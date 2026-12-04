#include "app.h"
#include "ofd_util.h"

/* 仅支持 OFD 用到的 XML 子集：UTF-8、元素、属性、文本、注释、CDATA、实体 */

typedef struct {
    const char *p;
    const char *end;
} Parser;

static char *dup_range(const char *a, const char *b)
{
    size_t n = (size_t)(b - a);
    char *s = (char *)malloc(n + 1);
    if (!s) return NULL;
    memcpy(s, a, n);
    s[n] = 0;
    return s;
}

static void skip_ws(Parser *ps)
{
    while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\r' || *ps->p == '\n')) ps->p++;
}

static int starts(Parser *ps, const char *s)
{
    size_t n = strlen(s);
    return (size_t)(ps->end - ps->p) >= n && memcmp(ps->p, s, n) == 0;
}

static char *decode_entities(const char *a, const char *b)
{
    size_t cap = (size_t)(b - a) + 1, len = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    while (a < b) {
        if (*a == '&') {
            const char *semi = memchr(a, ';', (size_t)(b - a));
            if (semi && semi - a < 12) {
                char ent[16];
                size_t el = (size_t)(semi - a - 1);
                memcpy(ent, a + 1, el);
                ent[el] = 0;
                if (!strcmp(ent, "lt")) { out[len++] = '<'; a = semi + 1; continue; }
                if (!strcmp(ent, "gt")) { out[len++] = '>'; a = semi + 1; continue; }
                if (!strcmp(ent, "amp")) { out[len++] = '&'; a = semi + 1; continue; }
                if (!strcmp(ent, "quot")) { out[len++] = '"'; a = semi + 1; continue; }
                if (!strcmp(ent, "apos")) { out[len++] = '\''; a = semi + 1; continue; }
                if (ent[0] == '#') {
                    long cp = strtol(ent + 1 + (ent[1] == 'x' || ent[1] == 'X' ? 1 : 0), NULL,
                                     (ent[1] == 'x' || ent[1] == 'X') ? 16 : 10);
                    if (cp < 0x80) out[len++] = (char)cp;
                    else if (cp < 0x800) {
                        out[len++] = (char)(0xC0 | (cp >> 6));
                        out[len++] = (char)(0x80 | (cp & 63));
                    } else if (cp < 0x10000) {
                        out[len++] = (char)(0xE0 | (cp >> 12));
                        out[len++] = (char)(0x80 | ((cp >> 6) & 63));
                        out[len++] = (char)(0x80 | (cp & 63));
                    } else {
                        out[len++] = (char)(0xF0 | (cp >> 18));
                        out[len++] = (char)(0x80 | ((cp >> 12) & 63));
                        out[len++] = (char)(0x80 | ((cp >> 6) & 63));
                        out[len++] = (char)(0x80 | (cp & 63));
                    }
                    a = semi + 1;
                    continue;
                }
            }
        }
        out[len++] = *a++;
    }
    out[len] = 0;
    return out;
}

static XmlNode *node_new(const char *name, size_t len, XmlNode *parent)
{
    XmlNode *n = (XmlNode *)calloc(1, sizeof(XmlNode));
    if (!n) return NULL;
    n->name = dup_range(name, name + len);
    n->parent = parent;
    n->text = xstrdup("");
    return n;
}

static void node_add_child(XmlNode *parent, XmlNode *child)
{
    XmlNode **nc = (XmlNode **)realloc(parent->children,
                                      (size_t)(parent->child_count + 1) * sizeof(XmlNode *));
    if (!nc) return;
    parent->children = nc;
    parent->children[parent->child_count++] = child;
}

static void node_append_text(XmlNode *n, const char *a, const char *b)
{
    char *decoded = decode_entities(a, b);
    size_t old, add;
    char *nt;
    if (!decoded) return;
    old = strlen(n->text);
    add = strlen(decoded);
    nt = (char *)realloc(n->text, old + add + 1);
    if (nt) {
        memcpy(nt + old, decoded, add + 1);
        n->text = nt;
    }
    free(decoded);
}

static XmlNode *parse_element(Parser *ps, XmlNode *parent);

static void skip_special(Parser *ps)
{
    if (starts(ps, "<!--")) {
        const char *q = strstr(ps->p + 4, "-->");
        ps->p = q ? q + 3 : ps->end;
    } else {
        const char *q = memchr(ps->p, '>', (size_t)(ps->end - ps->p));
        ps->p = q ? q + 1 : ps->end;
    }
}

static XmlNode *parse_element(Parser *ps, XmlNode *parent)
{
    const char *name_start;
    XmlNode *node;

    if (ps->p >= ps->end || *ps->p != '<') return NULL;
    ps->p++;
    name_start = ps->p;
    while (ps->p < ps->end && *ps->p != ' ' && *ps->p != '\t' && *ps->p != '\r' &&
           *ps->p != '\n' && *ps->p != '>' && *ps->p != '/') ps->p++;
    node = node_new(name_start, (size_t)(ps->p - name_start), parent);
    if (!node) return NULL;

    /* 属性 */
    for (;;) {
        const char *an, *av;
        char quote;
        XmlAttr *attr;
        skip_ws(ps);
        if (ps->p >= ps->end) break;
        if (*ps->p == '>' ) { ps->p++; break; }
        if (*ps->p == '/') {
            ps->p++;
            if (ps->p < ps->end && *ps->p == '>') ps->p++;
            return node; /* 自闭合 */
        }
        an = ps->p;
        while (ps->p < ps->end && *ps->p != '=' && *ps->p != ' ' && *ps->p != '>' &&
               *ps->p != '\t' && *ps->p != '\r' && *ps->p != '\n') ps->p++;
        attr = (XmlAttr *)calloc(1, sizeof(XmlAttr));
        if (!attr) break;
        attr->name = dup_range(an, ps->p);
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == '=') {
            ps->p++;
            skip_ws(ps);
            quote = (ps->p < ps->end && (*ps->p == '"' || *ps->p == '\'')) ? *ps->p++ : '"';
            av = ps->p;
            while (ps->p < ps->end && *ps->p != quote) ps->p++;
            attr->value = decode_entities(av, ps->p);
            if (ps->p < ps->end) ps->p++;
        } else {
            attr->value = xstrdup("");
        }
        attr->next = node->attrs;
        node->attrs = attr;
    }

    /* 内容 */
    for (;;) {
        const char *text_start;
        if (ps->p >= ps->end) break;
        if (*ps->p == '<') {
            if (starts(ps, "</")) {
                const char *q = memchr(ps->p, '>', (size_t)(ps->end - ps->p));
                ps->p = q ? q + 1 : ps->end;
                break;
            }
            if (starts(ps, "<!--") || starts(ps, "<?") || starts(ps, "<!")) {
                if (starts(ps, "<![CDATA[")) {
                    const char *q = strstr(ps->p + 9, "]]>");
                    const char *a = ps->p + 9;
                    const char *b = q ? q : ps->end;
                    char *raw = dup_range(a, b);
                    if (raw) {
                        size_t old = strlen(node->text), add = strlen(raw);
                        char *nt = (char *)realloc(node->text, old + add + 1);
                        if (nt) { memcpy(nt + old, raw, add + 1); node->text = nt; }
                        free(raw);
                    }
                    ps->p = q ? q + 3 : ps->end;
                    continue;
                }
                skip_special(ps);
                continue;
            }
            {
                XmlNode *child = parse_element(ps, node);
                if (child) node_add_child(node, child);
                else break;
            }
            continue;
        }
        text_start = ps->p;
        while (ps->p < ps->end && *ps->p != '<') ps->p++;
        node_append_text(node, text_start, ps->p);
    }
    return node;
}

XmlNode *xml_parse(const char *buf, size_t len)
{
    Parser ps;
    XmlNode *root = NULL;
    ps.p = buf;
    ps.end = buf + len;
    if (len >= 3 && (unsigned char)buf[0] == 0xEF &&
        (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) ps.p += 3;
    while (ps.p < ps.end) {
        skip_ws(&ps);
        if (ps.p >= ps.end) break;
        if (*ps.p != '<') { ps.p++; continue; }
        if (starts(&ps, "<?") || starts(&ps, "<!")) { skip_special(&ps); continue; }
        root = parse_element(&ps, NULL);
        break;
    }
    return root;
}

void xml_free(XmlNode *node)
{
    int i;
    XmlAttr *a, *an;
    if (!node) return;
    for (i = 0; i < node->child_count; i++) xml_free(node->children[i]);
    free(node->children);
    for (a = node->attrs; a; a = an) {
        an = a->next;
        free(a->name);
        free(a->value);
        free(a);
    }
    free(node->name);
    free(node->text);
    free(node);
}

const char *xml_local(const char *name)
{
    const char *c = strrchr(name, ':');
    return c ? c + 1 : name;
}

XmlNode *xml_child(XmlNode *node, const char *local_name)
{
    int i;
    if (!node) return NULL;
    for (i = 0; i < node->child_count; i++)
        if (!strcmp(xml_local(node->children[i]->name), local_name)) return node->children[i];
    return NULL;
}

const char *xml_attr(XmlNode *node, const char *attr_name)
{
    XmlAttr *a;
    if (!node) return NULL;
    for (a = node->attrs; a; a = a->next) {
        if (!strcmp(a->name, attr_name) || !strcmp(xml_local(a->name), attr_name)) return a->value;
    }
    return NULL;
}

const char *xml_text(XmlNode *node)
{
    return node && node->text ? node->text : "";
}

int xml_find_all(XmlNode *root, const char *local_name, XmlNode **out, int cap)
{
    int n = 0, i;
    if (!root) return 0;
    if (!strcmp(xml_local(root->name), local_name) && n < cap) out[n++] = root;
    for (i = 0; i < root->child_count && n < cap; i++) {
        int got = xml_find_all(root->children[i], local_name, out ? out + n : NULL, cap - n);
        n += got;
    }
    return n;
}
