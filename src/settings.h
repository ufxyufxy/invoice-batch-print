/* 配置持久化：ini 文件存 exe 同目录，仅用 XP 已有的 Profile API。 */
#ifndef INVOICE_SETTINGS_H
#define INVOICE_SETTINGS_H

#include "app.h"

/* 布局参数 */
void settings_load_layout(Layout *lo);
void settings_save_layout(const Layout *lo);

/* 文件列表记忆：加载返回路径数组(调用方 free 每个元素及数组)，保存当前 sources */
int  settings_load_files(wchar_t ***out_paths);
void settings_save_files(App *app);

/* 打印状态：按 路径#页码 记录 */
int  settings_get_printed(const wchar_t *wpath, int page);
void settings_set_printed(const wchar_t *wpath, int page, int printed);

/* 是否记忆文件列表（默认 1） */
int  settings_get_remember(void);
void settings_set_remember(int on);

/* 输出分辨率 DPI（打印 / OFD 渲染 / 导出装饰层）；缺省 OUTPUT_DPI_DEFAULT */
int  settings_get_dpi(void);
void settings_set_dpi(int dpi);

/* 文件列表显示格式：-1=文件名（默认），>=0 对应重命名模板下标 */
int  settings_get_listfmt(void);
void settings_set_listfmt(int fmt);

/* 发票历史：按发票号码记录。返回 1 表示已在历史中；add 记录号码+文件名+日期 */
int  settings_history_has(const char *invoice_no);
void settings_history_add(const char *invoice_no, const char *date, const char *name);
int  settings_history_count(void);
void settings_history_clear(void);

#endif
