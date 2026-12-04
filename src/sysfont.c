/* Windows 系统字体回退：裁剪版 MuPDF 去掉了内置 CJK/Noto 字体时，改用系统字体渲染 */
#include "sysfont.h"
#include "app.h"
#include <windows.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "mupdf/ucdn.h"

static int contains_ci(const char *hay, const char *needle)
{
    const char *h;
    size_t i;
    if (!hay || !needle) return 0;
    for (h = hay; *h; h++) {
        for (i = 0; needle[i] && h[i]; i++) {
            if (tolower((unsigned char)h[i]) != tolower((unsigned char)needle[i])) break;
        }
        if (!needle[i]) return 1;
    }
    return 0;
}

static int name_has_any(const char *name, const char *const *keys, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++)
        if (contains_ci(name, keys[i])) return 1;
    return 0;
}

static int is_hei_name(const char *name)
{
    static const char *const keys[] = {
        "SimHei", "HeiTi", "STHeiti", "MicrosoftYaHei", "YaHei", "MHei",
        "Gothic", "Gulim", "Dotum", "Malgun", "DengXian", "Deng",
        "Noto Sans CJK", "SourceHanSans", "黑体", "微软雅黑", "等线"
    };
    return name_has_any(name, keys, sizeof(keys) / sizeof(keys[0]));
}

static int is_song_name(const char *name)
{
    static const char *const keys[] = {
        "SimSun", "NSimSun", "Song", "STSong", "STZhongsong", "AdobeSong",
        "FangSong", "SimFang", "STFangsong", "Kai", "SimKai", "STKaiti",
        "Ming", "MSung", "Mincho", "Batang", "Noto Serif CJK", "SourceHanSerif",
        "FZSS", "FZFS", "FZKT", "宋体", "仿宋", "楷体", "华文"
    };
    return name_has_any(name, keys, sizeof(keys) / sizeof(keys[0]));
}

static int cjk_name_ordering(const char *name)
{
    if (name_has_any(name, (const char *const[]){
            "MingLiU", "PMingLiU", "MSung", "CNS", "Hant", "Bopomofo" }, 6))
        return FZ_ADOBE_CNS;
    if (name_has_any(name, (const char *const[]){
            "MS Gothic", "MS Mincho", "Meiryo", "Yu Gothic", "Yu Mincho",
            "Hiragino", "JIS", "Japan" }, 8))
        return FZ_ADOBE_JAPAN;
    if (name_has_any(name, (const char *const[]){
            "Gulim", "Batang", "Dotum", "Malgun", "KSC", "Korea" }, 6))
        return FZ_ADOBE_KOREA;
    return FZ_ADOBE_GB;
}

static int is_base14(const char *name)
{
    return contains_ci(name, "Helvetica") || contains_ci(name, "Times") ||
           contains_ci(name, "Courier") || contains_ci(name, "Symbol") ||
           contains_ci(name, "ZapfDingbats");
}

static int is_cjk_name(const char *name)
{
    static const char *keys[] = {
        "SimSun", "SimHei", "SimKai", "SimFang", "NSimSun", "FangSong", "KaiTi",
        "SongTi", "HeiTi", "MicrosoftYaHei", "YaHei", "STSong", "STKaiti",
        "STHeiti", "STFangsong", "AdobeSong", "AdobeHeiti", "MingLiU", "PMingLiU",
        "MSung", "MHei", "MS Gothic", "MS Mincho", "Yu Gothic", "Yu Mincho",
        "Hiragino", "Gulim", "Batang", "Dotum", "Malgun", "Meiryo",
        "SourceHan", "Noto Sans CJK", "Noto Serif CJK", "WenQuanYi", "DroidSansFallback",
        "FZ", "Founder", "GBK", "GB1", "CNS1", "JIS", "KSC", "DengXian", "Deng",
        "STZhongsong", "HuaWen", "CJK", "Han", "宋体", "黑体", "楷体", "仿宋",
        "微软雅黑", "等线", "方正", "华文"
    };
    size_t i;
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (contains_ci(name, keys[i])) return 1;
    return 0;
}

static void make_font_path(wchar_t *out, size_t cap, const wchar_t *file)
{
    wchar_t win[MAX_PATH];
    DWORD n = GetWindowsDirectoryW(win, MAX_PATH);
    const wchar_t *sep;
    if (n == 0 || n >= MAX_PATH) wcscpy(win, L"C:\\Windows");
    else win[n] = 0;
    sep = (win[wcslen(win) - 1] == L'\\' || win[wcslen(win) - 1] == L'/') ? L"" : L"\\";
    _snwprintf(out, cap - 1, L"%s%sFonts\\%s", win, sep, file);
    out[cap - 1] = 0;
}

static fz_font *load_font_files(fz_context *ctx, const wchar_t *const *files, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        wchar_t path[MAX_PATH];
        unsigned char *bytes;
        size_t size = 0;
        fz_buffer *buf = NULL;
        fz_font *font = NULL;
        make_font_path(path, MAX_PATH, files[i]);
        bytes = read_file_bytes(path, &size);
        if (!bytes || size == 0 || size > 64u * 1024u * 1024u) { free(bytes); continue; }
        fz_try(ctx) {
            buf = fz_new_buffer_from_copied_data(ctx, bytes, size);
            font = fz_new_font_from_buffer(ctx, NULL, buf, 0, 0);
            fz_set_font_embedding(ctx, font, 0);
        }
        fz_always(ctx) {
            fz_drop_buffer(ctx, buf);
            free(bytes);
        }
        fz_catch(ctx) {
            font = NULL;
        }
        if (font) return font;
    }
    return NULL;
}

static fz_font *load_latin(fz_context *ctx, int mono, int serif, int bold, int italic)
{
    const wchar_t *cands[6];
    int n = 0;
    if (mono) {
        if (bold && italic)      { cands[0] = L"courbi.ttf"; cands[1] = L"cour.ttf"; n = 2; }
        else if (bold)           { cands[0] = L"courbd.ttf"; cands[1] = L"cour.ttf"; n = 2; }
        else if (italic)         { cands[0] = L"couri.ttf";  cands[1] = L"cour.ttf"; n = 2; }
        else                     { cands[0] = L"cour.ttf";   n = 1; }
    } else if (serif) {
        if (bold && italic)      { cands[0] = L"timesbi.ttf"; cands[1] = L"times.ttf"; n = 2; }
        else if (bold)           { cands[0] = L"timesbd.ttf"; cands[1] = L"times.ttf"; n = 2; }
        else if (italic)         { cands[0] = L"timesi.ttf";  cands[1] = L"times.ttf"; n = 2; }
        else                     { cands[0] = L"times.ttf";   cands[1] = L"arial.ttf"; n = 2; }
    } else {
        if (bold && italic)      { cands[0] = L"arialbi.ttf"; cands[1] = L"arial.ttf"; n = 2; }
        else if (bold)           { cands[0] = L"arialbd.ttf"; cands[1] = L"arial.ttf"; n = 2; }
        else if (italic)         { cands[0] = L"ariali.ttf";  cands[1] = L"arial.ttf"; n = 2; }
        else                     { cands[0] = L"arial.ttf";   cands[1] = L"msyh.ttc"; cands[2] = L"msyh.ttf"; cands[3] = L"simsun.ttc"; cands[4] = L"simsun.ttf"; n = 5; }
    }
    return load_font_files(ctx, cands, n);
}

static fz_font *load_cjk(fz_context *ctx, int ordering, int prefer_sans, int bold)
{
    static const wchar_t *const gb_hei[] = { L"simhei.ttf", L"msyh.ttc", L"msyh.ttf", L"simsun.ttc", L"simsun.ttf" };
    static const wchar_t *const gb_serif[] = { L"simsun.ttc", L"simsun.ttf", L"simfang.ttf", L"simkai.ttf", L"msyh.ttc", L"msyh.ttf" };
    static const wchar_t *const cns[] = { L"mingliu.ttc", L"mingliu.ttf", L"pmingliu.ttc", L"simsun.ttc", L"msyh.ttc", L"msyh.ttf" };
    static const wchar_t *const jp_sans[] = { L"msgothic.ttc", L"msgothic.ttf", L"meiryo.ttc", L"yugothm.ttc", L"simsun.ttc" };
    static const wchar_t *const jp_serif[] = { L"msmincho.ttc", L"msgothic.ttc", L"meiryo.ttc", L"simsun.ttc" };
    static const wchar_t *const kr_sans[] = { L"gulim.ttc", L"malgun.ttf", L"dotum.ttc", L"simsun.ttc" };
    static const wchar_t *const kr_serif[] = { L"batang.ttc", L"gulim.ttc", L"malgun.ttf", L"simsun.ttc" };
    static const wchar_t *const bold_cjk[] = { L"msyhbd.ttc", L"msyhbd.ttf", L"simhei.ttf", L"msyh.ttc", L"msyh.ttf", L"simsun.ttc" };

    if (bold && ordering == FZ_ADOBE_GB)
        return load_font_files(ctx, bold_cjk, 6);
    switch (ordering) {
    case FZ_ADOBE_CNS:   return load_font_files(ctx, cns, 6);
    case FZ_ADOBE_JAPAN: return prefer_sans ? load_font_files(ctx, jp_sans, 5) : load_font_files(ctx, jp_serif, 4);
    case FZ_ADOBE_KOREA: return prefer_sans ? load_font_files(ctx, kr_sans, 4) : load_font_files(ctx, kr_serif, 4);
    case FZ_ADOBE_GB:
    default:             return (prefer_sans ? load_font_files(ctx, gb_hei, 5)
                                             : load_font_files(ctx, gb_serif, 6));
    }
}

static fz_font *hook_system_font(fz_context *ctx, const char *name, int bold, int italic, int needs_exact_metrics)
{
    if (!name) return NULL;
    if (is_cjk_name(name)) {
        int song = is_song_name(name);
        int sans = !song && is_hei_name(name);
        return load_cjk(ctx, cjk_name_ordering(name), sans, bold);
    }
    if (needs_exact_metrics || is_base14(name))
        return NULL; /* Base14 保留 MuPDF 内置字体，保证精确度量 */
    if (contains_ci(name, "Courier") || contains_ci(name, "Mono"))
        return load_latin(ctx, 1, 0, bold, italic);
    if (contains_ci(name, "Symbol") || contains_ci(name, "Dingbat") || contains_ci(name, "Wingding")) {
        static const wchar_t *const sym[] = { L"symbol.ttf", L"wingding.ttf" };
        return load_font_files(ctx, sym, 2);
    }
    if (contains_ci(name, "Times") || contains_ci(name, "Roman") || contains_ci(name, "Ming") ||
        contains_ci(name, "Mincho") || contains_ci(name, "Batang") || contains_ci(name, "Song"))
        return load_latin(ctx, 0, 1, bold, italic);
    return load_latin(ctx, 0, 0, bold, italic);
}

static fz_font *hook_cjk_font(fz_context *ctx, const char *name, int ordering, int serif)
{
    int bold = name && contains_ci(name, "Bold");
    int song = name && is_song_name(name);
    int sans = name && !song && (!serif || is_hei_name(name));
    return load_cjk(ctx, ordering, sans, bold);
}

static int fallback_ordering(int script, int language)
{
    if (language == FZ_LANG_zh_Hant)
        return FZ_ADOBE_CNS;
    if (language == FZ_LANG_ja) return FZ_ADOBE_JAPAN;
    if (language == FZ_LANG_ko) return FZ_ADOBE_KOREA;
    if (language == FZ_LANG_zh_Hans) return FZ_ADOBE_GB;
    if (script == UCDN_SCRIPT_HIRAGANA || script == UCDN_SCRIPT_KATAKANA) return FZ_ADOBE_JAPAN;
    if (script == UCDN_SCRIPT_HANGUL) return FZ_ADOBE_KOREA;
    if (script == UCDN_SCRIPT_HAN || script == UCDN_SCRIPT_BOPOMOFO) return FZ_ADOBE_GB;
    return -1;
}

static fz_font *hook_fallback_font(fz_context *ctx, int script, int language, int serif, int bold, int italic)
{
    int ordering = fallback_ordering(script, language);
    if (ordering >= 0)
        return load_cjk(ctx, ordering, !serif && bold, bold);
    return load_latin(ctx, 0, serif, bold, italic);
}

void sysfont_install(fz_context *ctx)
{
    if (!ctx) return;
    fz_install_load_system_font_funcs(ctx, hook_system_font, hook_cjk_font, hook_fallback_font);
}
