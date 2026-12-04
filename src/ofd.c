#include "app.h"
#include "ofd_util.h"
#include <windows.h>
#include <ctype.h>
#include "jbig2.h"

typedef struct OfdDoc OfdDoc;

/*
 * OFD 原生解析渲染（不依赖外部库/浏览器）：
 * 支持 TextObject / PathObject / ImageObject、模板页、DrawParam 默认样式、
 * 嵌入字体与系统字体替代、JBIG2(GBIG2) 图像（发票二维码）、签名印章合成。
 * 所有坐标按 OFD 规范以毫米为单位，对象坐标 = CTM -> 平移到 Boundary 原点。
 */

#define MAX_PATH_C 512
#define MAX_OBJS 4096

typedef struct { char *id, *name, *file; } OfdFont;
typedef struct { char *id, *file, *format; } OfdMedia;
typedef struct {
    char *id;
    float line_width;
    int has_fill, has_stroke;
    float fill[3], stroke[3];
} OfdDrawParam;
typedef struct { char *id, *path; } OfdTemplate;

struct OfdDoc {
    OfdZip zip;
    char doc_dir[MAX_PATH_C];
    float box[4];                 /* PhysicalBox: x y w h (mm) */
    OfdFont *fonts; int nfonts;
    OfdMedia *medias; int nmedias;
    OfdDrawParam *dps; int ndps;
    OfdTemplate *tpls; int ntpls;
    char **page_paths; char **page_ids; int npages;
    /* 字体缓存 */
    fz_font **font_cache; unsigned char **font_data; int font_cache_cap;
};

int ofd_doc_open_from_memory(fz_context *ctx, OfdDoc *d, unsigned char *data, size_t size);
void ofd_doc_close(fz_context *ctx, OfdDoc *d);

typedef struct {
    float fill[3], stroke[3];
    float line_width;
    int has_fill, has_stroke;
} Style;

/* ---------------- 小工具 ---------------- */

static void dir_of(const char *path, char *out, size_t cap)
{
    const char *s = strrchr(path, '/');
    size_t n = s ? (size_t)(s - path) : 0;
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
}

static void path_join(const char *dir, const char *rel, char *out, size_t cap)
{
    char d[MAX_PATH_C];
    out[0] = 0;
    if (!rel) return;
    while (*rel == '/') rel++;
    strncpy(d, dir ? dir : "", sizeof(d) - 1);
    d[sizeof(d) - 1] = 0;
    while (!strncmp(rel, "../", 3)) {
        char *s;
        rel += 3;
        s = strrchr(d, '/');
        if (s) *s = 0; else d[0] = 0;
    }
    if (d[0]) snprintf(out, cap, "%s/%s", d, rel);
    else snprintf(out, cap, "%s", rel);
}

static int parse_floats(const char *s, float *v, int cap)
{
    int n = 0;
    while (s && *s && n < cap) {
        char *end;
        float f = strtof(s, &end);
        if (end == s) { s++; continue; }
        v[n++] = f;
        s = end;
    }
    return n;
}

static void parse_color(const char *s, float rgb[3])
{
    float v[4] = { 0, 0, 0, 0 };
    int n = parse_floats(s, v, 4), i;
    for (i = 0; i < 3; i++) rgb[i] = (i < n ? v[i] : 0) / 255.0f;
}

static fz_matrix parse_ctm(const char *s)
{
    float v[6];
    if (!s) return fz_identity;
    if (parse_floats(s, v, 6) != 6) return fz_identity;
    return fz_make_matrix(v[0], v[1], v[2], v[3], v[4], v[5]);
}

static XmlNode *xml_from_zip(OfdDoc *d, const char *path)
{
    size_t size = 0;
    unsigned char *bytes = zip_read_name(&d->zip, path, &size);
    XmlNode *root;
    if (!bytes) return NULL;
    root = xml_parse((const char *)bytes, size);
    free(bytes);
    return root;
}

/* ---------------- 资源 ---------------- */

static void add_font(OfdDoc *d, XmlNode *n, const char *base_dir)
{
    OfdFont *f;
    const char *id = xml_attr(n, "ID");
    XmlNode *ff;
    char resolved[MAX_PATH_C];
    if (!id) return;
    d->fonts = (OfdFont *)realloc(d->fonts, (size_t)(d->nfonts + 1) * sizeof(OfdFont));
    d->font_cache = (fz_font **)realloc(d->font_cache, (size_t)(d->nfonts + 1) * sizeof(fz_font *));
    d->font_data = (unsigned char **)realloc(d->font_data, (size_t)(d->nfonts + 1) * sizeof(unsigned char *));
    f = &d->fonts[d->nfonts];
    memset(f, 0, sizeof(*f));
    f->id = xstrdup(id);
    f->name = xstrdup(xml_attr(n, "FontName") ? xml_attr(n, "FontName") : "");
    ff = xml_child(n, "FontFile");
    if (ff && xml_text(ff)[0]) {
        path_join(base_dir, xml_text(ff), resolved, sizeof(resolved));
        f->file = xstrdup(resolved);
    }
    d->font_cache[d->nfonts] = NULL;
    d->font_data[d->nfonts] = NULL;
    d->nfonts++;
}

static void add_media(OfdDoc *d, XmlNode *n, const char *base_dir)
{
    OfdMedia *m;
    const char *id = xml_attr(n, "ID");
    XmlNode *mf;
    char resolved[MAX_PATH_C];
    if (!id) return;
    mf = xml_child(n, "MediaFile");
    if (!mf) return;
    d->medias = (OfdMedia *)realloc(d->medias, (size_t)(d->nmedias + 1) * sizeof(OfdMedia));
    m = &d->medias[d->nmedias++];
    memset(m, 0, sizeof(*m));
    m->id = xstrdup(id);
    m->format = xstrdup(xml_attr(n, "Format") ? xml_attr(n, "Format") : "");
    path_join(base_dir, xml_text(mf), resolved, sizeof(resolved));
    m->file = xstrdup(resolved);
}

static void add_drawparam(OfdDoc *d, XmlNode *n)
{
    OfdDrawParam *p;
    const char *id = xml_attr(n, "ID");
    const char *lw;
    XmlNode *c;
    if (!id) return;
    d->dps = (OfdDrawParam *)realloc(d->dps, (size_t)(d->ndps + 1) * sizeof(OfdDrawParam));
    p = &d->dps[d->ndps++];
    memset(p, 0, sizeof(*p));
    p->id = xstrdup(id);
    p->line_width = 0.25f;
    lw = xml_attr(n, "LineWidth");
    if (lw) p->line_width = strtof(lw, NULL);
    c = xml_child(n, "FillColor");
    if (c) { p->has_fill = 1; parse_color(xml_attr(c, "Value"), p->fill); }
    c = xml_child(n, "StrokeColor");
    if (c) { p->has_stroke = 1; parse_color(xml_attr(c, "Value"), p->stroke); }
}

static void load_res(OfdDoc *d, const char *res_path)
{
    XmlNode *root = xml_from_zip(d, res_path);
    XmlNode *nodes[MAX_OBJS];
    char res_dir[MAX_PATH_C], base[MAX_PATH_C];
    const char *base_loc;
    int i, n;
    if (!root) return;
    dir_of(res_path, res_dir, sizeof(res_dir));
    base_loc = xml_attr(root, "BaseLoc");
    if (base_loc && base_loc[0]) path_join(res_dir, base_loc, base, sizeof(base));
    else strncpy(base, res_dir, sizeof(base)), base[sizeof(base) - 1] = 0;

    n = xml_find_all(root, "Font", nodes, MAX_OBJS);
    for (i = 0; i < n; i++) add_font(d, nodes[i], base);
    n = xml_find_all(root, "MultiMedia", nodes, MAX_OBJS);
    for (i = 0; i < n; i++) add_media(d, nodes[i], base);
    n = xml_find_all(root, "DrawParam", nodes, MAX_OBJS);
    for (i = 0; i < n; i++) add_drawparam(d, nodes[i]);
    xml_free(root);
}

static OfdFont *find_font(OfdDoc *d, const char *id)
{
    int i;
    for (i = 0; i < d->nfonts; i++) if (!strcmp(d->fonts[i].id, id)) return &d->fonts[i];
    return NULL;
}

static OfdMedia *find_media(OfdDoc *d, const char *id)
{
    int i;
    for (i = 0; i < d->nmedias; i++) if (!strcmp(d->medias[i].id, id)) return &d->medias[i];
    return NULL;
}

static void apply_drawparam(OfdDoc *d, const char *id, Style *st)
{
    int i;
    if (!id) return;
    for (i = 0; i < d->ndps; i++) {
        if (!strcmp(d->dps[i].id, id)) {
            OfdDrawParam *p = &d->dps[i];
            st->line_width = p->line_width;
            if (p->has_fill) { st->has_fill = 1; memcpy(st->fill, p->fill, sizeof(st->fill)); }
            if (p->has_stroke) { st->has_stroke = 1; memcpy(st->stroke, p->stroke, sizeof(st->stroke)); }
            return;
        }
    }
}

/* ---------------- 字体 ---------------- */

static fz_font *load_system_font(fz_context *ctx, const char *name, unsigned char **data_out)
{
    char lower[256];
    const wchar_t *candidates[6];
    int i, nc = 0;
    size_t size = 0;
    unsigned char *bytes;
    fz_font *font = NULL;

    for (i = 0; name[i] && i < 255; i++) lower[i] = (char)tolower((unsigned char)name[i]);
    lower[i] = 0;

    if (strstr(lower, "kai") || strstr(name, "楷")) {
        candidates[nc++] = L"C:\\Windows\\Fonts\\simkai.ttf";
        candidates[nc++] = L"C:\\Windows\\Fonts\\kaiu.ttf";
    }
    if (strstr(lower, "hei") || strstr(name, "黑")) candidates[nc++] = L"C:\\Windows\\Fonts\\simhei.ttf";
    if (strstr(lower, "fang") || strstr(name, "仿")) candidates[nc++] = L"C:\\Windows\\Fonts\\simfang.ttf";
    if (strstr(lower, "yahei") || strstr(name, "雅黑")) candidates[nc++] = L"C:\\Windows\\Fonts\\msyh.ttc";
    if (strstr(lower, "courier")) candidates[nc++] = L"C:\\Windows\\Fonts\\cour.ttf";
    if (strstr(lower, "times")) candidates[nc++] = L"C:\\Windows\\Fonts\\times.ttf";
    if (strstr(lower, "arial")) candidates[nc++] = L"C:\\Windows\\Fonts\\arial.ttf";
    /* 宋体及其他中文字体统一回退到系统宋体；XP / Win7+ 均自带 */
    candidates[nc++] = L"C:\\Windows\\Fonts\\simsun.ttc";
    candidates[nc++] = L"C:\\Windows\\Fonts\\arial.ttf";

    for (i = 0; i < nc; i++) {
        bytes = read_file_bytes(candidates[i], &size);
        if (!bytes) continue;
        fz_try(ctx) font = fz_new_font_from_memory(ctx, name, bytes, (int)size, 0, 0);
        fz_catch(ctx) font = NULL;
        if (font) { *data_out = bytes; return font; }
        free(bytes);
    }
    fz_try(ctx) font = fz_new_cjk_font(ctx, FZ_ADOBE_GB);
    fz_catch(ctx) font = NULL;
    *data_out = NULL;
    return font;
}

static fz_font *get_font(fz_context *ctx, OfdDoc *d, const char *id)
{
    OfdFont *f = id ? find_font(d, id) : NULL;
    int idx = f ? (int)(f - d->fonts) : -1;
    if (idx >= 0 && d->font_cache[idx]) return d->font_cache[idx];
    if (idx >= 0 && f->file) {
        size_t size = 0;
        unsigned char *bytes = zip_read_name(&d->zip, f->file, &size);
        if (bytes) {
            fz_font *font = NULL;
            fz_try(ctx) font = fz_new_font_from_memory(ctx, f->name, bytes, (int)size, 0, 0);
            fz_catch(ctx) font = NULL;
            if (font) {
                d->font_cache[idx] = font;
                d->font_data[idx] = bytes;
                return font;
            }
            free(bytes);
        }
    }
    {
        fz_font *font;
        unsigned char *data = NULL;
        font = load_system_font(ctx, f ? f->name : "宋体", &data);
        if (idx >= 0) { d->font_cache[idx] = font; d->font_data[idx] = data; }
        return font;
    }
}

/* ---------------- 文字 ---------------- */

static float *delta_push(float *vals, int *n, int *cap, float v)
{
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 32;
        float *nv = (float *)realloc(vals, (size_t)nc * sizeof(float));
        if (!nv) return vals;
        vals = nv;
        *cap = nc;
    }
    vals[(*n)++] = v;
    return vals;
}

/*
 * DeltaX / DeltaY 解析（GB/T 33190 表46 的重复组写法）：
 *   "3.175 3.175"            → 逐个数值
 *   "g 19 1.5875"            → 1.5875 重复 19 次
 *   "g 4 1.5875 3.175 ..."   → 1.5875 重复 4 次，紧跟的 3.175 作为**单个**数值追加
 * 注意第二例：组后的裸数值不属于重复组，若把它当组内元素循环展开会整体错位
 * （真实票样“开票日期”就因此被压成“20 21 年 0月24日”）。
 */
static float *parse_deltas(const char *s, int *count)
{
    float *vals = NULL;
    int n = 0, cap = 0;
    *count = 0;
    if (!s) return NULL;
    while (*s) {
        char *end;
        if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' || *s == ',') { s++; continue; }
        if (*s == 'g' || *s == 'G') {
            char *p = (char *)s + 1;
            long rep;
            float v;
            int i;
            while (*p == ' ' || *p == '\t') p++;
            rep = strtol(p, &end, 10);
            if (end == p) { s = p; continue; }
            p = end;
            while (*p == ' ' || *p == '\t') p++;
            v = strtof(p, &end);
            if (end == p) { s = p; continue; }
            s = end;
            if (rep < 0) rep = 0;
            if (rep > 100000) rep = 100000;
            for (i = 0; i < (int)rep; i++) vals = delta_push(vals, &n, &cap, v);
            /* 组后紧跟的裸数值只追加一次 */
            p = (char *)s;
            while (*p == ' ' || *p == '\t') p++;
            if (*p && *p != 'g' && *p != 'G') {
                float v2 = strtof(p, &end);
                if (end != p) { vals = delta_push(vals, &n, &cap, v2); s = end; }
            }
            continue;
        }
        {
            float v = strtof(s, &end);
            if (end == s) { s++; continue; }
            vals = delta_push(vals, &n, &cap, v);
            s = end;
        }
    }
    *count = n;
    return vals;
}

/* UTF-8 解码，兼容部分厂商的 \XXXX 十六进制转义 */
static int next_char(const char **ps)
{
    const unsigned char *s = (const unsigned char *)*ps;
    int cp;
    if (*s == '\\' && isxdigit(s[1]) && isxdigit(s[2]) && isxdigit(s[3]) && isxdigit(s[4])) {
        char hex[5];
        memcpy(hex, s + 1, 4);
        hex[4] = 0;
        *ps += 5;
        return (int)strtol(hex, NULL, 16);
    }
    if (*s < 0x80) { cp = *s; *ps += 1; }
    else if ((*s & 0xE0) == 0xC0) { cp = ((s[0] & 31) << 6) | (s[1] & 63); *ps += 2; }
    else if ((*s & 0xF0) == 0xE0) { cp = ((s[0] & 15) << 12) | ((s[1] & 63) << 6) | (s[2] & 63); *ps += 3; }
    else { cp = ((s[0] & 7) << 18) | ((s[1] & 63) << 12) | ((s[2] & 63) << 6) | (s[3] & 63); *ps += 4; }
    return cp;
}

/* 占位符：占一个字符槽位参与 ΔX 定位，但不渲染字形（国标 ¤ 与 PUA 字形索引类编码） */
static int is_placeholder(int cp)
{
    return cp == 0xA4
        || (cp >= 0xE000 && cp <= 0xF8FF)
        || (cp >= 0xF0000 && cp <= 0xFFFFD)
        || (cp >= 0x100000 && cp <= 0x10FFFD);
}

/* 空白：参与内容，但在“含空格/去空格”两种口径判定中用于区分序列 */
static int is_space_cp(int cp)
{
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == 0xA0
        || cp == 0x3000 || cp == 0x2002 || cp == 0x2003 || cp == 0x2009
        || cp == 0x200A || cp == 0x2028 || cp == 0x2029;
}

/* 表46：DeltaX 不出现时字型在 X 方向不做偏移，不能拿字号顶替；
 * 数组用尽（畸形文件）沿用末值兜底。 */
static float delta_at(const float *v, int n, int i)
{
    if (!v || n <= 0) return 0.0f;
    if (i < 0) return 0.0f;
    if (i < n) return v[i];
    return v[n - 1];
}

/* Boundary 宽自校验残差：按间距口径消费 min(序列长-1, ΔX 个数) 个 ΔX，
 * 累加和与 Boundary 宽的差越小说明口径越对；序列不足 2 字符时无法校验。 */
static float delta_sum_err(int seq_len, const float *dx, int ndx, float bw)
{
    int k, i;
    float sum = 0;
    if (seq_len < 2) return 1e30f;
    k = seq_len - 1;
    if (k > ndx) k = ndx;
    for (i = 0; i < k; i++) sum += dx[i];
    return fabsf(sum - bw);
}

/* 渲染单个 TextCode 段：位置逐字取自 ΔX/ΔY 的绝对推进量（不是附加偏移），
 * 与参考实现 fapiao-print 的 invoice-engine 保持一致。 */
static void draw_text_segment(fz_context *ctx, fz_device *dev, fz_text *text,
                              fz_font *font, XmlNode *tc,
                              float size, float hscale, float bw)
{
    int cps[8192], vis[8192];
    int ncp = 0, nvis = 0, ndx = 0, ndy = 0, i, chosen = -1;
    int has_delta, multiline = 0;
    const int *seq;
    int nseq;
    float *dx, *dy;
    const char *p, *s;
    float x, y, px, py;

    x = strtof(xml_attr(tc, "X") ? xml_attr(tc, "X") : "0", NULL);
    y = strtof(xml_attr(tc, "Y") ? xml_attr(tc, "Y") : "0", NULL);
    dx = parse_deltas(xml_attr(tc, "DeltaX"), &ndx);
    dy = parse_deltas(xml_attr(tc, "DeltaY"), &ndy);

    s = xml_text(tc);
    p = s ? s : "";
    while (*p && ncp < 8192) {
        int cp = next_char(&p);
        if (cp <= 0) continue;
        cps[ncp++] = cp;
        if (!is_space_cp(cp)) vis[nvis++] = cp;
    }
    if (ncp == 0) { free(dx); free(dy); return; }

    /* 字符序列与 ΔX 对齐有两种厂商口径：① 空格参与定位（规范口径）
     * ② 空格只是列分隔符、ΔX 按去空格序列对齐（数电票表头偏差）。
     * 主判据 Boundary 宽自校验，失效时退回长度拟合。 */
    has_delta = (ndx > 0 || ndy > 0) && ncp > 1;
    if (has_delta) {
        int fits_vis = (ndx + 1 == nvis) || (ndx == nvis);
        int fits_all = (ndx + 1 == ncp) || (ndx == ncp);
        for (i = 0; i < ndx; i++) if (dx[i] < 0.0f) { multiline = 1; break; }
        /* ΔX 出现负值＝换行回退，说明 ΔX 是按含空格的完整字符流生成的 */
        if (multiline && fits_all) chosen = 0;
        if (chosen < 0 && bw > 0.0f && ndx > 0 && ncp != nvis) {
            float err_all = delta_sum_err(ncp, dx, ndx, bw);
            float err_vis = delta_sum_err(nvis, dx, ndx, bw);
            /* 需一方误差有限且小于对方 70% 才切换，避免 Boundary 不精确时误判 */
            if (err_all < 1e29f && err_all * 10.0f < err_vis * 7.0f) chosen = 0;
            else if (err_vis < 1e29f && err_vis * 10.0f < err_all * 7.0f) chosen = 1;
        }
        if (chosen < 0) chosen = (!fits_vis && fits_all) ? 0 : 1;
    } else {
        chosen = 0;
    }
    seq = (chosen == 0) ? cps : vis;
    nseq = (chosen == 0) ? ncp : nvis;

    if (has_delta && nseq > 1) {
        px = x;
        py = y;
        for (i = 0; i < nseq; i++) {
            int cp = seq[i];
            fz_matrix trm;
            int glyph;
            if (i > 0) {
                px += delta_at(dx, ndx, i - 1);
                py += delta_at(dy, ndy, i - 1);
            }
            if (is_placeholder(cp) || is_space_cp(cp)) continue;
            glyph = fz_encode_character(ctx, font, cp);
            trm = fz_concat(fz_scale(size * hscale, -size), fz_translate(px, py));
            fz_show_glyph(ctx, text, font, trm, glyph, cp, 0, 0,
                          FZ_BIDI_NEUTRAL, FZ_LANG_UNSET);
        }
    } else {
        /* 无逐字定位：按字型自然宽度顺序排列 */
        px = x;
        py = y;
        for (i = 0; i < nseq; i++) {
            int cp = seq[i];
            fz_matrix trm;
            int glyph;
            float adv;
            if (cp == ' ' || cp == '\t') { px += size * 0.5f; continue; }
            glyph = fz_encode_character(ctx, font, cp);
            if (!is_placeholder(cp)) {
                trm = fz_concat(fz_scale(size * hscale, -size), fz_translate(px, py));
                fz_show_glyph(ctx, text, font, trm, glyph, cp, 0, 0,
                              FZ_BIDI_NEUTRAL, FZ_LANG_UNSET);
            }
            adv = glyph ? fz_advance_glyph(ctx, font, glyph, 0) * size * hscale : size * hscale;
            if (adv <= 0.0f) adv = size * hscale;
            px += adv;
        }
    }
    free(dx);
    free(dy);
}

static void draw_text_object(fz_context *ctx, OfdDoc *d, fz_device *dev, XmlNode *obj,
                             fz_matrix obj_ctm, const Style *base, float bw)
{
    const char *font_id = xml_attr(obj, "Font");
    float size = strtof(xml_attr(obj, "Size") ? xml_attr(obj, "Size") : "3.0", NULL);
    float hscale = strtof(xml_attr(obj, "HScale") ? xml_attr(obj, "HScale") : "1", NULL);
    fz_font *font = get_font(ctx, d, font_id);
    Style st = *base;
    XmlNode *color;
    fz_text *text = NULL;
    int i, segs = 0;

    color = xml_child(obj, "FillColor");
    if (color) { st.has_fill = 1; parse_color(xml_attr(color, "Value"), st.fill); }
    if (!font) return;
    if (hscale <= 0.0f) hscale = 1.0f;

    fz_try(ctx) {
        text = fz_new_text(ctx);
        for (i = 0; i < obj->child_count; i++) {
            XmlNode *tc = obj->children[i];
            if (!tc || !tc->name || strcmp(xml_local(tc->name), "TextCode")) continue;
            draw_text_segment(ctx, dev, text, font, tc, size, hscale, bw);
            segs++;
        }
        /* 无 TextCode 子节点时，退回对象级 TextCode 属性那条路径（测试构造/异常文件） */
        if (segs == 0) draw_text_segment(ctx, dev, text, font, obj, size, hscale, bw);
        fz_fill_text(ctx, dev, text, obj_ctm, fz_device_rgb(ctx), st.fill, 1.0f, fz_default_color_params);
    }
    fz_always(ctx) { fz_drop_text(ctx, text); }
    fz_catch(ctx) { }
}

/* ---------------- 路径 ---------------- */

static fz_path *build_path(fz_context *ctx, const char *data)
{
    fz_path *path = fz_new_path(ctx);
    const char *s = data;
    float cx = 0, cy = 0, sx = 0, sy = 0;
    fz_try(ctx) {
        while (s && *s) {
            char cmd = *s++;
            float v[8];
            int need = 0, i;
            switch (cmd) {
            case 'M': case 'L': need = 2; break;
            case 'B': case 'C': need = 6; break;
            case 'Q': need = 4; break;
            case 'H': case 'V': need = 1; break;
            case 'A': need = 7; break;
            case 'Z': case 'z':
                fz_closepath(ctx, path);
                cx = sx; cy = sy;
                continue;
            default: continue;
            }
            for (i = 0; i < need; i++) {
                char *end;
                while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' || *s == ',') s++;
                v[i] = strtof(s, &end);
                if (end == s) { i = need; break; }
                s = end;
            }
            switch (cmd) {
            case 'M': fz_moveto(ctx, path, v[0], v[1]); cx = sx = v[0]; cy = sy = v[1]; break;
            case 'L': fz_lineto(ctx, path, v[0], v[1]); cx = v[0]; cy = v[1]; break;
            case 'B': case 'C':
                fz_curveto(ctx, path, v[0], v[1], v[2], v[3], v[4], v[5]);
                cx = v[4]; cy = v[5];
                break;
            case 'Q': {
                float c1x = cx + 2.0f / 3.0f * (v[0] - cx);
                float c1y = cy + 2.0f / 3.0f * (v[1] - cy);
                float c2x = v[2] + 2.0f / 3.0f * (v[0] - v[2]);
                float c2y = v[3] + 2.0f / 3.0f * (v[1] - v[3]);
                fz_curveto(ctx, path, c1x, c1y, c2x, c2y, v[2], v[3]);
                cx = v[2]; cy = v[3];
                break;
            }
            case 'H': fz_lineto(ctx, path, v[0], cy); cx = v[0]; break;
            case 'V': fz_lineto(ctx, path, cx, v[0]); cy = v[0]; break;
            case 'A': /* 椭圆弧近似为直线，发票中极少使用 */
                fz_lineto(ctx, path, v[5], v[6]);
                cx = v[5]; cy = v[6];
                break;
            }
        }
    }
    fz_catch(ctx) { }
    return path;
}

static void draw_path_object(fz_context *ctx, OfdDoc *d, fz_device *dev, XmlNode *obj,
                             fz_matrix obj_ctm, const Style *base)
{
    XmlNode *ad = xml_child(obj, "AbbreviatedData");
    XmlNode *color;
    Style st = *base;
    fz_path *path = NULL;
    fz_stroke_state *stroke = NULL;
    const char *fill_attr = xml_attr(obj, "Fill");
    const char *stroke_attr = xml_attr(obj, "Stroke");
    int do_fill = fill_attr ? (!strcmp(fill_attr, "true") || !strcmp(fill_attr, "1")) : 0;
    int do_stroke = stroke_attr ? (!strcmp(stroke_attr, "true") || !strcmp(stroke_attr, "1")) : 1;
    const char *lw;

    if (!ad) return;
    color = xml_child(obj, "FillColor");
    if (color) { st.has_fill = 1; parse_color(xml_attr(color, "Value"), st.fill); }
    color = xml_child(obj, "StrokeColor");
    if (color) { st.has_stroke = 1; parse_color(xml_attr(color, "Value"), st.stroke); }
    lw = xml_attr(obj, "LineWidth");
    if (lw) st.line_width = strtof(lw, NULL);

    fz_try(ctx) {
        path = build_path(ctx, xml_text(ad));
        if (do_fill)
            fz_fill_path(ctx, dev, path, 0, obj_ctm, fz_device_rgb(ctx), st.fill, 1.0f, fz_default_color_params);
        if (do_stroke) {
            stroke = fz_new_stroke_state(ctx);
            stroke->linewidth = st.line_width > 0 ? st.line_width : 0.25f;
            fz_stroke_path(ctx, dev, path, stroke, obj_ctm, fz_device_rgb(ctx), st.stroke, 1.0f, fz_default_color_params);
        }
    }
    fz_always(ctx) {
        fz_drop_stroke_state(ctx, stroke);
        fz_drop_path(ctx, path);
    }
    fz_catch(ctx) { }
}

/* ---------------- 图像（含 JBIG2 二维码） ---------------- */

static fz_image *image_from_jbig2(fz_context *ctx, const unsigned char *bytes, size_t size)
{
    Jbig2Ctx *jctx;
    Jbig2Image *jimg;
    fz_pixmap *pix = NULL;
    fz_image *img = NULL;
    int x, y;

    /* 有的厂商是带文件头的 standalone 流，有的是无文件头的 embedded 流，两种都试 */
    jctx = jbig2_ctx_new(NULL, 0, NULL, NULL, NULL);
    if (!jctx) return NULL;
    if (jbig2_data_in(jctx, bytes, size) != 0 || jbig2_complete_page(jctx) != 0) {
        jbig2_ctx_free(jctx);
        jctx = jbig2_ctx_new(NULL, JBIG2_OPTIONS_EMBEDDED, NULL, NULL, NULL);
        if (!jctx) return NULL;
        if (jbig2_data_in(jctx, bytes, size) != 0 || jbig2_complete_page(jctx) != 0) {
            jbig2_ctx_free(jctx);
            return NULL;
        }
    }
    jimg = jbig2_page_out(jctx);
    if (!jimg) { jbig2_ctx_free(jctx); return NULL; }

    fz_try(ctx) {
        pix = fz_new_pixmap(ctx, fz_device_gray(ctx), (int)jimg->width, (int)jimg->height, NULL, 0);
        fz_clear_pixmap_with_value(ctx, pix, 0xff);
        for (y = 0; y < (int)jimg->height; y++) {
            const unsigned char *row = jimg->data + (size_t)y * jimg->stride;
            unsigned char *dst = pix->samples + (size_t)y * pix->stride;
            for (x = 0; x < (int)jimg->width; x++) {
                int bit = (row[x >> 3] >> (7 - (x & 7))) & 1;
                dst[x] = bit ? 0 : 255;
            }
        }
        img = fz_new_image_from_pixmap(ctx, pix, NULL);
    }
    fz_always(ctx) { fz_drop_pixmap(ctx, pix); }
    fz_catch(ctx) { img = NULL; }
    jbig2_release_page(jctx, jimg);
    jbig2_ctx_free(jctx);
    return img;
}

static void draw_image_object(fz_context *ctx, OfdDoc *d, fz_device *dev, XmlNode *obj,
                              fz_matrix obj_ctm, fz_matrix raw_ctm, float bw, float bh)
{
    const char *rid = xml_attr(obj, "ResourceID");
    OfdMedia *m = rid ? find_media(d, rid) : NULL;
    size_t size = 0;
    unsigned char *bytes;
    fz_image *img = NULL;
    fz_matrix m_ctm;

    if (!m) return;
    bytes = zip_read_name(&d->zip, m->file, &size);
    if (!bytes) return;

    fz_try(ctx) {
        if (m->format && (strstr(m->format, "BIG2") || strstr(m->format, "JB2"))) {
            img = image_from_jbig2(ctx, bytes, size);
        } else {
            fz_buffer *buf = fz_new_buffer_from_shared_data(ctx, bytes, size);
            fz_try(ctx) img = fz_new_image_from_buffer(ctx, buf);
            fz_always(ctx) fz_drop_buffer(ctx, buf);
            fz_catch(ctx) { fz_rethrow(ctx); }
        }
        if (img) {
            /* CTM 已含宽高缩放时以 CTM 为准，否则按 Boundary 宽高铺满 */
            if (raw_ctm.a == 1 && raw_ctm.d == 1 && raw_ctm.b == 0 && raw_ctm.c == 0)
                m_ctm = fz_concat(fz_scale(bw, bh), obj_ctm);
            else
                m_ctm = obj_ctm;
            fz_fill_image(ctx, dev, img, m_ctm, 1.0f, fz_default_color_params);
        }
    }
    fz_always(ctx) { fz_drop_image(ctx, img); }
    fz_catch(ctx) { }
    free(bytes);
}

/* ---------------- 页面对象遍历 ---------------- */

static void draw_container(fz_context *ctx, OfdDoc *d, fz_device *dev, XmlNode *container,
                           const Style *layer_style)
{
    int i;
    for (i = 0; i < container->child_count; i++) {
        XmlNode *obj = container->children[i];
        const char *ln = xml_local(obj->name);
        float b[4] = { 0, 0, 0, 0 };
        fz_matrix raw_ctm, obj_ctm;
        Style st = *layer_style;

        if (!strcmp(ln, "Layer") || !strcmp(ln, "PageBlock")) {
            Style inner = *layer_style;
            const char *dp = xml_attr(obj, "DrawParam");
            if (dp) apply_drawparam(d, dp, &inner);
            draw_container(ctx, d, dev, obj, &inner);
            continue;
        }
        if (strcmp(ln, "TextObject") && strcmp(ln, "PathObject") && strcmp(ln, "ImageObject"))
            continue;

        parse_floats(xml_attr(obj, "Boundary"), b, 4);
        raw_ctm = parse_ctm(xml_attr(obj, "CTM"));
        obj_ctm = fz_concat(raw_ctm, fz_translate(b[0], b[1]));
        apply_drawparam(d, xml_attr(obj, "DrawParam"), &st);

        if (!strcmp(ln, "TextObject")) draw_text_object(ctx, d, dev, obj, obj_ctm, &st, b[2]);
        else if (!strcmp(ln, "PathObject")) draw_path_object(ctx, d, dev, obj, obj_ctm, &st);
        else draw_image_object(ctx, d, dev, obj, obj_ctm, raw_ctm, b[2], b[3]);
    }
}

static void draw_content_file(fz_context *ctx, OfdDoc *d, fz_device *dev, const char *path)
{
    XmlNode *root = xml_from_zip(d, path);
    XmlNode *content;
    Style st;
    if (!root) return;
    memset(&st, 0, sizeof(st));
    st.line_width = 0.25f;
    content = xml_child(root, "Content");
    if (content) draw_container(ctx, d, dev, content, &st);
    xml_free(root);
}

/* ---------------- 签名印章 ---------------- */

static fz_pixmap *render_page(fz_context *ctx, OfdDoc *d, int page_index, float dpi,
                              int with_alpha, int depth);

static void draw_seals(fz_context *ctx, OfdDoc *d, fz_device *dev, int page_index,
                       float dpi, int depth)
{
    int i;
    if (depth > 0) return;
    for (i = 0; i < d->zip.count; i++) {
        const char *name = d->zip.entries[i].name;
        size_t nl = strlen(name);
        XmlNode *sig, *nodes[64];
        XmlNode *sv;
        int n, k;
        char signed_path[MAX_PATH_C];
        size_t sv_size = 0;
        (void)signed_path;
        unsigned char *sv_bytes;
        long pk = -1;
        size_t j;

        if (nl < 14 || _stricmp(name + nl - 14, "/Signature.xml")) continue;
        if (!strstr(name, "Signs")) continue;
        sig = xml_from_zip(d, name);
        if (!sig) continue;
        sv = NULL;
        n = xml_find_all(sig, "SignedValue", nodes, 64);
        if (n > 0) sv = nodes[0];
        if (!sv) { xml_free(sig); continue; }
        /* SignedValue 常写成 /Doc_0/Signs/.../SignedValue.dat，zip_find 会去掉开头斜杠并做后缀匹配 */
        sv_bytes = zip_read_name(&d->zip, xml_text(sv), &sv_size);
        if (!sv_bytes) { xml_free(sig); continue; }
        for (j = 0; j + 4 < sv_size; j++) {
            if (sv_bytes[j] == 'P' && sv_bytes[j + 1] == 'K' && sv_bytes[j + 2] == 3 && sv_bytes[j + 3] == 4) {
                pk = (long)j;
                break;
            }
        }
        if (pk >= 0) {
            /* 印章数据内嵌一个完整 OFD 包 */
            unsigned char *seal_bytes = (unsigned char *)malloc(sv_size - (size_t)pk);
            if (seal_bytes) {
                OfdDoc seal;
                memcpy(seal_bytes, sv_bytes + pk, sv_size - (size_t)pk);
                memset(&seal, 0, sizeof(seal));
                if (ofd_doc_open_from_memory(ctx, &seal, seal_bytes, sv_size - (size_t)pk)) {
                    n = xml_find_all(sig, "StampAnnot", nodes, 64);
                    for (k = 0; k < n; k++) {
                        const char *pref = xml_attr(nodes[k], "PageRef");
                        float b[4];
                        fz_pixmap *spix;
                        fz_image *simg = NULL;
                        fz_matrix m;
                        if (pref && d->page_ids[page_index] && strcmp(pref, d->page_ids[page_index])) continue;
                        if (parse_floats(xml_attr(nodes[k], "Boundary"), b, 4) != 4) continue;
                        spix = render_page(ctx, &seal, 0, dpi, 1, depth + 1);
                        if (!spix) continue;
                        fz_try(ctx) {
                            simg = fz_new_image_from_pixmap(ctx, spix, NULL);
                            m = fz_concat(fz_scale(b[2], b[3]), fz_translate(b[0], b[1]));
                            fz_fill_image(ctx, dev, simg, m, 1.0f, fz_default_color_params);
                        }
                        fz_always(ctx) {
                            fz_drop_image(ctx, simg);
                            fz_drop_pixmap(ctx, spix);
                        }
                        fz_catch(ctx) { }
                    }
                    ofd_doc_close(ctx, &seal);
                } else {
                    free(seal_bytes);
                }
            }
        }
        free(sv_bytes);
        xml_free(sig);
    }
}

/* ---------------- 页面渲染 ---------------- */

static fz_pixmap *render_page(fz_context *ctx, OfdDoc *d, int page_index, float dpi,
                              int with_alpha, int depth)
{
    float scale = dpi / 25.4f;
    float page_w = d->box[2], page_h = d->box[3];
    int w, h;
    fz_pixmap *pix = NULL;
    fz_device *dev = NULL;
    XmlNode *root = NULL;
    XmlNode *tpl_nodes[32];
    XmlNode *area_nodes[8];
    int i, n;

    /* 单页可自带 Area/PhysicalBox（印章包就是 30x20mm，与主文档不同） */
    root = xml_from_zip(d, d->page_paths[page_index]);
    if (root) {
        n = xml_find_all(root, "PhysicalBox", area_nodes, 8);
        if (n > 0) {
            float b[4];
            if (parse_floats(xml_text(area_nodes[0]), b, 4) == 4 && b[2] > 0 && b[3] > 0) {
                page_w = b[2];
                page_h = b[3];
            }
        }
    }
    w = (int)(page_w * scale + 0.5f);
    h = (int)(page_h * scale + 0.5f);

    if (w < 1) w = 1;
    if (h < 1) h = 1;

    fz_try(ctx) {
        pix = fz_new_pixmap(ctx, fz_device_rgb(ctx), w, h, NULL, with_alpha);
        if (with_alpha) fz_clear_pixmap(ctx, pix);
        else fz_clear_pixmap_with_value(ctx, pix, 0xff);
        /* OFD 坐标原点在左上、y 向下；MuPDF 绘制接口按 y 向上解释，
           这里先翻转回 y 向上，再由 draw device 映射到像素坐标 */
        dev = fz_new_draw_device(ctx, fz_scale(scale, scale), pix);

        if (root) {
            /* 先画背景模板页（发票表格线、底纹都在模板里） */
            n = xml_find_all(root, "Template", tpl_nodes, 32);
            for (i = 0; i < n; i++) {
                const char *z = xml_attr(tpl_nodes[i], "ZOrder");
                if (z && !strcmp(z, "Foreground")) continue;
                {
                    const char *tid = xml_attr(tpl_nodes[i], "TemplateID");
                    int t;
                    for (t = 0; t < d->ntpls; t++)
                        if (!strcmp(d->tpls[t].id, tid)) draw_content_file(ctx, d, dev, d->tpls[t].path);
                }
            }
            {
                Style st;
                XmlNode *content = xml_child(root, "Content");
                memset(&st, 0, sizeof(st));
                st.line_width = 0.25f;
                if (content) draw_container(ctx, d, dev, content, &st);
            }
            for (i = 0; i < n; i++) {
                const char *z = xml_attr(tpl_nodes[i], "ZOrder");
                if (!z || strcmp(z, "Foreground")) continue;
                {
                    const char *tid = xml_attr(tpl_nodes[i], "TemplateID");
                    int t;
                    for (t = 0; t < d->ntpls; t++)
                        if (!strcmp(d->tpls[t].id, tid)) draw_content_file(ctx, d, dev, d->tpls[t].path);
                }
            }
        }
        draw_seals(ctx, d, dev, page_index, dpi, depth);
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        xml_free(root);
    }
    fz_catch(ctx) {
        fz_drop_pixmap(ctx, pix);
        pix = NULL;
    }
    return pix;
}

/* ---------------- 文档打开 / 关闭 ---------------- */

void ofd_doc_close(fz_context *ctx, OfdDoc *d)
{
    int i;
    for (i = 0; i < d->nfonts; i++) {
        if (d->font_cache && d->font_cache[i]) fz_drop_font(ctx, d->font_cache[i]);
        free(d->font_data ? d->font_data[i] : NULL);
        free(d->fonts[i].id);
        free(d->fonts[i].name);
        free(d->fonts[i].file);
    }
    for (i = 0; i < d->nmedias; i++) {
        free(d->medias[i].id); free(d->medias[i].file); free(d->medias[i].format);
    }
    for (i = 0; i < d->ndps; i++) free(d->dps[i].id);
    for (i = 0; i < d->ntpls; i++) { free(d->tpls[i].id); free(d->tpls[i].path); }
    for (i = 0; i < d->npages; i++) { free(d->page_paths[i]); free(d->page_ids[i]); }
    free(d->fonts); free(d->font_cache); free(d->font_data);
    free(d->medias); free(d->dps); free(d->tpls);
    free(d->page_paths); free(d->page_ids);
    zip_close(&d->zip);
    memset(d, 0, sizeof(*d));
}

int ofd_doc_open_from_memory(fz_context *ctx, OfdDoc *d, unsigned char *data, size_t size)
{
    XmlNode *ofd_root = NULL, *doc_root = NULL;
    char doc_path[MAX_PATH_C];
    XmlNode *nodes[MAX_OBJS];
    int i, n;
    (void)ctx;

    memset(d, 0, sizeof(*d));
    if (!zip_open_memory(&d->zip, data, size)) return 0;

    /* 定位 Document.xml */
    doc_path[0] = 0;
    ofd_root = xml_from_zip(d, "OFD.xml");
    if (ofd_root) {
        n = xml_find_all(ofd_root, "DocRoot", nodes, 8);
        if (n > 0) {
            strncpy(doc_path, xml_text(nodes[0]), sizeof(doc_path) - 1);
            doc_path[sizeof(doc_path) - 1] = 0;
        }
        xml_free(ofd_root);
    }
    if (!doc_path[0]) {
        for (i = 0; i < d->zip.count; i++) {
            const char *nm = d->zip.entries[i].name;
            size_t l = strlen(nm);
            if (l >= 12 && !_stricmp(nm + l - 12, "/Document.xml")) {
                strncpy(doc_path, nm, sizeof(doc_path) - 1);
                break;
            }
        }
    }
    if (!doc_path[0]) { ofd_doc_close(ctx, d); return 0; }
    dir_of(doc_path, d->doc_dir, sizeof(d->doc_dir));

    doc_root = xml_from_zip(d, doc_path);
    if (!doc_root) { ofd_doc_close(ctx, d); return 0; }

    n = xml_find_all(doc_root, "PhysicalBox", nodes, 8);
    if (n > 0) parse_floats(xml_text(nodes[0]), d->box, 4);
    if (d->box[2] <= 0 || d->box[3] <= 0) { d->box[0] = d->box[1] = 0; d->box[2] = 210; d->box[3] = 140; }

    /* 资源文件 */
    n = xml_find_all(doc_root, "PublicRes", nodes, 8);
    for (i = 0; i < n; i++) {
        char p[MAX_PATH_C];
        path_join(d->doc_dir, xml_text(nodes[i]), p, sizeof(p));
        load_res(d, p);
    }
    n = xml_find_all(doc_root, "DocumentRes", nodes, 8);
    for (i = 0; i < n; i++) {
        char p[MAX_PATH_C];
        path_join(d->doc_dir, xml_text(nodes[i]), p, sizeof(p));
        load_res(d, p);
    }

    /* 模板页 */
    n = xml_find_all(doc_root, "TemplatePage", nodes, 64);
    for (i = 0; i < n; i++) {
        const char *id = xml_attr(nodes[i], "ID");
        const char *loc = xml_attr(nodes[i], "BaseLoc");
        char p[MAX_PATH_C];
        if (!id || !loc) continue;
        d->tpls = (OfdTemplate *)realloc(d->tpls, (size_t)(d->ntpls + 1) * sizeof(OfdTemplate));
        path_join(d->doc_dir, loc, p, sizeof(p));
        d->tpls[d->ntpls].id = xstrdup(id);
        d->tpls[d->ntpls].path = xstrdup(p);
        d->ntpls++;
    }

    /* 页面列表 */
    {
        XmlNode *pages = xml_child(doc_root, "Pages");
        if (pages) {
            for (i = 0; i < pages->child_count; i++) {
                XmlNode *pg = pages->children[i];
                const char *loc = xml_attr(pg, "BaseLoc");
                const char *id = xml_attr(pg, "ID");
                char p[MAX_PATH_C];
                if (strcmp(xml_local(pg->name), "Page") || !loc) continue;
                path_join(d->doc_dir, loc, p, sizeof(p));
                d->page_paths = (char **)realloc(d->page_paths, (size_t)(d->npages + 1) * sizeof(char *));
                d->page_ids = (char **)realloc(d->page_ids, (size_t)(d->npages + 1) * sizeof(char *));
                d->page_paths[d->npages] = xstrdup(p);
                d->page_ids[d->npages] = xstrdup(id ? id : "");
                d->npages++;
            }
        }
    }
    xml_free(doc_root);
    if (d->npages == 0) { ofd_doc_close(ctx, d); return 0; }
    return 1;
}

/* ---------------- 对外入口 ---------------- */

int ofd_load(fz_context *ctx, const wchar_t *wpath, Source *out, char *err, size_t errcap)
{
    size_t size = 0;
    unsigned char *bytes = read_file_bytes(wpath, &size);
    OfdDoc doc;
    int i, ok = 0;
    float rdpi = (float)g_output_dpi;

    /* OFD 页是整页位图，上限 600 DPI：再高会让多页 OFD 占用过多内存，
     * 而 600 DPI 已超过绝大多数打印机物理分辨率。 */
    if (rdpi < 300.0f) rdpi = 300.0f;
    if (rdpi > 600.0f) rdpi = 600.0f;

    if (!bytes) { snprintf(err, errcap, "无法读取 OFD 文件"); return 0; }
    memset(&doc, 0, sizeof(doc));
    if (!ofd_doc_open_from_memory(ctx, &doc, bytes, size)) {
        snprintf(err, errcap, "OFD 结构解析失败（不是有效的 OFD 文件）");
        return 0; /* bytes 已由 zip 层释放 */
    }

    out->pages = (RasterPage *)calloc((size_t)doc.npages, sizeof(RasterPage));
    out->page_count = doc.npages;
    if (!out->pages) { ofd_doc_close(ctx, &doc); snprintf(err, errcap, "内存不足"); return 0; }

    for (i = 0; i < doc.npages; i++) {
        fz_pixmap *pix = render_page(ctx, &doc, i, rdpi, 0, 0);
        fz_buffer *png = NULL;
        if (!pix) { snprintf(err, errcap, "OFD 第 %d 页渲染失败", i + 1); goto done; }
        fz_try(ctx) {
            unsigned char *pdata = NULL;
            size_t psize;
            png = fz_new_buffer_from_pixmap_as_png(ctx, pix, fz_default_color_params);
            psize = fz_buffer_storage(ctx, png, &pdata);
            out->pages[i].data = (unsigned char *)malloc(psize);
            if (!out->pages[i].data) fz_throw(ctx, FZ_ERROR_SYSTEM, "内存不足");
            memcpy(out->pages[i].data, pdata, psize);
            out->pages[i].size = psize;
            out->pages[i].width_pt = MM2PT(doc.box[2]);
            out->pages[i].height_pt = MM2PT(doc.box[3]);
        }
        fz_always(ctx) {
            fz_drop_buffer(ctx, png);
            fz_drop_pixmap(ctx, pix);
        }
        fz_catch(ctx) {
            snprintf(err, errcap, "OFD 第 %d 页编码失败：%s", i + 1, fz_caught_message(ctx));
            goto done;
        }
    }
    ok = 1;

done:
    ofd_doc_close(ctx, &doc);
    if (!ok) {
        for (i = 0; i < out->page_count; i++) free(out->pages[i].data);
        free(out->pages);
        out->pages = NULL;
        out->page_count = 0;
    }
    return ok;
}
