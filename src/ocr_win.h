#ifndef INVOICE_OCR_WIN_H
#define INVOICE_OCR_WIN_H
#include "app.h"

int ocr_win_supported(void);
char *ocr_win_extract_text(fz_context *ctx, Source *src, int page);

#endif
