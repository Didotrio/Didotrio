/*
 * deadlock.c - Bekleme grafiği (Wait-for Graph) tabanlı kilitlenme tespiti.
 *
 * Tasarım kuralları:
 *   - Dedektör YALNIZCA atomik durum alanlarını okur (state, waiting_buffer,
 *     progress, buffers[].lock_owner). Tamponların count/head/tail alanlarına
 *     dokunmaz ve tampon mutex'lerini ASLA kilitlemez.
 *   - Yanlış alarmı önlemek için yalnızca döngü bulunması yetmez: döngüdeki
 *     iş parçacıklarının ulaşabildiği tüm komşular da bloke olmalı ve
 *     döngüdeki iş parçacıklarının progress değeri DEADLOCK_CONFIRM_SCANS
 *     ardışık tarama boyunca değişmemiş olmalıdır.
 *   - Tespit edildiğinde log_event(LOG_DEADLOCK), deadlock_count++,
 *     last_deadlock kaydı ve atomic_store(&sim->running, 0) ile temiz kapanış
 *     tetiklenir (exit veya pthread_cancel kullanılmaz).
 */

#include "utils.h"

#include <stdarg.h>
#include <string.h>

/* ====================================================================
 * Bekleme grafiği (Wait-for Graph) kurulumu
 * ==================================================================== */

void deadlock_build_wfg(Simulation *sim, WaitForGraph *g)
{
    if (g == NULL)
        return;
    memset(g, 0, sizeof *g);

    if (sim == NULL)
        return;

    int n = sim->config.thread_count;
    if (n < 0)
        n = 0;
    if (n > MAX_THREADS)
        n = MAX_THREADS;
    g->n = n;

    ThreadState states[MAX_THREADS];
    int waiting[MAX_THREADS];
    for (int i = 0; i < n; i++) {
        states[i]  = (ThreadState)atomic_load(&sim->threads[i].state);
        waiting[i] = atomic_load(&sim->threads[i].waiting_buffer);
    }

    for (int i = 0; i < n; i++) {
        ThreadState st = states[i];
        int b = waiting[i];

        /* Beklemeden çıkış anında waiting_buffer geçici olarak -1 olabilir */
        if (b < 0 || b >= sim->config.buffer_count)
            continue;

        if (st == STATE_WAIT_LOCK) {
            g->blocked[i] = 1;
            int owner = atomic_load(&sim->buffers[b].lock_owner);
            if (owner >= 0 && owner < n)
                g->adj[i][owner] = 1;
        } else if (st == STATE_WAIT_FULL) {
            g->blocked[i] = 1;
            for (int j = 0; j < n; j++) {
                if (j != i && states[j] != STATE_FINISHED &&
                    sim->config.threads[j].input_buffer == b) {
                    g->adj[i][j] = 1;
                }
            }
        } else if (st == STATE_WAIT_EMPTY) {
            g->blocked[i] = 1;
            for (int j = 0; j < n; j++) {
                if (j != i && states[j] != STATE_FINISHED &&
                    sim->config.threads[j].output_buffer == b) {
                    g->adj[i][j] = 1;
                }
            }
        }
    }
}

/* ====================================================================
 * Döngü arama (tüm erişilebilir düğümleri bloke olan döngüler)
 * ==================================================================== */

static int dfs_find_cycle(const WaitForGraph *g, int n,
                          const unsigned char can_progress[MAX_THREADS],
                          int u, unsigned char color[MAX_THREADS],
                          int path[MAX_THREADS], int pos_in_path[MAX_THREADS],
                          int depth, DeadlockInfo *out)
{
    color[u] = 1;
    path[depth] = u;
    pos_in_path[u] = depth;

    for (int v = 0; v < n; v++) {
        if (!g->adj[u][v] || can_progress[v])
            continue;

        if (color[v] == 1) {
            int start = pos_in_path[v];
            int len   = depth - start + 1;
            out->found     = 1;
            out->cycle_len = len;
            for (int k = 0; k < len; k++)
                out->cycle[k] = path[start + k];
            return 1;
        }

        if (color[v] == 0) {
            if (dfs_find_cycle(g, n, can_progress, v, color, path,
                               pos_in_path, depth + 1, out)) {
                return 1;
            }
        }
    }

    color[u] = 2;
    pos_in_path[u] = -1;
    return 0;
}

int deadlock_find_cycle(const WaitForGraph *g, DeadlockInfo *out)
{
    if (out != NULL)
        memset(out, 0, sizeof *out);

    if (g == NULL || out == NULL || g->n <= 0)
        return 0;

    int n = g->n;
    if (n > MAX_THREADS)
        n = MAX_THREADS;

    /*
     * Bloke olmayan bir düğüme ulaşabilen düğümler gerçek kilitlenme
     * parçası değildir (ör. üretici dolu tamponda beklerken tüketici uyuyor).
     * Yalnızca tüm ulaşılabilir komşuları da bloke olan alt grafikte döngü aranır.
     */
    unsigned char can_progress[MAX_THREADS];
    for (int i = 0; i < n; i++)
        can_progress[i] = g->blocked[i] ? 0 : 1;

    int changed = 1;
    while (changed) {
        changed = 0;
        for (int u = 0; u < n; u++) {
            if (can_progress[u])
                continue;
            for (int v = 0; v < n; v++) {
                if (g->adj[u][v] && can_progress[v]) {
                    can_progress[u] = 1;
                    changed = 1;
                    break;
                }
            }
        }
    }

    unsigned char color[MAX_THREADS];
    int path[MAX_THREADS];
    int pos_in_path[MAX_THREADS];
    for (int i = 0; i < n; i++) {
        color[i] = 0;
        pos_in_path[i] = -1;
    }

    for (int i = 0; i < n; i++) {
        if (!can_progress[i] && color[i] == 0) {
            if (dfs_find_cycle(g, n, can_progress, i, color, path,
                               pos_in_path, 0, out)) {
                return 1;
            }
        }
    }

    return 0;
}

/* ====================================================================
 * Raporlama
 * ==================================================================== */

static void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
    if (*pos >= cap)
        return;

    va_list ap;
    va_start(ap, fmt);
    int written = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
    va_end(ap);

    if (written < 0)
        return;
    if ((size_t)written >= cap - *pos)
        *pos = cap - 1;
    else
        *pos += (size_t)written;
}

static const char *wait_tag(ThreadState st)
{
    switch (st) {
    case STATE_WAIT_LOCK:  return "LOCK";
    case STATE_WAIT_FULL:  return "FULL";
    case STATE_WAIT_EMPTY: return "EMPTY";
    default:               return "?";
    }
}

void deadlock_report(Simulation *sim, const DeadlockInfo *info)
{
    if (sim == NULL || info == NULL || !info->found || info->cycle_len <= 0)
        return;

    int wait_lock_cnt  = 0;
    int wait_full_cnt  = 0;
    int wait_empty_cnt = 0;

    char chain[280];
    size_t pos = 0;
    chain[0] = '\0';

    for (int k = 0; k < info->cycle_len; k++) {
        int idx = info->cycle[k];
        if (idx < 0 || idx >= sim->config.thread_count)
            continue;

        ThreadState st = (ThreadState)atomic_load(&sim->threads[idx].state);
        int wb = atomic_load(&sim->threads[idx].waiting_buffer);
        const char *bname = (wb >= 0 && wb < sim->config.buffer_count)
                            ? sim->buffers[wb].name
                            : "?";

        if (st == STATE_WAIT_LOCK)
            wait_lock_cnt++;
        else if (st == STATE_WAIT_FULL)
            wait_full_cnt++;
        else if (st == STATE_WAIT_EMPTY)
            wait_empty_cnt++;

        if (k > 0)
            append_fmt(chain, sizeof chain, &pos, " -> ");
        append_fmt(chain, sizeof chain, &pos, "%s[%s:%s]",
                   sim->threads[idx].cfg->id, wait_tag(st), bname);
    }

    int first = info->cycle[0];
    if (first >= 0 && first < sim->config.thread_count)
        append_fmt(chain, sizeof chain, &pos, " -> %s", sim->threads[first].cfg->id);

    const char *kind;
    if (wait_lock_cnt == info->cycle_len)
        kind = "WAIT_LOCK (kilit sirasi)";
    else if (wait_lock_cnt == 0 && wait_full_cnt > 0 && wait_empty_cnt == 0)
        kind = "WAIT_FULL (tampon dolu)";
    else if (wait_lock_cnt == 0 && wait_empty_cnt > 0 && wait_full_cnt == 0)
        kind = "WAIT_EMPTY (tampon bos)";
    else if (wait_lock_cnt == 0)
        kind = "WAIT_FULL/WAIT_EMPTY (tampon dongusu)";
    else
        kind = "KARMA (WAIT_LOCK + tampon)";

    log_event(sim, LOG_DEADLOCK, NULL, "Kilitlenme tespit edildi [%s]: %s", kind, chain);
}

/* ====================================================================
 * Dedektör iş parçacığı gövdesi
 * ==================================================================== */

/* DEADLOCK_SCAN_MS süresini kısa dilimlerle bekler; kapanışta erken döner. */
static int wait_scan_interval(Simulation *sim)
{
    int elapsed = 0;
    while (elapsed < DEADLOCK_SCAN_MS) {
        if (!atomic_load(&sim->running))
            return 0;

        int step = DEADLOCK_SCAN_MS - elapsed;
        if (step > WAIT_SLICE_MS)
            step = WAIT_SLICE_MS;
        sleep_ms(step);
        elapsed += step;
    }
    return atomic_load(&sim->running) ? 1 : 0;
}

void *deadlock_thread(void *arg)
{
    Simulation *sim = (Simulation *)arg;
    if (sim == NULL)
        return NULL;

    int confirm_scans = 0;
    unsigned char prev_in_cycle[MAX_THREADS];
    long long prev_progress[MAX_THREADS];
    memset(prev_in_cycle, 0, sizeof prev_in_cycle);
    memset(prev_progress, 0, sizeof prev_progress);

    while (wait_scan_interval(sim)) {
        WaitForGraph wfg;
        DeadlockInfo info;

        deadlock_build_wfg(sim, &wfg);
        if (!deadlock_find_cycle(&wfg, &info)) {
            confirm_scans = 0;
            memset(prev_in_cycle, 0, sizeof prev_in_cycle);
            continue;
        }

        long long cur_progress[MAX_THREADS];
        for (int i = 0; i < wfg.n; i++)
            cur_progress[i] = atomic_load(&sim->threads[i].progress);

        int same_stalled_cycle = (confirm_scans > 0);
        if (same_stalled_cycle) {
            for (int k = 0; k < info.cycle_len; k++) {
                int idx = info.cycle[k];
                if (!prev_in_cycle[idx] || cur_progress[idx] != prev_progress[idx]) {
                    same_stalled_cycle = 0;
                    break;
                }
            }
        }

        if (same_stalled_cycle) {
            confirm_scans++;
        } else {
            confirm_scans = 1;
            memset(prev_in_cycle, 0, sizeof prev_in_cycle);
            for (int k = 0; k < info.cycle_len; k++) {
                int idx = info.cycle[k];
                prev_in_cycle[idx] = 1;
                prev_progress[idx] = cur_progress[idx];
            }
        }

        if (confirm_scans >= DEADLOCK_CONFIRM_SCANS) {
            sim->last_deadlock = info;
            atomic_fetch_add(&sim->deadlock_count, 1);
            deadlock_report(sim, &info);
            atomic_store(&sim->running, 0);
            break;
        }
    }

    return NULL;
}
