#include "app.h"
#include "decor.h"

/*
 * 生成"源页面 -> 纸张目标矩形"的变换矩阵。
 * unit_square = 1 表示源是图像（MuPDF 图像以单位正方形为坐标系），
 * unit_square = 0 表示源是 PDF 页（坐标系为 fz_bound_page 的矩形）。
 * 只做等比缩放 + 90 度旋转 + 平移，发票内部内容不变形。
 */
fz_matrix placement_matrix(fz_rect src_bounds, fz_rect dst, int rotate, int unit_square)
{
    float dst_w = dst.x1 - dst.x0;
    float dst_h = dst.y1 - dst.y0;
    float uw = (rotate == 90 || rotate == 270) ? dst_h : dst_w; /* 未旋转内容宽 */
    float uh = (rotate == 90 || rotate == 270) ? dst_w : dst_h;
    fz_matrix m = fz_identity;
    fz_matrix rot;

    if (!unit_square) {
        float bw = src_bounds.x1 - src_bounds.x0;
        float bh = src_bounds.y1 - src_bounds.y0;
        if (bw <= 0) bw = 1;
        if (bh <= 0) bh = 1;
        m = fz_concat(fz_translate(-src_bounds.x0, -src_bounds.y0),
                      fz_scale(1.0f / bw, 1.0f / bh));
    }
    m = fz_concat(m, fz_scale(uw, uh));

    switch (rotate) {
    case 90:  rot = fz_make_matrix(0, 1, -1, 0, uh, 0); break;
    case 180: rot = fz_make_matrix(-1, 0, 0, -1, uw, uh); break;
    case 270: rot = fz_make_matrix(0, -1, 1, 0, 0, uw); break;
    default:  rot = fz_identity; break;
    }
    m = fz_concat(m, rot);
    m = fz_concat(m, fz_translate(dst.x0, dst.y0));
    return m;
}

static void draw_frame(fz_context *ctx, fz_device *dev, fz_rect r)
{
    fz_path *path = NULL;
    fz_stroke_state *stroke = NULL;
    float gray[1] = { 0.6f };
    fz_try(ctx) {
        path = fz_new_path(ctx);
        fz_moveto(ctx, path, r.x0, r.y0);
        fz_lineto(ctx, path, r.x1, r.y0);
        fz_lineto(ctx, path, r.x1, r.y1);
        fz_lineto(ctx, path, r.x0, r.y1);
        fz_closepath(ctx, path);
        stroke = fz_new_stroke_state(ctx);
        stroke->linewidth = 0.4f;
        fz_stroke_path(ctx, dev, path, stroke, fz_identity,
                       fz_device_gray(ctx), gray, 1.0f, fz_default_color_params);
    }
    fz_always(ctx) {
        fz_drop_stroke_state(ctx, stroke);
        fz_drop_path(ctx, path);
    }
    fz_catch(ctx) { /* 参考线失败不影响输出 */ }
}

static void render_item(fz_context *ctx, App *app, fz_device *dev, const PageItem *it, fz_rect cell)
{
    fz_rect bounds = app_page_bounds(ctx, it);
    fz_rect dst;
    fz_matrix m;

    layout_place_in_cell(&app->layout, cell,
                         bounds.x1 - bounds.x0, bounds.y1 - bounds.y0,
                         it->rotate, it->scale, it->dx_mm, it->dy_mm, &dst);

    if (it->src->type == SRC_PDF) {
        fz_page *page = NULL;
        fz_try(ctx) {
            page = fz_load_page(ctx, it->src->doc, it->page);
            m = placement_matrix(bounds, dst, it->rotate, 0);
            fz_run_page(ctx, page, dev, m, NULL);
        }
        fz_always(ctx) { fz_drop_page(ctx, page); }
        fz_catch(ctx) { /* 单页失败继续其他页 */ }
    } else {
        const RasterPage *rp = &it->src->pages[it->page];
        fz_buffer *buf = NULL;
        fz_image *img = NULL;
        fz_try(ctx) {
            buf = fz_new_buffer_from_shared_data(ctx, rp->data, rp->size);
            img = fz_new_image_from_buffer(ctx, buf);
            m = placement_matrix(fz_unit_rect, dst, it->rotate, 1);
            fz_fill_image(ctx, dev, img, m, 1.0f, fz_default_color_params);
        }
        fz_always(ctx) {
            fz_drop_image(ctx, img);
            fz_drop_buffer(ctx, buf);
        }
        fz_catch(ctx) { }
    }

    if (app->layout.draw_frame) draw_frame(ctx, dev, cell);
}

/* 把一张纸的所有内容画到设备；预览、打印、各像素带共用同一套绘制逻辑。 */
static void render_sheet_to_device(fz_context *ctx, App *app, fz_device *dev, int sheet)
{
    float pw, ph;
    Placement places[256];
    int n, i, per = app->layout.cols * app->layout.rows;

    if (per <= 0) per = 1;
    if (per > 256) per = 256;
    layout_paper_size(&app->layout, &pw, &ph);
    n = layout_sheet(app, sheet, places, per);
    for (i = 0; i < n; i++)
        render_item(ctx, app, dev, places[i].item, places[i].rect);
    decor_draw_sheet(ctx, dev, app, sheet, pw, ph);
}

/*
 * 分带渲染：只分配 [y0,y1) 这段像素行。
 * MuPDF 的 draw device 以 pixmap 原点作为 scissor，传入带偏移的 pixmap
 * 即可只绘制这一带，transform 仍用 fz_scale(zoom,zoom)，无需改坐标。
 * 这样 1200 DPI 打印时峰值内存也只相当于几百行像素。
 */
fz_pixmap *render_sheet_band(App *app, fz_context *ctx, int sheet, float dpi,
                             int y0, int y1)
{
    float pw, ph, zoom = dpi / 72.0f;
    fz_pixmap *pix = NULL;
    fz_device *dev = NULL;
    fz_irect bbox;
    int w;

    layout_paper_size(&app->layout, &pw, &ph);
    w = (int)(pw * zoom + 0.5f);
    if (w < 1) w = 1;
    if (y0 < 0) y0 = 0;
    if (y1 <= y0) y1 = y0 + 1;
    bbox = fz_make_irect(0, y0, w, y1);

    fz_try(ctx) {
        pix = fz_new_pixmap_with_bbox(ctx, fz_device_rgb(ctx), bbox, NULL, 0);
        fz_clear_pixmap_with_value(ctx, pix, 0xff);
        dev = fz_new_draw_device(ctx, fz_scale(zoom, zoom), pix);
        render_sheet_to_device(ctx, app, dev, sheet);
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
    }
    fz_catch(ctx) {
        fz_drop_pixmap(ctx, pix);
        pix = NULL;
    }
    return pix;
}

fz_pixmap *render_sheet(App *app, fz_context *ctx, int sheet, float dpi)
{
    float pw, ph;
    int h;
    layout_paper_size(&app->layout, &pw, &ph);
    h = (int)(ph * dpi / 72.0f + 0.5f);
    if (h < 1) h = 1;
    return render_sheet_band(app, ctx, sheet, dpi, 0, h);
}
