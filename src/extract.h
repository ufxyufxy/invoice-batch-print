/* 发票字段提取（PDF 文本层 / OFD 结构化 XML），纯 C、无第三方依赖。 */
#ifndef INVOICE_EXTRACT_H
#define INVOICE_EXTRACT_H

#include "app.h"

typedef struct {
    char invoice_code[64];   /* 发票代码 */
    char invoice_no[64];     /* 发票号码 */
    char date[32];           /* 开票日期 */
    char amount[64];         /* 价税合计（小写） */
    char net_amount[64];     /* 不含税金额 */
    char tax_amount[64];     /* 税额 */
    char buyer[256];         /* 购买方名称 */
    char seller[256];        /* 销售方名称 */
    int has_amount;          /* 是否成功提取到金额 */
    int kind;                /* 票种 INV_* */
    int check_ok;            /* 金额校验：0=未校验 1=通过 -1=失败 */
    int extracted;           /* 缓存标记 */
} InvoiceFields;

int extract_fields(fz_context *ctx, Source *src, int page, InvoiceFields *out);
/* 带缓存：同一 Source 的同一页只提取一次 */
InvoiceFields *extract_fields_cached(fz_context *ctx, Source *src, int page);
double amount_to_double(const char *amount);
double invoice_gross_amount(const InvoiceFields *f);
int classify_text(const char *text);
const char *kind_name(int kind);
int invoice_check_amounts(const InvoiceFields *f);

/* xml_invoice.c */
int xml_invoice_parse(const wchar_t *wpath, InvoiceFields *out);

#endif
