#ifndef INVOICE_RENAME_H
#define INVOICE_RENAME_H
#include "app.h"
#include "extract.h"

/* 按模板批量重命名磁盘文件。tpl_id 对应预设模板下标。
 * 成功/跳过数量通过 done/skipped 返回（可为 NULL）。 */
int rename_sources(App *app, fz_context *ctx, int tpl_id, int *done, int *skipped);
int rename_template_count(void);
const char *rename_template_name(int i);   /* UTF-8 显示名 */

/* 把发票字段按模板下标展开为 UTF-8 文本（与重命名共用同一套模板）。
 * tpl_id 越界时返回空串，便于文件列表回退到文件名显示。 */
void rename_expand_fields(const InvoiceFields *f, int tpl_id, char *out, size_t cap);

/* 文件列表专用显示模板 */
int  list_template_count(void);
const char *list_template_name(int i);
void list_expand_fields(const InvoiceFields *f, int idx, char *out, size_t cap);

#endif
