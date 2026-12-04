#include "app.h"
#include "ofd_util.h"
#include <zlib.h>

static unsigned short rd16(const unsigned char *p) { return (unsigned short)(p[0] | (p[1] << 8)); }
static unsigned long rd32(const unsigned char *p)
{
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

int zip_open(OfdZip *z, const wchar_t *wpath)
{
    size_t size = 0;
    unsigned char *data = read_file_bytes(wpath, &size);
    if (!data) { memset(z, 0, sizeof(*z)); return 0; }
    return zip_open_memory(z, data, size);
}

int zip_open_memory(OfdZip *z, unsigned char *data, size_t size)
{
    size_t pos;
    long eocd = -1;
    unsigned long cd_offset, cd_size;
    unsigned short total;
    int i;

    memset(z, 0, sizeof(*z));
    if (!data || size < 22) { free(data); return 0; }
    for (pos = size - 22;; pos--) {
        if (rd32(data + pos) == 0x06054b50ul) { eocd = (long)pos; break; }
        if (pos == 0 || size - pos > 66000) break;
    }
    if (eocd < 0) { free(data); return 0; }

    total = rd16(data + eocd + 10);
    cd_size = rd32(data + eocd + 12);
    cd_offset = rd32(data + eocd + 16);
    (void)cd_size;
    if (cd_offset >= size) { free(data); return 0; }

    z->data = data;
    z->size = size;
    z->entries = (ZipEntry *)calloc(total ? total : 1, sizeof(ZipEntry));
    if (!z->entries) { free(data); memset(z, 0, sizeof(*z)); return 0; }

    pos = cd_offset;
    for (i = 0; i < total; i++) {
        unsigned short name_len, extra_len, comment_len;
        ZipEntry *e;
        if (pos + 46 > size || rd32(data + pos) != 0x02014b50ul) break;
        e = &z->entries[z->count];
        e->method = rd16(data + pos + 10);
        e->comp_size = rd32(data + pos + 20);
        e->raw_size = rd32(data + pos + 24);
        name_len = rd16(data + pos + 28);
        extra_len = rd16(data + pos + 30);
        comment_len = rd16(data + pos + 32);
        e->local_offset = rd32(data + pos + 42);
        if (pos + 46 + name_len > size) break;
        e->name = (char *)malloc((size_t)name_len + 1);
        if (!e->name) break;
        memcpy(e->name, data + pos + 46, name_len);
        e->name[name_len] = 0;
        z->count++;
        pos += 46 + name_len + extra_len + comment_len;
    }
    return z->count > 0;
}

void zip_close(OfdZip *z)
{
    int i;
    for (i = 0; i < z->count; i++) free(z->entries[i].name);
    free(z->entries);
    free(z->data);
    memset(z, 0, sizeof(*z));
}

static int name_eq(const char *a, const char *b)
{
    return _stricmp(a, b) == 0;
}

const ZipEntry *zip_find(const OfdZip *z, const char *name)
{
    int i;
    size_t n = strlen(name);
    const char *clean = name;
    while (*clean == '/') clean++;
    for (i = 0; i < z->count; i++)
        if (name_eq(z->entries[i].name, clean)) return &z->entries[i];
    /* 后缀匹配：允许只给相对路径 */
    for (i = 0; i < z->count; i++) {
        const char *en = z->entries[i].name;
        size_t el = strlen(en);
        if (el >= n && _stricmp(en + el - n, clean) == 0 &&
            (el == n || en[el - n - 1] == '/')) return &z->entries[i];
    }
    return NULL;
}

unsigned char *zip_read(const OfdZip *z, const ZipEntry *e, size_t *out_size)
{
    const unsigned char *p;
    unsigned short name_len, extra_len;
    unsigned char *out;

    *out_size = 0;
    if (!e || e->local_offset + 30 > z->size) return NULL;
    p = z->data + e->local_offset;
    if (rd32(p) != 0x04034b50ul) return NULL;
    name_len = rd16(p + 26);
    extra_len = rd16(p + 28);
    p += 30 + name_len + extra_len;
    if ((size_t)(p - z->data) + e->comp_size > z->size) return NULL;

    out = (unsigned char *)malloc((size_t)e->raw_size + 1);
    if (!out) return NULL;
    if (e->method == 0) {
        memcpy(out, p, e->raw_size);
    } else if (e->method == 8) {
        z_stream zs;
        int ret;
        memset(&zs, 0, sizeof(zs));
        zs.next_in = (Bytef *)p;
        zs.avail_in = e->comp_size;
        zs.next_out = out;
        zs.avail_out = e->raw_size;
        if (inflateInit2(&zs, -15) != Z_OK) { free(out); return NULL; }
        ret = inflate(&zs, Z_FINISH);
        inflateEnd(&zs);
        if (ret != Z_STREAM_END && ret != Z_OK) { free(out); return NULL; }
    } else {
        free(out);
        return NULL;
    }
    out[e->raw_size] = 0;
    *out_size = e->raw_size;
    return out;
}

unsigned char *zip_read_name(const OfdZip *z, const char *name, size_t *out_size)
{
    return zip_read(z, zip_find(z, name), out_size);
}
