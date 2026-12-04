#include "app.h"
#include <windows.h>

/* 全局输出分辨率，启动时由 INI / 命令行设定，运行中由界面下拉框修改 */
int g_output_dpi = OUTPUT_DPI_DEFAULT;

wchar_t *utf8_to_wide(const char *s)
{
    int n;
    wchar_t *out;
    if (!s) return NULL;
    n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    out = (wchar_t *)calloc((size_t)n, sizeof(wchar_t));
    if (!out) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n);
    return out;
}

char *wide_to_utf8(const wchar_t *ws)
{
    int n;
    char *out;
    if (!ws) return NULL;
    n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    out = (char *)malloc((size_t)n);
    if (!out) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out, n, NULL, NULL);
    return out;
}

unsigned char *read_file_bytes(const wchar_t *wpath, size_t *size_out)
{
    HANDLE h;
    DWORD hi = 0, lo, got;
    unsigned char *buf;
    size_t total = 0;

    *size_out = 0;
    h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    lo = GetFileSize(h, &hi);
    if (hi != 0 || lo == INVALID_FILE_SIZE) { CloseHandle(h); return NULL; }
    buf = (unsigned char *)malloc((size_t)lo + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    while (total < (size_t)lo) {
        DWORD chunk = (DWORD)((lo - total) > (1u << 20) ? (1u << 20) : (lo - total));
        if (!ReadFile(h, buf + total, chunk, &got, NULL) || got == 0) break;
        total += got;
    }
    CloseHandle(h);
    if (total != (size_t)lo) { free(buf); return NULL; }
    buf[total] = 0;
    *size_out = total;
    return buf;
}

char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

void app_log_error(const char *msg)
{
    wchar_t *w = utf8_to_wide(msg ? msg : "未知错误");
    if (w) {
        MessageBoxW(NULL, w, L"电子发票批量排版打印", MB_ICONERROR | MB_OK);
        free(w);
    }
}
