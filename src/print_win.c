#include "app.h"
#include <windows.h>
#include <commdlg.h>

/* 每个像素带的高度（源像素行）。分带后 1200 DPI 打印的峰值内存也只有几 MB。 */
#define PRINT_BAND_ROWS 384

/*
 * 把 MuPDF RGB pixmap 转成 24 位 top-down DIB 并拉伸到打印机 DC。
 * biHeight 取负值表示自上而下，分带渲染可按行直接输出，无需整页上下翻转。
 */
static int blit_band(HDC dc, fz_pixmap *pix, int x, int y, int w, int h)
{
    BITMAPINFO bi;
    unsigned char *bits;
    int stride = ((pix->w * 3 + 3) / 4) * 4;
    int row, col, n = pix->n;

    if (w <= 0 || h <= 0) return 1;
    bits = (unsigned char *)malloc((size_t)stride * pix->h);
    if (!bits) return 0;
    for (row = 0; row < pix->h; row++) {
        const unsigned char *src = pix->samples + (size_t)row * pix->stride;
        unsigned char *dst = bits + (size_t)row * stride;
        for (col = 0; col < pix->w; col++) {
            const unsigned char *s = src + (size_t)col * n;
            unsigned char *d = dst + col * 3;
            if (n >= 3) { d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; }
            else { d[0] = d[1] = d[2] = s[0]; }
        }
    }
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = pix->w;
    bi.bmiHeader.biHeight = -pix->h;   /* top-down DIB */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(dc, x, y, w, h, 0, 0, pix->w, pix->h, bits, &bi,
                  DIB_RGB_COLORS, SRCCOPY);
    free(bits);
    return 1;
}

/* 逐像素带渲染并输出一张纸；返回 0 表示中途渲染/内存失败。 */
static int print_one_sheet(HDC dc, App *app, fz_context *ctx, int sheet,
                           float dpi, int out_w, int out_h, int ox, int oy)
{
    float zoom = dpi / 72.0f;
    float pw, ph;
    int W, H, y0, ok = 1;

    layout_paper_size(&app->layout, &pw, &ph);
    W = (int)(pw * zoom + 0.5f);
    H = (int)(ph * zoom + 0.5f);
    if (W < 1) W = 1;
    if (H < 1) H = 1;

    for (y0 = 0; y0 < H; y0 += PRINT_BAND_ROWS) {
        int y1 = y0 + PRINT_BAND_ROWS;
        int ty0, ty1;
        fz_pixmap *pix;
        if (y1 > H) y1 = H;
        pix = render_sheet_band(app, ctx, sheet, dpi, y0, y1);
        if (!pix) { ok = 0; break; }
        ty0 = oy + (int)((double)y0 * out_h / H + 0.5);
        ty1 = oy + (int)((double)y1 * out_h / H + 0.5);
        if (ty1 <= ty0) ty1 = ty0 + 1;
        if (!blit_band(dc, pix, ox, ty0, out_w, ty1 - ty0)) ok = 0;
        fz_drop_pixmap(ctx, pix);
        if (!ok) break;
    }
    return ok;
}

int print_sheets(App *app, fz_context *ctx, void *hwnd, char *err, size_t errcap)
{
    PRINTDLGW pd;
    DOCINFOW di;
    HDC dc;
    int dpi_x, dpi_y, area_w, area_h, sheets, s;
    int out_w, out_h, ox, oy;
    float pw, ph, dpi;
    int ok = 0;

    err[0] = 0;
    if (app->item_count == 0) { snprintf(err, errcap, "没有可打印的发票"); return 0; }

    memset(&pd, 0, sizeof(pd));
    pd.lStructSize = sizeof(pd);
    pd.hwndOwner = (HWND)hwnd;
    pd.Flags = PD_RETURNDC | PD_ALLPAGES | PD_NOSELECTION;
    pd.nCopies = 1;
    if (!PrintDlgW(&pd)) return 0; /* 用户取消 */
    if (!pd.hDC) { snprintf(err, errcap, "无法获取打印机"); return 0; }

    dc = pd.hDC;
    dpi_x = GetDeviceCaps(dc, LOGPIXELSX);
    dpi_y = GetDeviceCaps(dc, LOGPIXELSY);
    area_w = GetDeviceCaps(dc, HORZRES);
    area_h = GetDeviceCaps(dc, VERTRES);
    if (dpi_x <= 0) dpi_x = 600;
    if (dpi_y <= 0) dpi_y = dpi_x;

    layout_paper_size(&app->layout, &pw, &ph);
    sheets = layout_sheet_count(app);

    /*
     * 渲染 DPI 与纸张适配系数解耦：
     * 旧版用 fit（可打印区 / 整张纸）去乘打印机 DPI，驱动只要把 HORZRES
     * 报得偏小就会把渲染 DPI 压到一两百，打印出来自然发虚。
     * 现在渲染 DPI 固定为用户设定的输出精度（默认 600，可选 1200），
     * fit 只用于把成品图缩放到可打印区，绝不降低渲染分辨率。
     */
    dpi = (float)g_output_dpi;
    {
        float native_w = pw * dpi_x / 72.0f;
        float native_h = ph * dpi_y / 72.0f;
        float fit = 1.0f;
        if (area_w > 0 && native_w > 0) {
            float f = (float)area_w / native_w;
            if (f < fit) fit = f;
        }
        if (area_h > 0 && native_h > 0) {
            float f = (float)area_h / native_h;
            if (f < fit) fit = f;
        }
        if (fit > 1.0f) fit = 1.0f;
        out_w = (int)(native_w * fit + 0.5f);
        out_h = (int)(native_h * fit + 0.5f);
    }
    if (out_w < 1) out_w = 1;
    if (out_h < 1) out_h = 1;
    if (area_w <= 0) area_w = out_w;
    if (area_h <= 0) area_h = out_h;
    ox = (area_w - out_w) / 2;
    oy = (area_h - out_h) / 2;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;

    /* 预检：先渲染一个像素带，内存不足则自动降档，避免打印中途失败重印。 */
    for (;;) {
        fz_pixmap *probe = render_sheet_band(app, ctx, 0, dpi, 0, PRINT_BAND_ROWS);
        if (probe) { fz_drop_pixmap(ctx, probe); break; }
        if (dpi <= 150.0f) {
            snprintf(err, errcap, "内存不足，无法按当前输出精度渲染，请降低输出精度后重试");
            goto cleanup;
        }
        dpi /= 2.0f;
        if (dpi < 150.0f) dpi = 150.0f;
    }

    memset(&di, 0, sizeof(di));
    di.cbSize = sizeof(di);
    di.lpszDocName = L"电子发票批量排版打印";

    if (StartDocW(dc, &di) > 0) {
        ok = 1;
        for (s = 0; s < sheets; s++) {
            if (StartPage(dc) <= 0) break;
            SetStretchBltMode(dc, HALFTONE);   /* 缩放时保留细节，不用 COLORONCOLOR */
            SetBrushOrgEx(dc, 0, 0, NULL);
            if (!print_one_sheet(dc, app, ctx, s, dpi, out_w, out_h, ox, oy)) {
                ok = 0;
                EndPage(dc);
                break;
            }
            EndPage(dc);
        }
        EndDoc(dc);
        if (!ok && !err[0])
            snprintf(err, errcap, "打印渲染失败（内存不足），请降低输出精度后重试");
    } else {
        snprintf(err, errcap, "启动打印任务失败");
    }

cleanup:
    DeleteDC(dc);
    if (pd.hDevMode) GlobalFree(pd.hDevMode);
    if (pd.hDevNames) GlobalFree(pd.hDevNames);
    return ok && err[0] == 0;
}
