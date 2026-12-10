/*
 * posix/sys.c — Zaman, rastgelelik, pthread, argv (Linux + macOS).
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "core/error.h"
#include "platform/platform.h"

uint64_t ld_time_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

void ld_sleep_ms(uint32_t ms)
{
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

#if defined(__APPLE__)
#include <stdlib.h> /* arc4random_buf */
int ld_random_bytes(void *buf, size_t len)
{
    arc4random_buf(buf, len);
    return LD_OK;
}
#else
int ld_random_bytes(void *buf, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return LD_ERR_IO;
    unsigned char *p = buf;
    while (len > 0) {
        ssize_t r = read(fd, p, len);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            close(fd);
            return LD_ERR_IO;
        }
        p += r;
        len -= (size_t)r;
    }
    close(fd);
    return LD_OK;
}
#endif

int ld_hostname(char *buf, size_t cap)
{
    if (cap == 0 || gethostname(buf, cap) != 0)
        return LD_ERR_IO;
    buf[cap - 1] = '\0';
    return LD_OK;
}

void ld_console_init(void) {}

char **ld_argv_utf8(int argc, char **argv)
{
    /* POSIX'te argv zaten (yerel ayar UTF-8 ise) UTF-8'dir; tek tip
     * serbest bırakma için kopyalanır. */
    char **out = calloc((size_t)argc + 1, sizeof *out);
    if (!out)
        return NULL;
    for (int i = 0; i < argc; i++) {
        out[i] = strdup(argv[i]);
        if (!out[i]) {
            ld_argv_free(i, out);
            return NULL;
        }
    }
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
    pthread_t       t;
    void          (*fn)(void *);
    void           *arg;
    pthread_mutex_t lk;       /* detached / done yarışı için */
    int             detached; /* ld_thread_detach çağrıldı */
    int             done;     /* fn döndü */
};

static void thread_free(ld_thread_t *t)
{
    pthread_mutex_destroy(&t->lk);
    free(t);
}

/* Ayrılmış (detached) bir iş parçacığının tanımlayıcısını, hangisi sonra
 * olursa (fn dönüşü ya da detach çağrısı) o serbest bırakır: sızıntı yok
 * (LeakSanitizer temiz), çift free yok. */
static void *thread_tramp(void *p)
{
    ld_thread_t *t = p;
    t->fn(t->arg);
    pthread_mutex_lock(&t->lk);
    int detached = t->detached;
    t->done      = 1;
    pthread_mutex_unlock(&t->lk);
    if (detached)
        thread_free(t);
    return NULL;
}

int ld_thread_start(ld_thread_t **out, void (*fn)(void *), void *arg)
{
    ld_thread_t *t = calloc(1, sizeof *t);
    if (!t)
        return LD_ERR_NOMEM;
    t->fn  = fn;
    t->arg = arg;
    if (pthread_mutex_init(&t->lk, NULL) != 0) {
        free(t);
        return LD_ERR_IO;
    }
    if (pthread_create(&t->t, NULL, thread_tramp, t) != 0) {
        thread_free(t);
        return LD_ERR_IO;
    }
    *out = t;
    return LD_OK;
}

void ld_thread_join(ld_thread_t *t)
{
    if (!t)
        return;
    pthread_join(t->t, NULL);
    thread_free(t);
}

struct ld_mutex {
    pthread_mutex_t m;
};

ld_mutex_t *ld_mutex_create(void)
{
    ld_mutex_t *m = malloc(sizeof *m);
    if (m && pthread_mutex_init(&m->m, NULL) != 0) {
        free(m);
        return NULL;
    }
    return m;
}

void ld_mutex_destroy(ld_mutex_t *m)
{
    if (!m)
        return;
    pthread_mutex_destroy(&m->m);
    free(m);
}

void ld_mutex_lock(ld_mutex_t *m) { pthread_mutex_lock(&m->m); }
void ld_mutex_unlock(ld_mutex_t *m) { pthread_mutex_unlock(&m->m); }

void ld_thread_detach(ld_thread_t *t)
{
    if (!t)
        return;
    pthread_detach(t->t);
    pthread_mutex_lock(&t->lk);
    int done    = t->done;
    t->detached = 1;
    pthread_mutex_unlock(&t->lk);
    if (done)
        thread_free(t); /* fn zaten döndü: tramp serbest bırakmayacak */
}

struct ld_cond {
    pthread_cond_t c;
};

ld_cond_t *ld_cond_create(void)
{
    ld_cond_t *c = malloc(sizeof *c);
    if (!c)
        return NULL;
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
#if !defined(__APPLE__)
    /* Duvar saati değişikliklerinden etkilenmemek için monoton saat. */
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
    int r = pthread_cond_init(&c->c, &attr);
    pthread_condattr_destroy(&attr);
    if (r != 0) {
        free(c);
        return NULL;
    }
    return c;
}

void ld_cond_destroy(ld_cond_t *c)
{
    if (!c)
        return;
    pthread_cond_destroy(&c->c);
    free(c);
}

int ld_cond_wait(ld_cond_t *c, ld_mutex_t *m, int timeout_ms)
{
    if (timeout_ms < 0)
        return pthread_cond_wait(&c->c, &m->m) == 0 ? LD_OK : LD_ERR_IO;

    struct timespec ts;
    int r;
#if defined(__APPLE__)
    /* macOS pthread_condattr_setclock sunmaz; göreli bekleme kullanılır. */
    ts.tv_sec  = timeout_ms / 1000;
    ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
    r = pthread_cond_timedwait_relative_np(&c->c, &m->m, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    r = pthread_cond_timedwait(&c->c, &m->m, &ts);
#endif
    if (r == 0)
        return LD_OK;
    return r == ETIMEDOUT ? LD_ERR_TIMEOUT : LD_ERR_IO;
}

void ld_cond_signal(ld_cond_t *c) { pthread_cond_signal(&c->c); }
void ld_cond_broadcast(ld_cond_t *c) { pthread_cond_broadcast(&c->c); }

/* ---- Temiz kapanış --------------------------------------------------- */

#include <signal.h>

static volatile sig_atomic_t g_shutdown = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_shutdown = 1; /* yalnız async-signal-safe işlem */
}

int ld_shutdown_install(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* SA_RESTART yok */
    if (sigaction(SIGINT, &sa, NULL) != 0 || sigaction(SIGTERM, &sa, NULL) != 0)
        return LD_ERR_IO;
    return LD_OK;
}

int ld_shutdown_requested(void) { return g_shutdown != 0; }

void ld_shutdown_request(void) { g_shutdown = 1; }

void ld_shutdown_done(void) {}
