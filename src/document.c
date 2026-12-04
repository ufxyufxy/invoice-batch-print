#include "app.h"

static const wchar_t *path_ext(const wchar_t *p)
{
    const wchar_t *dot = wcsrchr(p, L'.');
    return dot ? dot : L"";
}

static int ext_is(const wchar_t *ext, const wchar_t *v)
{
    return _wcsicmp(ext, v) == 0;
}

void app_init(App *app)
{
    memset(app, 0, sizeof(*app));
    app->layout.paper = PAPER_A4;
    app->layout.landscape = 0;
    app->layout.cols = 1;
    app->layout.rows = 2;
    app->layout.margin_mm = 5.0f;
    app->layout.gap_x_mm = 3.0f;
    app->layout.gap_y_mm = 3.0f;
    app->layout.scale_mode = SCALE_FIT;
    app->layout.align = ALIGN_CENTER;
    app->layout.draw_frame = 0;
}

static void source_destroy(fz_context *ctx, Source *s)
{
    int i;
    if (!s) return;
    if (s->doc) fz_drop_document(ctx, s->doc);
    free(s->bytes);
    if (s->pages) {
        for (i = 0; i < s->page_count; i++) free(s->pages[i].data);
        free(s->pages);
    }
    free(s->field_cache);
    free(s->wpath);
    free(s->name);
    free(s);
}

void app_clear_items(App *app)
{
    app->item_count = 0;
}

void app_free(App *app, fz_context *ctx)
{
    int i;
    for (i = 0; i < app->source_count; i++) source_destroy(ctx, app->sources[i]);
    free(app->sources);
    free(app->items);
    memset(app, 0, sizeof(*app));
}

static Source *source_new(App *app, SrcType type, const wchar_t *wpath)
{
    Source *s = (Source *)calloc(1, sizeof(Source));
    const wchar_t *base;
    if (!s) return NULL;
    s->type = type;
    s->wpath = _wcsdup(wpath);
    base = wcsrchr(wpath, L'\\');
    if (!base) base = wcsrchr(wpath, L'/');
    base = base ? base + 1 : wpath;
    s->name = wide_to_utf8(base);
    if (app->source_count == app->source_cap) {
        int cap = app->source_cap ? app->source_cap * 2 : 8;
        Source **ns = (Source **)realloc(app->sources, (size_t)cap * sizeof(Source *));
        if (!ns) { free(s->wpath); free(s->name); free(s); return NULL; }
        app->sources = ns;
        app->source_cap = cap;
    }
    app->sources[app->source_count++] = s;
    return s;
}

static int item_push(App *app, Source *s, int page)
{
    PageItem *it;
    if (app->item_count == app->item_cap) {
        int cap = app->item_cap ? app->item_cap * 2 : 16;
        PageItem *ni = (PageItem *)realloc(app->items, (size_t)cap * sizeof(PageItem));
        if (!ni) return 0;
        app->items = ni;
        app->item_cap = cap;
    }
    it = &app->items[app->item_count++];
    memset(it, 0, sizeof(*it));
    it->src = s;
    it->page = page;
    it->scale = 1.0f;
    return 1;
}

static int add_pdf(App *app, fz_context *ctx, const wchar_t *wpath, char *err, size_t errcap)
{
    Source *s = NULL;
    fz_stream *stm = NULL;
    size_t size = 0;
    unsigned char *bytes = read_file_bytes(wpath, &size);
    int i, n;

    if (!bytes) { snprintf(err, errcap, "无法读取文件"); return 0; }
    s = source_new(app, SRC_PDF, wpath);
    if (!s) { free(bytes); snprintf(err, errcap, "内存不足"); return 0; }
    s->bytes = bytes;
    s->size = size;

    fz_try(ctx) {
        stm = fz_open_memory(ctx, bytes, size);
        s->doc = fz_open_document_with_stream(ctx, ".pdf", stm);
        n = fz_count_pages(ctx, s->doc);
    }
    fz_always(ctx) { fz_drop_stream(ctx, stm); }
    fz_catch(ctx) {
        snprintf(err, errcap, "PDF 打开失败：%s", fz_caught_message(ctx));
        return 0;
    }
    s->page_count = n;
    for (i = 0; i < n; i++)
        if (!item_push(app, s, i)) { snprintf(err, errcap, "内存不足"); return 0; }
    return 1;
}

static int add_image(App *app, fz_context *ctx, const wchar_t *wpath, char *err, size_t errcap)
{
    Source *s;
    size_t size = 0;
    unsigned char *bytes = read_file_bytes(wpath, &size);
    fz_image *img = NULL;
    float dpi_x = 96.0f, dpi_y = 96.0f;

    if (!bytes) { snprintf(err, errcap, "无法读取文件"); return 0; }
    s = source_new(app, SRC_IMAGE, wpath);
    if (!s) { free(bytes); snprintf(err, errcap, "内存不足"); return 0; }
    s->pages = (RasterPage *)calloc(1, sizeof(RasterPage));
    if (!s->pages) { free(bytes); snprintf(err, errcap, "内存不足"); return 0; }
    s->page_count = 1;
    s->pages[0].data = bytes;
    s->pages[0].size = size;

    fz_try(ctx) {
        fz_buffer *buf = fz_new_buffer_from_shared_data(ctx, bytes, size);
        img = fz_new_image_from_buffer(ctx, buf);
        if (img->xres > 0) dpi_x = (float)img->xres;
        if (img->yres > 0) dpi_y = (float)img->yres;
        s->pages[0].width_pt = img->w * 72.0f / dpi_x;
        s->pages[0].height_pt = img->h * 72.0f / dpi_y;
    }
    fz_always(ctx) { fz_drop_image(ctx, img); }
    fz_catch(ctx) {
        snprintf(err, errcap, "图片解码失败：%s", fz_caught_message(ctx));
        return 0;
    }
    if (!item_push(app, s, 0)) { snprintf(err, errcap, "内存不足"); return 0; }
    return 1;
}

int app_add_file(App *app, fz_context *ctx, const wchar_t *wpath, char *err, size_t errcap)
{
    const wchar_t *ext = path_ext(wpath);
    err[0] = 0;
    if (ext_is(ext, L".pdf")) return add_pdf(app, ctx, wpath, err, errcap);
    if (ext_is(ext, L".ofd")) {
        Source *s = source_new(app, SRC_OFD, wpath);
        int i;
        if (!s) { snprintf(err, errcap, "内存不足"); return 0; }
        if (!ofd_load(ctx, wpath, s, err, errcap)) return 0;
        for (i = 0; i < s->page_count; i++)
            if (!item_push(app, s, i)) { snprintf(err, errcap, "内存不足"); return 0; }
        return 1;
    }
    if (ext_is(ext, L".xml")) {
        Source *s = source_new(app, SRC_XML, wpath);
        if (!s) { snprintf(err, errcap, "内存不足"); return 0; }
        s->page_count = 1;
        if (!item_push(app, s, 0)) { snprintf(err, errcap, "内存不足"); return 0; }
        app->items[app->item_count - 1].no_layout = 1; /* 纯数据，不参与排版 */
        return 1;
    }
    if (ext_is(ext, L".png") || ext_is(ext, L".jpg") || ext_is(ext, L".jpeg") ||
        ext_is(ext, L".bmp") || ext_is(ext, L".gif") || ext_is(ext, L".tif") ||
        ext_is(ext, L".tiff") || ext_is(ext, L".webp") || ext_is(ext, L".jpx") ||
        ext_is(ext, L".j2k") || ext_is(ext, L".pnm"))
        return add_image(app, ctx, wpath, err, errcap);
    snprintf(err, errcap, "不支持的文件类型（仅支持 PDF / OFD / 常见图片）");
    return 0;
}

void app_remove_item(App *app, int index)
{
    if (index < 0 || index >= app->item_count) return;
    memmove(&app->items[index], &app->items[index + 1],
            (size_t)(app->item_count - index - 1) * sizeof(PageItem));
    app->item_count--;
}

void app_move_item(App *app, int index, int delta)
{
    int target;
    PageItem tmp;
    if (index < 0 || index >= app->item_count) return;
    target = index + delta;
    if (target < 0 || target >= app->item_count) return;
    tmp = app->items[index];
    app->items[index] = app->items[target];
    app->items[target] = tmp;
}

fz_rect app_page_bounds(fz_context *ctx, const PageItem *it)
{
    fz_rect r = fz_make_rect(0, 0, 0, 0);
    if (it->src->type == SRC_PDF) {
        fz_page *page = NULL;
        fz_try(ctx) {
            page = fz_load_page(ctx, it->src->doc, it->page);
            r = fz_bound_page(ctx, page);
        }
        fz_always(ctx) { fz_drop_page(ctx, page); }
        fz_catch(ctx) { r = fz_make_rect(0, 0, MM2PT(210), MM2PT(140)); }
        return r;
    }
    if (it->src->type == SRC_XML || !it->src->pages)
        return fz_make_rect(0, 0, MM2PT(210), MM2PT(140));
    r.x1 = it->src->pages[it->page].width_pt;
    r.y1 = it->src->pages[it->page].height_pt;
    return r;
}
