/*
 * test_shutdown.c — GERÇEK Ctrl+C ile temiz kapanış (süreç düzeyinde).
 *
 * Test, `localdrop listen --yes` sürecini başlatır, ona yarım kalan bir
 * aktarım açar ve gerçek bir kesme gönderir:
 *   Windows: süreç kendi (gizli) konsolunda başlar; test o konsola
 *            AttachConsole ile bağlanıp GenerateConsoleCtrlEvent(CTRL_C)
 *            gönderir → SetConsoleCtrlHandler yolu sınanır.
 *   POSIX  : kill(pid, SIGINT) → sigaction yolu sınanır.
 * Beklenenler:
 *   - süreç kısa sürede ve 0 koduyla çıkar (30 sn'lik zaman aşımını beklemez)
 *   - yarım aktarımın gönderenine ERROR CANCELLED gelir
 *   - .ldpart dosyası silinir
 *   - ağa BYE gönderilir (pasif keşif LEFT görür, TIMEOUT değil)
 *
 * argv[1] = localdrop yürütülebilir dosyası, argv[2] = geçici klasör.
 */
#if !defined(_WIN32)
/* -std=c11 (uzantısız) glibc'de fork/kill/execl/waitpid'i gizler. */
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "net/conn.h"
#include "net/discovery.h"
#include "platform/platform.h"
#include "test_util.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define CHILD_NAME "sd-test-cocuk"
#define CHILD_PORT 47871

static char g_exe[1024], g_tmp[1024], g_dir[1200];

/* ---- Alt süreç ------------------------------------------------------- */

#if defined(_WIN32)
typedef HANDLE child_t;

static int child_spawn(child_t *c, DWORD *pid)
{
    char cmd[4096];
    snprintf(cmd, sizeof cmd, "\"%s\" listen --yes --name %s --port %d --dir \"%s\"", g_exe,
             CHILD_NAME, CHILD_PORT, g_dir);
    wchar_t wcmd[4096];
    if (!MultiByteToWideChar(CP_UTF8, 0, cmd, -1, wcmd, 4096))
        return 0;
    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb          = sizeof si;
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &pi))
        return 0;
    CloseHandle(pi.hThread);
    *c   = pi.hProcess;
    *pid = pi.dwProcessId;
    return 1;
}

/* Çocuğun konsoluna bağlan, Ctrl+C üret, ayrıl. Testin kendisi olayı
 * yok sayar (SetConsoleCtrlHandler(NULL, TRUE)). */
static int child_interrupt(child_t c, DWORD pid)
{
    (void)c;
    FreeConsole();
    if (!AttachConsole(pid))
        return 0;
    SetConsoleCtrlHandler(NULL, TRUE);
    BOOL ok = GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
    Sleep(50);
    FreeConsole();
    return ok != 0;
}

static int child_wait(child_t c, int ms, int *code)
{
    if (WaitForSingleObject(c, (DWORD)ms) != WAIT_OBJECT_0)
        return 0;
    DWORD ec = 1;
    GetExitCodeProcess(c, &ec);
    *code = (int)ec;
    return 1;
}

static void child_kill(child_t c)
{
    TerminateProcess(c, 99);
    WaitForSingleObject(c, 2000);
}
static void child_release(child_t c) { CloseHandle(c); }
typedef DWORD pid_type;
#else
typedef pid_t child_t;
typedef pid_t pid_type;

static int child_spawn(child_t *c, pid_type *pid)
{
    char port[16];
    snprintf(port, sizeof port, "%d", CHILD_PORT);
    pid_t p = fork();
    if (p < 0)
        return 0;
    if (p == 0) {
        execl(g_exe, g_exe, "listen", "--yes", "--name", CHILD_NAME, "--port", port, "--dir",
              g_dir, (char *)NULL);
        _exit(127);
    }
    *c = *pid = p;
    return 1;
}

static int child_interrupt(child_t c, pid_type pid)
{
    (void)pid;
    return kill(c, SIGINT) == 0;
}

static int child_wait(child_t c, int ms, int *code)
{
    uint64_t until = ld_time_ms() + (uint64_t)ms;
    for (;;) {
        int st;
        pid_t r = waitpid(c, &st, WNOHANG);
        if (r == c) {
            *code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
            return 1;
        }
        if (ld_time_ms() >= until)
            return 0;
        ld_sleep_ms(20);
    }
}

static void child_kill(child_t c)
{
    kill(c, SIGKILL);
    int st;
    waitpid(c, &st, 0);
}
static void child_release(child_t c) { (void)c; }
#endif

/* ---- Keşif gözlemcisi ------------------------------------------------ */

typedef struct {
    ld_mutex_t *lock;
    int         joined, left, timed_out;
} watch_t;

static void on_event(void *user, ld_peer_event_t ev, const ld_peer_t *p)
{
    watch_t *w = user;
    if (strcmp(p->name, CHILD_NAME) != 0)
        return;
    ld_mutex_lock(w->lock);
    if (ev == LD_PEER_JOINED) w->joined = 1;
    if (ev == LD_PEER_LEFT) w->left = 1;
    if (ev == LD_PEER_TIMEOUT) w->timed_out = 1;
    ld_mutex_unlock(w->lock);
}

static int watch_get(watch_t *w, int *field)
{
    ld_mutex_lock(w->lock);
    int v = *field;
    ld_mutex_unlock(w->lock);
    return v;
}

/* ---- Test ------------------------------------------------------------ */

static void test_ctrl_c_graceful(void)
{
    watch_t w;
    memset(&w, 0, sizeof w);
    w.lock = ld_mutex_create();
    ld_discovery_config_t dc;
    memset(&dc, 0, sizeof dc);
    ld_random_bytes(dc.device_id, sizeof dc.device_id);
    strcpy(dc.name, "sd-test-gozlemci");
    dc.passive  = 1;
    dc.on_event = on_event;
    dc.user     = &w;
    ld_discovery_t *disc = NULL;
    int have_disc = ld_discovery_start(&dc, &disc) == LD_OK;

    char part[1400];
    snprintf(part, sizeof part, "%s/yarim.bin.ldpart", g_dir);
    ld_file_remove(part);

    child_t child;
    pid_type pid;
    CHECK(child_spawn(&child, &pid));

    /* Çocuk dinlemeye başlayana dek bağlanmayı dene. */
    ld_conn_t c;
    ld_conn_init(&c, LD_INVALID_SOCKET, 5000);
    uint64_t until = ld_time_ms() + 10000;
    while (c.s == LD_INVALID_SOCKET && ld_time_ms() < until) {
        c.s = ld_tcp_connect("127.0.0.1", CHILD_PORT, 500, NULL);
        if (c.s == LD_INVALID_SOCKET)
            ld_sleep_ms(100);
    }
    CHECK(c.s != LD_INVALID_SOCKET);

    /* El sıkışma + META + tek parça: aktarım yarım kalır. */
    ld_discovery_msg_t m;
    memset(&m, 0, sizeof m);
    m.kind = LD_DISC_ANNOUNCE;
    m.name_len = 1;
    m.name[0]  = 'g';
    uint8_t buf[LD_FILE_META_FIXED + 64];
    size_t n = ld_discovery_encode(buf, sizeof buf, &m);
    ld_conn_send(&c, LD_PKT_DISCOVERY, buf, n, NULL, 0, NULL);
    ld_header_t h;
    const uint8_t *p;
    CHECK_EQ_INT(ld_conn_recv(&c, &h, &p, 5000), LD_OK);
    ld_file_meta_t meta;
    memset(&meta, 0, sizeof meta);
    meta.transfer_id = 77;
    meta.file_size   = 8u * 65536u;
    meta.chunk_size  = 65536;
    meta.chunk_count = 8;
    strcpy(meta.name, "yarim.bin");
    meta.name_len = 9;
    n = ld_file_meta_encode(buf, sizeof buf, &meta);
    ld_conn_send(&c, LD_PKT_FILE_META, buf, n, NULL, 0, NULL);
    CHECK_EQ_INT(ld_conn_recv(&c, &h, &p, 5000), LD_OK);
    CHECK_EQ_INT(h.type, LD_PKT_ACK);
    static uint8_t chunk[65536];
    uint8_t pre[LD_FILE_CHUNK_FIXED];
    ld_file_chunk_encode_prefix(pre, 77, 0);
    ld_conn_send(&c, LD_PKT_FILE_CHUNK, pre, sizeof pre, chunk, sizeof chunk, NULL);
    until = ld_time_ms() + 3000;
    while (!ld_path_exists(part) && ld_time_ms() < until)
        ld_sleep_ms(20);
    CHECK(ld_path_exists(part));

    /* Keşfin çocuğu görmesini bekle (BYE'yi ayırt edebilmek için). */
    until = ld_time_ms() + 6000;
    while (have_disc && !watch_get(&w, &w.joined) && ld_time_ms() < until)
        ld_sleep_ms(50);

    /* Gerçek Ctrl+C */
    uint64_t t0 = ld_time_ms();
    CHECK(child_interrupt(child, pid));
    int code = -1;
    int exited = child_wait(child, 5000, &code);
    uint64_t dt = ld_time_ms() - t0;
    if (!exited)
        child_kill(child);
    child_release(child);

    /* Gönderen tarafı: ERROR CANCELLED (ya da en azından kapanan bağlantı). */
    int got_cancel = 0;
    while (ld_conn_recv(&c, &h, &p, 2000) == LD_OK) {
        ld_error_msg_t e;
        if (h.type == LD_PKT_ERROR && ld_error_decode(p, h.payload_len, &e) == LD_OK &&
            e.code == LD_E_CANCELLED)
            got_cancel = 1;
    }
    ld_conn_close(&c);

    until = ld_time_ms() + 2000;
    while (have_disc && !watch_get(&w, &w.left) && ld_time_ms() < until)
        ld_sleep_ms(50);

    printf("  çıkış: %s, kod %d, %llu ms; CANCELLED=%d; keşif: katıldı=%d ayrıldı(BYE)=%d\n",
           exited ? "evet" : "HAYIR", code, (unsigned long long)dt, got_cancel,
           watch_get(&w, &w.joined), watch_get(&w, &w.left));
    CHECK(exited);
    CHECK_EQ_INT(code, 0);
    CHECK(dt < 3000);
    CHECK(got_cancel);
    CHECK(!ld_path_exists(part));
    if (have_disc && watch_get(&w, &w.joined)) {
        CHECK(watch_get(&w, &w.left));       /* BYE alındı */
        CHECK(!watch_get(&w, &w.timed_out)); /* zaman aşımıyla değil */
    }

    ld_discovery_stop(disc);
    ld_mutex_destroy(w.lock);
}

int main(int argc, char **argv)
{
    char **uargv = ld_argv_utf8(argc, argv);
    if (!uargv || argc < 3) {
        fprintf(stderr, "kullanım: test_shutdown <localdrop> <geçici-klasör>\n");
        ld_argv_free(argc, uargv);
        return TEST_SKIP_CODE;
    }
    snprintf(g_exe, sizeof g_exe, "%s", uargv[1]);
    snprintf(g_tmp, sizeof g_tmp, "%s", uargv[2]);
    ld_argv_free(argc, uargv);
    snprintf(g_dir, sizeof g_dir, "%s/sd_dl", g_tmp);
    ld_mkdir(g_tmp);
    ld_mkdir(g_dir);
    if (ld_net_init() != LD_OK)
        return 1;

    RUN(test_ctrl_c_graceful);

    ld_net_shutdown();
    return TEST_EXIT();
}
