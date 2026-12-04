#include "decor.h"
#include <windows.h>

static fz_font *g_deco_font = NULL;
static unsigned char *g_deco_bytes = NULL;

/*
 * 预览/打印用屏幕坐标（y 向下），导出 PDF 用页面坐标（y 向上）。
 * 导出时仅把位置镜像过去，文字矩阵本身不再叠加 y 翻转，
 * 否则字形会被上下镜像。 */
static int g_pdf_coords = 0;
static float g_pdf_ph = 0.0f;

/* 加载系统 CJK 字体用于装饰文字；失败返回 NULL（装饰自动跳过，不影响主体）。 */
static fz_font *load_font(fz_context *ctx)
{
    static const wchar_t *cands[] = {
        L"C:\\Windows\\Fonts\\msyh.ttc",
        L"C:\\Windows\\Fonts\\msyh.ttf",
        L"C:\\Windows\\Fonts\\simsun.ttc",
        L"C:\\Windows\\Fonts\\simhei.ttf",
        L"C:\\Windows\\Fonts\\simsun.ttf"
    };
    int i;
    if (g_deco_font) return g_deco_font;
    for (i = 0; i < 5; i++) {
        size_t size = 0;
        unsigned char *bytes = read_file_bytes(cands[i], &size);
        if (!bytes) continue;
        fz_try(ctx) {
            fz_buffer *buf = fz_new_buffer_from_shared_data(ctx, bytes, size);
            g_deco_font = fz_new_font_from_buffer(ctx, NULL, buf, 0, 0);
            fz_drop_buffer(ctx, buf);
        }
        fz_catch(ctx) { g_deco_font = NULL; }
        if (g_deco_font) { g_deco_bytes = bytes; break; }
        free(bytes);
    }
    return g_deco_font;
}

static void show_plain(fz_context *ctx, fz_device *dev, fz_font *font, const char *utf8,
                       float x, float y, float size, float gray, float alpha)
{
    fz_text *text = NULL;
    float col[1] = { gray };
    if (g_pdf_coords) y = g_pdf_ph - y;
    fz_try(ctx) {
        fz_matrix trm = fz_scale(size, size);
        trm.e = x; trm.f = y;
        text = fz_new_text(ctx);
        fz_show_string(ctx, text, font, trm, utf8, 0, 0, FZ_BIDI_NEUTRAL, (fz_text_language)0);
        fz_fill_text(ctx, dev, text, fz_identity, fz_device_gray(ctx),
                     col, alpha, fz_default_color_params);
    }
    fz_always(ctx) { fz_drop_text(ctx, text); }
    fz_catch(ctx) { }
}

static void show_rot(fz_context *ctx, fz_device *dev, fz_font *font, const char *utf8,
                     float cx, float cy, float size, float angle, float gray, float alpha)
{
    fz_text *text = NULL;
    float col[1] = { gray };
    if (g_pdf_coords) { cy = g_pdf_ph - cy; angle = -angle; }
    fz_try(ctx) {
        fz_matrix trm = fz_concat(fz_scale(size, size), fz_rotate(angle));
        trm = fz_concat(trm, fz_translate(cx, cy));
        text = fz_new_text(ctx);
        fz_show_string(ctx, text, font, trm, utf8, 0, 0, FZ_BIDI_NEUTRAL, (fz_text_language)0);
        fz_fill_text(ctx, dev, text, fz_identity, fz_device_gray(ctx),
                     col, alpha, fz_default_color_params);
    }
    fz_always(ctx) { fz_drop_text(ctx, text); }
    fz_catch(ctx) { }
}

static void append_str(char *dst, size_t cap, const char *s)
{
    size_t n = strlen(dst);
    if (n + 1 >= cap) return;
    if (n) { strncat(dst, "  ", cap - n - 1); n = strlen(dst); }
    strncat(dst, s, cap - n - 1);
}

void decor_draw_sheet(fz_context *ctx, fz_device *dev, App *app, int sheet, float pw, float ph)
{
    Layout *lo = &app->layout;
    fz_font *font;
    int need = lo->draw_number || lo->watermark_on || lo->footer_page ||
               lo->footer_date || lo->footer_text[0];
    if (!need) return;
    font = load_font(ctx);
    if (!font) return;

    fz_try(ctx) {
        if (lo->watermark_on && lo->watermark[0])
            show_rot(ctx, dev, font, lo->watermark, pw * 0.30f, ph * 0.55f,
                     pw / 9.0f, -45.0f, 0.45f, 0.16f);

        if (lo->draw_number) {
            Placement places[256];
            int per = lo->cols * lo->rows, n, k;
            if (per < 1) per = 1;
            if (per > 256) per = 256;
            n = layout_sheet(app, sheet, places, per);
            for (k = 0; k < n; k++) {
                char buf[16];
                snprintf(buf, sizeof(buf), "%d", sheet * per + k + 1);
                show_plain(ctx, dev, font, buf,
                           places[k].rect.x0 + 3.0f, places[k].rect.y0 + 11.0f,
                           9.0f, 0.35f, 0.85f);
            }
        }

        {
            char foot[512];
            foot[0] = 0;
            if (lo->footer_page) {
                char b[32];
                snprintf(b, sizeof(b), "%d / %d", sheet + 1, layout_sheet_count(app));
                append_str(foot, sizeof(foot), b);
            }
            if (lo->footer_date) {
                SYSTEMTIME st;
                char b[32];
                GetLocalTime(&st);
                snprintf(b, sizeof(b), "%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
                append_str(foot, sizeof(foot), b);
            }
            if (lo->footer_text[0]) append_str(foot, sizeof(foot), lo->footer_text);
            if (foot[0])
                show_plain(ctx, dev, font, foot, MM2PT(lo->margin_mm),
                           ph - MM2PT(5), 8.0f, 0.30f, 0.9f);
        }
    }
    fz_catch(ctx) { }
}

void decor_draw_sheet_pdf(fz_context *ctx, fz_device *dev, App *app,
                          int sheet, float pw, float ph)
{
    g_pdf_coords = 1;
    g_pdf_ph = ph;
    fz_try(ctx) {
        decor_draw_sheet(ctx, dev, app, sheet, pw, ph);
    }
    fz_always(ctx) {
        g_pdf_coords = 0;
    }
    fz_catch(ctx) { /* 装饰失败不影响发票导出 */ }
}
