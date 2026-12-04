#include "rename.h"
#include "extract.h"
#include <windows.h>

static const char *g_tpls[] = {
    "{no}",
    "{date}_{no}",
    "{seller}_{amount}",
    "{date}_{seller}_{no}",
    "{kind}_{no}_{amount}",
    "{seller}_{date}_{no}_{amount}",
    "{seller}_{date}_{amount}"
};
static const char *g_tpl_names[] = {
    "发票号码",
    "日期_号码",
    "销售方_金额",
    "日期_销售方_号码",
    "票种_号码_金额",
    "销售方_日期_号码_金额",
    "销售方_日期_金额"
};

int rename_template_count(void) { return (int)(sizeof(g_tpls) / sizeof(g_tpls[0])); }
const char *rename_template_name(int i)
{
    if (i < 0 || i >= rename_template_count()) return "";
    return g_tpl_names[i];
}

static void field_expand(const InvoiceFields *f, const char *tpl, char *out, size_t cap)
{
    size_t n = 0;
    out[0] = 0;
    while (*tpl && n + 1 < cap) {
        if (*tpl == '{') {
            const char *e = strchr(tpl, '}');
            if (e) {
                char key[16];
                size_t kl = (size_t)(e - tpl - 1);
                const char *val = "";
                char amt[64];
                size_t vl;
                if (kl > 15) kl = 15;
                memcpy(key, tpl + 1, kl); key[kl] = 0;
                if (!strcmp(key, "date")) val = f->date;
                else if (!strcmp(key, "no")) val = f->invoice_no;
                else if (!strcmp(key, "code")) val = f->invoice_code;
                else if (!strcmp(key, "amount")) {
                    snprintf(amt, sizeof(amt), "%.2f", invoice_gross_amount(f));
                    val = amt;
                }
                else if (!strcmp(key, "seller")) val = f->seller;
                else if (!strcmp(key, "buyer")) val = f->buyer;
                else if (!strcmp(key, "kind")) val = kind_name(f->kind);
                vl = strlen(val);
                if (n + vl < cap) { memcpy(out + n, val, vl); n += vl; out[n] = 0; }
                tpl = e + 1;
                continue;
            }
        }
        out[n++] = *tpl++;
        out[n] = 0;
    }
}

void rename_expand_fields(const InvoiceFields *f, int tpl_id, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!f || tpl_id < 0 || tpl_id >= rename_template_count()) return;
    field_expand(f, g_tpls[tpl_id], out, cap);
}

static void sanitize(wchar_t *s)
{
    wchar_t *p;
    for (p = s; *p; p++) {
        if (wcschr(L"\\/:*?\"<>|", *p)) *p = L'_';
    }
    /* 去掉首尾空格与点 */
    while (*s == L' ' || *s == L'.') s++;
}

int rename_sources(App *app, fz_context *ctx, int tpl_id, int *done, int *skipped)
{
    int i, ok = 0, skip = 0;
    if (tpl_id < 0 || tpl_id >= rename_template_count()) tpl_id = 0;
    for (i = 0; i < app->source_count; i++) {
        Source *src = app->sources[i];
        InvoiceFields *f = extract_fields_cached(ctx, src, 0);
        char base8[512];
        wchar_t *wbase;
        wchar_t dir[MAX_PATH], newpath[MAX_PATH], ext[32];
        wchar_t *slash, *dot;
        int seq = 0;
        if (!f || (!f->invoice_no[0] && !f->has_amount && !f->date[0] && !f->seller[0])) { skip++; continue; }
        field_expand(f, g_tpls[tpl_id], base8, sizeof(base8));
        wbase = utf8_to_wide(base8);
        if (!wbase) { skip++; continue; }
        sanitize(wbase);
        if (!wbase[0]) { free(wbase); skip++; continue; }

        wcscpy(dir, src->wpath);
        slash = wcsrchr(dir, L'\\');
        dot = wcsrchr(src->wpath, L'.');
        wcscpy(ext, dot ? dot : L"");
        if (slash) *slash = 0; else dir[0] = 0;

        for (;;) {
            if (seq == 0)
                _snwprintf(newpath, MAX_PATH - 1, L"%s\\%s%s", dir, wbase, ext);
            else
                _snwprintf(newpath, MAX_PATH - 1, L"%s\\%s_%d%s", dir, wbase, seq, ext);
            newpath[MAX_PATH - 1] = 0;
            if (_wcsicmp(newpath, src->wpath) == 0) break; /* 同名，无需改 */
            if (GetFileAttributesW(newpath) == INVALID_FILE_ATTRIBUTES) break; /* 可用 */
            seq++;
            if (seq > 999) break;
        }
        if (_wcsicmp(newpath, src->wpath) == 0) { free(wbase); skip++; continue; }
        if (MoveFileW(src->wpath, newpath)) {
            wchar_t *nb;
            free(src->wpath);
            src->wpath = _wcsdup(newpath);
            nb = wcsrchr(newpath, L'\\');
            nb = nb ? nb + 1 : newpath;
            free(src->name);
            src->name = wide_to_utf8(nb);
            ok++;
        } else {
            skip++;
        }
        free(wbase);
    }
    if (done) *done = ok;
    if (skipped) *skipped = skip;
    return ok;
}

/* 文件列表专用显示模板：与重命名模板分离，第 2 项为常用“销售方 日期 号码”。 */
static const char *g_list_tpls[] = {
    "",
    "{no}",
    "{seller} {date} {no}",
    "{date}_{no}",
    "{seller}_{amount}",
    "{date}_{seller}_{no}",
    "{kind}_{no}_{amount}",
    "{seller}_{date}_{no}_{amount}",
    "{seller}_{date}_{amount}"
};
static const char *g_list_names[] = {
    "文件名",
    "发票号码",
    "销售方 日期 号码",
    "日期_号码",
    "销售方_金额",
    "日期_销售方_号码",
    "票种_号码_金额",
    "销售方_日期_号码_金额",
    "销售方_日期_金额"
};

int list_template_count(void) { return (int)(sizeof(g_list_tpls) / sizeof(g_list_tpls[0])); }
const char *list_template_name(int i)
{
    if (i < 0 || i >= list_template_count()) return "";
    return g_list_names[i];
}
static void truncate_utf8_chars(char *s, int max_chars)
{
    int n = 0;
    char *p = s;
    while (*p) {
        unsigned char c = (unsigned char)*p;
        int len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (n >= max_chars) { *p = 0; break; }
        p += len;
        n++;
    }
}

void list_expand_fields(const InvoiceFields *f, int idx, char *out, size_t cap)
{
    InvoiceFields tmp;
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!f || idx < 0 || idx >= list_template_count()) return;
    if (idx == 0) return; /* 文件名由调用方处理 */
    tmp = *f;
    truncate_utf8_chars(tmp.seller, 8);   /* 列表里销售方过长只保留前 8 个字 */
    field_expand(&tmp, g_list_tpls[idx], out, cap);
}
