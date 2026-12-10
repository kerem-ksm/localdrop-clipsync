/*
 * win32/sys.c — Zaman, rastgelelik, iş parçacıkları, konsol, argv.
 */
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <process.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"
#include "win32_util.h"

uint64_t ld_time_ms(void) { return (uint64_t)GetTickCount64(); }

void ld_sleep_ms(uint32_t ms) { Sleep(ms); }

int ld_random_bytes(void *buf, size_t len)
{
    if (len > ULONG_MAX)
        return LD_ERR_ARG;
    NTSTATUS st = BCryptGenRandom(NULL, (PUCHAR)buf, (ULONG)len,
                                  BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return BCRYPT_SUCCESS(st) ? LD_OK : LD_ERR_IO;
}

int ld_hostname(char *buf, size_t cap)
{
    wchar_t w[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
    if (cap == 0 || !GetComputerNameW(w, &n))
        return LD_ERR_IO;
    int r = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, (int)(cap > INT_MAX ? INT_MAX : cap),
                                NULL, NULL);
    return r > 0 ? LD_OK : LD_ERR_IO;
}

void ld_console_init(void)
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
}

char **ld_argv_utf8(int argc, char **argv)
{
    (void)argv;
    int wargc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv)
        return NULL;
    if (wargc != argc) {
        LocalFree(wargv);
        return NULL;
    }
    char **out = calloc((size_t)argc + 1, sizeof *out);
    if (!out) {
        LocalFree(wargv);
        return NULL;
    }
    for (int i = 0; i < argc; i++) {
        out[i] = ld_win_to_utf8(wargv[i]);
        if (!out[i]) {
            ld_argv_free(i, out);
            LocalFree(wargv);
            return NULL;
        }
    }
    LocalFree(wargv);
    return out;
}

void ld_argv_free(int argc, char **argv)
{
    if (!argv)
        return;
    for (int i = 0; i < argc; i++)
        free(argv[i]);
    free(argv);
}

/* ---- İş parçacıkları ------------------------------------------------- */

struct ld_thread {
    HANDLE h;
    void (*fn)(void *);
    void *arg;
};

static unsigned __stdcall thread_tramp(void *p)
{
    ld_thread_t *t = (ld_thread_t *)p;
    t->fn(t->arg);
    return 0;
}

int ld_thread_start(ld_thread_t **out, void (*fn)(void *), void *arg)
{
    ld_thread_t *t = calloc(1, sizeof *t);
    if (!t)
        return LD_ERR_NOMEM;
    t->fn  = fn;
    t->arg = arg;
    uintptr_t h = _beginthreadex(NULL, 0, thread_tramp, t, 0, NULL);
    if (h == 0) {
        free(t);
        return LD_ERR_IO;
    }
    t->h = (HANDLE)h;
    *out = t;
    return LD_OK;
}

void ld_thread_join(ld_thread_t *t)
{
    if (!t)
        return;
    WaitForSingleObject(t->h, INFINITE);
    CloseHandle(t->h);
    free(t);
}

void ld_thread_detach(ld_thread_t *t)
{
    if (!t)
        return;
    /* Tutamacı kapatmak iş parçacığını durdurmaz; t yapısı süreç sonuna
     * kadar iş parçacığı tarafından kullanılabileceği için serbest
     * bırakılmaz (tek seferlik, küçük). */
    CloseHandle(t->h);
    t->h = NULL;
}

struct ld_mutex {
    SRWLOCK lock;
};

ld_mutex_t *ld_mutex_create(void)
{
    ld_mutex_t *m = malloc(sizeof *m);
    if (m)
        InitializeSRWLock(&m->lock);
    return m;
}

void ld_mutex_destroy(ld_mutex_t *m) { free(m); }
void ld_mutex_lock(ld_mutex_t *m) { AcquireSRWLockExclusive(&m->lock); }
void ld_mutex_unlock(ld_mutex_t *m) { ReleaseSRWLockExclusive(&m->lock); }

struct ld_cond {
    CONDITION_VARIABLE cv;
};

ld_cond_t *ld_cond_create(void)
{
    ld_cond_t *c = malloc(sizeof *c);
    if (c)
        InitializeConditionVariable(&c->cv);
    return c;
}

void ld_cond_destroy(ld_cond_t *c) { free(c); }

int ld_cond_wait(ld_cond_t *c, ld_mutex_t *m, int timeout_ms)
{
    DWORD ms = timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms;
    if (SleepConditionVariableSRW(&c->cv, &m->lock, ms, 0))
        return LD_OK;
    return GetLastError() == ERROR_TIMEOUT ? LD_ERR_TIMEOUT : LD_ERR_IO;
}

void ld_cond_signal(ld_cond_t *c) { WakeConditionVariable(&c->cv); }
void ld_cond_broadcast(ld_cond_t *c) { WakeAllConditionVariable(&c->cv); }

/* ---- Temiz kapanış --------------------------------------------------- */

static volatile LONG g_shutdown = 0;
static HANDLE        g_done_event = NULL;

static BOOL WINAPI console_ctrl(DWORD type)
{
    InterlockedExchange(&g_shutdown, 1);
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        return TRUE; /* işlendi: süreç sonlandırılmaz, ana döngü temizler */
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        /* İşleyici döndüğünde süreç öldürülür (sistem ~5 sn tanır):
         * ana iş parçacığı temizliği (BYE dahil) bitirene dek bekle. */
        if (g_done_event)
            WaitForSingleObject(g_done_event, 4000);
        return TRUE;
    default:
        return FALSE;
    }
}

int ld_shutdown_install(void)
{
    if (!g_done_event)
        g_done_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    /* "Ctrl+C'yi yok say" özniteliği üst süreçten kalıtılmış olabilir
     * (ör. CREATE_NEW_PROCESS_GROUP, bazı kabuklar): normal işlemeye döndür. */
    SetConsoleCtrlHandler(NULL, FALSE);
    return SetConsoleCtrlHandler(console_ctrl, TRUE) ? LD_OK : LD_ERR_IO;
}

int ld_shutdown_requested(void)
{
    return InterlockedCompareExchange(&g_shutdown, 0, 0) != 0;
}

void ld_shutdown_request(void)
{
    InterlockedExchange(&g_shutdown, 1);
}

void ld_shutdown_done(void)
{
    if (g_done_event)
        SetEvent(g_done_event);
}
