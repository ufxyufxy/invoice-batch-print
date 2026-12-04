#include "ocr_win.h"
#include <windows.h>

typedef struct { float y, x; char *text; } OcrFrag;

static int g_checked = -1;
static int g_ok = 0;
static unsigned g_seq = 0;

int ocr_win_supported(void)
{
    typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);
    if (g_checked >= 0) return g_ok;
    g_checked = 1;
    g_ok = 0;
    {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        RtlGetVersionFn fn = nt ? (RtlGetVersionFn)GetProcAddress(nt, "RtlGetVersion") : NULL;
        OSVERSIONINFOW vi;
        memset(&vi, 0, sizeof(vi));
        vi.dwOSVersionInfoSize = sizeof(vi);
        if (!fn || fn(&vi) != 0 || vi.dwMajorVersion < 10) return 0;
    }
    {
        wchar_t ps[MAX_PATH];
        if (!SearchPathW(NULL, L"power" L"shell.exe", NULL, MAX_PATH, ps, NULL)) return 0;
    }
    g_ok = 1;
    return 1;
}

static int temp_path(wchar_t *out, size_t cap, const wchar_t *ext)
{
    wchar_t dir[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, dir);
    if (!n || n >= MAX_PATH) return 0;
    _snwprintf(out, cap, L"%sinvoice_ocr_%lu_%u.%s",
               dir, (unsigned long)GetCurrentProcessId(), ++g_seq, ext);
    out[cap - 1] = 0;
    return 1;
}

static int render_pdf(fz_context *ctx, Source *src, int page, const wchar_t *png)
{
    fz_page *pg = NULL;
    fz_pixmap *pix = NULL;
    int ok = 0;
    fz_var(pg);
    fz_var(pix);
    fz_try(ctx) {
        char *u = wide_to_utf8(png);
        pg = fz_load_page(ctx, src->doc, page);
        pix = fz_new_pixmap_from_page(ctx, pg, fz_scale(400.0f / 72.0f, 400.0f / 72.0f),
                                      fz_device_rgb(ctx), 0);
        if (pix && u) {
            fz_save_pixmap_as_png(ctx, pix, u);
            ok = 1;
        }
        free(u);
    }
    fz_always(ctx) {
        fz_drop_pixmap(ctx, pix);
        fz_drop_page(ctx, pg);
    }
    fz_catch(ctx) {
        ok = 0;
    }
    return ok;
}

static int write_script(const wchar_t *path)
{
    static const char *script =
        "param([string]$Image,[string]$Out)\n"
        "$ErrorActionPreference='Stop'\n"
        "Add-Type -AssemblyName System.Runtime.WindowsRuntime\n"
        "$asTaskGeneric=([System.WindowsRuntimeSystemExtensions].GetMethods()|Where-Object{$_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'})[0]\n"
        "function Await($op,$t){$m=$asTaskGeneric.MakeGenericMethod($t);$task=$m.Invoke($null,@($op));$task.Wait(-1)|Out-Null;$task.Result}\n"
        "[Windows.Storage.StorageFile,Windows.Storage,ContentType=WindowsRuntime]|Out-Null\n"
        "[Windows.Graphics.Imaging.BitmapDecoder,Windows.Foundation,ContentType=WindowsRuntime]|Out-Null\n"
        "[Windows.Media.Ocr.OcrEngine,Windows.Foundation,ContentType=WindowsRuntime]|Out-Null\n"
        "[Windows.Globalization.Language,Windows.Globalization,ContentType=WindowsRuntime]|Out-Null\n"
        "$file=Await ([Windows.Storage.StorageFile]::GetFileFromPathAsync($Image)) ([Windows.Storage.StorageFile])\n"
        "$stream=Await ($file.OpenAsync([Windows.Storage.FileAccessMode]::Read)) ([Windows.Storage.Streams.IRandomAccessStream])\n"
        "$decoder=Await ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($stream)) ([Windows.Graphics.Imaging.BitmapDecoder])\n"
        "$bmp=Await ($decoder.GetSoftwareBitmapAsync()) ([Windows.Graphics.Imaging.SoftwareBitmap])\n"
        "$engine=$null\n"
        "foreach($code in @('zh-Hans-CN','zh-Hans','zh-CN')){try{$lang=New-Object Windows.Globalization.Language $code;$engine=[Windows.Media.Ocr.OcrEngine]::TryCreateFromLanguage($lang);if($engine){break}}catch{}}\n"
        "if(-not $engine){$engine=[Windows.Media.Ocr.OcrEngine]::TryCreateFromUserProfileLanguages()}\n"
        "if(-not $engine){exit 2}\n"
        "$res=Await ($engine.RecognizeAsync($bmp)) ([Windows.Media.Ocr.OcrResult])\n"
        "$sb=New-Object Text.StringBuilder\n"
        "foreach($line in $res.Lines){$xs=@();$ys=@();foreach($w in $line.Words){$xs+=$w.BoundingRect.X;$ys+=$w.BoundingRect.Y};if($xs.Count -gt 0){$x=($xs|Measure-Object -Minimum).Minimum;$y=($ys|Measure-Object -Minimum).Minimum;[void]$sb.AppendLine(\"$([math]::Round($y,1))`t$([math]::Round($x,1))`t$($line.Text)\")}}\n"
        "[IO.File]::WriteAllText($Out,$sb.ToString(),[Text.Encoding]::UTF8)\n";
    FILE *f = _wfopen(path, L"wb");
    if (!f) return 0;
    fwrite(script, 1, strlen(script), f);
    fclose(f);
    return 1;
}

static int run_ps(const wchar_t *img, const wchar_t *out, const wchar_t *script)
{
    wchar_t cmd[4096];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    swprintf(cmd, 4096,
             L"power" L"shell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"%ls\" -Image \"%ls\" -Out \"%ls\"",
             script, img, out);
    cmd[4095] = 0;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return 0;
    WaitForSingleObject(pi.hProcess, 60000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

static char *parse_file(const wchar_t *path)
{
    size_t size = 0;
    unsigned char *raw = read_file_bytes(path, &size);
    OcrFrag frags[2048];
    int n = 0;
    char *p;
    char *result = NULL;
    if (!raw || size == 0) return NULL;
    p = (char *)raw;
    if (size >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    while (*p && n < 2048) {
        char *e = NULL;
        double y = strtod(p, &e);
        double x;
        char *nl;
        if (e == p) break;
        p = e;
        x = strtod(p, &e);
        if (e == p) break;
        p = e;
        while (*p == '\t' || *p == ' ') p++;
        nl = strchr(p, '\n');
        if (nl) *nl = 0;
        {
            char *cr = strchr(p, '\r');
            if (cr) *cr = 0;
        }
        if (*p) {
            frags[n].y = (float)y;
            frags[n].x = (float)x;
            frags[n].text = xstrdup(p);
            n++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(raw);
    if (n == 0) return NULL;
    {
        int *order = (int *)malloc(sizeof(int) * (size_t)n);
        int *row = (int *)malloc(sizeof(int) * (size_t)n);
        int i, j;
        if (!order || !row) {
            free(order); free(row);
            for (i = 0; i < n; i++) free(frags[i].text);
            return NULL;
        }
        for (i = 0; i < n; i++) order[i] = i;
        for (i = 0; i < n; i++) {
            for (j = i + 1; j < n; j++) {
                int a = order[i], b = order[j], sw = 0;
                if (frags[b].y < frags[a].y - 8.0f) sw = 1;
                else if (fabsf(frags[b].y - frags[a].y) <= 8.0f && frags[b].x < frags[a].x) sw = 1;
                if (sw) { int t = order[i]; order[i] = order[j]; order[j] = t; }
            }
        }
        {
            int r = 0;
            float last_y = frags[order[0]].y;
            for (i = 0; i < n; i++) {
                int idx = order[i];
                if (i > 0 && frags[idx].y > last_y + 8.0f) { r++; last_y = frags[idx].y; }
                row[idx] = r;
            }
        }
        for (i = 0; i < n; i++) {
            for (j = i + 1; j < n; j++) {
                int a = order[i], b = order[j], sw = 0;
                if (row[b] < row[a] || (row[b] == row[a] && frags[b].x < frags[a].x)) sw = 1;
                if (sw) { int t = order[i]; order[i] = order[j]; order[j] = t; }
            }
        }
        {
            size_t cap = 4096, len = 0;
            char *buf = (char *)malloc(cap);
            int last_row = -1;
            if (buf) {
                buf[0] = 0;
                for (i = 0; i < n; i++) {
                    int idx = order[i];
                    size_t tl = strlen(frags[idx].text);
                    if (last_row >= 0 && row[idx] != last_row) {
                        if (len + 2 >= cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
                        buf[len++] = '\n';
                    }
                    if (len + tl + 2 >= cap) {
                        while (len + tl + 2 >= cap) cap *= 2;
                        buf = (char *)realloc(buf, cap);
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
        free(order);
        free(row);
    }
    for (int k = 0; k < n; k++) free(frags[k].text);
    return result;
}

char *ocr_win_extract_text(fz_context *ctx, Source *src, int page)
{
    wchar_t img[MAX_PATH], out[MAX_PATH], script[MAX_PATH];
    char *result = NULL;
    int is_pdf = (src->type == SRC_PDF);
    if (!ocr_win_supported()) return NULL;
    img[0] = out[0] = script[0] = 0;
    if (is_pdf) {
        if (!temp_path(img, MAX_PATH, L"png")) return NULL;
        if (!render_pdf(ctx, src, page, img)) {
            DeleteFileW(img);
            return NULL;
        }
    } else {
        wchar_t *q;
        wcsncpy(img, src->wpath, MAX_PATH - 1);
        img[MAX_PATH - 1] = 0;
        for (q = img; *q; q++) if (*q == L'/') *q = L'\\';
    }
    if (!temp_path(out, MAX_PATH, L"txt") || !temp_path(script, MAX_PATH, L"ps1")) goto done;
    if (!write_script(script)) goto done;
    if (!run_ps(img, out, script)) goto done;
    result = parse_file(out);
done:
    if (is_pdf) DeleteFileW(img);
    DeleteFileW(out);
    DeleteFileW(script);
    return result;
}
