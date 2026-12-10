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
