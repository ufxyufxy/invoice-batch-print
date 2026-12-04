#include "app.h"

void layout_paper_size(const Layout *lo, float *w_pt, float *h_pt)
{
    float w = 210.0f, h = 297.0f;
    switch (lo->paper) {
    case PAPER_A5: w = 148.0f; h = 210.0f; break;
    case PAPER_A3: w = 297.0f; h = 420.0f; break;
    case PAPER_B5: w = 176.0f; h = 250.0f; break;
    case PAPER_LETTER: w = 215.9f; h = 279.4f; break;
    case PAPER_LEGAL: w = 215.9f; h = 355.6f; break;
    default: break;
    }
    if (lo->landscape) { float t = w; w = h; h = t; }
    *w_pt = MM2PT(w);
    *h_pt = MM2PT(h);
}

int layout_sheet_count(const App *app)
{
    int per = app->layout.cols * app->layout.rows;
    int i, count = 0;
    if (per <= 0) per = 1;
    for (i = 0; i < app->item_count; i++)
        if (!app->items[i].no_layout) count++;
    if (count == 0) return 0;
    return (count + per - 1) / per;
}

/* 第 n 个可排版项在 items 中的索引；无则 -1 */
static int layout_nth_index(const App *app, int n)
{
    int i, c = 0;
    for (i = 0; i < app->item_count; i++) {
        if (app->items[i].no_layout) continue;
        if (c == n) return i;
        c++;
    }
    return -1;
}

/* item 的逻辑排版序号（前面可排版项数量）；no_layout 项返回 -1 */
int layout_logical_index(const App *app, int item_index)
{
    int i, c = 0;
    if (item_index < 0 || item_index >= app->item_count) return -1;
    if (app->items[item_index].no_layout) return -1;
    for (i = 0; i < item_index; i++)
        if (!app->items[i].no_layout) c++;
    return c;
}

/* 单元格尺寸(点) */
static void cell_size(const Layout *lo, float paper_w, float paper_h, float *cw, float *ch)
{
    float margin = MM2PT(lo->margin_mm);
    float gx = MM2PT(lo->gap_x_mm);
    float gy = MM2PT(lo->gap_y_mm);
    int cols = lo->cols > 0 ? lo->cols : 1;
    int rows = lo->rows > 0 ? lo->rows : 1;
    float avail_w = paper_w - 2 * margin - gx * (cols - 1);
    float avail_h = paper_h - 2 * margin - gy * (rows - 1);
    if (avail_w < 1) avail_w = 1;
    if (avail_h < 1) avail_h = 1;
    *cw = avail_w / cols;
    *ch = avail_h / rows;
}

/* 计算某一项在单元格中的目标矩形；src_w/src_h 为原始尺寸(点)，已含页面旋转 */
void layout_place_in_cell(const Layout *lo, fz_rect cell, float src_w, float src_h,
                          int rotate, float user_scale, float dx_mm, float dy_mm,
                          fz_rect *out)
{
    float rw = src_w, rh = src_h;
    float scale, w, h, x, y;

    if (rotate == 90 || rotate == 270) { rw = src_h; rh = src_w; }
    if (rw <= 0) rw = 1;
    if (rh <= 0) rh = 1;

    if (lo->scale_mode == SCALE_ORIGINAL)
        scale = 1.0f;
    else {
        float sx = (cell.x1 - cell.x0) / rw;
        float sy = (cell.y1 - cell.y0) / rh;
        scale = sx < sy ? sx : sy;
    }
    scale *= (user_scale > 0.01f ? user_scale : 1.0f);
    w = rw * scale;
    h = rh * scale;

    if (lo->align == ALIGN_TOPLEFT) {
        x = cell.x0;
        y = cell.y0;
    } else {
        x = cell.x0 + ((cell.x1 - cell.x0) - w) / 2.0f;
        y = cell.y0 + ((cell.y1 - cell.y0) - h) / 2.0f;
    }
    x += MM2PT(dx_mm);
    y += MM2PT(dy_mm);
    *out = fz_make_rect(x, y, x + w, y + h);
}

fz_rect layout_cell_rect(const Layout *lo, float paper_w, float paper_h, int slot)
{
    float cw, ch, margin = MM2PT(lo->margin_mm);
    float gx = MM2PT(lo->gap_x_mm), gy = MM2PT(lo->gap_y_mm);
    int cols = lo->cols > 0 ? lo->cols : 1;
    int col = slot % cols;
    int row = slot / cols;
    float x, y;
    cell_size(lo, paper_w, paper_h, &cw, &ch);
    x = margin + col * (cw + gx);
    y = margin + row * (ch + gy);
    return fz_make_rect(x, y, x + cw, y + ch);
}

int layout_sheet(const App *app, int sheet, Placement *out, int cap)
{
    float pw, ph, cw, ch;
    int per = app->layout.cols * app->layout.rows;
    int i, n = 0;
    if (per <= 0) per = 1;
    layout_paper_size(&app->layout, &pw, &ph);
    cell_size(&app->layout, pw, ph, &cw, &ch);
    for (i = 0; i < per; i++) {
        int logical = sheet * per + i;
        int idx = layout_nth_index(app, logical);
        if (idx < 0 || n >= cap) break;
        out[n].item = &app->items[idx];
        out[n].rect = layout_cell_rect(&app->layout, pw, ph, i);
        n++;
    }
    return n;
}
