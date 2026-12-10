/*
 * test_clip_dedup.c — ClipSync döngü önleme (dedup) birim testleri ve
 * CLIPBOARD kodeki. Ağ ve gerçek pano yok: iki düğüm bellekte simüle edilir.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clipboard/dedup.h"
#include "core/error.h"
#include "core/sha256.h"
#include "test_util.h"

static const uint8_t ID_A[16] = { 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8,
                                  0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xA0 };
static const uint8_t ID_B[16] = { 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8,
                                  0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xB0 };

static ld_clipboard_t make_remote(const uint8_t origin[16], uint64_t id, const char *txt)
{
    ld_clipboard_t m;
    memset(&m, 0, sizeof m);
    m.clip_id = id;
    memcpy(m.origin_id, origin, 16);
    m.format   = LD_CLIP_FMT_TEXT_UTF8;
    m.data     = (const uint8_t *)txt;
    m.data_len = strlen(txt);
    ld_sha256(m.data, m.data_len, m.sha256);
    return m;
}

static void test_codec(void)
{
    const char *txt = "pano ✓";
    ld_clipboard_t m = make_remote(ID_A, 0x0102030405060708ull, txt);
    uint8_t buf[LD_CLIPBOARD_FIXED + 32];
    CHECK_EQ_INT((int)ld_clipboard_encode_prefix(buf, sizeof buf, &m), (int)LD_CLIPBOARD_FIXED);
    CHECK_EQ_INT((int)ld_clipboard_encode_prefix(buf, 59, &m), 0);
    CHECK_EQ_INT(buf[0], 0x01); /* big-endian */
    CHECK_EQ_INT(buf[7], 0x08);
    memcpy(buf + LD_CLIPBOARD_FIXED, txt, m.data_len);

    ld_clipboard_t d;
    CHECK_EQ_INT(ld_clipboard_decode(buf, LD_CLIPBOARD_FIXED + m.data_len, &d), LD_OK);
    CHECK(d.clip_id == m.clip_id);
    CHECK_MEM(d.origin_id, ID_A, 16);
    CHECK_EQ_INT(d.format, LD_CLIP_FMT_TEXT_UTF8);
    CHECK_MEM(d.sha256, m.sha256, 32);
    CHECK_EQ_INT((int)d.data_len, (int)m.data_len);
    CHECK(d.data == buf + LD_CLIPBOARD_FIXED); /* kopyasız */

    CHECK_EQ_INT(ld_clipboard_decode(buf, 59, &d), LD_ERR_PROTO);
    buf[26] = 1; /* reserved */
    CHECK_EQ_INT(ld_clipboard_decode(buf, LD_CLIPBOARD_FIXED, &d), LD_ERR_PROTO);
    buf[26] = 0;
    buf[24] = 9; /* bilinmeyen format */
    CHECK_EQ_INT(ld_clipboard_decode(buf, LD_CLIPBOARD_FIXED, &d), LD_ERR_PROTO);
}

static void test_local_filters(void)
{
    ld_clip_dedup_t d;
    ld_clip_dedup_init(&d, ID_A, 1);
    ld_clipboard_t out;

    CHECK_EQ_INT(ld_clip_dedup_local(&d, (const uint8_t *)"", 0, 1000, &out), LD_CLIP_SKIP_EMPTY);
    CHECK_EQ_INT(ld_clip_dedup_local(&d, (const uint8_t *)"merhaba", 7, 1000, &out), LD_CLIP_SEND);
    CHECK(out.clip_id == 1);
    CHECK_MEM(out.origin_id, ID_A, 16);
    /* değişmemiş içerik (bir saat sonra bile) gönderilmez */
    CHECK_EQ_INT(ld_clip_dedup_local(&d, (const uint8_t *)"merhaba", 7, 3600000, &out), LD_CLIP_SKIP_SAME);
    CHECK(d.last_ms == 1000); /* zaman damgası son senkronizasyonda kalır */

    /* hız sınırı: durum değişmez, sonraki yoklamada aynı içerik gider */
    CHECK_EQ_INT(ld_clip_dedup_local(&d, (const uint8_t *)"yeni", 4, 1000 + 10, &out), LD_CLIP_SKIP_RATE);
    CHECK_EQ_INT(ld_clip_dedup_local(&d, (const uint8_t *)"yeni", 4, 1000 + LD_CLIP_MIN_INTERVAL_MS, &out), LD_CLIP_SEND);
    CHECK(out.clip_id == 2);

    /* 1 MiB sınırı: tam sınır geçer, bir bayt fazlası geçmez */
    size_t big = LD_CLIP_MAX_BYTES + 1;
    uint8_t *buf = malloc(big);
    memset(buf, 'x', big);
    CHECK_EQ_INT(ld_clip_dedup_local(&d, buf, big, 5000, &out), LD_CLIP_SKIP_TOOBIG);
    CHECK_EQ_INT(ld_clip_dedup_local(&d, buf, big - 1, 5000, &out), LD_CLIP_SEND);
    free(buf);

    /* geçersiz UTF-8 ve gömülü NUL */
    CHECK_EQ_INT(ld_clip_dedup_local(&d, (const uint8_t *)"\xC3\x28", 2, 9000, &out), LD_CLIP_DROP_FORMAT);
    CHECK_EQ_INT(ld_clip_dedup_local(&d, (const uint8_t *)"a\0b", 3, 9000, &out), LD_CLIP_DROP_FORMAT);
}

static void test_remote_filters(void)
{
    ld_clip_dedup_t d;
    ld_clip_dedup_init(&d, ID_A, 1);

    ld_clipboard_t self = make_remote(ID_A, 7, "benim");
    CHECK_EQ_INT(ld_clip_dedup_remote(&d, &self, 100), LD_CLIP_DROP_SELF);

    ld_clipboard_t m = make_remote(ID_B, 1, "uzaktan");
    CHECK_EQ_INT(ld_clip_dedup_remote(&d, &m, 100), LD_CLIP_APPLY);
    CHECK(d.last_ms == 100);
    CHECK_EQ_INT(ld_clip_dedup_remote(&d, &m, 200), LD_CLIP_DROP_DUP);

    ld_clipboard_t bad = make_remote(ID_B, 2, "bozuk");
    bad.sha256[0] ^= 0xFF;
    CHECK_EQ_INT(ld_clip_dedup_remote(&d, &bad, 300), LD_CLIP_DROP_BADHASH);

    ld_clipboard_t empty = make_remote(ID_B, 3, "");
    CHECK_EQ_INT(ld_clip_dedup_remote(&d, &empty, 300), LD_CLIP_SKIP_EMPTY);

    ld_clipboard_t png = make_remote(ID_B, 4, "PNG");
    png.format = LD_CLIP_FMT_IMAGE_PNG;
    CHECK_EQ_INT(ld_clip_dedup_remote(&d, &png, 300), LD_CLIP_DROP_FORMAT);

    /* farklı clip_id ama aynı içerik → yazmaya gerek yok */
    ld_clipboard_t same = make_remote(ID_B, 5, "uzaktan");
    CHECK_EQ_INT(ld_clip_dedup_remote(&d, &same, 400), LD_CLIP_SKIP_SAME);

    /* uygulanan içerik yerelde "değişiklik" olarak görülünce yankılanmaz */
    ld_clipboard_t out;
    CHECK_EQ_INT(ld_clip_dedup_local(&d, (const uint8_t *)"uzaktan", 7, 500, &out), LD_CLIP_SKIP_SAME);

    /* halka taşınca en eski kayıt unutulur (sınırlı bellek) */
    for (uint64_t i = 100; i < 100 + LD_CLIP_RECENT; i++) {
        char t[32];
        snprintf(t, sizeof t, "m%u", (unsigned)i);
        ld_clipboard_t x = make_remote(ID_B, i, t);
        ld_clip_dedup_remote(&d, &x, 1000);
    }
    CHECK_EQ_INT((int)d.recent_n, LD_CLIP_RECENT);
    ld_clipboard_t again = make_remote(ID_B, 1, "uzaktan-yeni");
    CHECK_EQ_INT(ld_clip_dedup_remote(&d, &again, 2000), LD_CLIP_APPLY);
}

/* ---- İki düğümlü ping-pong simülasyonu -------------------------------- */

typedef struct {
    ld_clip_dedup_t d;
    char            clip[64];  /* simüle edilmiş sistem panosu */
    char            seen[64];  /* izleyicinin son okuduğu */
} node_t;

typedef struct {
    ld_clipboard_t m;
    char           text[64];
    int            to; /* 0 = A, 1 = B */
} msg_t;

static msg_t g_q[256];
static int   g_qn;

/* İzleyici: pano içeriği son okumadan farklıysa yerel değişiklik say. */
static void watch(node_t *n, int self_idx, uint64_t now)
{
    if (!strcmp(n->clip, n->seen))
        return;
    ld_clipboard_t out;
    ld_clip_verdict_t v =
        ld_clip_dedup_local(&n->d, (const uint8_t *)n->clip, strlen(n->clip), now, &out);
    if (v == LD_CLIP_SKIP_RATE)
        return; /* seen güncellenmez: sonra yeniden denenir */
    snprintf(n->seen, sizeof n->seen, "%s", n->clip);
    if (v == LD_CLIP_SEND) {
        msg_t *q = &g_q[g_qn++];
        q->m = out;
        snprintf(q->text, sizeof q->text, "%s", n->clip);
        q->m.data = (const uint8_t *)q->text;
        q->to = !self_idx;
    }
}

static int run_sim(node_t nodes[2], uint64_t *now, int max_steps)
{
    int sent = 0;
    for (int step = 0; step < max_steps; step++) {
        *now += 50;
        int before = g_qn;
        watch(&nodes[0], 0, *now);
        watch(&nodes[1], 1, *now);
        sent += g_qn - before;
        /* teslim et */
        int n = g_qn;
        g_qn = 0;
        msg_t local[256];
        memcpy(local, g_q, sizeof(msg_t) * (size_t)n);
        for (int i = 0; i < n; i++) {
            local[i].m.data = (const uint8_t *)local[i].text;
            node_t *dst = &nodes[local[i].to];
            if (ld_clip_dedup_remote(&dst->d, &local[i].m, *now) == LD_CLIP_APPLY)
                snprintf(dst->clip, sizeof dst->clip, "%s", local[i].text);
        }
    }
    return sent;
}

static void test_two_node_no_ping_pong(void)
{
    node_t n[2];
    memset(n, 0, sizeof n);
    ld_clip_dedup_init(&n[0].d, ID_A, 1);
    ld_clip_dedup_init(&n[1].d, ID_B, 1);
    uint64_t now = 10000;
    g_qn = 0;

    /* A kopyalar: tam bir mesaj gider, B uygular, kimse geri yollamaz. */
    snprintf(n[0].clip, sizeof n[0].clip, "ilk metin");
    int sent = run_sim(n, &now, 50);
    CHECK_EQ_INT(sent, 1);
    CHECK(!strcmp(n[1].clip, "ilk metin"));

    /* B kopyalar: yine yalnız bir mesaj. */
    now += 1000;
    snprintf(n[1].clip, sizeof n[1].clip, "ikinci");
    sent = run_sim(n, &now, 50);
    CHECK_EQ_INT(sent, 1);
    CHECK(!strcmp(n[0].clip, "ikinci"));

    /* Aynı anda farklı kopyalama (çakışma): sınırlı mesaj, sonra sessizlik. */
    now += 1000;
    snprintf(n[0].clip, sizeof n[0].clip, "A-cakisma");
    snprintf(n[1].clip, sizeof n[1].clip, "B-cakisma");
    sent = run_sim(n, &now, 50);
    CHECK(sent <= 2);
    int quiet = run_sim(n, &now, 200); /* 10 sn daha: hiç trafik olmamalı */
    CHECK_EQ_INT(quiet, 0);
}

int main(void)
{
    RUN(test_codec);
    RUN(test_local_filters);
    RUN(test_remote_filters);
    RUN(test_two_node_no_ping_pong);
    return TEST_EXIT();
}
