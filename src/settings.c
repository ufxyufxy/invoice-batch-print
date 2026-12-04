#include "settings.h"
#include <windows.h>

static void ini_path(wchar_t *out, size_t cap)
{
    wchar_t exe[MAX_PATH];
    wchar_t *slash;
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    exe[n] = 0;
    slash = wcsrchr(exe, L'\\');
    if (slash) *slash = 0;
    _snwprintf(out, (int)cap - 1, L"%s\\invoice-xp.ini", exe);
    out[cap - 1] = 0;
}

static int rd_str(const wchar_t *sec, const wchar_t *key, wchar_t *buf, int cap)
{
    wchar_t ini[MAX_PATH];
    ini_path(ini, MAX_PATH);
    GetPrivateProfileStringW(sec, key, L"", buf, cap, ini);
    return buf[0] != 0;
}

static int rd_int(const wchar_t *sec, const wchar_t *key, int def)
{
    wchar_t buf[64];
    if (!rd_str(sec, key, buf, 63)) return def;
    return _wtoi(buf);
}

static float rd_float(const wchar_t *sec, const wchar_t *key, float def)
{
    wchar_t buf[64];
    char mb[64];
    if (!rd_str(sec, key, buf, 63)) return def;
    if (!WideCharToMultiByte(CP_UTF8, 0, buf, -1, mb, sizeof(mb), NULL, NULL)) return def;
    return (float)atof(mb);
}

static void wr_str(const wchar_t *sec, const wchar_t *key, const wchar_t *val)
{
    wchar_t ini[MAX_PATH];
    ini_path(ini, MAX_PATH);
    WritePrivateProfileStringW(sec, key, val, ini);
}

static void wr_int(const wchar_t *sec, const wchar_t *key, int v)
{
    wchar_t buf[32];
    _snwprintf(buf, 31, L"%d", v);
    buf[31] = 0;
    wr_str(sec, key, buf);
}

static void wr_float(const wchar_t *sec, const wchar_t *key, float v)
{
    wchar_t buf[48];
    _snwprintf(buf, 47, L"%g", (double)v);
    buf[47] = 0;
    wr_str(sec, key, buf);
}

#define SEC L"layout"

void settings_load_layout(Layout *lo)
{
    wchar_t buf[256];
    lo->paper       = rd_int(SEC, L"paper", lo->paper);
    lo->landscape   = rd_int(SEC, L"landscape", lo->landscape);
    lo->cols        = rd_int(SEC, L"cols", lo->cols);
    lo->rows        = rd_int(SEC, L"rows", lo->rows);
    lo->margin_mm   = rd_float(SEC, L"margin", lo->margin_mm);
    lo->gap_x_mm    = rd_float(SEC, L"gapx", lo->gap_x_mm);
    lo->gap_y_mm    = rd_float(SEC, L"gapy", lo->gap_y_mm);
    lo->scale_mode  = rd_int(SEC, L"scalemode", lo->scale_mode);
    lo->align       = rd_int(SEC, L"align", lo->align);
    lo->draw_frame  = rd_int(SEC, L"frame", lo->draw_frame);
    lo->draw_number = rd_int(SEC, L"number", 0);
    lo->watermark_on= rd_int(SEC, L"wmon", 0);
    lo->footer_page = rd_int(SEC, L"ftpage", 0);
    lo->footer_date = rd_int(SEC, L"ftdate", 0);
    if (lo->cols < 1) lo->cols = 1;
    if (lo->rows < 1) lo->rows = 1;
    if (lo->cols > 10) lo->cols = 10;
    if (lo->rows > 10) lo->rows = 10;
    if (rd_str(SEC, L"wmtext", buf, 255)) {
        char *u = wide_to_utf8(buf);
        if (u) { strncpy(lo->watermark, u, sizeof(lo->watermark) - 1); free(u); }
    }
    if (rd_str(SEC, L"fttext", buf, 255)) {
        char *u = wide_to_utf8(buf);
        if (u) { strncpy(lo->footer_text, u, sizeof(lo->footer_text) - 1); free(u); }
    }
}

void settings_save_layout(const Layout *lo)
{
    wchar_t *w;
    wr_int(SEC, L"paper", lo->paper);
    wr_int(SEC, L"landscape", lo->landscape);
    wr_int(SEC, L"cols", lo->cols);
    wr_int(SEC, L"rows", lo->rows);
    wr_float(SEC, L"margin", lo->margin_mm);
    wr_float(SEC, L"gapx", lo->gap_x_mm);
    wr_float(SEC, L"gapy", lo->gap_y_mm);
    wr_int(SEC, L"scalemode", lo->scale_mode);
    wr_int(SEC, L"align", lo->align);
    wr_int(SEC, L"frame", lo->draw_frame);
    wr_int(SEC, L"number", lo->draw_number);
    wr_int(SEC, L"wmon", lo->watermark_on);
    wr_int(SEC, L"ftpage", lo->footer_page);
    wr_int(SEC, L"ftdate", lo->footer_date);
    w = utf8_to_wide(lo->watermark);
    if (w) { wr_str(SEC, L"wmtext", w); free(w); }
    w = utf8_to_wide(lo->footer_text);
    if (w) { wr_str(SEC, L"fttext", w); free(w); }
}

int settings_load_files(wchar_t ***out_paths)
{
    int n = rd_int(L"files", L"count", 0), i, got = 0;
    wchar_t **arr;
    *out_paths = NULL;
    if (n <= 0 || n > 4096) return 0;
    arr = (wchar_t **)calloc((size_t)n, sizeof(wchar_t *));
    if (!arr) return 0;
    for (i = 0; i < n; i++) {
        wchar_t key[32], buf[MAX_PATH];
        _snwprintf(key, 31, L"f%d", i);
        key[31] = 0;
        if (rd_str(L"files", key, buf, MAX_PATH - 1)) arr[got++] = _wcsdup(buf);
    }
    *out_paths = arr;
    return got;
}

void settings_save_files(App *app)
{
    int i;
    wr_str(L"files", NULL, NULL); /* 清空整个 section */
    wr_int(L"files", L"count", app->source_count);
    for (i = 0; i < app->source_count; i++) {
        wchar_t key[32];
        _snwprintf(key, 31, L"f%d", i);
        key[31] = 0;
        wr_str(L"files", key, app->sources[i]->wpath);
    }
}

static void make_pkey(const wchar_t *wpath, int page, wchar_t *out, size_t cap)
{
    _snwprintf(out, (int)cap - 1, L"%s#%d", wpath, page);
    out[cap - 1] = 0;
}

int settings_get_printed(const wchar_t *wpath, int page)
{
    wchar_t key[MAX_PATH + 16], buf[8];
    make_pkey(wpath, page, key, MAX_PATH + 16);
    if (!rd_str(L"printed", key, buf, 7)) return 0;
    return buf[0] == L'1';
}

void settings_set_printed(const wchar_t *wpath, int page, int printed)
{
    wchar_t key[MAX_PATH + 16];
    make_pkey(wpath, page, key, MAX_PATH + 16);
    wr_str(L"printed", key, printed ? L"1" : NULL);
}

int settings_get_remember(void) { return rd_int(L"ui", L"remember", 1); }
void settings_set_remember(int on) { wr_int(L"ui", L"remember", on); }

int settings_get_dpi(void)
{
    int v = rd_int(L"ui", L"dpi", OUTPUT_DPI_DEFAULT);
    if (v < OUTPUT_DPI_MIN) v = OUTPUT_DPI_MIN;
    if (v > OUTPUT_DPI_MAX) v = OUTPUT_DPI_MAX;
    return v;
}

void settings_set_dpi(int dpi)
{
    if (dpi < OUTPUT_DPI_MIN) dpi = OUTPUT_DPI_MIN;
    if (dpi > OUTPUT_DPI_MAX) dpi = OUTPUT_DPI_MAX;
    wr_int(L"ui", L"dpi", dpi);
}

int settings_get_listfmt(void)
{
    wchar_t buf[32];
    int v;
    if (!rd_str(L"ui", L"listfmt", buf, 31)) return -1;
    v = _wtoi(buf);
    return v >= 0 ? v : -1;
}

void settings_set_listfmt(int fmt)
{
    wr_int(L"ui", L"listfmt", fmt < 0 ? -1 : fmt);
}

/* ---------------- 发票历史（按号码） ----------------
 * INI 的 [history] 段：key=发票号码（UTF-8 转宽字符安全），value=日期|文件名。
 * Profile API 的 key 名不能含 '='，发票号码为纯数字，安全。
 */
#define HIST_SEC L"history"

int settings_history_has(const char *invoice_no)
{
    wchar_t key[128], buf[512];
    if (!invoice_no || !invoice_no[0]) return 0;
    MultiByteToWideChar(CP_UTF8, 0, invoice_no, -1, key, 128);
    key[127] = 0;
    if (!rd_str(HIST_SEC, key, buf, 511)) return 0;
    return buf[0] != 0;
}

void settings_history_add(const char *invoice_no, const char *date, const char *name)
{
    wchar_t key[128], val[512], *wdate = NULL, *wname = NULL;
    if (!invoice_no || !invoice_no[0]) return;
    MultiByteToWideChar(CP_UTF8, 0, invoice_no, -1, key, 128);
    key[127] = 0;
    if (date) wdate = utf8_to_wide(date);
    if (name) wname = utf8_to_wide(name);
    _snwprintf(val, 511, L"%s|%s", wdate ? wdate : L"", wname ? wname : L"");
    val[511] = 0;
    if (!wdate && !wname) wcscpy(val, L"1");
    wr_str(HIST_SEC, key, val);
    free(wdate);
    free(wname);
}

int settings_history_count(void)
{
    wchar_t ini[MAX_PATH], buf[65536];
    DWORD n;
    ini_path(ini, MAX_PATH);
    n = GetPrivateProfileSectionW(HIST_SEC, buf, 65535, ini);
    if (n == 0) return 0;
    /* buf 是 "key=value\0key=value\0\0"，统计非空 key 数 */
    {
        int count = 0;
        wchar_t *p = buf;
        while (*p) {
            count++;
            p += wcslen(p) + 1;
        }
        return count;
    }
}

void settings_history_clear(void)
{
    wr_str(HIST_SEC, NULL, NULL);
}
