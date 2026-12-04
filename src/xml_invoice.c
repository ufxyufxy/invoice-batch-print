/* 数电票 XML（EInvoice）字段直提：纯数据，不参与排版/导出/打印。 */
#include "app.h"
#include "extract.h"
#include "ofd_util.h"

static void pick(XmlNode *root, const char **names, int nnames, char *out, size_t cap)
{
    int i, j;
    out[0] = 0;
    for (i = 0; i < nnames && !out[0]; i++) {
        XmlNode *nodes[16];
        int c = xml_find_all(root, names[i], nodes, 16);
        if (c > 16) c = 16;
        for (j = 0; j < c; j++) {
            const char *t = xml_text(nodes[j]);
            const char *e;
            size_t n;
            while (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n') t++;
            if (!*t) continue;
            e = t + strlen(t);
            while (e > t && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) e--;
            n = (size_t)(e - t);
            if (n >= cap) n = cap - 1;
            memcpy(out, t, n);
            out[n] = 0;
            break;
        }
    }
}

static void collect_text(XmlNode *n, char *buf, size_t cap, size_t *len)
{
    int i;
    if (!n) return;
    if (n->text) {
        size_t tl = strlen(n->text);
        if (*len + tl + 2 < cap) {
            memcpy(buf + *len, n->text, tl);
            *len += tl;
            buf[(*len)++] = ' ';
            buf[*len] = 0;
        }
    }
    for (i = 0; i < n->child_count; i++) collect_text(n->children[i], buf, cap, len);
}

int xml_invoice_parse(const wchar_t *wpath, InvoiceFields *out)
{
    size_t size = 0, len = 0;
    unsigned char *bytes;
    XmlNode *root;
    char *alltext;

    static const char *no_names[] = { "InvoiceNumber", "InvoiceNo", "EInvoiceNumber" };
    static const char *code_names[] = { "InvoiceCode" };
    static const char *date_names[] = { "IssueTime", "IssueDate", "InvoiceDate", "MakeTime", "BillingDate" };
    static const char *amt_names[] = { "TotalAmount", "TaxInclusiveAmount", "AmountIncludingTax" };
    static const char *net_names[] = { "TotalAmountWithoutTax", "AmountWithoutTax", "TotalNetAmount", "NetAmount" };
    static const char *tax_names[] = { "TotalTaxAmount", "TaxAmount", "TotalTax" };
    static const char *buyer_names[] = { "BuyerName", "Buyer", "PurchaseName" };
    static const char *seller_names[] = { "SellerName", "Seller", "SaleName" };

    memset(out, 0, sizeof(*out));
    bytes = read_file_bytes(wpath, &size);
    if (!bytes) return 0;
    root = xml_parse((const char *)bytes, size);
    free(bytes);
    if (!root) return 0;

    pick(root, no_names, 3, out->invoice_no, sizeof(out->invoice_no));
    pick(root, code_names, 1, out->invoice_code, sizeof(out->invoice_code));
    pick(root, date_names, 5, out->date, sizeof(out->date));
    pick(root, amt_names, 3, out->amount, sizeof(out->amount));
    pick(root, net_names, 4, out->net_amount, sizeof(out->net_amount));
    pick(root, tax_names, 3, out->tax_amount, sizeof(out->tax_amount));
    pick(root, buyer_names, 3, out->buyer, sizeof(out->buyer));
    pick(root, seller_names, 3, out->seller, sizeof(out->seller));
    out->has_amount = out->amount[0] != 0;

    alltext = (char *)malloc(65536);
    if (alltext) {
        alltext[0] = 0;
        collect_text(root, alltext, 65536, &len);
        out->kind = classify_text(alltext);
        free(alltext);
    }
    out->check_ok = invoice_check_amounts(out);
    out->extracted = 1;
    xml_free(root);
    return out->invoice_no[0] || out->has_amount || out->buyer[0] || out->seller[0];
}
