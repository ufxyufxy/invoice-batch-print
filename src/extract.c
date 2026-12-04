/* 发票字段提取：PDF 走 MuPDF 文本层，OFD 走结构化 XML。 */
#include "app.h"
#include "extract.h"
#include "ocr_win.h"
#include "ofd_util.h"
#include <windows.h>
#include <ctype.h>

static void field_clear(InvoiceFields *f)
{
    memset(f, 0, sizeof(*f));
}

static void strip_spaces(char *s)
{
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    p = s + strlen(s);
    while (p > s && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\r' || p[-1] == '\n')) { p[-1] = 0; p--; }
}

/* 生成去掉空白的副本，便于中文标签模糊匹配；keep_nl=1 保留换行 */
static char *compact_text(const char *text, int keep_nl)
{
    size_t n = strlen(text), i, k = 0;
    char *d = (char *)malloc(n + 1);
    if (!d) return NULL;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') continue;
        if (c == '\n') { if (keep_nl) d[k++] = '\n'; continue; }
        if (c == 0xE3 && i + 2 < n && (unsigned char)text[i + 1] == 0x80 &&
            (unsigned char)text[i + 2] == 0x80) { i += 2; continue; } /* 全角空格 */
        d[k++] = text[i];
    }
    d[k] = 0;
    return d;
}

/* 解析不定长十进制整数 */
static int parse_uint(const char **pp, const char *end, int maxlen)
{
    int v = 0, n = 0;
    while (*pp < end && **pp >= '0' && **pp <= '9' && n < maxlen) {
        v = v * 10 + (**pp - '0'); (*pp)++; n++;
    }
    return n ? v : -1;
}

static int copy_number(const char *p, char *out, size_t cap)
{
    size_t n = 0;
    while (*p && n + 1 < cap) {
        char c = *p;
        if ((c >= '0' && c <= '9') || c == '.' || c == ',' || c == '-') {
            out[n++] = (c == ',') ? ' ' : c;
        } else if (c == ' ' || c == '\t') {
            /* OCR 常在数字间插空格，跳过 */
        } else if (n > 0) {
            break;
        }
        p++;
    }
    out[n] = 0;
    return n > 0;
}

static int is_fullwidth_colon(const char *p)
{
    return !strncmp(p, "：", 3);
}

static int copy_label_value(const char *p, char *out, size_t cap)
{
    size_t n = 0;
    while (*p) {
        if (is_fullwidth_colon(p)) { p += 3; continue; }
        if (*p == ':' || *p == ' ' || *p == '\t') { p++; continue; }
        break;
    }
    while (*p && n + 1 < cap) {
        unsigned char c = (unsigned char)*p;
        if (*p == '\n' || *p == '\r') break;
        if (c >= 0x80) {
            if (!strncmp(p, "纳税人", 9) || !strncmp(p, "地址", 6) ||
                !strncmp(p, "开户行", 9) || !strncmp(p, "电话", 6) ||
                !strncmp(p, "销售方", 9) || !strncmp(p, "购买方", 9) ||
                !strncmp(p, "密码区", 9) || !strncmp(p, "密码", 6) ||
                !strncmp(p, "密", 3) ||
                !strncmp(p, "校验", 6) || !strncmp(p, "计费", 6) ||
                !strncmp(p, "票据", 6) || !strncmp(p, "机器编号", 12) ||
                !strncmp(p, "备注", 6) || !strncmp(p, "收款人", 9) ||
                !strncmp(p, "复核", 6) || !strncmp(p, "开票人", 9) ||
                !strncmp(p, "项目名称", 12) || !strncmp(p, "价税合计", 12) ||
                !strncmp(p, "发票代码", 12) || !strncmp(p, "发票号码", 12) ||
                !strncmp(p, "合计", 6)) break;
        }
        out[n++] = *p++;
    }
    out[n] = 0;
    strip_spaces(out);
    return n > 0;
}

static int match_date(const char *text, char *out, size_t cap)
{
    char *c = compact_text(text, 0);   /* 去掉所有空白，含换行 */
    const char *anchor, *p, *lim, *end;
    if (!c) { out[0] = 0; return 0; }
    end = c + strlen(c);
    anchor = strstr(c, "开票日期");
    if (!anchor) anchor = strstr(c, "开票时间");
    lim = anchor ? anchor + 64 : end;
    if (lim > end) lim = end;
    for (p = anchor ? anchor : c; p + 8 <= lim; p++) {
        int y, m, d;
        const char *q;
        if (!(p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9' &&
              p[2] >= '0' && p[2] <= '9' && p[3] >= '0' && p[3] <= '9')) continue;
        y = (p[0]-'0')*1000 + (p[1]-'0')*100 + (p[2]-'0')*10 + (p[3]-'0');
        if (y < 1990 || y > 2100) continue;
        q = p + 4;
        /* 模式 A: 2024年1月15日 */
        if (q + 2 < end && !strncmp(q, "\xe5\xb9\xb4", 3)) {
            const char *r = q + 3;
            m = parse_uint(&r, end, 2);
            if (m >= 1 && m <= 12 && r + 2 < end && !strncmp(r, "\xe6\x9c\x88", 3)) {
                r += 3;
                d = parse_uint(&r, end, 2);
                if (d >= 1 && d <= 31) {
                    snprintf(out, cap, "%04d-%02d-%02d", y, m, d);
                    free(c); return 1;
                }
            }
        }
        /* 模式 B: 2024-01-15 / 2024/01/15 / 2024.01.15 */
        if (*q == '-' || *q == '/' || *q == '.') {
            char sep = *q;
            const char *r = q + 1;
            m = parse_uint(&r, end, 2);
            if (m >= 1 && m <= 12 && r < end && *r == sep) {
                r++;
                d = parse_uint(&r, end, 2);
                if (d >= 1 && d <= 31) {
                    snprintf(out, cap, "%04d-%02d-%02d", y, m, d);
                    free(c); return 1;
                }
            }
        }
        /* 模式 C: 20240115（仅当紧跟"开票日期"标签，避免误抓发票号码） */
        if (anchor && p - anchor < 20 &&
            p[4] >= '0' && p[4] <= '9' && p[5] >= '0' && p[5] <= '9' &&
            p[6] >= '0' && p[6] <= '9' && p[7] >= '0' && p[7] <= '9') {
            m = (p[4]-'0')*10 + (p[5]-'0');
            d = (p[6]-'0')*10 + (p[7]-'0');
            if (m >= 1 && m <= 12 && d >= 1 && d <= 31) {
                snprintf(out, cap, "%04d-%02d-%02d", y, m, d);
                free(c); return 1;
            }
        }
    }
    free(c);
    out[0] = 0;
    return 0;
}

/* 开票日期不在标签附近时的兜底：全文找第一个合法日期 */
static int match_date_any(const char *text, char *out, size_t cap)
{
    char *c = compact_text(text, 0);
    const char *p, *end;
    if (!c) { out[0] = 0; return 0; }
    end = c + strlen(c);
    for (p = c; p + 8 <= end; p++) {
        int y, m, d;
        const char *q;
        if (!(p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9' &&
              p[2] >= '0' && p[2] <= '9' && p[3] >= '0' && p[3] <= '9')) continue;
        y = (p[0]-'0')*1000 + (p[1]-'0')*100 + (p[2]-'0')*10 + (p[3]-'0');
        if (y < 1990 || y > 2100) continue;
        q = p + 4;
        if (q + 2 < end && !strncmp(q, "\xe5\xb9\xb4", 3)) {   /* 年 */
            const char *r = q + 3;
            m = parse_uint(&r, end, 2);
            if (m >= 1 && m <= 12 && r + 2 < end && !strncmp(r, "\xe6\x9c\x88", 3)) {
                r += 3;
                d = parse_uint(&r, end, 2);
                if (d >= 1 && d <= 31) {
                    snprintf(out, cap, "%04d-%02d-%02d", y, m, d);
                    free(c); return 1;
                }
            }
        }
        if (*q == '-' || *q == '/' || *q == '.') {
            char sep = *q;
            const char *r = q + 1;
            m = parse_uint(&r, end, 2);
            if (m >= 1 && m <= 12 && r < end && *r == sep) {
                r++;
                d = parse_uint(&r, end, 2);
                if (d >= 1 && d <= 31) {
                    snprintf(out, cap, "%04d-%02d-%02d", y, m, d);
                    free(c); return 1;
                }
            }
        }
        if (q[0] >= '0' && q[0] <= '9' && q[1] >= '0' && q[1] <= '9' &&
            q[2] >= '0' && q[2] <= '9' && q[3] >= '0' && q[3] <= '9') {
            m = (q[0]-'0')*10 + (q[1]-'0');
            d = (q[2]-'0')*10 + (q[3]-'0');
            if (m >= 1 && m <= 12 && d >= 1 && d <= 31) {
                snprintf(out, cap, "%04d-%02d-%02d", y, m, d);
                free(c); return 1;
            }
        }
    }
    free(c);
    out[0] = 0;
    return 0;
}

static int match_amount(const char *text, char *out, size_t cap, int *has)
{
    const char *anchor = strstr(text, "¥");
    if (!anchor) anchor = strstr(text, "￥");
    if (!anchor) {
        const char *lw = strstr(text, "小写");
        if (lw) anchor = lw;
    }
    if (anchor) {
        const char *p = anchor;
        if (!strchr("¥￥", *p)) {
            while (*p && !((*p >= '0' && *p <= '9') || *p == '.')) p++;
        }
        if (copy_number(p, out, cap)) { *has = 1; return 1; }
    }
    {
        const char *p = text;
        while (*p) {
            if ((*p >= '0' && *p <= '9') || *p == '.') {
                const char *dot = strchr(p, '.');
                if (dot && dot - p < 12) {
                    const char *tail = dot + 1;
                    int dc = 0;
                    while (tail[dc] >= '0' && tail[dc] <= '9') dc++;
                    if (dc >= 2) {
                        size_t n = 0;
                        const char *q = p;
                        while (q < tail + dc && n + 1 < cap) {
                            char c = *q;
                            if ((c >= '0' && c <= '9') || c == '.') out[n++] = c;
                            q++;
                        }
                        out[n] = 0;
                        *has = 1;
                        return 1;
                    }
                }
            }
            p++;
        }
    }
    out[0] = 0;
    return 0;
}

/* 名称候选：去掉同行后面的杂串；纯数字/证件号不是名称 */
static int clean_name(const char *src, char *out, size_t cap)
{
    size_t n = 0;
    int digit = 1;
    static const char *suffixes[] = {
        "公司", "集团", "厂", "店", "中心", "合作社", "事务所", "学校",
        "医院", "银行", "酒店", "宾馆", "商行", "门市部", "经营部",
        "服务部", "工作室", "研究院", "协会", "学会", "委员会",
        "管理局", "税务局", "政府", "超市", "商场", "药房"
    };
    if (!src) return 0;
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n' ||
           *src == '.' || *src == '-' || *src == '_') src++;
    while (!strncmp(src, "．", 3) || !strncmp(src, "·", 2)) src += 3;
    while (*src && n + 1 < cap) {
        if (*src == ' ' || *src == '\t' || *src == '\n' || *src == '\r') {
            const char *nxt = src;
            size_t si;
            int join = 0;
            while (*nxt == ' ' || *nxt == '\t' || *nxt == '\n' || *nxt == '\r') nxt++;
            if (!*nxt) break;
            for (si = 0; si < sizeof(suffixes) / sizeof(suffixes[0]); si++) {
                size_t sl = strlen(suffixes[si]);
                if (!strncmp(nxt, suffixes[si], sl)) { join = 1; break; }
            }
            if (!strncmp(nxt, "支公司", 9) || !strncmp(nxt, "分公司", 9)) join = 1;
            if (!join) break;
            src = nxt;
            continue;
        }
        {
            unsigned char c = (unsigned char)*src;
            out[n++] = *src++;
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') || c == '-' || c == 'X')) digit = 0;
        }
    }
    out[n] = 0;
    if (n < 4 || digit) { out[0] = 0; return 0; }
    /* 名称后面常粘着“转账”、密码区等杂串，按常见企业后缀截断 */
    {
        size_t i, best = 0;
        for (i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
            const char *p = out;
            while ((p = strstr(p, suffixes[i])) != NULL) {
                size_t end = (size_t)(p - out) + strlen(suffixes[i]);
                if (end >= 6 && end > best) best = end;   /* 取最后一次出现，保留完整公司名 */
                p++;
            }
        }
        if (best > 0) out[best] = 0;
    }
    return 1;
}

static int try_name_line(const char *start, char *out, size_t cap)
{
    char tmp[256];
    if (!start) return 0;
    if (!copy_label_value(start, tmp, sizeof(tmp))) return 0;
    return clean_name(tmp, out, cap);
}

/* 在“购买方 / 销售方”段内找名称，避免把“项目名称”当成销售方。 */
static int name_in_section(const char *text, const char *section,
                           char *out, size_t cap, int flatten)
{
    char *c = compact_text(text, flatten ? 0 : 1);
    const char *p, *end;
    out[0] = 0;
    if (!c) return 0;
    end = c + strlen(c);
    p = c;
    while ((p = strstr(p, section)) != NULL) {
        const char *lim = p + 300;
        const char *q = p + strlen(section);
        if (lim > end) lim = end;
        while (q < lim) {
            const char *h = strstr(q, "名称");
            const char *v;
            if (!h || h >= lim) break;
            /* 跳过明细表的“项目名称 / 货物名称 / 服务名称” */
            if (h > c) {
                if (!strncmp(h - 6, "项目", 6) || !strncmp(h - 6, "货物", 6) ||
                    !strncmp(h - 6, "服务", 6) || !strncmp(h - 6, "劳务", 6)) {
                    q = h + 6;
                    continue;
                }
            }
            v = h + 6;
            while (*v == '\n' || *v == '\r') v++;
            if (try_name_line(v, out, cap)) { free(c); return 1; }
            /* 模板标签与动态值分行时，试下一行、再试上一行 */
            {
                const char *nl = strchr(h, '\n');
                if (nl) {
                    const char *v2 = nl + 1;
                    while (*v2 == ' ' || *v2 == '\t' || *v2 == '\r' || *v2 == '\n') v2++;
                    if (try_name_line(v2, out, cap)) { free(c); return 1; }
                }
                if (h > c) {
                    const char *ls = h;
                    while (ls > c && ls[-1] != '\n') ls--;
                    if (ls > c) {
                        const char *prev = ls - 1;
                        while (prev > c && prev[-1] != '\n') prev--;
                        if (try_name_line(prev, out, cap)) { free(c); return 1; }
                    }
                }
            }
            q = h + 6;
        }
        p += strlen(section);
    }
    free(c);
    out[0] = 0;
    return 0;
}

/* 票面没有“购买方/销售方”段标签时的兜底：按“名称”出现顺序取，跳过明细表列名 */
static void fallback_names(const char *text, char *buyer, size_t bcap, char *seller, size_t scap)
{
    char *c = compact_text(text, 1);
    const char *p;
    int idx = 0;
    if (!c) return;
    p = c;
    while (*p) {
        const char *h = strstr(p, "名称");
        const char *v;
        if (!h) break;
        if (h > c && (!strncmp(h - 6, "项目", 6) || !strncmp(h - 6, "货物", 6) ||
                      !strncmp(h - 6, "服务", 6) || !strncmp(h - 6, "劳务", 6))) {
            p = h + 6;
            continue;
        }
        v = h + 6;
        while (*v == '\n' || *v == '\r') v++;
        if (idx == 0) { if (!try_name_line(v, buyer, bcap)) copy_label_value(v, buyer, bcap); }
        else { if (!try_name_line(v, seller, scap)) copy_label_value(v, seller, scap); break; }
        idx++;
        p = v;
    }
    free(c);
}

static void match_names(const char *text, char *buyer, size_t bcap, char *seller, size_t scap, int flatten)
{
    buyer[0] = seller[0] = 0;
    if (!text) return;
    if (!name_in_section(text, "购买方", buyer, bcap, flatten) &&
        !name_in_section(text, "购方", buyer, bcap, flatten))
        name_in_section(text, "买方", buyer, bcap, flatten);
    if (!name_in_section(text, "销售方", seller, scap, flatten) &&
        !name_in_section(text, "销方", seller, scap, flatten))
        name_in_section(text, "卖方", seller, scap, flatten);
    if (!buyer[0] || !seller[0]) fallback_names(text, buyer, bcap, seller, scap);
}

static void match_line_number(const char *text, const char *kw, char *out, size_t cap)
{
    char *c = compact_text(text, 1);   /* 去掉字间空格，保留换行 */
    const char *h;
    out[0] = 0;
    if (!c) return;
    h = strstr(c, kw);
    if (h) {
        const char *p = h + strlen(kw);
        int found = 0;
        while (*p && *p != '\n' && *p != '\r' && !((*p >= '0' && *p <= '9'))) p++;
        if (*p >= '0' && *p <= '9') found = 1;
        if (!found) {
            while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') p++;
            while (*p && *p != '\n' && *p != '\r' && !((*p >= '0' && *p <= '9'))) p++;
            if (*p >= '0' && *p <= '9') found = 1;
        }
        if (found && copy_number(p, out, cap)) { free(c); return; }
        out[0] = 0;
    }
    free(c);
}

/* 兜底：标准电子发票的代码=12位、号码=8位（标签在模板页时按数字长度识别） */
static void fallback_digit_fields(const char *text, InvoiceFields *f)
{
    const char *p = text;
    while (*p) {
        int nd = 0;
        while (p[nd] >= '0' && p[nd] <= '9') nd++;
        if (nd == 20 && !f->invoice_no[0]) {
            memcpy(f->invoice_no, p, 20); f->invoice_no[20] = 0;
        } else if (nd == 12 && !f->invoice_code[0]) {
            memcpy(f->invoice_code, p, 12); f->invoice_code[12] = 0;
        } else if (nd == 8 && !f->invoice_no[0]) {
            memcpy(f->invoice_no, p, 8); f->invoice_no[8] = 0;
        }
        p += nd ? nd : 1;
    }
}

/* 从 p 起解析一个金额：可带 ￥/¥ 前缀、千分位逗号，必须含 2 位小数 */
static int parse_money_at(const char *p, const char *end, double *out, const char **next)
{
    const char *q = p;
    char buf[64];
    size_t k = 0;
    int digits = 0, dec = 0, dot = 0;
    if (q + 2 < end && (unsigned char)q[0] == 0xEF &&
        (unsigned char)q[1] == 0xBF && (unsigned char)q[2] == 0xA5) q += 3;      /* ￥ */
    else if (q + 1 < end && (unsigned char)q[0] == 0xC2 &&
             (unsigned char)q[1] == 0xA5) q += 2;                                 /* ¥ */
    if (q >= end || !(*q >= '0' && *q <= '9')) return 0;
    while (q < end && k + 1 < sizeof(buf)) {
        char c = *q;
        if (c >= '0' && c <= '9') {
            buf[k++] = c;
            if (dot) dec++; else digits++;
            q++;
        } else if (c == ',') {
            q++;                       /* 千分位 */
        } else if (c == '.' && !dot) {
            buf[k++] = '.'; dot = 1; q++;
        } else break;
    }
    if (!dot || dec != 2 || digits < 1) return 0;
    if (digits > 9) return 0;            /* 整数位超过 9 位，视为文本片段粘连，丢弃 */
    /* 后面紧跟 .数字 说明是 2024.01.15 这类日期，排除 */
    if (q < end && *q == '.' && q + 1 < end && q[1] >= '0' && q[1] <= '9') return 0;
    buf[k] = 0;
    if (out) *out = atof(buf);
    if (next) *next = q;
    return 1;
}

static int collect_money(const char *s, const char *e, double *vals, int cap)
{
    int n = 0;
    const char *p = s;
    while (p < e && n < cap) {
        double v; const char *nx;
        if (p > s && p[-1] >= '0' && p[-1] <= '9') { p++; continue; }
        if (parse_money_at(p, e, &v, &nx)) {
            if (nx > p) vals[n++] = v;
            p = nx;
        } else p++;
    }
    return n;
}

/* 判断 [s,e) 内是否含关键字（不跨行） */
static int range_has(const char *s, const char *e, const char *kw)
{
    size_t kl = strlen(kw);
    const char *p = s;
    while (p + kl <= e) {
        if (!memcmp(p, kw, kl)) return 1;
        p++;
    }
    return 0;
}

/* 一次性提取 价税合计 / 不含税金额 / 税额，并做交叉校验与推导 */
/* 中文大写金额：贰佰肆拾陆圆肆角叁分 -> 246.43（OCR 数字误识别时作为权威值） */
static int parse_cn_amount(const char *p, double *out)
{
    double total = 0.0, section = 0.0;
    int number = 0, seen = 0;
    while (*p) {
        int v = -1, unit = 0;
        if (!strncmp(p, "零", 3)) { number = 0; p += 3; continue; }
        if (!strncmp(p, "壹", 3)) v = 1;
        else if (!strncmp(p, "贰", 3) || !strncmp(p, "貳", 3)) v = 2;
        else if (!strncmp(p, "叁", 3) || !strncmp(p, "參", 3)) v = 3;
        else if (!strncmp(p, "肆", 3)) v = 4;
        else if (!strncmp(p, "伍", 3)) v = 5;
        else if (!strncmp(p, "陆", 3) || !strncmp(p, "陸", 3)) v = 6;
        else if (!strncmp(p, "柒", 3)) v = 7;
        else if (!strncmp(p, "捌", 3)) v = 8;
        else if (!strncmp(p, "玖", 3)) v = 9;
        if (v >= 0) { number = v; seen = 1; p += 3; continue; }
        if (!strncmp(p, "拾", 3)) unit = 10;
        else if (!strncmp(p, "佰", 3)) unit = 100;
        else if (!strncmp(p, "仟", 3)) unit = 1000;
        if (unit) {
            if (!number) number = 1;
            section += number * unit;
            number = 0;
            seen = 1;
            p += 3;
            continue;
        }
        if (!strncmp(p, "万", 3)) {
            section = (section + number) * 10000.0;
            total += section;
            section = 0; number = 0;
            seen = 1;
            p += 3;
            continue;
        }
        if (!strncmp(p, "亿", 3)) {
            total = (total + section + number) * 100000000.0;
            section = 0; number = 0;
            seen = 1;
            p += 3;
            continue;
        }
        if (!strncmp(p, "圆", 3) || !strncmp(p, "元", 3)) {
            total += section + number;
            section = 0; number = 0;
            p += 3;
            continue;
        }
        if (!strncmp(p, "角", 3)) { total += number * 0.1; number = 0; p += 3; continue; }
        if (!strncmp(p, "分", 3)) { total += number * 0.01; number = 0; break; }
        p++;
    }
    if (seen && total > 0.0 && total < 1000000000.0) {
        *out = total;
        return 1;
    }
    return 0;
}

static void match_amounts(const char *text, InvoiceFields *f)
{
    char *c = compact_text(text, 1);      /* 去空格，保留换行 */
    double total = 0, net = 0, tax = 0;
    int have_total = 0, have_net = 0, have_tax = 0;
    if (!c) return;
    {
        const char *end = c + strlen(c);
        /* 1) 价税合计：优先"（小写）"，其次"价税合计" */
        const char *a = strstr(c, "\xe5\xb0\x8f\xe5\x86\x99");   /* 小写 */
        if (!a) a = strstr(c, "\xe4\xbb\xb7\xe7\xa8\x8e\xe5\x90\x88\xe8\xae\xa1"); /* 价税合计 */
        int label_found = (a != NULL);
        if (a) {
            const char *lim = (a + 96 < end) ? a + 96 : end;
            const char *p = a;
            while (p < lim) {
                double v; const char *nx;
                if (parse_money_at(p, lim, &v, &nx)) { total = v; have_total = 1; break; }
                p++;
            }
        }
        /* 2) 合计行（含"合计"但不含"价税合计"/"小写"）：通常是不含税金额 + 税额 */
        {
            const char *line = c;
            while (line < end) {
                const char *le = strchr(line, '\n');
                if (!le || le > end) le = end;
                if (range_has(line, le, "\xe5\x90\x88\xe8\xae\xa1") &&          /* 合计 */
                    !range_has(line, le, "\xe4\xbb\xb7\xe7\xa8\x8e") &&        /* 价税 */
                    !range_has(line, le, "\xe5\xb0\x8f\xe5\x86\x99")) {         /* 小写 */
                    double vals[8];
                    int nv = collect_money(line, le, vals, 8);
                    if (nv >= 2) { net = vals[0]; tax = vals[1]; have_net = have_tax = 1; }
                    else if (nv == 1 && !have_net) { net = vals[0]; have_net = 1; }
                }
                if (le >= end) break;
                line = le + 1;
            }
        }
        /* 2.5) 无标签锚点（OFD 常见：标签与数值是分离的文本片段）
                 用 ¥/￥ 金额集合里的 a+b=c 关系还原 不含税/税额/价税合计 */
        if (!label_found) {
            double yen[32];
            int ny = 0;
            const char *p2 = c;
            while (p2 < end && ny < 32) {
                if ((p2 + 2 < end && (unsigned char)p2[0] == 0xEF &&
                     (unsigned char)p2[1] == 0xBF && (unsigned char)p2[2] == 0xA5) ||
                    (p2 + 1 < end && (unsigned char)p2[0] == 0xC2 &&
                     (unsigned char)p2[1] == 0xA5)) {
                    double v; const char *nx;
                    if (parse_money_at(p2, end, &v, &nx)) {
                        if (v > 0 && v < 1000000000.0) yen[ny++] = v;
                        p2 = nx; continue;
                    }
                }
                p2++;
            }
            /* 找 a + b = c 且 c 为三者最大 */
            {
                int i2, j2, k2;
                for (i2 = 0; i2 < ny && !have_net; i2++)
                    for (j2 = 0; j2 < ny && !have_net; j2++)
                        for (k2 = 0; k2 < ny; k2++) {
                            double a2 = yen[i2], b2 = yen[j2], c2 = yen[k2];
                            if (i2 == j2 || j2 == k2 || i2 == k2) continue;
                            if (a2 < b2) continue;
                            if (c2 < a2 || c2 < b2) continue;
                            if (fabs(a2 + b2 - c2) < 0.02) {
                                net = a2; tax = b2; total = c2;
                                have_net = have_tax = have_total = 1;
                                break;
                            }
                        }
            }
        }
        /* 3) 兜底：全文找一对金额，其和等于价税合计 */
        if (have_total && (!have_net || !have_tax)) {
            double vals[64];
            int nv = collect_money(c, end, vals, 64);
            int i, j;
            for (i = 0; i < nv && !(have_net && have_tax); i++) {
                for (j = i + 1; j < nv; j++) {
                    double x = vals[i], y2 = vals[j];
                    if (fabs(x + y2 - total) < 0.02 && x >= y2) {
                        net = x; tax = y2; have_net = have_tax = 1; break;
                    }
                }
            }
        }
        /* 4) 三者知二推一 */
        if (have_total && have_net && !have_tax) { tax = total - net; if (tax > -0.005) have_tax = 1; }
        if (have_total && have_tax && !have_net) { net = total - tax; if (net > -0.005) have_net = 1; }
        if (!have_total && have_net && have_tax) { total = net + tax; have_total = 1; }
        /* 5) 无合计行时按票面税率反推不含税金额与税额 */
        if (have_total && !have_net && !have_tax) {
            const char *r = strstr(c, "\xe7\xa8\x8e\xe7\x8e\x87");      /* 税率 */
            if (!r) r = strstr(c, "\xe5\xbe\x81\xe6\x94\xb6\xe7\x8e\x87"); /* 征收率 */
            const char *scan = r ? r : c;
            const char *lim = r ? r + 24 : end;
            double rate = -1;
            if (lim > end) lim = end;
            while (scan < lim && scan + 1 < end) {
                if (*scan >= '0' && *scan <= '9') {
                    const char *t = scan; int v = 0, nd = 0;
                    while (t < end && *t >= '0' && *t <= '9' && nd < 2) {
                        v = v * 10 + (*t - '0'); t++; nd++;
                    }
                    if (nd >= 1 && t < end &&
                        (*t == '%' || (t + 2 < end && (unsigned char)t[0] == 0xEF &&
                                       (unsigned char)t[1] == 0xBC && (unsigned char)t[2] == 0x85))) {
                        double cand = v / 100.0;
                        if (cand >= 0 && cand <= 0.20) { rate = cand; break; }
                    }
                    scan = t;
                } else scan++;
            }
            if (rate >= 0) {
                double n2 = total / (1.0 + rate);
                n2 = ((int)(n2 * 100.0 + 0.5)) / 100.0;
                net = n2; tax = total - n2;
                have_net = have_tax = 1;
            }
        }
        /* 5) 完全没找到时用旧锚点兜底（老式发票） */
        if (!have_total) {
            char tmp[64]; int has = 0;
            if (match_amount(text, tmp, sizeof(tmp), &has) && has) {
                total = amount_to_double(tmp); have_total = 1;
            }
        }
        /* 5.5) 免税 / 不征税：税额为 0，不含税金额 = 已确认的价税合计
                 只在总额已可靠得出时推导，不再扫描全文取最大值（避免文本片段粘连） */
        if (have_total && !have_net && !have_tax && total > 0 && total < 1000000000.0 &&
            (strstr(c, "\xe5\x85\x8d\xe7\xa8\x8e") ||       /* 免税 */
             strstr(c, "\xe4\xb8\x8d\xe5\xbe\x81\xe7\xa8\x8e"))) {  /* 不征税 */
            net = total; tax = 0; have_net = have_tax = 1;
        }
    }
    /* OCR 数字可能误识别，中文大写金额优先 */
    {
        const char *cn = strstr(c, "大写");
        double cv;
        if (!cn) cn = strstr(c, "价税合计");
        if (cn && parse_cn_amount(cn, &cv)) {
            total = cv;
            have_total = 1;
        }
    }
    /* 含税金额优先：不含税 + 税额 能对上时，确保 amount 是价税合计 */
    if (have_net && have_tax) {
        double gross = net + tax;
        if (!have_total || total < gross - 0.02) {
            total = gross;
            have_total = 1;
        }
    }
    if (have_total) {
        snprintf(f->amount, sizeof(f->amount), "%.2f", total);
        f->has_amount = 1;
    }
    if (have_net) snprintf(f->net_amount, sizeof(f->net_amount), "%.2f", net);
    if (have_tax) snprintf(f->tax_amount, sizeof(f->tax_amount), "%.2f", tax);
    free(c);
}

/* 防止把发票代码当成发票号码：两者相同时号码可疑，优先重新按标签提取。 */
static void normalize_invoice_numbers(InvoiceFields *f)
{
    size_t nl, cl;
    if (!f) return;
    nl = strlen(f->invoice_no);
    cl = strlen(f->invoice_code);
    if (nl == 12 && !f->invoice_code[0]) {
        memcpy(f->invoice_code, f->invoice_no, 12);
        f->invoice_code[12] = 0;
        f->invoice_no[0] = 0;
        nl = 0;
        cl = 12;
    }
    if (nl && cl && !strcmp(f->invoice_no, f->invoice_code)) {
        f->invoice_no[0] = 0;
        nl = 0;
    }
    if (nl && nl != 8 && nl != 10 && nl != 20) {
        /* 非标准长度且没有代码时，多半是误抓的片段 */
        if (!f->invoice_code[0]) {
            f->invoice_code[0] = 0;
        }
    }
}

static void match_fields(const char *text, InvoiceFields *f, int flatten_names)
{
    field_clear(f);
    if (!text) return;

    match_line_number(text, "发票号码", f->invoice_no, sizeof(f->invoice_no));
    if (!f->invoice_no[0]) {
        const char *h = strstr(text, "号码");
        if (h) {
            if (!strncmp(h, "纳税人识别号", 18) || !strncmp(h, "订单号", 9) || !strncmp(h, "序列号", 9)) {
                /* 避开这些标签，重新向后找 */
                const char *h2 = strstr(h + 3, "号码");
                if (h2) match_line_number(h2, "号码", f->invoice_no, sizeof(f->invoice_no));
            } else {
                match_line_number(h, "号码", f->invoice_no, sizeof(f->invoice_no));
            }
        }
    }

    match_line_number(text, "发票代码", f->invoice_code, sizeof(f->invoice_code));
    if (f->invoice_code[0]) {
        int nd = 0;
        const char *cp = f->invoice_code;
        while (*cp >= '0' && *cp <= '9') { cp++; nd++; }
        if (nd < 10) f->invoice_code[0] = 0;   /* 数电票没有代码，别把年份/信用代码当代码 */
    }

    match_date(text, f->date, sizeof(f->date));
    if (!f->date[0]) match_date_any(text, f->date, sizeof(f->date));
    match_amounts(text, f);
    match_names(text, f->buyer, sizeof(f->buyer), f->seller, sizeof(f->seller), flatten_names);
    fallback_digit_fields(text, f);
    normalize_invoice_numbers(f);
}

/* 含税金额（价税合计）：优先用 amount；若 amount 明显小于 不含税+税额，则用两者之和 */
double invoice_gross_amount(const InvoiceFields *f)
{
    double a, n, t, g;
    if (!f) return 0;
    a = amount_to_double(f->amount);
    if (!f->net_amount[0] || !f->tax_amount[0]) return a;
    n = amount_to_double(f->net_amount);
    t = amount_to_double(f->tax_amount);
    g = n + t;
    if (g > 0.0) {
        if (a <= 0.0 || a < g - 0.05) return g;
        if (fabs(a - g) <= 0.05) return a;
    }
    return a;
}

double amount_to_double(const char *amount)
{
    char tmp[64];
    int i = 0;
    const char *p = amount;
    if (!p) return 0;
    for (; *p && i < 60; p++) {
        char c = *p;
        if ((c >= '0' && c <= '9') || c == '.' || c == '-') tmp[i++] = c;
    }
    tmp[i] = 0;
    if (i == 0) return 0;
    return atof(tmp);
}

typedef struct { float y, x; char *text; } PdfFrag;

/* PDF 名称按坐标归属：支持左右两栏和竖排“购买方信息/销售方信息”。 */
static int geom_section(const char *s, int seller)
{
    if (!s) return 0;
    if (seller)
        return strstr(s, "销售方") != NULL || strstr(s, "销方") != NULL || !strcmp(s, "销");
    return strstr(s, "购买方") != NULL || strstr(s, "购方") != NULL || !strcmp(s, "购");
}

static int geom_name_label(const char *s)
{
    const char *h;
    if (!s) return 0;
    h = strstr(s, "名称");
    if (!h) return 0;
    if (h > s) {
        if (!strncmp(h - 6, "项目", 6) || !strncmp(h - 6, "货物", 6) ||
            !strncmp(h - 6, "服务", 6) || !strncmp(h - 6, "劳务", 6)) return 0;
    }
    return 1;
}

static int geom_value(PdfFrag *frags, int n, int li, char *out, size_t cap)
{
    float lx = frags[li].x, ly = frags[li].y;
    int idxs[32], cnt = 0, i, j;
    char raw[512];
    size_t rn = 0;

    /* 同一行右侧、相邻的片段拼起来，处理“杭州中心 + 支公司”被拆开的情况 */
    for (i = 0; i < n && cnt < 32; i++) {
        float dy = fabsf(frags[i].y - ly);
        float dx = frags[i].x - lx;
        if (i == li || !frags[i].text || !frags[i].text[0]) continue;
        if (dy > 3.5f || dx <= 2.0f || dx > 220.0f) continue;
        if (geom_name_label(frags[i].text) || geom_section(frags[i].text, 0) ||
            geom_section(frags[i].text, 1)) continue;
        idxs[cnt++] = i;
    }
    for (i = 0; i < cnt; i++) {
        for (j = i + 1; j < cnt; j++) {
            if (frags[idxs[j]].x < frags[idxs[i]].x) {
                int t = idxs[i]; idxs[i] = idxs[j]; idxs[j] = t;
            }
        }
    }
    raw[0] = 0;
    {
        float last_right = -1.0f;
        for (i = 0; i < cnt; i++) {
            const char *t = frags[idxs[i]].text;
            size_t tl = strlen(t);
            if (last_right >= 0.0f && frags[idxs[i]].x - last_right > 45.0f) break;
            if (rn + tl + 1 < sizeof(raw)) {
                memcpy(raw + rn, t, tl);
                rn += tl;
                raw[rn] = 0;
            }
            last_right = frags[idxs[i]].x + (float)tl * 2.0f;
        }
    }
    if (rn >= 4 && try_name_line(raw, out, cap)) return 1;

    /* 没有同行值时，再找下一行 */
    {
        int best = -1;
        float best_score = 1e9f;
        for (i = 0; i < n; i++) {
            float dy, dx;
            if (i == li || !frags[i].text || !frags[i].text[0]) continue;
            dy = ly - frags[i].y;
            dx = fabsf(frags[i].x - lx);
            if (dy >= 4.0f && dy <= 30.0f && dx < 90.0f) {
                float score = dy + dx * 0.1f;
                if (score < best_score) { best_score = score; best = i; }
            }
        }
        if (best >= 0) return try_name_line(frags[best].text, out, cap);
    }
    return 0;
}

static void geom_names(PdfFrag *frags, int n, char *buyer, size_t bcap, char *seller, size_t scap)
{
    float bx[16], by[16], sx[16], sy[16];
    int nb = 0, ns = 0, i, j;
    for (i = 0; i < n; i++) {
        if (!frags[i].text) continue;
        if (geom_section(frags[i].text, 0) && nb < 16) {
            bx[nb] = frags[i].x; by[nb] = frags[i].y; nb++;
        } else if (geom_section(frags[i].text, 1) && ns < 16) {
            sx[ns] = frags[i].x; sy[ns] = frags[i].y; ns++;
        }
    }
    if (!nb && !ns) return;
    for (i = 0; i < n; i++) {
        char val[256];
        float db = 1e9f, ds = 1e9f;
        if (!geom_name_label(frags[i].text)) continue;
        if (!geom_value(frags, n, i, val, sizeof(val)) || !val[0]) continue;
        for (j = 0; j < nb; j++) {
            float d = fabsf(frags[i].y - by[j]) + fabsf(frags[i].x - bx[j]) * 0.25f;
            if (d < db) db = d;
        }
        for (j = 0; j < ns; j++) {
            float d = fabsf(frags[i].y - sy[j]) + fabsf(frags[i].x - sx[j]) * 0.25f;
            if (d < ds) ds = d;
        }
        if (nb && db <= ds) {
            if (!buyer[0]) { strncpy(buyer, val, bcap - 1); buyer[bcap - 1] = 0; }
        } else if (ns) {
            if (!seller[0]) { strncpy(seller, val, scap - 1); seller[scap - 1] = 0; }
        }
    }
}

/* PDF 文本层按坐标重排：同一行按 x 从左到右，避免标签和值因内容流顺序错位。 */
static char *collect_pdf_text(fz_context *ctx, Source *src, int page, InvoiceFields *names)
{
    fz_page *pg = NULL;
    fz_stext_page *st = NULL;
    PdfFrag *frags = NULL;
    int nfrag = 0, cap = 0;
    char *result = NULL;

    fz_var(pg);
    fz_var(st);

    fz_try(ctx) {
        fz_stext_block *b;
        pg = fz_load_page(ctx, src->doc, page);
        st = fz_new_stext_page_from_page(ctx, pg, NULL);
        for (b = st->first_block; b; b = b->next) {
            fz_stext_line *ln;
            if (b->type != FZ_STEXT_BLOCK_TEXT) continue;
            for (ln = b->u.t.first_line; ln; ln = ln->next) {
                fz_stext_char *ch;
                size_t len = 0, lcap = 64;
                char *txt = (char *)malloc(lcap);
                if (!txt) continue;
                txt[0] = 0;
                for (ch = ln->first_char; ch; ch = ch->next) {
                    if (ch->c >= 32) {
                        char utf8[8];
                        int n = fz_runetochar(utf8, ch->c);
                        if (n > 0) {
                            if (len + (size_t)n + 1 > lcap) {
                                char *nt;
                                lcap = lcap * 2 + (size_t)n;
                                nt = (char *)realloc(txt, lcap);
                                if (!nt) break;
                                txt = nt;
                            }
                            memcpy(txt + len, utf8, (size_t)n);
                            len += (size_t)n;
                            txt[len] = 0;
                        }
                    }
                }
                if (txt && txt[0]) {
                    if (nfrag == cap) {
                        int nc = cap ? cap * 2 : 64;
                        PdfFrag *nf = (PdfFrag *)realloc(frags, sizeof(PdfFrag) * (size_t)nc);
                        if (!nf) { free(txt); break; }
                        frags = nf;
                        cap = nc;
                    }
                    frags[nfrag].y = ln->bbox.y1;
                    frags[nfrag].x = ln->bbox.x0;
                    frags[nfrag].text = txt;
                    nfrag++;
                } else {
                    free(txt);
                }
            }
        }
    }
    fz_always(ctx) {
        fz_drop_stext_page(ctx, st);
        fz_drop_page(ctx, pg);
    }
    fz_catch(ctx) {
        result = NULL;
    }

    /* 兼容竖排的“购买方/销售方”：把单字“购/销”换成完整段名并上移，
       让后续名称匹配能按段归属，而不是按文本先后顺序猜。 */
    for (int vi = 0; vi < nfrag; vi++) {
        if (frags[vi].text && strlen(frags[vi].text) == 3 &&
            (!strcmp(frags[vi].text, "购") || !strcmp(frags[vi].text, "销"))) {
            const char *mark = (!strcmp(frags[vi].text, "购")) ? "购买方" : "销售方";
            char *nt = (char *)malloc(10);
            if (nt) {
                strcpy(nt, mark);
                free(frags[vi].text);
                frags[vi].text = nt;
                frags[vi].y += 25.0f;
            }
        }
    }

    if (nfrag > 0) {
        int *order = (int *)malloc(sizeof(int) * (size_t)nfrag);
        int *row = (int *)malloc(sizeof(int) * (size_t)nfrag);
        if (order && row) {
            int i, j;
            for (i = 0; i < nfrag; i++) order[i] = i;
            /* 先按 y 从上到下、x 从左到右排 */
            for (i = 0; i < nfrag; i++) {
                for (j = i + 1; j < nfrag; j++) {
                    int aa = order[i], bb = order[j], sw = 0;
                    if (frags[bb].y > frags[aa].y + 3.0f) sw = 1;
                    else if (fabs(frags[bb].y - frags[aa].y) <= 3.0f && frags[bb].x < frags[aa].x) sw = 1;
                    if (sw) { int t = order[i]; order[i] = order[j]; order[j] = t; }
                }
            }
            {
                int r = 0;
                float last_y = frags[order[0]].y;
                for (i = 0; i < nfrag; i++) {
                    int idx = order[i];
                    if (i > 0 && frags[idx].y < last_y - 3.0f) {
                        r++;
                        last_y = frags[idx].y;
                    }
                    row[idx] = r;
                }
            }
            for (i = 0; i < nfrag; i++) {
                for (j = i + 1; j < nfrag; j++) {
                    int aa = order[i], bb = order[j], sw = 0;
                    if (row[bb] < row[aa] || (row[bb] == row[aa] && frags[bb].x < frags[aa].x)) sw = 1;
                    if (sw) { int t = order[i]; order[i] = order[j]; order[j] = t; }
                }
            }
            {
                size_t bcap = 8192, len = 0;
                char *buf = (char *)malloc(bcap);
                int last_row = -1;
                if (buf) {
                    buf[0] = 0;
                    for (i = 0; i < nfrag; i++) {
                        int idx = order[i];
                        size_t tl = strlen(frags[idx].text);
                        if (last_row >= 0 && row[idx] != last_row) {
                            if (len + 2 >= bcap) { bcap *= 2; buf = (char *)realloc(buf, bcap); }
                            buf[len++] = '\n';
                        }
                        if (len + tl + 2 >= bcap) {
                            while (len + tl + 2 >= bcap) bcap *= 2;
                            buf = (char *)realloc(buf, bcap);
                        }
                        if (last_row >= 0 && row[idx] == last_row) buf[len++] = ' ';
                        memcpy(buf + len, frags[idx].text, tl);
                        len += tl;
                        buf[len] = 0;
                        last_row = row[idx];
                    }
                    result = buf;
                }
            }
        }
        free(order);
        free(row);
    }
    if (names) geom_names(frags, nfrag, names->buyer, sizeof(names->buyer), names->seller, sizeof(names->seller));
    for (int k = 0; k < nfrag; k++) free(frags[k].text);
    free(frags);
    return result;
}

typedef struct { float y, x; char *text; } OfdFrag;

/* 把一个 Content.xml 中带坐标的文本片段加入 frags */
static void add_text_frags(OfdZip *zip, const ZipEntry *entry,
                           OfdFrag *frags, int *nfrag, int max)
{
    size_t size = 0;
    unsigned char *bytes = zip_read(zip, entry, &size);
    XmlNode *root = bytes ? xml_parse((const char *)bytes, size) : NULL;
    if (bytes) free(bytes);
    if (!root) return;
    {
        XmlNode *nodes[1024];
        int n = xml_find_all(root, "TextObject", nodes, 1024);
        int i, j;
        if (n > 1024) n = 1024;
        for (i = 0; i < n && *nfrag < max; i++) {
            XmlNode *to = nodes[i];
            const char *bound = xml_attr(to, "Boundary");
            float bx = 0, by = 0;
            char *txt = NULL;
            size_t cap = 0, len = 0;
            if (bound) {
                const char *pp = bound;
                bx = strtof(pp, (char **)&pp);
                by = strtof(pp, (char **)&pp);
            }
            for (j = 0; j < to->child_count; j++) {
                XmlNode *tc = to->children[j];
                const char *t;
                if (!tc->name || strcmp(xml_local(tc->name), "TextCode")) continue;
                t = xml_text(tc);
                if (t && *t) {
                    size_t tl = strlen(t);
                    if (len + tl + 2 > cap) {
                        cap = cap ? cap * 2 : 128;
                        txt = (char *)realloc(txt, cap);
                    }
                    if (len) txt[len++] = ' ';
                    memcpy(txt + len, t, tl);
                    len += tl;
                    txt[len] = 0;
                }
            }
            if (txt && *txt) {
                frags[*nfrag].y = by;
                frags[*nfrag].x = bx;
                frags[*nfrag].text = txt;
                (*nfrag)++;
            } else {
                free(txt);
            }
        }
    }
    xml_free(root);
}

/* OFD：页面动态值 + 模板静态标签共同还原票面文本。
 * 同一行的片段按 x 排序，否则模板标签会排到数值后面，导致号码/日期/名称提取错位。 */
static char *collect_ofd_text(const wchar_t *wpath, int page)
{
    OfdZip zip;
    char *result = NULL;
    int i, j, n_page = 0, n_tpl = 0, nfrag = 0;
    const ZipEntry *page_entries[256], *tpl_entries[256];
    OfdFrag frags[4096];
    int *order = NULL, *row = NULL;

    memset(&zip, 0, sizeof(zip));
    if (!zip_open(&zip, wpath)) return NULL;
    for (i = 0; i < zip.count && n_page < 256; i++) {
        const char *nm = zip.entries[i].name;
        size_t l = strlen(nm);
        if (l >= 11 && !_stricmp(nm + l - 11, "Content.xml") && strstr(nm, "Pages"))
            page_entries[n_page++] = &zip.entries[i];
    }
    for (i = 0; i < zip.count && n_tpl < 256; i++) {
        const char *nm = zip.entries[i].name;
        size_t l = strlen(nm);
        if (l >= 11 && !_stricmp(nm + l - 11, "Content.xml") && strstr(nm, "Tpls"))
            tpl_entries[n_tpl++] = &zip.entries[i];
    }
    if (page < 0 || page >= n_page) { zip_close(&zip); return NULL; }

    add_text_frags(&zip, page_entries[page], frags, &nfrag, 4096);
    for (i = 0; i < n_tpl && nfrag < 4096; i++)
        add_text_frags(&zip, tpl_entries[i], frags, &nfrag, 4096);
    zip_close(&zip);

    if (nfrag == 0) return NULL;
    order = (int *)malloc(sizeof(int) * (size_t)nfrag);
    row = (int *)malloc(sizeof(int) * (size_t)nfrag);
    if (!order || !row) {
        free(order); free(row);
        for (i = 0; i < nfrag; i++) free(frags[i].text);
        return NULL;
    }
    for (i = 0; i < nfrag; i++) order[i] = i;

    /* 先按 y、x 排，用 1.5mm 容差把同一行聚成一个 row */
    for (i = 0; i < nfrag; i++) {
        for (j = i + 1; j < nfrag; j++) {
            int aa = order[i], bb = order[j], sw = 0;
            if (frags[bb].y < frags[aa].y - 1.5f) sw = 1;
            else if (fabs(frags[bb].y - frags[aa].y) <= 1.5f && frags[bb].x < frags[aa].x) sw = 1;
            if (sw) { int t = order[i]; order[i] = order[j]; order[j] = t; }
        }
    }
    {
        int r = 0;
        float last_y = frags[order[0]].y;
        for (i = 0; i < nfrag; i++) {
            int idx = order[i];
            if (i > 0 && frags[idx].y > last_y + 1.5f) { r++; last_y = frags[idx].y; }
            row[idx] = r;
        }
    }
    /* 再按 row、x 排，保证“标签 数值”顺序 */
    for (i = 0; i < nfrag; i++) {
        for (j = i + 1; j < nfrag; j++) {
            int aa = order[i], bb = order[j], sw = 0;
            if (row[bb] < row[aa] || (row[bb] == row[aa] && frags[bb].x < frags[aa].x)) sw = 1;
            if (sw) { int t = order[i]; order[i] = order[j]; order[j] = t; }
        }
    }

    {
        size_t cap = 8192, len = 0;
        char *buf = (char *)malloc(cap);
        int last_row = -1;
        if (buf) {
            buf[0] = 0;
            for (i = 0; i < nfrag; i++) {
                int idx = order[i];
                size_t tl = strlen(frags[idx].text);
                if (last_row >= 0 && row[idx] != last_row) {
                    if (len + 2 >= cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
                    buf[len++] = '\n';
                }
                if (len + tl + 2 >= cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
                if (last_row >= 0 && row[idx] == last_row) {
                    if (len + 2 >= cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
                    buf[len++] = ' ';
                }
                memcpy(buf + len, frags[idx].text, tl);
                len += tl;
                buf[len] = 0;
                last_row = row[idx];
            }
            result = buf;
        }
    }
    free(order);
    free(row);
    for (i = 0; i < nfrag; i++) free(frags[i].text);
    return result;
}

static int needs_ocr(const InvoiceFields *f)
{
    return !f->invoice_no[0] && !f->invoice_code[0] && !f->date[0] &&
           !f->has_amount && !f->buyer[0] && !f->seller[0];
}

int extract_fields(fz_context *ctx, Source *src, int page, InvoiceFields *out)
{
    char *text = NULL;
    InvoiceFields geom;
    field_clear(out);
    memset(&geom, 0, sizeof(geom));
    if (!src || page < 0) return 0;

    if (src->type == SRC_XML) return xml_invoice_parse(src->wpath, out);

    if (src->type == SRC_PDF) text = collect_pdf_text(ctx, src, page, &geom);
    else if (src->type == SRC_OFD) text = collect_ofd_text(src->wpath, page);

    if (text) {
        match_fields(text, out, src->type == SRC_PDF);
        if (src->type == SRC_PDF) {
            if (geom.buyer[0]) { strncpy(out->buyer, geom.buyer, sizeof(out->buyer) - 1); out->buyer[sizeof(out->buyer) - 1] = 0; }
            if (geom.seller[0]) { strncpy(out->seller, geom.seller, sizeof(out->seller) - 1); out->seller[sizeof(out->seller) - 1] = 0; }
        }
    }

    /* Win10+：文字层缺失或关键字段全空时，用系统 OCR 兜底 */
    if ((!text || needs_ocr(out)) &&
        (src->type == SRC_PDF || src->type == SRC_IMAGE) && ocr_win_supported()) {
        char *ocr = ocr_win_extract_text(ctx, src, page);
        if (ocr && ocr[0]) {
            free(text);
            text = ocr;
            field_clear(out);
            match_fields(text, out, 1);
        }
    }

    if (!text) return 0;
    out->kind = classify_text(text);
    out->check_ok = invoice_check_amounts(out);
    out->extracted = 1;
    free(text);
    return out->invoice_no[0] || out->invoice_code[0] || out->date[0] ||
           out->has_amount || out->buyer[0] || out->seller[0];
}

int classify_text(const char *text)
{
    if (!text) return INV_OTHER;
    if (strstr(text, "通行费")) return INV_TOLL;
    if (strstr(text, "医疗")) return INV_MEDICAL;
    if (strstr(text, "非税")) return INV_NONTAX;
    if (strstr(text, "铁路") || strstr(text, "火车票") || strstr(text, "电子客票") ||
        strstr(text, "行程单") || strstr(text, "客运")) return INV_TRAIN;
    if (strstr(text, "增值税专用发票") || strstr(text, "专用发票")) return INV_SPECIAL;
    if (strstr(text, "普通发票")) return INV_NORMAL;
    return INV_OTHER;
}

const char *kind_name(int kind)
{
    switch (kind) {
    case INV_SPECIAL: return "专票";
    case INV_NORMAL:  return "普票";
    case INV_TRAIN:   return "车票";
    case INV_TOLL:    return "通行费";
    case INV_MEDICAL: return "医疗";
    case INV_NONTAX:  return "非税";
    default:          return "其他";
    }
}

int invoice_check_amounts(const InvoiceFields *f)
{
    double a, n, t, d;
    if (!f->amount[0] || !f->net_amount[0] || !f->tax_amount[0]) return 0;
    a = amount_to_double(f->amount);
    n = amount_to_double(f->net_amount);
    t = amount_to_double(f->tax_amount);
    d = n + t - a;
    if (d < 0) d = -d;
    return d <= 0.011 ? 1 : -1;
}

InvoiceFields *extract_fields_cached(fz_context *ctx, Source *src, int page)
{
    InvoiceFields *arr;
    if (!src || page < 0 || page >= src->page_count) return NULL;
    if (!src->field_cache) {
        src->field_cache = calloc((size_t)src->page_count, sizeof(InvoiceFields));
        src->field_cache_count = src->page_count;
        if (!src->field_cache) return NULL;
    }
    arr = (InvoiceFields *)src->field_cache;
    if (!arr[page].extracted) {
        extract_fields(ctx, src, page, &arr[page]);
        arr[page].extracted = 1;
    }
    return &arr[page];
}
