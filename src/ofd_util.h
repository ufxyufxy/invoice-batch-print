/* OFD 读取用的轻量 ZIP / XML 工具（不依赖第三方库，仅用 MuPDF 自带 zlib） */
#ifndef OFD_UTIL_H
#define OFD_UTIL_H

#include <stddef.h>

typedef struct {
    char *name;
    unsigned short method;
    unsigned long comp_size;
    unsigned long raw_size;
    unsigned long local_offset;
} ZipEntry;

typedef struct {
    unsigned char *data;
    size_t size;
    ZipEntry *entries;
    int count;
} OfdZip;

int zip_open(OfdZip *z, const wchar_t *wpath);
int zip_open_memory(OfdZip *z, unsigned char *data, size_t size); /* 接管 data 所有权 */
void zip_close(OfdZip *z);
const ZipEntry *zip_find(const OfdZip *z, const char *name);      /* 忽略大小写，全路径或后缀匹配 */
unsigned char *zip_read(const OfdZip *z, const ZipEntry *e, size_t *out_size);
unsigned char *zip_read_name(const OfdZip *z, const char *name, size_t *out_size);

/* ---- 迷你 XML DOM ---- */
typedef struct XmlAttr {
    char *name;
    char *value;
    struct XmlAttr *next;
} XmlAttr;

typedef struct XmlNode {
    char *name;                 /* 含命名空间前缀的原始名 */
    char *text;                 /* 合并后的文本内容 */
    XmlAttr *attrs;
    struct XmlNode **children;
    int child_count;
    struct XmlNode *parent;
} XmlNode;

XmlNode *xml_parse(const char *buf, size_t len);
void xml_free(XmlNode *node);
const char *xml_local(const char *name);
XmlNode *xml_child(XmlNode *node, const char *local_name);
const char *xml_attr(XmlNode *node, const char *attr_name);
const char *xml_text(XmlNode *node);
/* 深度优先收集所有指定本地名的节点，返回个数 */
int xml_find_all(XmlNode *root, const char *local_name, XmlNode **out, int cap);

#endif
