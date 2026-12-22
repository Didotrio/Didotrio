/*
 * simulation.c - Sistemin kurulumu, başlatılması, yürütülmesi ve kapatılması.
 *
 * Başlatma sırası:
 *   config_load -> logger_init -> buffer_init -> ThreadCtx kurulumu
 *   -> running=1, start_ns=now_ns() -> iş parçacıkları ve deadlock dedektörü
 *
 * Kapanış sırası:
 *   running=0 -> önce iş parçacıkları, sonra dedektör join
 *   -> metrics_compute -> simulation_cleanup (buffer_destroy -> logger_close)
 */

#include "utils.h"

#include <string.h>

#define SIM_POLL_SLICE_MS 50

int simulation_init(Simulation *sim, const char *config_path, const char *log_path)
{
    if (sim == NULL || config_path == NULL)
        return -1;

    memset(sim, 0, sizeof *sim);
    atomic_init(&sim->running, 0);
    atomic_init(&sim->deadlock_count, 0);

    if (config_load(config_path, &sim->config) != 0)
        return -1;

    if (logger_init(sim, log_path) != 0)
        return -1;

    for (int i = 0; i < sim->config.buffer_count; i++) {
        const BufferConfig *bc = &sim->config.buffers[i];
        if (buffer_init(&sim->buffers[i], bc->name, i, bc->size) != 0) {
            for (int j = 0; j < i; j++)
                buffer_destroy(&sim->buffers[j]);
            logger_close(sim);
            return -1;
        }
    }

    for (int i = 0; i < sim->config.thread_count; i++) {
        ThreadCtx *t = &sim->threads[i];
        t->index = i;
        t->cfg   = &sim->config.threads[i];
        t->sim   = sim;
        atomic_init(&t->state, STATE_INIT);
        atomic_init(&t->waiting_buffer, -1);
        atomic_init(&t->progress, 0);
    }

    return 0;
}

int simulation_run(Simulation *sim)
{
    if (sim == NULL)
        return -1;

    /* İş parçacıkları başlamadan önce running bayrağı ve başlangıç saati hazır olmalı */
    atomic_store(&sim->running, 1);
    sim->start_ns = now_ns();

    log_event(sim, LOG_INFO, NULL,
              "simulasyon baslatiliyor (sure=%d sn, tampon=%d, thread=%d)",
              sim->config.duration_sec,
              sim->config.buffer_count,
              sim->config.thread_count);

    int created = 0;
    for (int i = 0; i < sim->config.thread_count; i++) {
        ThreadCtx *t = &sim->threads[i];
        void *(*fn)(void *) = (t->cfg->type == THREAD_PRODUCER)
                              ? producer_thread
                              : consumer_thread;
        if (pthread_create(&t->tid, NULL, fn, t) != 0) {
            log_event(sim, LOG_ERROR, NULL, "%s thread'i olusturulamadi", t->cfg->id);
            atomic_store(&sim->running, 0);
            for (int j = 0; j < created; j++)
                pthread_join(sim->threads[j].tid, NULL);
            return -1;
        }
        created++;
    }

    if (pthread_create(&sim->deadlock_tid, NULL, deadlock_thread, sim) != 0) {
        log_event(sim, LOG_ERROR, NULL, "deadlock dedektor thread'i olusturulamadi");
        atomic_store(&sim->running, 0);
        for (int i = 0; i < created; i++)
            pthread_join(sim->threads[i].tid, NULL);
        return -1;
    }

    /* Süre dolana veya dedektör running'i 0 yapana kadar kısa dilimlerle bekle */
    long long duration_ns = (long long)sim->config.duration_sec * 1000000000LL;
    while (atomic_load(&sim->running)) {
        long long elapsed_ns = now_ns() - sim->start_ns;
        if (elapsed_ns >= duration_ns)
            break;

        long long remaining_ns = duration_ns - elapsed_ns;
        int slice_ms = SIM_POLL_SLICE_MS;
        if (remaining_ns < (long long)SIM_POLL_SLICE_MS * 1000000LL) {
            slice_ms = (int)((remaining_ns + 999999LL) / 1000000LL);
            if (slice_ms < 1)
                slice_ms = 1;
        }
        sleep_ms(slice_ms);
    }

    /* Kapanış sırası: running=0 -> iş parçacıkları -> dedektör -> metrikler */
    atomic_store(&sim->running, 0);

    for (int i = 0; i < created; i++)
        pthread_join(sim->threads[i].tid, NULL);

    pthread_join(sim->deadlock_tid, NULL);

    log_event(sim, LOG_INFO, NULL, "simulasyon durduruldu");
    metrics_compute(sim);
    return 0;
}

void simulation_cleanup(Simulation *sim)
{
    if (sim == NULL)
        return;

    for (int i = 0; i < sim->config.buffer_count; i++)
        buffer_destroy(&sim->buffers[i]);

    logger_close(sim);
}
