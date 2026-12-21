/*
 * producer.c - Üretici iş parçacığı (P1>A biçimindeki tanımlar).
 *
 * Üretici, her interval_ms'de bir tamsayı üretip çıktı tamponuna ekler.
 * Tampon doluysa buffer_put içinde yer açılana kadar bekler.
 * Üretim logu (LOG_PRODUCE) ve kilit logları buffer.c tarafından yazılır.
 */

#include "utils.h"

/*
 * Üretilen değerler benzersizdir: (iş parçacığı indeksi * VALUE_BASE) + sıra no.
 * Böylece hangi üreticinin kaçıncı öğesi olduğu değerden anlaşılır; testlerde
 * veri kaybı veya kopya olup olmadığı bu sayede denetlenir.
 */
#define VALUE_BASE 1000000

void *producer_thread(void *arg)
{
    ThreadCtx  *t   = (ThreadCtx *)arg;
    Simulation *sim = t->sim;
    const char *id  = t->cfg->id;

    /* Yapılandırma hatasına karşı koruma: üreticinin çıktı tamponu olmalı */
    if (t->cfg->output_buffer < 0) {
        log_event(sim, LOG_ERROR, id, "ureticinin cikti tamponu tanimli degil");
        atomic_store(&t->state, STATE_FINISHED);
        return NULL;
    }
    BoundedBuffer *out = &sim->buffers[t->cfg->output_buffer];
    int seq = 0;                                /* üretilen öğe sırası */

    atomic_store(&t->state, STATE_RUNNING);
    log_event(sim, LOG_INFO, id, "uretici basladi: %s tamponuna her %d ms",
              out->name, t->cfg->interval_ms);

    while (atomic_load(&sim->running)) {
        int value = t->index * VALUE_BASE + seq;

        /* Tampona ekle; -1 dönerse sistem kapanıyor demektir */
        if (buffer_put(sim, t, out, value) != 0)
            break;
        seq++;
        t->stats.items_done++;

        /* Bir sonraki üretime kadar bekle (sleep ile zamanlama) */
        atomic_store(&t->state, STATE_SLEEPING);
        sleep_ms(t->cfg->interval_ms);
        atomic_store(&t->state, STATE_RUNNING);
    }

    atomic_store(&t->state, STATE_FINISHED);
    log_event(sim, LOG_INFO, id, "uretici durdu, toplam uretim: %lld",
              (long long)t->stats.items_done);
    return NULL;
}
