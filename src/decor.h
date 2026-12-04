#ifndef INVOICE_DECOR_H
#define INVOICE_DECOR_H
#include "app.h"

/* 在一页上绘制装饰：单元格编号、页脚（页码/日期/自定义文本）、水印。
 * 预览/打印直接画到 draw device；坐标单位：点。 */
void decor_draw_sheet(fz_context *ctx, fz_device *dev, App *app, int sheet, float pw, float ph);

/*
 * 导出 PDF 专用：装饰以矢量文字写入 PDF 页面坐标（y 向上）。
 * 预览/打印的 decor_draw_sheet 用屏幕坐标（y 向下），两者位置镜像对应，
 * 但不能在内容流里叠加 y 翻转矩阵，否则字形会上下镜像。 */
void decor_draw_sheet_pdf(fz_context *ctx, fz_device *dev, App *app,
                          int sheet, float pw, float ph);

#endif
