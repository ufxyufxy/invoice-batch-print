/* Windows 系统字体回退：给裁剪版 MuPDF 提供中文/CJK 字体 */
#ifndef SYSFONT_H
#define SYSFONT_H

#include "mupdf/fitz.h"

void sysfont_install(fz_context *ctx);

#endif
