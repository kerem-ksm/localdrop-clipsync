/*
 * clip.c — Win32 pano: CF_UNICODETEXT (UTF-16) ↔ UTF-8, CRLF ↔ LF.
 *
 * Yazarken OpenClipboard(NULL) kullanılamaz: belgelere göre EmptyClipboard
 * sahibi NULL yapar ve SetClipboardData başarısız olabilir. Bu yüzden her
 * yazma için geçici, görünmez bir "message-only" pencere (HWND_MESSAGE,
 * hazır "STATIC" sınıfı) oluşturulur ve hemen yok edilir. Gecikmeli
 * oluşturma (delayed rendering) kullanılmadığı için veri pencere yok
 * edildikten sonra da panoda kalır; pompalanmayan bir pencerenin başka
 * uygulamaları kilitlemesi riski de böylece olmaz.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"
#include "win32_util.h"

#define OPEN_RETRIES 20 /* başka bir uygulama panoyu kısa süre tutabilir */

static int open_clipboard(HWND owner)
{
    for (int i = 0; i < OPEN_RETRIES; i++) {
        if (OpenClipboard(owner))
            return 1;
        Sleep(15);
    }
    return 0;
}

const char *ld_clip_backend(void) { return "win32"; }

uint64_t ld_clip_sequence(void) { return (uint64_t)GetClipboardSequenceNumber(); }

int ld_clip_get_text(char **out, size_t *len, size_t max)
{
    *out = NULL;
    *len = 0;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT))
        return LD_ERR_NOTFOUND;
    if (!open_clipboard(NULL))
        return LD_ERR_IO;

    int r = LD_ERR_NOTFOUND;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *w = h ? GlobalLock(h) : NULL;
    if (w) {
        char *u = ld_win_to_utf8(w);
        GlobalUnlock(h);
        r = LD_ERR_IO;
        if (u) {
            /* CRLF → LF (yerinde; tek başına CR korunur) */
            size_t j = 0;
            for (size_t i = 0; u[i]; i++) {
                if (u[i] == '\r' && u[i + 1] == '\n')
                    continue;
                u[j++] = u[i];
            }
            u[j] = '\0';
            if (j > max) {
                free(u);
                r = LD_ERR_TOOBIG;
            } else {
                *out = u;
                *len = j;
                r = LD_OK;
            }
        }
    }
    CloseClipboard();
    return r;
}

int ld_clip_set_text(const char *utf8, size_t len)
{
    /* LF → CRLF, NUL ile sonlandırılmış kopya (girdi NUL içermemeli). */
    size_t lf = 0;
    for (size_t i = 0; i < len; i++)
        if (utf8[i] == '\n' && (i == 0 || utf8[i - 1] != '\r'))
            lf++;
    char *tmp = malloc(len + lf + 1);
    if (!tmp)
        return LD_ERR_NOMEM;
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (utf8[i] == '\n' && (i == 0 || utf8[i - 1] != '\r'))
            tmp[j++] = '\r';
        tmp[j++] = utf8[i];
    }
    tmp[j] = '\0';
    wchar_t *w = ld_win_to_wide(tmp);
    free(tmp);
    if (!w)
        return LD_ERR_IO;

    size_t bytes = (wcslen(w) + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    void *dst = mem ? GlobalLock(mem) : NULL;
    if (!dst) {
        if (mem)
            GlobalFree(mem);
        free(w);
        return LD_ERR_NOMEM;
    }
    memcpy(dst, w, bytes);
    GlobalUnlock(mem);
    free(w);

    HWND wnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL,
                               GetModuleHandleW(NULL), NULL);
    int r = LD_ERR_IO;
    if (wnd && open_clipboard(wnd)) {
        if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, mem))
            r = LD_OK; /* sahiplik sisteme geçti: mem serbest bırakılmaz */
        CloseClipboard();
    }
    if (r != LD_OK)
        GlobalFree(mem);
    if (wnd)
        DestroyWindow(wnd);
    return r;
}
