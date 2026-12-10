#include "server.h"

#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"
#include "util/queue.h"

#define POLL_MS 200 /* durdurma bayrağının kontrol sıklığı */

typedef struct {
    ld_socket_t s;
    char        ip[LD_IP_STRLEN];
} job_t;

struct ld_server {
    ld_server_config_t cfg;
    ld_cancel_t        user_cancel; /* çağıranın kendi iptal kancası (varsa) */
    char               bind_ip[LD_IP_STRLEN];
    ld_socket_t        ls;
    uint16_t           port;

    ld_queue_t  *jobs;
    ld_thread_t *acceptor;
    ld_thread_t *workers[LD_SERVER_MAX_WORKERS];
    int          nworkers;

    /* lock: stop + active[] — kapanış yarışlarının tek kaynağı */
    ld_mutex_t  *lock;
    int          stop;
    ld_socket_t  active[LD_SERVER_MAX_WORKERS];
};

static int is_stopping(ld_server_t *s)
{
    ld_mutex_lock(s->lock);
    int v = s->stop;
    ld_mutex_unlock(s->lock);
    return v;
}

/* Etkin aktarımların iptal kancası: shutdown() Windows'ta select()'i
 * uyandırmadığı için asıl kesme mekanizması budur (bkz. conn.c). */
static int server_cancelled(void *ctx)
{
    ld_server_t *s = ctx;
    if (is_stopping(s))
        return 1;
    return s->user_cancel.fn ? s->user_cancel.fn(s->user_cancel.ctx) : 0;
}

/* ---- Kabul iş parçacığı ---------------------------------------------- */

static void acceptor_main(void *arg)
{
    ld_server_t *s = arg;
    while (!is_stopping(s)) {
        if (ld_sock_wait(s->ls, 0, POLL_MS) != 1)
            continue;
        job_t *j = malloc(sizeof *j);
        if (!j)
            continue;
        j->s = ld_tcp_accept(s->ls, j->ip, NULL);
        if (j->s == LD_INVALID_SOCKET) {
            free(j);
            continue;
        }
        /* Kuyruk doluysa bekle ama durdurmayı kaçırma. */
        int r;
        while ((r = ld_queue_push(s->jobs, j, POLL_MS)) == LD_ERR_TIMEOUT && !is_stopping(s)) {
        }
        if (r != LD_OK) {
            ld_sock_close(j->s);
            free(j);
        }
    }
}

/* ---- İşçi iş parçacıkları -------------------------------------------- */

typedef struct {
    ld_server_t *srv;
    int          slot;
} worker_arg_t;

static void worker_main(void *arg)
{
    worker_arg_t *wa = arg;
    ld_server_t  *s  = wa->srv;
    const int     slot = wa->slot;
    free(wa);

    void *item;
    while (ld_queue_pop(s->jobs, &item, -1) == LD_OK) {
        job_t *j = item;

        /* Kayıt ve durdurma kontrolü AYNI kilit altında: stop() bu soketi ya
         * görüp shutdown eder ya da biz stop'u görüp hiç hizmet vermeyiz. */
        ld_mutex_lock(s->lock);
        int serve = !s->stop;
        if (serve)
            s->active[slot] = j->s;
        ld_mutex_unlock(s->lock);

        if (serve)
            ld_transfer_serve_conn(j->s, j->ip, &s->cfg.recv);

        /* Önce kayıttan düş, SONRA kapat: stop() asla kapatılmış (ve belki
         * yeniden kullanılmış) bir tutamaca shutdown uygulamaz. */
        ld_mutex_lock(s->lock);
        s->active[slot] = LD_INVALID_SOCKET;
        ld_mutex_unlock(s->lock);
        ld_sock_close(j->s);
        free(j);
    }
}

/* ---- Genel API ------------------------------------------------------- */

static void destroy(ld_server_t *s)
{
    ld_queue_destroy(s->jobs);
    ld_mutex_destroy(s->lock);
    ld_sock_close(s->ls);
    free(s);
}

int ld_server_start(const ld_server_config_t *cfg, ld_server_t **out)
{
    if (!cfg || !out || !cfg->recv.self || !cfg->recv.dir)
        return LD_ERR_ARG;
    int nw = cfg->workers > 0 ? cfg->workers : LD_SERVER_DEFAULT_WORKERS;
    if (nw > LD_SERVER_MAX_WORKERS)
        return LD_ERR_ARG;

    ld_server_t *s = calloc(1, sizeof *s);
    if (!s)
        return LD_ERR_NOMEM;
    s->cfg = *cfg;
    s->ls  = LD_INVALID_SOCKET;
    s->user_cancel      = cfg->recv.cancel;
    s->cfg.recv.cancel.fn  = server_cancelled;
    s->cfg.recv.cancel.ctx = s;
    if (cfg->bind_ip) {
        strncpy(s->bind_ip, cfg->bind_ip, LD_IP_STRLEN - 1);
        s->cfg.bind_ip = s->bind_ip;
    }
    for (int i = 0; i < LD_SERVER_MAX_WORKERS; i++)
        s->active[i] = LD_INVALID_SOCKET;

    s->lock = ld_mutex_create();
    s->jobs = ld_queue_create((size_t)(cfg->queue_len > 0 ? cfg->queue_len : 2 * nw));
    s->ls   = ld_tcp_listen(s->cfg.bind_ip, cfg->port, 16, &s->port);
    if (!s->lock || !s->jobs || s->ls == LD_INVALID_SOCKET) {
        int r = s->ls == LD_INVALID_SOCKET ? LD_ERR_IO : LD_ERR_NOMEM;
        destroy(s);
        return r;
    }

    for (int i = 0; i < nw; i++) {
        worker_arg_t *wa = malloc(sizeof *wa);
        if (!wa)
            break;
        wa->srv  = s; /* iş parçacığı başlamadan ÖNCE doldurulur */
        wa->slot = i;
        if (ld_thread_start(&s->workers[i], worker_main, wa) != LD_OK) {
            free(wa);
            break;
        }
        s->nworkers++;
    }
    if (s->nworkers != nw || ld_thread_start(&s->acceptor, acceptor_main, s) != LD_OK) {
        s->acceptor = NULL;
        ld_server_stop(s);
        return LD_ERR_IO;
    }
    *out = s;
    return LD_OK;
}

uint16_t ld_server_port(const ld_server_t *s) { return s->port; }

int ld_server_active(ld_server_t *s)
{
    int n = 0;
    ld_mutex_lock(s->lock);
    for (int i = 0; i < s->nworkers; i++)
        if (s->active[i] != LD_INVALID_SOCKET)
            n++;
    ld_mutex_unlock(s->lock);
    return n;
}

void ld_server_stop(ld_server_t *s)
{
    if (!s)
        return;

    /* 1) Bayrağı kaldır ve etkin bağlantıları kes (aynı kilit altında). */
    ld_mutex_lock(s->lock);
    s->stop = 1;
    for (int i = 0; i < s->nworkers; i++)
        if (s->active[i] != LD_INVALID_SOCKET)
            ld_sock_shutdown(s->active[i]);
    ld_mutex_unlock(s->lock);

    /* 2) Yeni kabul yok. */
    ld_thread_join(s->acceptor);

    /* 3) Kuyruğu kapat: işçiler kalan işleri (hizmet vermeden) kapatıp çıkar. */
    ld_queue_close(s->jobs);
    for (int i = 0; i < s->nworkers; i++)
        ld_thread_join(s->workers[i]);

    destroy(s);
}
