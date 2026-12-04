#include "app.h"
#include "extract.h"
#include "settings.h"
#include "rename.h"
#include "sysfont.h"
#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shellapi.h>
#include <ctype.h>

/*
 * Win32 原生界面。只使用 Windows XP 已有的 API，
 * 编译为 32 位、静态链接，单文件 exe 可在 XP ~ Win11 运行。
 */

#define APP_TITLE L"电子发票批量排版打印"
#define IDC_LIST       100
#define IDC_ADD        101
#define IDC_REMOVE     102
#define IDC_UP         103
#define IDC_DOWN       104
#define IDC_CLEAR      105
#define IDC_PAPER      106
#define IDC_LANDSCAPE  107
#define IDC_COLS       108
#define IDC_ROWS       109
#define IDC_MARGIN     110
#define IDC_GAPX       111
#define IDC_GAPY       112
#define IDC_SCALEMODE  113
#define IDC_ALIGN      114
#define IDC_FRAME      115
#define IDC_ROTATE     116
#define IDC_ITEMSCALE  117
#define IDC_EXPORT     118
#define IDC_PRINT      119
#define IDC_PREV       120
#define IDC_NEXT       121
#define IDC_PAGEINFO   122
#define IDC_STATUS     123
#define IDC_PREVIEW    124
#define IDC_SCALEPCT   125
#define IDC_EXPORTCSV  126
#define IDC_NUMBER     130
#define IDC_WATERMARK  131
#define IDC_WMTEXT     132
#define IDC_FTPAGE     133
#define IDC_FTDATE     134
#define IDC_FTTEXT     135
#define IDC_FILTER     136
#define IDC_DEDUP      137
#define IDC_RENAME     138
#define IDC_REMEMBER   139
#define IDC_RNTPL      140
#define IDC_OPENPDF    141   /* 不导出，直接打开排版 PDF */
#define IDC_OPENCSV    142   /* 不导出，直接打开台账 CSV */
#define IDC_DPI        143   /* 输出精度（打印 / OFD / 导出装饰层） */
#define IDC_LISTFMT    144   /* 文件列表显示格式（文件名 / 重命名模板） */
#define IDC_ABOUT      145   /* 关于 */

static const wchar_t *dpi_items[] = { L"300 DPI", L"600 DPI (推荐)", L"900 DPI", L"1200 DPI" };
static const int dpi_values[] = { 300, 600, 900, 1200 };
#define DPI_ITEM_COUNT 4

static int dpi_index_of(int v)
{
    int i;
    for (i = 0; i < DPI_ITEM_COUNT; i++) if (dpi_values[i] == v) return i;
    return 1; /* 默认 600 */
}

static App g_app;
static fz_context *g_ctx;
static HWND g_hwnd, g_list, g_preview, g_status, g_pageinfo, g_total;
static HWND g_cols, g_rows, g_margin, g_gapx, g_gapy, g_paper, g_scalemode, g_align;
static HWND g_itemscale;
static HWND g_wmtext, g_fttext, g_filter_cb, g_rntpl, g_dpi, g_listfmt;
static int g_filter = 0;
static int g_listfmt_idx = 0;   /* 0=文件名，1..N 对应重命名模板下标+1 */
static int g_hist_new = 0;      /* 本次导入发现的历史重复张数 */
static int g_syncing = 0;
static int *g_view = NULL;
static int g_view_count = 0;
static int g_sheet = 0;
#define UI_LIST_TOP   222
#define UI_SPLIT_W    6
static int g_list_w = 300;
static int g_dragging_split = 0;
static int g_version = 0;                 /* 排版/数据变化时递增，用于预览缓存 */
static fz_pixmap *g_cache = NULL;
static int g_cache_version = -1, g_cache_sheet = -1, g_cache_w = -1, g_cache_h = -1;
static HFONT g_font;
static int g_cli_mode = 0;   /* 命令行批处理：不弹任何模态对话框 */

static void cli_log(const wchar_t *text)
{
    char mb[1024];
    FILE *f;
    if (!WideCharToMultiByte(CP_UTF8, 0, text, -1, mb, sizeof(mb), NULL, NULL)) return;
    f = fopen("invoice-print.log", "a");
    if (f) { fprintf(f, "%s\n", mb); fclose(f); }
}

static void refresh_list(void);
static void invalidate_preview(void);
static int write_csv_to(const wchar_t *path, int *out_n, double *out_total);
static void detect_duplicates(void);
static void check_history_dups(int record, int from_index);
static void restore_printed(void);
static void layout_to_controls(HWND hwnd);
static int current_item(void);
static void open_pdf_direct(void);
static void open_csv_direct(void);

static void set_status(const wchar_t *text)
{
    SetWindowTextW(g_status, text);
}

static void set_statusf(const wchar_t *fmt, int a, int b)
{
    wchar_t buf[256];
    _snwprintf(buf, 255, fmt, a, b);
    buf[255] = 0;
    set_status(buf);
}

static void show_error(const char *msg)
{
    wchar_t *w = utf8_to_wide(msg);
    if (w) {
        MessageBoxW(g_hwnd, w, APP_TITLE, MB_ICONERROR | MB_OK);
        free(w);
    }
}

/* ---------------- 预览 ---------------- */

static void invalidate_preview(void)
{
    g_version++;
    InvalidateRect(g_preview, NULL, TRUE);
    {
        int sheets = layout_sheet_count(&g_app);
        wchar_t buf[64];
        if (sheets == 0) g_sheet = 0;
        else if (g_sheet >= sheets) g_sheet = sheets - 1;
        _snwprintf(buf, 63, L"第 %d / %d 页", sheets ? g_sheet + 1 : 0, sheets);
        buf[63] = 0;
        SetWindowTextW(g_pageinfo, buf);
    }
}

static void paint_preview(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    int w, h, sheets = layout_sheet_count(&g_app);

    GetClientRect(hwnd, &rc);
    w = rc.right - rc.left;
    h = rc.bottom - rc.top;
    FillRect(dc, &rc, (HBRUSH)GetStockObject(GRAY_BRUSH));

    if (sheets == 0) {
        const wchar_t *hint = L"点击“添加文件”或把 PDF / OFD / 图片拖入窗口";
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, g_font);
        DrawTextW(dc, hint, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return;
    }

    if (!g_cache || g_cache_version != g_version || g_cache_sheet != g_sheet ||
        g_cache_w != w || g_cache_h != h) {
        float pw, ph, zoom, dpi;
        layout_paper_size(&g_app.layout, &pw, &ph);
        zoom = (w - 20) / pw;
        if ((h - 40) / ph < zoom) zoom = (h - 40) / ph;
        if (zoom < 0.05f) zoom = 0.05f;
        dpi = 72.0f * zoom;
        fz_drop_pixmap(g_ctx, g_cache);
        g_cache = NULL;
        g_cache = render_sheet(&g_app, g_ctx, g_sheet, dpi);
        g_cache_version = g_version;
        g_cache_sheet = g_sheet;
        g_cache_w = w;
        g_cache_h = h;
    }

    if (g_cache) {
        BITMAPINFO bi;
        unsigned char *bits;
        int stride = ((g_cache->w * 3 + 3) / 4) * 4;
        int row, col, n = g_cache->n;
        int ox = (w - g_cache->w) / 2, oy = (h - g_cache->h) / 2;
        RECT paper = { ox - 1, oy - 1, ox + g_cache->w + 1, oy + g_cache->h + 1 };
        HBRUSH white = (HBRUSH)GetStockObject(WHITE_BRUSH);
        FillRect(dc, &paper, white);
        FrameRect(dc, &paper, (HBRUSH)GetStockObject(GRAY_BRUSH));

        bits = (unsigned char *)malloc((size_t)stride * g_cache->h);
        if (bits) {
            for (row = 0; row < g_cache->h; row++) {
                const unsigned char *src = g_cache->samples + (size_t)row * g_cache->stride;
                unsigned char *dst = bits + (size_t)row * stride;
                for (col = 0; col < g_cache->w; col++) {
                    const unsigned char *s = src + (size_t)col * n;
                    unsigned char *d = dst + col * 3;
                    d[0] = s[2]; d[1] = s[1]; d[2] = s[0];
                }
            }
            memset(&bi, 0, sizeof(bi));
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = g_cache->w;
            bi.bmiHeader.biHeight = -g_cache->h; /* 自上而下 */
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 24;
            bi.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(dc, HALFTONE);
            StretchDIBits(dc, ox, oy, g_cache->w, g_cache->h, 0, 0,
                          g_cache->w, g_cache->h, bits, &bi, DIB_RGB_COLORS, SRCCOPY);
            free(bits);
        }
    }
    EndPaint(hwnd, &ps);
}

/* ---------------- 数据操作 ---------------- */

static int view_to_item(int row)
{
    if (row < 0 || row >= g_view_count) return -1;
    return g_view[row];
}

static int current_item(void)
{
    int row = (int)SendMessage(g_list, LB_GETCURSEL, 0, 0);
    return view_to_item(row);
}

static int filter_match(int idx)
{
    PageItem *it = &g_app.items[idx];
    switch (g_filter) {
    case 1: return !it->printed;
    case 2: return it->printed;
    case 3: return it->duplicate;
    case 4: return it->no_layout;
    default: return 1;
    }
}

static void detect_duplicates(void)
{
    int i, j;
    for (i = 0; i < g_app.item_count; i++) g_app.items[i].duplicate = 0;
    for (i = 0; i < g_app.item_count; i++) {
        InvoiceFields *fi = extract_fields_cached(g_ctx, g_app.items[i].src, g_app.items[i].page);
        if (!fi || !fi->invoice_no[0]) continue;
        for (j = i + 1; j < g_app.item_count; j++) {
            InvoiceFields *fj = extract_fields_cached(g_ctx, g_app.items[j].src, g_app.items[j].page);
            if (fj && fj->invoice_no[0] && !strcmp(fi->invoice_no, fj->invoice_no))
                g_app.items[j].duplicate = 1;
        }
    }
}

/* 历史重复检测：导入新发票时，号码若已在历史记录中出现则标红提醒。
 * record=1 时把本批发票号码写入历史；=0 时只检测不写入（如启动时恢复列表）。
 * from_index 是本批新增项的起始下标，避免把已在列表中的旧项重复计数。 */
static void check_history_dups(int record, int from_index)
{
    int i, hits = 0;
    if (from_index < 0) from_index = 0;
    for (i = from_index; i < g_app.item_count; i++) {
        PageItem *it = &g_app.items[i];
        InvoiceFields *f;
        it->history_dup = 0;
        if (it->no_layout) continue;
        f = extract_fields_cached(g_ctx, it->src, it->page);
        if (!f || !f->invoice_no[0]) continue;
        if (settings_history_has(f->invoice_no)) {
            it->history_dup = 1;
            hits++;
        }
    }
    if (record) {
        for (i = from_index; i < g_app.item_count; i++) {
            PageItem *it = &g_app.items[i];
            InvoiceFields *f;
            if (it->no_layout) continue;
            f = extract_fields_cached(g_ctx, it->src, it->page);
            if (!f || !f->invoice_no[0]) continue;
            settings_history_add(f->invoice_no, f->date, it->src->name);
        }
    }
    g_hist_new = hits;
}

static void restore_printed(void)
{
    int i;
    for (i = 0; i < g_app.item_count; i++) {
        PageItem *it = &g_app.items[i];
        if (!it->printed && !it->no_layout)
            it->printed = settings_get_printed(it->src->wpath, it->page);
    }
}

static void dedup_remove(void)
{
    int i, removed = 0;
    for (i = g_app.item_count - 1; i >= 0; i--) {
        if (g_app.items[i].duplicate) { app_remove_item(&g_app, i); removed++; }
    }
    if (removed) {
        wchar_t buf[64];
        _snwprintf(buf, 63, L"已去除 %d 张重复发票", removed);
        buf[63] = 0;
        set_status(buf);
    }
    detect_duplicates();
    refresh_list();
}

static void refresh_list(void)
{
    int i, printed = 0, dups = 0;
    double total = 0.0;
    SendMessageW(g_list, LB_RESETCONTENT, 0, 0);
    g_view = (int *)realloc(g_view, sizeof(int) * (size_t)(g_app.item_count ? g_app.item_count : 1));
    g_view_count = 0;
    for (i = 0; i < g_app.item_count; i++) {
        PageItem *it = &g_app.items[i];
        InvoiceFields *f;
        wchar_t *wname, *wkind;
        wchar_t line[720];
        if (it->printed) printed++;
        if (it->duplicate) dups++;
        f = extract_fields_cached(g_ctx, it->src, it->page);
        if (f) total += invoice_gross_amount(f);
        if (!filter_match(i)) continue;
        /* 列表显示格式：0=文件名；>0 用重命名模板展开字段，缺字段时回退文件名 */
        if (g_listfmt_idx > 0 && f) {
            char tplbuf[512];
            list_expand_fields(f, g_listfmt_idx, tplbuf, sizeof(tplbuf));
            wname = utf8_to_wide(tplbuf);
            if (!wname || !wname[0]) {
                free(wname);
                wname = utf8_to_wide(it->src->name);
            }
        } else {
            wname = utf8_to_wide(it->src->name);
        }
        wkind = utf8_to_wide(f ? kind_name(f->kind) : "其他");
        _snwprintf(line, 719, L"%03d %s p%d [%s]%s%s%s%s%s",
                   i + 1, wname ? wname : L"?", it->page + 1,
                   wkind ? wkind : L"",
                   it->no_layout ? L"[数电]" : L"",
                   it->printed ? L"[已打]" : L"",
                   it->duplicate ? L"[重复]" : L"",
                   it->history_dup ? L"[历史重复]" : L"",
                   it->rotate ? (it->rotate == 90 ? L"[旋90]" :
                                 it->rotate == 180 ? L"[旋180]" : L"[旋270]") : L"");
        line[719] = 0;
        SendMessageW(g_list, LB_ADDSTRING, 0, (LPARAM)line);
        g_view[g_view_count++] = i;
        free(wname);
        free(wkind);
    }
    {
        wchar_t buf[160];
        _snwprintf(buf, 159, L"共 %d 项（显示 %d），%d 张纸；已打印 %d，重复 %d；合计 ¥%.2f",
                   g_app.item_count, g_view_count, layout_sheet_count(&g_app), printed, dups, total);
        buf[159] = 0;
        set_status(buf);
        _snwprintf(buf, 159, L"合计 ¥%.2f", total);
        buf[159] = 0;
        if (g_total) SetWindowTextW(g_total, buf);
    }
    invalidate_preview();
}

static void add_files(int count, wchar_t **paths)
{
    int i, added = 0, old_count = g_app.item_count;
    char err[512];
    HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    for (i = 0; i < count; i++) {
        if (g_cli_mode) {
            wchar_t line[MAX_PATH + 32];
            _snwprintf(line, MAX_PATH + 31, L"加载: %s", paths[i]);
            line[MAX_PATH + 31] = 0;
            cli_log(line);
        }
        if (app_add_file(&g_app, g_ctx, paths[i], err, sizeof(err))) added++;
        else {
            wchar_t msg[1024];
            wchar_t *em = utf8_to_wide(err);
            _snwprintf(msg, 1023, L"%s\n%s", paths[i], em ? em : L"加载失败");
            msg[1023] = 0;
            if (g_cli_mode) cli_log(msg);
            else MessageBoxW(g_hwnd, msg, APP_TITLE, MB_ICONWARNING | MB_OK);
            free(em);
        }
    }
    SetCursor(old);
    if (added) {
        restore_printed();
        /* 先检测历史重复（此时新号码还没写入），再把本批号码写入历史 */
        check_history_dups(1, old_count);
        detect_duplicates();
        refresh_list();
        if (g_hist_new > 0 && !g_cli_mode) {
            wchar_t msg[256];
            _snwprintf(msg, 255, L"发现 %d 张重复发票（红色显示），请勿重复报销", g_hist_new);
            msg[255] = 0;
            set_status(msg);
        }
    }
}

static void open_dialog(void)
{
    OPENFILENAMEW ofn;
    wchar_t *buf = (wchar_t *)calloc(65536, sizeof(wchar_t));
    if (!buf) return;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"发票文件 (*.pdf;*.ofd;*.xml;*.png;*.jpg;*.jpeg;*.bmp)\0*.pdf;*.ofd;*.xml;*.png;*.jpg;*.jpeg;*.bmp\0PDF (*.pdf)\0*.pdf\0OFD (*.ofd)\0*.ofd\0数电票 XML (*.xml)\0*.xml\0图片 (*.png;*.jpg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 65536;
    ofn.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST;
    ofn.lpstrTitle = L"选择发票文件（可多选）";
    if (GetOpenFileNameW(&ofn)) {
        wchar_t *p = buf;
        wchar_t dir[MAX_PATH] = L"";
        if (p[ofn.nFileOffset - 1] == 0 && ofn.nFileOffset > 0 && buf[ofn.nFileOffset] != 0) {
            /* 多选：首段是目录 */
            wcscpy(dir, p);
            p += wcslen(p) + 1;
            while (*p) {
                wchar_t full[MAX_PATH];
                _snwprintf(full, MAX_PATH - 1, L"%s\\%s", dir, p);
                full[MAX_PATH - 1] = 0;
                wchar_t *one = _wcsdup(full);
                add_files(1, &one);
                free(one);
                p += wcslen(p) + 1;
            }
        } else {
            add_files(1, &p);
        }
    }
    free(buf);
}

static float get_float(HWND edit, float def)
{
    wchar_t buf[64];
    char mb[64];
    GetWindowTextW(edit, buf, 63);
    if (!WideCharToMultiByte(CP_UTF8, 0, buf, -1, mb, sizeof(mb), NULL, NULL)) return def;
    return (float)atof(mb);
}

static int get_int(HWND edit, int def)
{
    wchar_t buf[64];
    GetWindowTextW(edit, buf, 63);
    if (!buf[0]) return def;
    return _wtoi(buf);
}

static void read_settings(void)
{
    if (g_syncing) return;
    Layout *lo = &g_app.layout;
    lo->paper = (int)SendMessage(g_paper, CB_GETCURSEL, 0, 0);
    if (lo->paper < 0) lo->paper = PAPER_A4;
    lo->landscape = (int)IsDlgButtonChecked(g_hwnd, IDC_LANDSCAPE);
    lo->cols = get_int(g_cols, 1);
    lo->rows = get_int(g_rows, 2);
    if (lo->cols < 1) lo->cols = 1;
    if (lo->rows < 1) lo->rows = 1;
    if (lo->cols > 10) lo->cols = 10;
    if (lo->rows > 10) lo->rows = 10;
    lo->margin_mm = get_float(g_margin, 5.0f);
    lo->gap_x_mm = get_float(g_gapx, 3.0f);
    lo->gap_y_mm = get_float(g_gapy, 3.0f);
    lo->scale_mode = (int)SendMessage(g_scalemode, CB_GETCURSEL, 0, 0) == 1 ? SCALE_ORIGINAL : SCALE_FIT;
    lo->align = (int)SendMessage(g_align, CB_GETCURSEL, 0, 0) == 1 ? ALIGN_TOPLEFT : ALIGN_CENTER;
    lo->draw_frame = (int)IsDlgButtonChecked(g_hwnd, IDC_FRAME);
    lo->draw_number = (int)IsDlgButtonChecked(g_hwnd, IDC_NUMBER);
    lo->watermark_on = (int)IsDlgButtonChecked(g_hwnd, IDC_WATERMARK);
    lo->footer_page = (int)IsDlgButtonChecked(g_hwnd, IDC_FTPAGE);
    lo->footer_date = (int)IsDlgButtonChecked(g_hwnd, IDC_FTDATE);
    {
        wchar_t wb[128];
        char *u;
        GetWindowTextW(g_wmtext, wb, 127);
        u = wide_to_utf8(wb);
        if (u) { strncpy(lo->watermark, u, sizeof(lo->watermark) - 1); lo->watermark[sizeof(lo->watermark) - 1] = 0; free(u); }
        GetWindowTextW(g_fttext, wb, 127);
        u = wide_to_utf8(wb);
        if (u) { strncpy(lo->footer_text, u, sizeof(lo->footer_text) - 1); lo->footer_text[sizeof(lo->footer_text) - 1] = 0; free(u); }
    }
    {
        int sel = current_item();
        float pct = get_float(g_itemscale, 100.0f);
        if (sel >= 0 && sel < g_app.item_count)
            g_app.items[sel].scale = pct > 1 ? pct / 100.0f : 1.0f;
    }
    invalidate_preview();
}

/* 命令行批量模式：exe 直接跟文件路径，可追加 /export:输出.pdf 或 /print */
static void process_cmdline(void)
{
    int argc = 0, i, do_print = 0, did_batch = 0, do_openpdf = 0, do_opencsv = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    wchar_t *export_path = NULL, *csv_path = NULL;
    char err[512];
    if (!argv) return;
    /* 先单独扫一遍 /dpi:：文件是在主循环里逐个导入的，OFD 渲染分辨率
     * 在导入那一刻就已确定，因此 /dpi: 无论写在参数哪个位置都必须先生效。 */
    for (i = 1; i < argc; i++) {
        if (!wcsncmp(argv[i], L"/dpi:", 5) && argv[i][5]) {
            int v = _wtoi(argv[i] + 5);
            if (v >= OUTPUT_DPI_MIN && v <= OUTPUT_DPI_MAX)
                g_output_dpi = v;   /* 命令行临时覆盖，不改 INI 默认值 */
        }
    }
    for (i = 1; i < argc; i++) {
        if (!wcsncmp(argv[i], L"/export:", 8) && argv[i][8]) export_path = _wcsdup(argv[i] + 8);
        else if (!wcsncmp(argv[i], L"/csv:", 5) && argv[i][5]) csv_path = _wcsdup(argv[i] + 5);
        else if (!_wcsicmp(argv[i], L"/print")) do_print = 1;
        else if (!_wcsicmp(argv[i], L"/openpdf")) do_openpdf = 1;
        else if (!_wcsicmp(argv[i], L"/opencsv")) do_opencsv = 1;
        else if (!wcsncmp(argv[i], L"/dpi:", 5) && argv[i][5]) {
            int v = _wtoi(argv[i] + 5);
            if (v >= OUTPUT_DPI_MIN && v <= OUTPUT_DPI_MAX)
                g_output_dpi = v;   /* 命令行临时覆盖，不改 INI 默认值 */
        }
        else {
            wchar_t *one = _wcsdup(argv[i]);
            add_files(1, &one);
            free(one);
        }
    }
    if (g_dpi) SendMessage(g_dpi, CB_SETCURSEL, dpi_index_of(g_output_dpi), 0);
    if (export_path) {
        did_batch = 1;
        if (export_pdf(&g_app, g_ctx, export_path, err, sizeof(err))) {
            set_status(L"命令行导出完成");
            cli_log(L"导出完成");
        } else {
            wchar_t *w = utf8_to_wide(err);
            set_status(w ? w : L"命令行导出失败");
            cli_log(w ? w : L"命令行导出失败");
            free(w);
        }
        free(export_path);
    }
    if (csv_path) {
        did_batch = 1;
        int n = 0;
        double total = 0.0;
        if (write_csv_to(csv_path, &n, &total)) {
            wchar_t msg[256];
            _snwprintf(msg, 255, L"台账导出完成：%d 条，合计 ¥%.2f", n, total);
            msg[255] = 0;
            cli_log(msg);
        } else {
            cli_log(L"台账导出失败");
        }
        free(csv_path);
    }
    if (do_print) {
        did_batch = 1;
        if (!print_sheets(&g_app, g_ctx, g_hwnd, err, sizeof(err)) && err[0]) {
            wchar_t *w = utf8_to_wide(err);
            set_status(w ? w : L"命令行打印失败");
            cli_log(w ? w : L"命令行打印失败");
            free(w);
        }
    }
    if (do_openpdf) { did_batch = 1; open_pdf_direct(); }
    if (do_opencsv) { did_batch = 1; open_csv_direct(); }
    if (did_batch) PostQuitMessage(0); /* 批处理完成后自动退出 */
    GlobalFree(argv);
}

/* 写入字段台账 CSV（UTF-8 BOM，Excel 可直接打开）；成功返回 1 */
static int write_csv_to(const wchar_t *path, int *out_n, double *out_total)
{
    FILE *f = _wfopen(path, L"wb");
    int i, n = 0;
    double total = 0.0;
    if (!f) return 0;
    fputc(0xEF, f); fputc(0xBB, f); fputc(0xBF, f);
    fprintf(f, "序号,文件名,页码,票种,发票代码,发票号码,开票日期,价税合计,不含税金额,税额,购买方名称,销售方名称,金额校验\n");
    for (i = 0; i < g_app.item_count; i++) {
        PageItem *it = &g_app.items[i];
        InvoiceFields *fp = extract_fields_cached(g_ctx, it->src, it->page);
        InvoiceFields fld;
        if (fp) fld = *fp; else memset(&fld, 0, sizeof(fld));
        {
            double gross = invoice_gross_amount(&fld);
            char grossbuf[64];
            snprintf(grossbuf, sizeof(grossbuf), "%.2f", gross);
            if (fld.invoice_no[0] || gross > 0 || fld.buyer[0] || fld.seller[0] || fld.date[0]) n++;
            if (gross > 0) total += gross;
            fprintf(f, "%d,\"%s\",%d,\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"\n",
                i + 1, it->src->name ? it->src->name : "", it->page + 1,
                kind_name(fld.kind), fld.invoice_code, fld.invoice_no, fld.date,
                gross > 0 ? grossbuf : "", fld.net_amount, fld.tax_amount,
                fld.buyer, fld.seller,
                fld.check_ok == 1 ? "通过" : fld.check_ok == -1 ? "不符" : "");
        }
    }
    fprintf(f, "合计,,,,,,,%.2f,,,,,\n", total);  /* 13 列，金额落在第 8 列「价税合计」 */
    fclose(f);
    if (out_n) *out_n = n;
    if (out_total) *out_total = total;
    return 1;
}

/* 导出字段台账 CSV */
static void export_csv_dialog(void)
{
    OPENFILENAMEW ofn;
    wchar_t file[MAX_PATH] = L"发票台账.csv";
    int n = 0;
    double total = 0.0;
    HCURSOR old;

    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"CSV 文件 (*.csv)\0*.csv\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"csv";
    ofn.Flags = OFN_OVERWRITEPROMPT;
    ofn.lpstrTitle = L"导出字段台账";
    if (!GetSaveFileNameW(&ofn)) return;
    read_settings();
    old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    if (!write_csv_to(file, &n, &total)) { SetCursor(old); show_error("无法创建 CSV 文件"); return; }
    SetCursor(old);

    {
        wchar_t msg[256];
        _snwprintf(msg, 255, L"已导出台账：%d 条字段，价税合计 ¥%.2f", n, total);
        msg[255] = 0;
        set_status(msg);
        MessageBoxW(g_hwnd, msg, APP_TITLE, MB_ICONINFORMATION | MB_OK);
    }
}

static void export_dialog(void)
{
    OPENFILENAMEW ofn;
    wchar_t file[MAX_PATH] = L"发票排版.pdf";
    char err[512];
    HCURSOR old;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"PDF 文件 (*.pdf)\0*.pdf\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"pdf";
    ofn.Flags = OFN_OVERWRITEPROMPT;
    ofn.lpstrTitle = L"导出排版后的 PDF";
    if (!GetSaveFileNameW(&ofn)) return;
    read_settings();
    old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    if (export_pdf(&g_app, g_ctx, file, err, sizeof(err))) {
        SetCursor(old);
        if (MessageBoxW(g_hwnd, L"导出成功，是否打开所在文件夹？", APP_TITLE,
                        MB_ICONINFORMATION | MB_YESNO) == IDYES) {
            wchar_t args[MAX_PATH + 32];
            wchar_t *slash;
            wcscpy(args, L"/select,");
            wcscat(args, file);
            (void)slash;
            ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOW);
        }
    } else {
        SetCursor(old);
        show_error(err);
    }
}

/* -------- 不导出，直接打开（临时文件 + 系统默认程序） -------- */

static unsigned g_open_seq = 0;

/* 在系统临时目录生成唯一文件名；XP 起 GetTempPathW/GetCurrentProcessId 均可用 */
static int make_temp_path(wchar_t *out, const wchar_t *prefix, const wchar_t *ext)
{
    wchar_t dir[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, dir)) return 0;
    _snwprintf(out, MAX_PATH - 1, L"%s%s_%lu_%u.%s", dir, prefix,
               (unsigned long)GetCurrentProcessId(), ++g_open_seq, ext);
    out[MAX_PATH - 1] = 0;
    return 1;
}

static void shell_open_file(const wchar_t *path)
{
    HINSTANCE r = ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
    if ((int)(INT_PTR)r <= 32) {
        if (g_cli_mode)
            cli_log(L"文件已生成，但系统未关联默认程序，无法自动打开");
        else
            show_error("文件已生成，但系统未关联默认程序（PDF 阅读器 / Excel），请手动打开临时目录中的文件。");
    }
}

static void open_pdf_direct(void)
{
    wchar_t path[MAX_PATH], msg[MAX_PATH + 80];
    char err[512];
    HCURSOR old;
    if (layout_sheet_count(&g_app) == 0) {
        if (!g_cli_mode)
            MessageBoxW(g_hwnd, L"请先添加发票文件", APP_TITLE, MB_ICONINFORMATION | MB_OK);
        return;
    }
    read_settings();
    if (!make_temp_path(path, L"发票排版预览_", L"pdf")) return;
    err[0] = 0;
    old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    if (!export_pdf(&g_app, g_ctx, path, err, sizeof(err))) {
        SetCursor(old);
        show_error(err[0] ? err : "生成预览 PDF 失败");
        return;
    }
    SetCursor(old);
    _snwprintf(msg, MAX_PATH + 79, L"已在临时目录生成排版 PDF 并打开：%s", path);
    msg[MAX_PATH + 79] = 0;
    set_status(msg);
    shell_open_file(path);
}

static void open_csv_direct(void)
{
    wchar_t path[MAX_PATH], msg[MAX_PATH + 80];
    int n = 0;
    double total = 0.0;
    HCURSOR old;
    if (g_app.item_count == 0) {
        if (!g_cli_mode)
            MessageBoxW(g_hwnd, L"请先添加发票文件", APP_TITLE, MB_ICONINFORMATION | MB_OK);
        return;
    }
    if (!make_temp_path(path, L"发票台账_", L"csv")) return;
    old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    if (!write_csv_to(path, &n, &total)) {
        SetCursor(old);
        show_error("生成临时台账失败");
        return;
    }
    SetCursor(old);
    _snwprintf(msg, MAX_PATH + 79, L"已生成临时台账（%d 条，合计 %.2f）并打开：%s", n, total, path);
    msg[MAX_PATH + 79] = 0;
    set_status(msg);
    shell_open_file(path);
}

/* ---------------- 窗口过程 ---------------- */

static LRESULT CALLBACK preview_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) { paint_preview(hwnd); return 0; }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_LBUTTONDOWN) {
        int sheets = layout_sheet_count(&g_app);
        (void)sheets;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND make_label(HWND parent, const wchar_t *text, int x, int y, int w, int h)
{
    return CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE,
                           x, y, w, h, parent, NULL, NULL, NULL);
}

static HWND make_edit(HWND parent, int id, const wchar_t *text, int x, int y, int w, int h)
{
    return CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", text,
                           WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_NUMBER,
                           x, y, w, h, parent, (HMENU)(size_t)id, NULL, NULL);
}

static HWND make_text(HWND parent, int id, const wchar_t *text, int x, int y, int w, int h)
{
    return CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", text,
                           WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                           x, y, w, h, parent, (HMENU)(size_t)id, NULL, NULL);
}

static HWND make_button(HWND parent, int id, const wchar_t *text, int x, int y, int w, int h)
{
    return CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                           x, y, w, h, parent, (HMENU)(size_t)id, NULL, NULL);
}

static HWND make_combo(HWND parent, int id, const wchar_t **items, int count, int sel,
                       int x, int y, int w, int h)
{
    HWND c = CreateWindowExW(0, L"COMBOBOX", L"",
                             WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                             x, y, w, h, parent, (HMENU)(size_t)id, NULL, NULL);
    int i;
    for (i = 0; i < count; i++) SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)items[i]);
    SendMessage(c, CB_SETCURSEL, sel, 0);
    return c;
}

static BOOL CALLBACK set_font_cb(HWND w, LPARAM f)
{
    SendMessageW(w, WM_SETFONT, (WPARAM)f, TRUE);
    return TRUE;
}

static void build_ui(HWND hwnd)
{
    static const wchar_t *papers[] = { L"A4", L"A5", L"A3", L"B5", L"Letter", L"Legal" };
    static const wchar_t *scales[] = { L"自适应单元格", L"原始大小" };
    static const wchar_t *aligns[] = { L"居中", L"左上" };
    static const wchar_t *filters[] = { L"全部", L"未打印", L"已打印", L"重复", L"数电票" };
    int y1 = 8, y2 = 44, y3 = 80, y4 = 116, y5 = 152, y6 = 186;
    HWND h;
    int ri;

    /* 第 1 行：文件操作 */
    make_button(hwnd, IDC_ADD, L"添加文件", 10, y1, 80, 26);
    make_button(hwnd, IDC_REMOVE, L"移除", 96, y1, 56, 26);
    make_button(hwnd, IDC_UP, L"上移", 158, y1, 56, 26);
    make_button(hwnd, IDC_DOWN, L"下移", 220, y1, 56, 26);
    make_button(hwnd, IDC_CLEAR, L"清空", 282, y1, 56, 26);
    h = CreateWindowExW(0, L"BUTTON", L"启动恢复文件列表", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                        350, y1 + 4, 160, 20, hwnd, (HMENU)(size_t)IDC_REMEMBER, NULL, NULL);

    /* 第 2 行：输出与快速打开 */
    make_button(hwnd, IDC_EXPORT, L"导出 PDF", 10, y2, 100, 26);
    make_button(hwnd, IDC_EXPORTCSV, L"导出台账", 116, y2, 100, 26);
    make_button(hwnd, IDC_PRINT, L"打印", 222, y2, 80, 26);
    make_button(hwnd, IDC_OPENPDF, L"直接打开PDF", 308, y2, 110, 26);
    make_button(hwnd, IDC_OPENCSV, L"直接打开台账", 424, y2, 110, 26);
    make_button(hwnd, IDC_ABOUT, L"关于", 540, y2, 80, 26);

    /* 第 3 行：预览与选中页操作 */
    make_button(hwnd, IDC_PREV, L"上一页", 10, y3, 70, 26);
    make_button(hwnd, IDC_NEXT, L"下一页", 86, y3, 70, 26);
    g_pageinfo = make_label(hwnd, L"第 0 / 0 页", 162, y3 + 5, 110, 20);
    make_button(hwnd, IDC_ROTATE, L"选中页旋转90°", 280, y3, 120, 26);
    make_label(hwnd, L"选中页缩放%", 618, y3 + 5, 84, 20);
    g_itemscale = make_edit(hwnd, IDC_ITEMSCALE, L"100", 706, y3, 48, 24);

    /* 第 4 行：排版布局 */
    make_label(hwnd, L"纸张", 10, y4 + 5, 34, 20);
    g_paper = make_combo(hwnd, IDC_PAPER, papers, 6, 0, 48, y4, 76, 200);
    h = CreateWindowExW(0, L"BUTTON", L"横向", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                        132, y4 + 4, 56, 20, hwnd, (HMENU)(size_t)IDC_LANDSCAPE, NULL, NULL);
    make_label(hwnd, L"列", 196, y4 + 5, 20, 20);
    g_cols = make_edit(hwnd, IDC_COLS, L"1", 220, y4, 36, 24);
    make_label(hwnd, L"行", 264, y4 + 5, 20, 20);
    g_rows = make_edit(hwnd, IDC_ROWS, L"2", 288, y4, 36, 24);
    make_label(hwnd, L"边距mm", 332, y4 + 5, 54, 20);
    g_margin = make_edit(hwnd, IDC_MARGIN, L"5", 390, y4, 44, 24);
    make_label(hwnd, L"水平间距", 442, y4 + 5, 60, 20);
    g_gapx = make_edit(hwnd, IDC_GAPX, L"3", 506, y4, 40, 24);
    make_label(hwnd, L"垂直间距", 554, y4 + 5, 60, 20);
    g_gapy = make_edit(hwnd, IDC_GAPY, L"3", 618, y4, 40, 24);
    make_label(hwnd, L"缩放", 666, y4 + 5, 34, 20);
    g_scalemode = make_combo(hwnd, IDC_SCALEMODE, scales, 2, 0, 704, y4, 110, 200);
    make_label(hwnd, L"对齐", 822, y4 + 5, 34, 20);
    g_align = make_combo(hwnd, IDC_ALIGN, aligns, 2, 0, 860, y4, 70, 200);
    h = CreateWindowExW(0, L"BUTTON", L"裁切参考线", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                        938, y4 + 4, 100, 20, hwnd, (HMENU)(size_t)IDC_FRAME, NULL, NULL);

    /* 第 5 行：装饰与输出精度 */
    h = CreateWindowExW(0, L"BUTTON", L"编号", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                        10, y5 + 4, 54, 20, hwnd, (HMENU)(size_t)IDC_NUMBER, NULL, NULL);
    h = CreateWindowExW(0, L"BUTTON", L"水印", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                        70, y5 + 4, 50, 20, hwnd, (HMENU)(size_t)IDC_WATERMARK, NULL, NULL);
    g_wmtext = make_text(hwnd, IDC_WMTEXT, L"", 124, y5, 110, 24);
    h = CreateWindowExW(0, L"BUTTON", L"页码", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                        242, y5 + 4, 50, 20, hwnd, (HMENU)(size_t)IDC_FTPAGE, NULL, NULL);
    h = CreateWindowExW(0, L"BUTTON", L"日期", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                        298, y5 + 4, 50, 20, hwnd, (HMENU)(size_t)IDC_FTDATE, NULL, NULL);
    make_label(hwnd, L"页脚", 356, y5 + 5, 34, 20);
    g_fttext = make_text(hwnd, IDC_FTTEXT, L"", 394, y5, 200, 24);
    make_label(hwnd, L"输出精度", 602, y5 + 5, 60, 20);
    g_dpi = make_combo(hwnd, IDC_DPI, dpi_items, DPI_ITEM_COUNT,
                       dpi_index_of(g_output_dpi), 666, y5, 132, 200);

    /* 列表工具栏：紧贴文件列表上方，列表显示在筛选前面 */
    make_label(hwnd, L"列表显示", 10, y6 + 5, 60, 20);
    {
        const wchar_t *listfmts[16];
        int k, n = list_template_count();
        if (n > 16) n = 16;
        for (k = 0; k < n; k++) listfmts[k] = utf8_to_wide(list_template_name(k));
        g_listfmt = make_combo(hwnd, IDC_LISTFMT, listfmts, n, g_listfmt_idx,
                               74, y6, 150, 200);
        for (k = 0; k < n; k++) free((void *)listfmts[k]);
    }
    g_total = make_label(hwnd, L"合计 ¥0.00", 232, y6 + 5, 120, 20);
    make_label(hwnd, L"筛选", 362, y6 + 5, 34, 20);
    g_filter_cb = make_combo(hwnd, IDC_FILTER, filters, 5, 0, 400, y6, 110, 200);
    make_label(hwnd, L"模板", 522, y6 + 5, 34, 20);
    g_rntpl = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                              560, y6, 150, 200, hwnd, (HMENU)(size_t)IDC_RNTPL, NULL, NULL);
    for (ri = 0; ri < rename_template_count(); ri++) {
        wchar_t *wn = utf8_to_wide(rename_template_name(ri));
        if (wn) { SendMessageW(g_rntpl, CB_ADDSTRING, 0, (LPARAM)wn); free(wn); }
    }
    SendMessage(g_rntpl, CB_SETCURSEL, 1, 0);
    make_button(hwnd, IDC_RENAME, L"批量重命名", 716, y6, 96, 26);
    make_button(hwnd, IDC_DEDUP, L"一键去重", 818, y6, 88, 26);

    g_list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                             WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT |
                             LBS_OWNERDRAWFIXED | LBS_HASSTRINGS,
                             0, 0, 100, 100, hwnd, (HMENU)(size_t)IDC_LIST, NULL, NULL);
    g_preview = CreateWindowExW(0, L"InvoicePreview", L"",
                                WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                0, 0, 100, 100, hwnd, (HMENU)(size_t)IDC_PREVIEW, NULL, NULL);
    g_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                               0, 0, 100, 20, hwnd, (HMENU)(size_t)IDC_STATUS, NULL, NULL);

    EnumChildWindows(hwnd, set_font_cb, (LPARAM)g_font);
    (void)h;
}

static void layout_to_controls(HWND hwnd)
{
    g_syncing = 1;
    wchar_t buf[64];
    wchar_t *w;
    Layout *lo = &g_app.layout;
    SendMessage(g_paper, CB_SETCURSEL, lo->paper, 0);
    CheckDlgButton(hwnd, IDC_LANDSCAPE, lo->landscape ? BST_CHECKED : BST_UNCHECKED);
    _snwprintf(buf, 63, L"%d", lo->cols); buf[63] = 0; SetWindowTextW(g_cols, buf);
    _snwprintf(buf, 63, L"%d", lo->rows); buf[63] = 0; SetWindowTextW(g_rows, buf);
    _snwprintf(buf, 63, L"%g", (double)lo->margin_mm); buf[63] = 0; SetWindowTextW(g_margin, buf);
    _snwprintf(buf, 63, L"%g", (double)lo->gap_x_mm); buf[63] = 0; SetWindowTextW(g_gapx, buf);
    _snwprintf(buf, 63, L"%g", (double)lo->gap_y_mm); buf[63] = 0; SetWindowTextW(g_gapy, buf);
    SendMessage(g_scalemode, CB_SETCURSEL, lo->scale_mode == SCALE_ORIGINAL ? 1 : 0, 0);
    SendMessage(g_align, CB_SETCURSEL, lo->align == ALIGN_TOPLEFT ? 1 : 0, 0);
    CheckDlgButton(hwnd, IDC_FRAME, lo->draw_frame ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_NUMBER, lo->draw_number ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_WATERMARK, lo->watermark_on ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_FTPAGE, lo->footer_page ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_FTDATE, lo->footer_date ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_REMEMBER, settings_get_remember() ? BST_CHECKED : BST_UNCHECKED);
    SendMessage(g_dpi, CB_SETCURSEL, dpi_index_of(g_output_dpi), 0);
    if (g_listfmt) {
        int n = (int)SendMessage(g_listfmt, CB_GETCOUNT, 0, 0);
        int idx = g_listfmt_idx;
        if (idx >= n) idx = 0;
        SendMessage(g_listfmt, CB_SETCURSEL, idx, 0);
    }
    w = utf8_to_wide(lo->watermark); if (w) { SetWindowTextW(g_wmtext, w); free(w); }
    w = utf8_to_wide(lo->footer_text); if (w) { SetWindowTextW(g_fttext, w); free(w); }
    g_syncing = 0;
}

static int near_splitter(HWND hwnd, int x, int y)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    if (y < UI_LIST_TOP || y > rc.bottom - 24) return 0;
    return (x >= g_list_w - 3 && x <= g_list_w + UI_SPLIT_W + 3);
}

static void layout_children(HWND hwnd)
{
    RECT rc;
    int w, h, top = UI_LIST_TOP, status_h = 24, max_lw;
    GetClientRect(hwnd, &rc);
    w = rc.right - rc.left;
    h = rc.bottom - rc.top;
    max_lw = w - 220;
    if (max_lw < 160) max_lw = w / 2;
    if (g_list_w < 160) g_list_w = 160;
    if (g_list_w > max_lw) g_list_w = max_lw;
    MoveWindow(g_list, 0, top, g_list_w, h - top - status_h, TRUE);
    MoveWindow(g_preview, g_list_w + UI_SPLIT_W, top,
               w - g_list_w - UI_SPLIT_W, h - top - status_h, TRUE);
    MoveWindow(g_status, 0, h - status_h, w, status_h, TRUE);
}

static void show_about(void)
{
    static const wchar_t *msg =
        L"电子发票批量排版打印\n\n"
        L"免费使用，单文件绿色版。\n"
        L"联系方式：ufxy@msn.com\n"
        L"项目地址：https://github.com/ufxyufxy/invoice-batch-print\n\n"
        L"支持 PDF / OFD / 图片 / 数电票 XML 排版、打印、台账与批量重命名。\n"
        L"Windows 10/11 可用系统 OCR 识别扫描件；Windows XP 不支持 OCR。";
    MessageBoxW(g_hwnd, msg, L"关于", MB_ICONINFORMATION | MB_OK);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_output_dpi = settings_get_dpi();
        {
            int f = settings_get_listfmt();
            g_listfmt_idx = (f < 0 ? 2 : f);
            if (g_listfmt_idx < 0 || g_listfmt_idx >= list_template_count()) g_listfmt_idx = 2;
        }
        build_ui(hwnd);
        settings_load_layout(&g_app.layout);
        layout_to_controls(hwnd);
        layout_children(hwnd);
        DragAcceptFiles(hwnd, TRUE);
        if (!g_cli_mode && settings_get_remember()) {
            wchar_t **paths = NULL;
            int n = settings_load_files(&paths), i;
            for (i = 0; i < n; i++) {
                add_files(1, &paths[i]);
                free(paths[i]);
            }
            free(paths);
        }
        /* 恢复的列表只检测不记录，避免把已存在的发票再次写入历史 */
        check_history_dups(0, 0);
        refresh_list();
        process_cmdline();
        return 0;

    case WM_SIZE:
        layout_children(hwnd);
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (near_splitter(hwnd, pt.x, pt.y)) {
                SetCursor(LoadCursor(NULL, IDC_SIZEWE));
                return TRUE;
            }
        }
        break;

    case WM_LBUTTONDOWN: {
        int x = (int)(short)LOWORD(lp);
        int y = (int)(short)HIWORD(lp);
        if (near_splitter(hwnd, x, y)) {
            g_dragging_split = 1;
            SetCapture(hwnd);
            return 0;
        }
        break;
    }

    case WM_MOUSEMOVE: {
        int x = (int)(short)LOWORD(lp);
        int y = (int)(short)HIWORD(lp);
        if (g_dragging_split) {
            g_list_w = x - 3;
            layout_children(hwnd);
            return 0;
        }
        if (near_splitter(hwnd, x, y)) SetCursor(LoadCursor(NULL, IDC_SIZEWE));
        break;
    }

    case WM_LBUTTONUP:
        if (g_dragging_split) {
            g_dragging_split = 0;
            ReleaseCapture();
            return 0;
        }
        break;

    case WM_DRAWITEM: {
        /* 自绘文件列表：历史重复的发票用红色字体显示 */
        DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
        wchar_t text[1024];
        int idx, item;
        COLORREF bg, fg;
        if (di->CtlID != IDC_LIST) break;
        bg = (di->itemState & ODS_SELECTED) ? GetSysColor(COLOR_HIGHLIGHT) : GetSysColor(COLOR_WINDOW);
        fg = (di->itemState & ODS_SELECTED) ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_WINDOWTEXT);
        idx = (int)di->itemID;
        item = view_to_item(idx);
        if (item >= 0 && item < g_app.item_count && g_app.items[item].history_dup &&
            !(di->itemState & ODS_SELECTED))
            fg = RGB(220, 0, 0);
        SetBkColor(di->hDC, bg);
        SetTextColor(di->hDC, fg);
        FillRect(di->hDC, &di->rcItem, (HBRUSH)(di->itemState & ODS_SELECTED ?
                 COLOR_HIGHLIGHT + 1 : COLOR_WINDOW + 1));
        text[0] = 0;
        SendMessageW(g_list, LB_GETTEXT, (WPARAM)di->itemID, (LPARAM)text);
        DrawTextW(di->hDC, text, -1, &di->rcItem, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        if (di->itemState & ODS_FOCUS)
            DrawFocusRect(di->hDC, &di->rcItem);
        return TRUE;
    }

    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        int count = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0), i;
        for (i = 0; i < count; i++) {
            wchar_t path[MAX_PATH];
            if (DragQueryFileW(drop, i, path, MAX_PATH)) {
                wchar_t *one = _wcsdup(path);
                add_files(1, &one);
                free(one);
            }
        }
        DragFinish(drop);
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        switch (id) {
        case IDC_ADD: open_dialog(); return 0;
        case IDC_ABOUT: show_about(); return 0;
        case IDC_REMOVE: {
            int sel = current_item();
            if (sel >= 0) { app_remove_item(&g_app, sel); detect_duplicates(); refresh_list(); }
            return 0;
        }
        case IDC_UP: case IDC_DOWN: {
            int sel = current_item();
            if (sel >= 0) {
                app_move_item(&g_app, sel, id == IDC_UP ? -1 : 1);
                refresh_list();
            }
            return 0;
        }
        case IDC_CLEAR:
            g_app.item_count = 0;
            refresh_list();
            return 0;
        case IDC_ROTATE: {
            int sel = current_item();
            if (sel >= 0 && sel < g_app.item_count) {
                g_app.items[sel].rotate = (g_app.items[sel].rotate + 90) % 360;
                refresh_list();
            }
            return 0;
        }
        case IDC_EXPORT: export_dialog(); return 0;
        case IDC_EXPORTCSV: export_csv_dialog(); return 0;
        case IDC_OPENPDF: open_pdf_direct(); return 0;
        case IDC_OPENCSV: open_csv_direct(); return 0;
        case IDC_DEDUP: dedup_remove(); return 0;
        case IDC_REMEMBER:
            settings_set_remember((int)IsDlgButtonChecked(hwnd, IDC_REMEMBER));
            return 0;
        case IDC_RENAME: {
            int tpl = (int)SendMessage(g_rntpl, CB_GETCURSEL, 0, 0);
            int done = 0, skipped = 0;
            wchar_t msg[128];
            if (g_app.source_count == 0) return 0;
            if (MessageBoxW(hwnd, L"将按模板重命名磁盘上的文件，是否继续？", APP_TITLE,
                            MB_ICONQUESTION | MB_YESNO) != IDYES) return 0;
            rename_sources(&g_app, g_ctx, tpl, &done, &skipped);
            _snwprintf(msg, 127, L"重命名完成：成功 %d 个，跳过 %d 个", done, skipped);
            msg[127] = 0;
            set_status(msg);
            MessageBoxW(hwnd, msg, APP_TITLE, MB_ICONINFORMATION | MB_OK);
            refresh_list();
            return 0;
        }
        case IDC_PRINT: {
            char err[512];
            HCURSOR old;
            int ok, i;
            read_settings();
            old = SetCursor(LoadCursor(NULL, IDC_WAIT));
            ok = print_sheets(&g_app, g_ctx, hwnd, err, sizeof(err));
            SetCursor(old);
            if (ok) {
                for (i = 0; i < g_app.item_count; i++) {
                    PageItem *it = &g_app.items[i];
                    if (!it->no_layout) {
                        it->printed = 1;
                        settings_set_printed(it->src->wpath, it->page, 1);
                    }
                }
                refresh_list();
            } else if (err[0]) show_error(err);
            return 0;
        }
        case IDC_PREV:
            if (g_sheet > 0) { g_sheet--; invalidate_preview(); }
            return 0;
        case IDC_NEXT:
            if (g_sheet + 1 < layout_sheet_count(&g_app)) { g_sheet++; invalidate_preview(); }
            return 0;
        case IDC_LIST:
            if (code == LBN_SELCHANGE) {
                int sel = current_item();
                if (sel >= 0 && sel < g_app.item_count) {
                    int per = g_app.layout.cols * g_app.layout.rows;
                    int logical = layout_logical_index(&g_app, sel);
                    wchar_t buf[16];
                    if (per < 1) per = 1;
                    if (logical >= 0) g_sheet = logical / per;
                    _snwprintf(buf, 15, L"%d", (int)(g_app.items[sel].scale * 100));
                    buf[15] = 0;
                    SetWindowTextW(g_itemscale, buf);
                    invalidate_preview();
                }
            }
            return 0;
        default:
            if (id == IDC_DPI && code == CBN_SELCHANGE) {
                int i = (int)SendMessage(g_dpi, CB_GETCURSEL, 0, 0);
                if (i >= 0 && i < DPI_ITEM_COUNT) {
                    g_output_dpi = dpi_values[i];
                    settings_set_dpi(g_output_dpi);
                }
                return 0;
            }
            if (id == IDC_LISTFMT && code == CBN_SELCHANGE) {
                int i = (int)SendMessage(g_listfmt, CB_GETCURSEL, 0, 0);
                if (i >= 0) {
                    g_listfmt_idx = i;
                    settings_set_listfmt(i);
                    refresh_list();
                }
                return 0;
            }
            if (id == IDC_FILTER && code == CBN_SELCHANGE) {
                g_filter = (int)SendMessage(g_filter_cb, CB_GETCURSEL, 0, 0);
                refresh_list();
                return 0;
            }
            if (code == EN_CHANGE || code == CBN_SELCHANGE || code == BN_CLICKED) {
                if (id == IDC_ITEMSCALE && code == EN_CHANGE) { read_settings(); return 0; }
                if (id >= IDC_PAPER && id <= IDC_FRAME) { read_settings(); return 0; }
                if (id >= IDC_NUMBER && id <= IDC_FTTEXT) { read_settings(); return 0; }
            }
            return 0;
        }
    }

    case WM_KEYDOWN:
        if ((GetKeyState(VK_CONTROL) & 0x8000) && (wp == 'O' || wp == 'P')) {
            SendMessage(hwnd, WM_COMMAND, wp == 'O' ? IDC_ADD : IDC_PRINT, 0);
            return 0;
        }
        if (wp == VK_LEFT && g_sheet > 0) { g_sheet--; invalidate_preview(); }
        if (wp == VK_RIGHT && g_sheet + 1 < layout_sheet_count(&g_app)) { g_sheet++; invalidate_preview(); }
        if (wp == VK_DELETE) SendMessage(hwnd, WM_COMMAND, IDC_REMOVE, 0);
        return 0;

    case WM_CLOSE:
        if (!g_cli_mode) {
            read_settings();
            settings_save_layout(&g_app.layout);
            if (settings_get_remember()) settings_save_files(&g_app);
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    WNDCLASSW wc, pc;
    HWND hwnd;
    MSG msg;
    (void)prev; (void)cmd;

    {
        const wchar_t *cl = GetCommandLineW();
        g_cli_mode = (cl && (wcsstr(cl, L"/export:") || wcsstr(cl, L"/csv:") ||
                            wcsstr(cl, L"/print") || wcsstr(cl, L"/openpdf") ||
                            wcsstr(cl, L"/opencsv"))) ? 1 : 0;
    }
    app_init(&g_app);
    g_ctx = fz_new_context(NULL, NULL, 256 << 20);
    if (!g_ctx) {
        MessageBoxW(NULL, L"初始化渲染引擎失败", APP_TITLE, MB_ICONERROR);
        return 1;
    }
    sysfont_install(g_ctx);
    fz_register_document_handlers(g_ctx);

    g_font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"InvoicePrintMain";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    RegisterClassW(&wc);

    memset(&pc, 0, sizeof(pc));
    pc.lpfnWndProc = preview_proc;
    pc.hInstance = inst;
    pc.hCursor = LoadCursor(NULL, IDC_ARROW);
    pc.lpszClassName = L"InvoicePreview";
    RegisterClassW(&pc);

    hwnd = CreateWindowExW(0, L"InvoicePrintMain", APP_TITLE,
                           WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           CW_USEDEFAULT, CW_USEDEFAULT, 1100, 760,
                           NULL, NULL, inst, NULL);
    ShowWindow(hwnd, g_cli_mode ? SW_HIDE : show);
    UpdateWindow(hwnd);

    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    fz_drop_pixmap(g_ctx, g_cache);
    app_free(&g_app, g_ctx);
    fz_drop_context(g_ctx);
    DeleteObject(g_font);
    return 0;
}
