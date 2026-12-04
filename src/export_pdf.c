#include "app.h"
#include "decor.h"
#include <mupdf/pdf/annot.h>
#include <mupdf/pdf/form.h>
#include <mupdf/pdf/page.h>
#include <mupdf/pdf/font.h>

/*
 * 导出 PDF：严格保持发票原始内容。
 *  - PDF 页：把源页深拷贝(graft)进目标文档，再包装成 Form XObject，
 *    内容流、字体、矢量图形、二维码原样保留，只在外层做 cm 等比变换；
 *  - 图片 / OFD 渲染结果：原始 PNG/JPEG 字节直接作为图像 XObject 嵌入。
 */

typedef struct {
    Source *src;
    int page;
    pdf_obj *obj;       /* XObject 间接引用 */
    char name[16];      /* 资源名 R0,R1... */
    pdf_obj *overlay_obj; /* 批注/表单外观叠加层 */
    char overlay_name[16]; /* 资源名 A0,A1... */
    int temp_page;      /* graft 产生的临时页号，最后删除 */
} XRef;

static fz_buffer *load_contents_buffer(fz_context *ctx, pdf_obj *pageobj)
{
    pdf_obj *contents = pdf_dict_get(ctx, pageobj, PDF_NAME(Contents));
    fz_buffer *out = fz_new_buffer(ctx, 1024);
    fz_try(ctx) {
        if (pdf_is_array(ctx, contents)) {
            int i, n = pdf_array_len(ctx, contents);
            for (i = 0; i < n; i++) {
                fz_buffer *part = pdf_load_stream(ctx, pdf_array_get(ctx, contents, i));
                fz_try(ctx) {
                    fz_append_buffer(ctx, out, part);
                    fz_append_data(ctx, out, "\n", 1);
                }
                fz_always(ctx) { fz_drop_buffer(ctx, part); }
                fz_catch(ctx) { fz_rethrow(ctx); }
            }
        } else if (contents) {
            fz_buffer *part = pdf_load_stream(ctx, contents);
            fz_try(ctx) { fz_append_buffer(ctx, out, part); }
            fz_always(ctx) { fz_drop_buffer(ctx, part); }
            fz_catch(ctx) { fz_rethrow(ctx); }
        }
    }
    fz_catch(ctx) {
        fz_drop_buffer(ctx, out);
        fz_rethrow(ctx);
    }
    return out;
}

static pdf_obj *make_form_from_grafted_page(fz_context *ctx, pdf_document *out,
                                            pdf_obj *pageobj, fz_rect bbox)
{
    pdf_obj *res = pdf_dict_get(ctx, pageobj, PDF_NAME(Resources));
    pdf_obj *xo = NULL;
    fz_buffer *buf = load_contents_buffer(ctx, pageobj);
    fz_try(ctx) {
        if (!res) res = pdf_new_dict(ctx, out, 4);
        xo = pdf_new_xobject(ctx, out, bbox, fz_identity, res, buf);
    }
    fz_always(ctx) { fz_drop_buffer(ctx, buf); }
    fz_catch(ctx) { fz_rethrow(ctx); }
    return xo;
}

/* 将 PDF 批注/表单外观记录为独立矢量 Form XObject；不改动原始页面内容流和字体资源。 */
static pdf_obj *make_annot_overlay_form(fz_context *ctx, pdf_document *out,
                                        pdf_document *srcdoc, int page_no,
                                        fz_rect bbox, fz_matrix page_ctm)
{
    pdf_page *sp = NULL;
    pdf_obj *res = NULL, *xo = NULL;
    fz_buffer *contents = NULL;
    fz_device *dev = NULL;

    fz_try(ctx) {
        sp = (pdf_page *)fz_load_page(ctx, (fz_document *)srcdoc, page_no);
        if (!pdf_first_annot(ctx, sp) && !pdf_first_widget(ctx, sp))
            break;
        res = pdf_new_dict(ctx, out, 4);
        contents = fz_new_buffer(ctx, 1024);
        dev = pdf_new_pdf_device(ctx, out, fz_invert_matrix(page_ctm), res, contents);
        fz_try(ctx) { pdf_run_page_annots_with_usage(ctx, sp, dev, fz_identity, "View", NULL); }
        fz_catch(ctx) { fz_report_error(ctx); }
        fz_try(ctx) { pdf_run_page_widgets_with_usage(ctx, sp, dev, fz_identity, "View", NULL); }
        fz_catch(ctx) { fz_report_error(ctx); }
        fz_close_device(ctx, dev);
        xo = pdf_new_xobject(ctx, out, bbox, fz_identity, res, contents);
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_buffer(ctx, contents);
        pdf_drop_obj(ctx, res);
        fz_drop_page(ctx, (fz_page *)sp);
    }
    fz_catch(ctx) {
        pdf_drop_obj(ctx, xo);
        xo = NULL;
    }
    return xo;
}

static void append_cm(fz_context *ctx, fz_buffer *buf, fz_matrix m, const char *name)
{
    char line[256];
    snprintf(line, sizeof(line),
             "q\n%.6f %.6f %.6f %.6f %.4f %.4f cm\n/%s Do\nQ\n",
             m.a, m.b, m.c, m.d, m.e, m.f, name);
    fz_append_string(ctx, buf, line);
}

int export_pdf(App *app, fz_context *ctx, const wchar_t *wpath, char *err, size_t errcap)
{
    pdf_document *out = NULL;
    XRef *xrefs = NULL;
    int xref_count = 0, ok = 0, decor_used = 0;
    int sheets, s, i;
    char *path_utf8 = wide_to_utf8(wpath);
    float pw, ph;
    pdf_write_options opts;

    err[0] = 0;
    if (app->item_count == 0) { snprintf(err, errcap, "没有可导出的发票"); goto done; }
    if (!path_utf8) { snprintf(err, errcap, "路径编码失败"); goto done; }

    xrefs = (XRef *)calloc((size_t)app->item_count, sizeof(XRef));
    if (!xrefs) { snprintf(err, errcap, "内存不足"); goto done; }

    layout_paper_size(&app->layout, &pw, &ph);
    sheets = layout_sheet_count(app);

    fz_try(ctx) {
        out = pdf_create_document(ctx);

        /* 1. 为每个发票页准备 XObject */
        for (i = 0; i < app->item_count; i++) {
            PageItem *it = &app->items[i];
            XRef *xr = &xrefs[xref_count];
            int j, found = 0;
            if (it->no_layout) continue; /* XML 纯数据不参与导出 */
            for (j = 0; j < xref_count; j++) {
                if (xrefs[j].src == it->src && xrefs[j].page == it->page) { found = 1; break; }
            }
            if (found) continue;
            xr->src = it->src;
            xr->page = it->page;
            xr->obj = NULL;
            xr->overlay_obj = NULL;
            xr->temp_page = -1;
            snprintf(xr->name, sizeof(xr->name), "R%d", xref_count);
            snprintf(xr->overlay_name, sizeof(xr->overlay_name), "A%d", xref_count);

            if (it->src->type == SRC_PDF) {
                pdf_document *srcdoc = (pdf_document *)it->src->doc;
                pdf_obj *pageobj;
                fz_rect box;
                fz_matrix page_ctm;
                xr->temp_page = pdf_count_pages(ctx, out);
                pdf_graft_page(ctx, out, -1, srcdoc, it->page);
                pageobj = pdf_lookup_page_obj(ctx, out, xr->temp_page);
                pdf_page_obj_transform_box(ctx, pageobj, &box, &page_ctm, FZ_CROP_BOX);
                xr->obj = make_form_from_grafted_page(ctx, out, pageobj, box);
                xr->overlay_obj = make_annot_overlay_form(ctx, out, srcdoc, it->page, box, page_ctm);
            } else {
                const RasterPage *rp = &it->src->pages[it->page];
                fz_buffer *buf = fz_new_buffer_from_shared_data(ctx, rp->data, rp->size);
                fz_image *img = NULL;
                fz_try(ctx) {
                    img = fz_new_image_from_buffer(ctx, buf);
                    xr->obj = pdf_add_image(ctx, out, img);
                }
                fz_always(ctx) {
                    fz_drop_image(ctx, img);
                    fz_drop_buffer(ctx, buf);
                }
                fz_catch(ctx) { fz_rethrow(ctx); }
            }
            xref_count++;
        }

        /* 2. 删除 graft 进来的临时页，只保留 XObject 对象 */
        for (i = xref_count - 1; i >= 0; i--) {
            if (xrefs[i].temp_page >= 0) {
                int k, tp = xrefs[i].temp_page;
                pdf_delete_page(ctx, out, tp);
                for (k = 0; k < xref_count; k++)
                    if (xrefs[k].temp_page > tp) xrefs[k].temp_page--;
            }
        }

        /* 3. 逐张纸生成页面 */
        for (s = 0; s < sheets; s++) {
            Placement places[256];
            int per = app->layout.cols * app->layout.rows;
            int n, k;
            fz_buffer *content = fz_new_buffer(ctx, 4096);
            pdf_obj *resources = pdf_new_dict(ctx, out, 4);
            pdf_obj *xobjs = pdf_new_dict(ctx, out, 8);
            pdf_obj *page = NULL;

            if (per <= 0) per = 1;
            if (per > 256) per = 256;

            fz_try(ctx) {
                pdf_dict_put(ctx, resources, PDF_NAME(XObject), xobjs);
                n = layout_sheet(app, s, places, per);
                for (k = 0; k < n; k++) {
                    const PageItem *it = places[k].item;
                    fz_rect bounds = app_page_bounds(ctx, it);
                    fz_rect dst, dpage;
                    fz_matrix m;
                    int xi;
                    for (xi = 0; xi < xref_count; xi++)
                        if (xrefs[xi].src == it->src && xrefs[xi].page == it->page) break;
                    if (xi == xref_count) continue;

                    layout_place_in_cell(&app->layout, places[k].rect,
                                         bounds.x1 - bounds.x0, bounds.y1 - bounds.y0,
                                         it->rotate, it->scale, it->dx_mm, it->dy_mm, &dst);
                    /* dst 是自上而下的纸张坐标；PDF 页面坐标自下而上，只换算矩形位置，
                     * 不能在内容矩阵上再叠一次 y 翻转（会让发票上下镜像）。 */
                    dpage = fz_make_rect(dst.x0, ph - dst.y1, dst.x1, ph - dst.y0);
                    if (it->src->type == SRC_PDF) {
                        /* PDF 页：graft 后内容流仍是源页原始坐标，
                         * 源页空间(经 page_ctm)与 dst 同为自上而下，最后再翻到 PDF 页坐标。 */
                        fz_matrix page_ctm = fz_identity;
                        fz_rect box;
                        pdf_document *srcdoc = (pdf_document *)it->src->doc;
                        pdf_page *sp = (pdf_page *)fz_load_page(ctx, (fz_document *)srcdoc, it->page);
                        fz_try(ctx) { pdf_page_transform(ctx, sp, &box, &page_ctm); }
                        fz_always(ctx) { fz_drop_page(ctx, (fz_page *)sp); }
                        fz_catch(ctx) { fz_rethrow(ctx); }
                        m = placement_matrix(bounds, dst, it->rotate, 0);
                        m = fz_concat(fz_concat(page_ctm, m), fz_make_matrix(1, 0, 0, -1, 0, ph));
                    } else {
                        m = placement_matrix(fz_unit_rect, dpage, (360 - it->rotate) % 360, 1);
                    }
                    pdf_dict_put(ctx, xobjs, pdf_new_name(ctx, xrefs[xi].name), xrefs[xi].obj);
                    append_cm(ctx, content, m, xrefs[xi].name);
                    if (it->src->type == SRC_PDF && xrefs[xi].overlay_obj) {
                        pdf_dict_put(ctx, xobjs, pdf_new_name(ctx, xrefs[xi].overlay_name), xrefs[xi].overlay_obj);
                        append_cm(ctx, content, m, xrefs[xi].overlay_name);
                    }

                    if (app->layout.draw_frame) {
                        fz_rect c = places[k].rect;
                        char line[200];
                        snprintf(line, sizeof(line),
                                 "0.6 0.6 0.6 RG 0.4 w\n%.3f %.3f %.3f %.3f re S\n",
                                 c.x0, ph - c.y1, c.x1 - c.x0, c.y1 - c.y0);
                        fz_append_string(ctx, content, line);
                    }
                }
                /* 装饰层改为纯矢量内容流。
                 * 旧版把水印/编号/页脚渲染成 200 DPI 透明位图再嵌入 PDF，
                 * 打印放大时文字明显发虚；改用 pdf device 直接写文字与透明度，
                 * 无限分辨率且体积更小。独立资源字典包成 Form XObject，
                 * 避免与页面 R0/A0 资源重名。
                 * 注意：不能在内容流里叠加 y 翻转矩阵，否则字形会上下镜像；
                 * 坐标换算由 decor_draw_sheet_pdf 在绘制时完成。 */
                if (app->layout.draw_number || app->layout.watermark_on ||
                    app->layout.footer_page || app->layout.footer_date || app->layout.footer_text[0]) {
                    decor_used = 1;
                    fz_buffer *dbuf = NULL;
                    pdf_obj *dres = NULL, *dxo = NULL;
                    fz_device *ddev = NULL;
                    fz_try(ctx) {
                        dbuf = fz_new_buffer(ctx, 1024);
                        dres = pdf_new_dict(ctx, out, 4);
                        ddev = pdf_new_pdf_device(ctx, out, fz_identity, dres, dbuf);
                        decor_draw_sheet_pdf(ctx, ddev, app, s, pw, ph);
                        fz_close_device(ctx, ddev);
                        fz_drop_device(ctx, ddev); ddev = NULL;
                        dxo = pdf_new_xobject(ctx, out, fz_make_rect(0, 0, pw, ph),
                                              fz_identity, dres, dbuf);
                        pdf_dict_put(ctx, xobjs, pdf_new_name(ctx, "Decor"), dxo);
                        append_cm(ctx, content, fz_identity, "Decor");
                    }
                    fz_always(ctx) {
                        if (ddev) fz_drop_device(ctx, ddev);
                        pdf_drop_obj(ctx, dxo);
                        pdf_drop_obj(ctx, dres);
                        fz_drop_buffer(ctx, dbuf);
                    }
                    fz_catch(ctx) { /* 装饰失败不影响发票导出 */ }
                }
                page = pdf_add_page(ctx, out, fz_make_rect(0, 0, pw, ph), 0, resources, content);
                pdf_insert_page(ctx, out, -1, page);
            }
            fz_always(ctx) {
                if (page) pdf_drop_obj(ctx, page);
                pdf_drop_obj(ctx, resources);
                pdf_drop_obj(ctx, xobjs);
                fz_drop_buffer(ctx, content);
            }
            fz_catch(ctx) { fz_rethrow(ctx); }
        }

        /* 装饰文字由 pdf device 写入系统 CJK 字体，默认会嵌入整套字体
         * （微软雅黑 TTC 约 19MB）。写盘前做字体子集化，只留下用到的字形。 */
        if (decor_used) {
            fz_try(ctx) { pdf_subset_fonts(ctx, out, 0, NULL); }
            fz_catch(ctx) { /* 子集化失败不影响导出，只是体积略大 */ }
        }
        opts = pdf_default_write_options;
        opts.do_garbage = 1;
        opts.do_compress = 1;
        opts.do_compress_images = 1;
        pdf_save_document(ctx, out, path_utf8, &opts);
        ok = 1;
    }
    fz_catch(ctx) {
        snprintf(err, errcap, "导出失败：%s", fz_caught_message(ctx));
        ok = 0;
    }

done:
    if (out) pdf_drop_document(ctx, out);
    free(xrefs);
    free(path_utf8);
    return ok;
}
