/*
 * consumer.c - Tüketici ve dönüştürücü iş parçacıkları.
 *
 *   A>C1     (THREAD_CONSUMER)    : A'dan alır, hesaplama süresi kadar bekler.
 *   B>C3>A   (THREAD_TRANSFORMER) : B'den alır, işler ve A'ya ekler.
 *
 * Tampon boşsa tüketici, veri gelene kadar buffer.c içinde bekler.
 * Tüketim/üretim logları ve kilit logları buffer.c tarafından yazılır.
 */

#include "utils.h"

/* Hesaplamayı simüle eden bekleme (interval_ms kadar) */
static void simulate_work(ThreadCtx *t)
{
    atomic_store(&t->state, STATE_SLEEPING);
    sleep_ms(t->cfg->interval_ms);
    atomic_store(&t->state, STATE_RUNNING);
}

/* Yalnızca tüketen iş parçacığının ana döngüsü */
static void run_consumer(Simulation *sim, ThreadCtx *t, BoundedBuffer *in)
{
    Item item;

    while (atomic_load(&sim->running)) {
        /* Tampondan al (boşsa bekler); öğe tampondan silinir */
        if (buffer_get(sim, t, in, &item) != 0)
            break;
        t->stats.items_done++;

        simulate_work(t);       /* alınan veriyi "işle" */
    }
}

/*
 * Tüketip başka tampona üreten iş parçacığının ana döngüsü.
 * Aktarım buffer_transfer ile atomik yapılır (girdi kilidi -> çıktı kilidi).
 */
static void run_transformer(Simulation *sim, ThreadCtx *t,
                            BoundedBuffer *in, BoundedBuffer *out)
{
    Item item;

    while (atomic_load(&sim->running)) {
        if (buffer_transfer(sim, t, in, out, &item) != 0)
            break;
        t->stats.items_done++;

        simulate_work(t);
    }
}

void *consumer_thread(void *arg)
{
    ThreadCtx  *t   = (ThreadCtx *)arg;
    Simulation *sim = t->sim;
    const char *id  = t->cfg->id;

    /* Yapılandırma hatasına karşı koruma */
    if (t->cfg->input_buffer < 0 ||
        (t->cfg->type == THREAD_TRANSFORMER && t->cfg->output_buffer < 0)) {
        log_event(sim, LOG_ERROR, id, "tampon tanimi eksik");
        atomic_store(&t->state, STATE_FINISHED);
        return NULL;
    }

    BoundedBuffer *in = &sim->buffers[t->cfg->input_buffer];

    atomic_store(&t->state, STATE_RUNNING);

    if (t->cfg->type == THREAD_TRANSFORMER) {
        BoundedBuffer *out = &sim->buffers[t->cfg->output_buffer];
        log_event(sim, LOG_INFO, id, "donusturucu basladi: %s -> %s, her %d ms",
                  in->name, out->name, t->cfg->interval_ms);
        run_transformer(sim, t, in, out);
    } else {
        log_event(sim, LOG_INFO, id, "tuketici basladi: %s tamponundan her %d ms",
                  in->name, t->cfg->interval_ms);
        run_consumer(sim, t, in);
    }

    atomic_store(&t->state, STATE_FINISHED);
    log_event(sim, LOG_INFO, id, "durdu, toplam islem: %lld",
              (long long)t->stats.items_done);
    return NULL;
}
