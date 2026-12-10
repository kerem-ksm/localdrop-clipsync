/*
 * test_clipboard.c — Sistem panosu (platform katmanı).
 *
 * Kullanıcının gerçek panosuna yazdığı için İSTEĞE BAĞLIDIR:
 *   LD_TEST_CLIPBOARD=1 ctest -R clipboard
 * Aksi halde 77 (SKIP) döner. Çalıştığında önceki pano metnini saklar ve
 * test sonunda geri yükler.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"
#include "test_util.h"

static void test_roundtrip(void)
{
    /* Türkçe + emoji (UTF-16 vekil çifti) + LF satır sonları */
    const char *txt = "Merhaba\nDünya: ğüşiöç ĞÜŞİÖÇ 🚀\n\tson satır";
    CHECK_EQ_INT(ld_clip_set_text(txt, strlen(txt)), LD_OK);

    char *got = NULL;
    size_t n = 0;
    CHECK_EQ_INT(ld_clip_get_text(&got, &n, 1 << 20), LD_OK);
    CHECK_EQ_INT((int)n, (int)strlen(txt));
    if (got && n == strlen(txt))
        CHECK_MEM(got, txt, n); /* LF → (CRLF) → LF kayıpsız */
    free(got);
}

static void test_crlf_normalized(void)
{
    const char *txt = "a\r\nb\nc";
    CHECK_EQ_INT(ld_clip_set_text(txt, strlen(txt)), LD_OK);
    char *got = NULL;
    size_t n = 0;
    CHECK_EQ_INT(ld_clip_get_text(&got, &n, 1024), LD_OK);
    CHECK(got && !strcmp(got, "a\nb\nc"));
    free(got);
}

static void test_limits_and_sequence(void)
{
    uint64_t s0 = ld_clip_sequence();
    const char *txt = "0123456789";
    CHECK_EQ_INT(ld_clip_set_text(txt, 10), LD_OK);
    uint64_t s1 = ld_clip_sequence();
    if (s0 != 0 || s1 != 0) /* sayaç destekleniyorsa değişmiş olmalı */
        CHECK(s1 != s0);

    char *got = NULL;
    size_t n = 0;
    CHECK_EQ_INT(ld_clip_get_text(&got, &n, 9), LD_ERR_TOOBIG);
    CHECK(got == NULL);
    CHECK_EQ_INT(ld_clip_get_text(&got, &n, 10), LD_OK);
    free(got);
}

int main(void)
{
    const char *en = getenv("LD_TEST_CLIPBOARD");
    if (!en || strcmp(en, "1") != 0) {
        printf("atlandı: gerçek panoyu değiştirir (LD_TEST_CLIPBOARD=1 ile çalıştırın)\n");
        return TEST_SKIP_CODE;
    }
    if (!ld_clip_backend()) {
        printf("atlandı: pano arka ucu yok (xclip/xsel/wl-clipboard kurulu değil)\n");
        return TEST_SKIP_CODE;
    }
    printf("arka uç: %s\n", ld_clip_backend());

    char *saved = NULL;
    size_t saved_len = 0;
    int had = ld_clip_get_text(&saved, &saved_len, 64u << 20) == LD_OK;

    RUN(test_roundtrip);
    RUN(test_crlf_normalized);
    RUN(test_limits_and_sequence);

    if (had)
        ld_clip_set_text(saved, saved_len);
    free(saved);
    return TEST_EXIT();
}
