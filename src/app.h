/*
 * 电子发票批量排版打印 - 公共数据结构
 * 纯 C11 + Win32 + MuPDF(静态链接)，最终生成单文件 exe。
 *
 * 核心原则：发票内容严格保持原始格式。
 *   - PDF 来源：导出时按页面对象(Form XObject)原样移植，矢量、字体、二维码不重新排版；
 *   - 图片来源：原始字节直接嵌入，不重采样、不改色彩；
 *   - OFD 来源：按 OFD 原始对象(文字/路径/图像)高分辨率渲染，不改版式；
 *   - 排版只做等比缩放、旋转、平移，绝不拉伸变形、不重排发票内部元素。
 */
#ifndef INVOICE_APP_H
#define INVOICE_APP_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#define MM2PT(mm) ((float)(mm) * 72.0f / 25.4f)
#define PT2MM(pt) ((float)(pt) * 25.4f / 72.0f)

/*
 * 输出分辨率（DPI）：打印光栅化、OFD 页渲染、PDF 导出装饰层共用。
 * 默认 600 DPI（打印清晰且内存可控）；可在界面"输出精度"下拉框、
 * 命令行 /dpi:600 或 invoice-xp.ini 的 [ui] dpi= 中调整。
 * 打印采用分带渲染，1200 DPI 也不会占用整页大位图内存。
 */
#define OUTPUT_DPI_DEFAULT 600
#define OUTPUT_DPI_MIN 150
#define OUTPUT_DPI_MAX 1200
extern int g_output_dpi;

typedef enum { SRC_PDF = 0, SRC_IMAGE = 1, SRC_OFD = 2, SRC_XML = 3 } SrcType;

/* 票种 */
enum { INV_OTHER = 0, INV_SPECIAL, INV_NORMAL, INV_TRAIN, INV_TOLL, INV_MEDICAL, INV_NONTAX };

/* 栅格类来源(图片 / OFD 页)的一页：保留原始字节 */
typedef struct {
    unsigned char *data;    /* PNG / JPEG 原始字节 */
    size_t size;
    float width_pt;         /* 页面原始尺寸(点) */
    float height_pt;
} RasterPage;

typedef struct {
    SrcType type;
    wchar_t *wpath;         /* 完整路径，用于显示 */
    char *name;             /* UTF-8 文件名 */
    fz_document *doc;       /* SRC_PDF 有效 */
    unsigned char *bytes;   /* PDF 文件原始字节，doc 生命周期内必须保留 */
    size_t size;
    RasterPage *pages;      /* SRC_IMAGE / SRC_OFD 有效 */
    int page_count;
    int refcount;
    void *field_cache;      /* extract.c 管理的 InvoiceFields 数组(按页) */
    int field_cache_count;
} Source;

typedef struct {
    Source *src;
    int page;               /* 来源内的页码，从 0 开始 */
    int rotate;             /* 0 / 90 / 180 / 270，仅影响摆放 */
    float scale;            /* 用户附加缩放，1.0 为原始 */
    float dx_mm, dy_mm;     /* 单元格内手动微调 */
    int printed;            /* 打印状态标记 */
    int no_layout;          /* 1=纯数据(XML 数电票)，不参与排版/导出/打印 */
    int duplicate;          /* 1=发票号与其他项重复（当前列表内） */
    int history_dup;        /* 1=发票号在历史记录中出现过（跨会话重复） */
} PageItem;

enum { PAPER_A4 = 0, PAPER_A5 = 1, PAPER_A3 = 2, PAPER_B5 = 3, PAPER_LETTER = 4, PAPER_LEGAL = 5 };
enum { SCALE_FIT = 0, SCALE_ORIGINAL = 1 };
enum { ALIGN_CENTER = 0, ALIGN_TOPLEFT = 1 };

typedef struct {
    int paper;
    int landscape;
    int cols, rows;         /* 每张纸 列 x 行 */
    float margin_mm;        /* 页边距 */
    float gap_x_mm, gap_y_mm;
    int scale_mode;
    int align;
    int draw_frame;         /* 是否画单元格裁切参考线 */
    int draw_number;        /* 单元格编号标记 */
    int watermark_on;       /* 水印开关 */
    char watermark[64];     /* 水印文字(UTF-8) */
    int footer_page;        /* 页脚：页码 */
    int footer_date;        /* 页脚：打印日期 */
    char footer_text[128];  /* 页脚：自定义文本(UTF-8) */
} Layout;

typedef struct {
    Source **sources;
    int source_count, source_cap;
    PageItem *items;
    int item_count, item_cap;
    Layout layout;
} App;

/* 一页纸上的摆放结果 */
typedef struct {
    const PageItem *item;
    fz_rect rect;           /* 在纸张上的位置，单位:点 */
} Placement;

/* util.c */
wchar_t *utf8_to_wide(const char *s);
char *wide_to_utf8(const wchar_t *ws);
unsigned char *read_file_bytes(const wchar_t *wpath, size_t *size_out);
char *xstrdup(const char *s);
void app_log_error(const char *msg);

/* document.c */
void app_init(App *app);
void app_free(App *app, fz_context *ctx);
int  app_add_file(App *app, fz_context *ctx, const wchar_t *wpath, char *err, size_t errcap);
void app_remove_item(App *app, int index);
void app_move_item(App *app, int index, int delta);
fz_rect app_page_bounds(fz_context *ctx, const PageItem *it);

/* ofd.c */
int ofd_load(fz_context *ctx, const wchar_t *wpath, Source *out, char *err, size_t errcap);

/* layout.c */
void layout_paper_size(const Layout *lo, float *w_pt, float *h_pt);
int  layout_sheet_count(const App *app);
int  layout_sheet(const App *app, int sheet, Placement *out, int cap);
int  layout_logical_index(const App *app, int item_index);
fz_rect layout_cell_rect(const Layout *lo, float paper_w, float paper_h, int slot);
void layout_place_in_cell(const Layout *lo, fz_rect cell, float src_w, float src_h,
                          int rotate, float user_scale, float dx_mm, float dy_mm,
                          fz_rect *out);
fz_matrix placement_matrix(fz_rect src_bounds, fz_rect dst, int rotate, int unit_square);

/* render.c
 * render_sheet_band 只渲染 [y0,y1) 这段像素带，返回的 pixmap 原点 y=y0，
 * 用于高 DPI 分带打印，避免一次性分配整页大位图。 */
fz_pixmap *render_sheet(App *app, fz_context *ctx, int sheet, float dpi);
fz_pixmap *render_sheet_band(App *app, fz_context *ctx, int sheet, float dpi,
                             int y0, int y1);

/* export_pdf.c */
int export_pdf(App *app, fz_context *ctx, const wchar_t *wpath, char *err, size_t errcap);

/* print_win.c */
int print_sheets(App *app, fz_context *ctx, void *hwnd, char *err, size_t errcap);

#endif
