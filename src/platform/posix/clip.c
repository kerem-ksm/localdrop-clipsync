/*
 * clip.c — POSIX pano: harici araçlarla (popen).
 *
 *   macOS   : pbpaste / pbcopy
 *   Wayland : wl-paste --no-newline / wl-copy        (WAYLAND_DISPLAY varsa)
 *   X11     : xclip -selection clipboard / xsel -b   (DISPLAY varsa)
 *
 * Araç yoksa LD_ERR_NOTSUP. Değişim sayacı yoktur (ld_clip_sequence → 0):
 * çağıran içeriği periyodik yoklar ve hash ile karşılaştırır.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#include "core/error.h"
#include "platform/platform.h"

typedef struct {
    const char *name;
    const char *get_cmd;
    const char *set_cmd;
    const char *probe; /* aracın varlığını sınayan komut */
} backend_t;

static const backend_t k_backends[] = {
#if defined(__APPLE__)
    { "pbcopy", "pbpaste", "pbcopy", "command -v pbcopy >/dev/null 2>&1" },
#endif
    { "wl-clipboard", "wl-paste --no-newline --type text 2>/dev/null", "wl-copy --type text/plain",
      "[ -n \"$WAYLAND_DISPLAY\" ] && command -v wl-copy >/dev/null 2>&1" },
    { "xclip", "xclip -selection clipboard -o 2>/dev/null", "xclip -selection clipboard -i",
      "[ -n \"$DISPLAY\" ] && command -v xclip >/dev/null 2>&1" },
    { "xsel", "xsel -b -o 2>/dev/null", "xsel -b -i",
      "[ -n \"$DISPLAY\" ] && command -v xsel >/dev/null 2>&1" },
};

/* İlk çağrıda seçilir. Yarış zararsız: her iş parçacığı aynı sonucu bulur,
 * ama yine de tek bir yazımla yayımlanır. */
static const backend_t *volatile g_backend = NULL;
static volatile int g_probed = 0;

static const backend_t *backend(void)
{
    if (!g_probed) {
        const backend_t *found = NULL;
        for (size_t i = 0; i < sizeof k_backends / sizeof k_backends[0]; i++) {
            int st = system(k_backends[i].probe);
            if (st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
                found = &k_backends[i];
                break;
            }
        }
        g_backend = found;
        g_probed  = 1;
    }
    return g_backend;
}

const char *ld_clip_backend(void)
{
    const backend_t *b = backend();
    return b ? b->name : NULL;
}

uint64_t ld_clip_sequence(void) { return 0; }

int ld_clip_get_text(char **out, size_t *len, size_t max)
{
    *out = NULL;
    *len = 0;
    const backend_t *b = backend();
    if (!b)
        return LD_ERR_NOTSUP;
    FILE *p = popen(b->get_cmd, "r");
    if (!p)
        return LD_ERR_IO;

    size_t cap = 4096, n = 0;
    char *buf = malloc(cap + 1);
    int r = buf ? LD_OK : LD_ERR_NOMEM;
    while (r == LD_OK) {
        if (n == cap) {
            if (cap > max) { r = LD_ERR_TOOBIG; break; }
            cap *= 2;
            char *nb = realloc(buf, cap + 1);
            if (!nb) { r = LD_ERR_NOMEM; break; }
            buf = nb;
        }
        size_t got = fread(buf + n, 1, cap - n, p);
        if (got == 0)
            break;
        n += got;
    }
    int st = pclose(p);
    if (r == LD_OK && n > max)
        r = LD_ERR_TOOBIG;
    if (r == LD_OK && n == 0)
        r = (st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 127) ? LD_ERR_NOTSUP : LD_ERR_NOTFOUND;
    if (r != LD_OK) {
        free(buf);
        return r;
    }
    /* CRLF → LF (Windows'tan kopyalanmış metin için de tutarlı hash) */
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '\r' && i + 1 < n && buf[i + 1] == '\n')
            continue;
        buf[j++] = buf[i];
    }
    buf[j] = '\0';
    *out = buf;
    *len = j;
    return LD_OK;
}

int ld_clip_set_text(const char *utf8, size_t len)
{
    const backend_t *b = backend();
    if (!b)
        return LD_ERR_NOTSUP;
    FILE *p = popen(b->set_cmd, "w");
    if (!p)
        return LD_ERR_IO;
    size_t w = fwrite(utf8, 1, len, p);
    int st = pclose(p);
    if (w != len || st == -1 || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
        return LD_ERR_IO;
    return LD_OK;
}
