/*
 * metrics.c - Didotrio Grubu | İşletim Sistemleri 2026 Dönem Projesi
 *
 * Simülasyon tamamlandıktan sonra performans metriklerini hesaplar,
 * düzenli bir özet rapor olarak ekrana yazdırır ve istenirse CSV
 * dosyasına kaydeder.
 *
 * ÖNEMLİ: ThreadStats ve BufferStats alanları atomik değildir. Veri yarışı
 * (race condition) oluşmaması için bu modüldeki fonksiyonlar YALNIZCA tüm
 * üretici, tüketici ve dedektör iş parçacıkları join edildikten sonra
 * çağrılmalıdır.
 */

#include "utils.h"

#include <stdio.h>
#include <string.h>
#include <sys/resource.h>

/* İş parçacığı rolünü okunabilir Türkçe metne çevirir. */
static const char *thread_type_str(ThreadType type)
{
    switch (type) {
    case THREAD_PRODUCER:    return "URETICI";
    case THREAD_CONSUMER:    return "TUKETICI";
    case THREAD_TRANSFORMER: return "DONUSTURUCU";
    default:                 return "BILINMEYEN";
    }
}

/* Dönüştürücü (TRANSFORMER) iş parçacıklarının toplam aktarım sayısını hesaplar. */
static long long sum_transformer_items(const Simulation *sim)
{
    long long total = 0;

    for (int i = 0; i < sim->config.thread_count; i++) {
        const ThreadCtx *t = &sim->threads[i];
        if (t->cfg != NULL && t->cfg->type == THREAD_TRANSFORMER)
            total += t->stats.items_done;
    }
    return total;
}

/*
 * Simülasyon sonunda sim->report yapısını doldurur.
 * Verim (throughput), yalnızca CONSUMER iş parçacıklarının tükettiği öğe
 * sayısının gerçek geçen süreye bölünmesiyle hesaplanır.
 */
void metrics_compute(Simulation *sim)
{
    if (sim == NULL)
        return;

    MetricsReport *r = &sim->report;
    memset(r, 0, sizeof(*r));

    /* Gerçek geçen süre (Deney 3 kilitlenme yüzünden t:60'tan önce bitebilir) */
    long long end_ns = now_ns();
    long long elapsed_ns = (sim->start_ns > 0 && end_ns > sim->start_ns)
                         ? (end_ns - sim->start_ns)
                         : 0;
    r->elapsed_sec = ns_to_sec(elapsed_ns);

    /* İş parçacığı bazlı üretim, tüketim ve bloke sürelerini topla */
    long long total_produced = 0;
    long long total_consumed = 0;
    long long total_block_ns = 0;

    for (int i = 0; i < sim->config.thread_count; i++) {
        const ThreadCtx *t = &sim->threads[i];
        if (t->cfg == NULL)
            continue;

        if (t->cfg->type == THREAD_PRODUCER)
            total_produced += t->stats.items_done;
        else if (t->cfg->type == THREAD_CONSUMER)
            total_consumed += t->stats.items_done;

        /* Toplam bloke süresi = mutex bekleme + semafor (dolu/boş) bekleme */
        total_block_ns += t->stats.lock_wait_ns + t->stats.sem_wait_ns;
    }

    r->total_produced = total_produced;
    r->total_consumed = total_consumed;
    r->throughput = (r->elapsed_sec > 0.0)
                  ? ((double)total_consumed / r->elapsed_sec)
                  : 0.0;

    r->total_block_ms = ns_to_ms(total_block_ns);
    r->avg_thread_block_ms = (sim->config.thread_count > 0)
                           ? (r->total_block_ms / (double)sim->config.thread_count)
                           : 0.0;

    /* Tampon bazlı ortalama öğe bekleme süresi: toplam bekleme / toplam get */
    long long total_item_wait_ns = 0;
    long long total_gets = 0;

    for (int b = 0; b < sim->config.buffer_count; b++) {
        total_item_wait_ns += sim->buffers[b].stats.total_item_wait_ns;
        total_gets += sim->buffers[b].stats.get_count;
    }

    r->avg_item_wait_ms = (total_gets > 0)
                        ? (ns_to_ms(total_item_wait_ns) / (double)total_gets)
                        : 0.0;

    /* Tespit edilen kilitlenme sayısı */
    r->deadlock_count = atomic_load(&sim->deadlock_count);

    /* Süreç CPU kullanımı (kullanıcı + çekirdek/sistem süresi) */
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        r->cpu_user_sec = (double)ru.ru_utime.tv_sec
                        + (double)ru.ru_utime.tv_usec / 1000000.0;
        r->cpu_sys_sec  = (double)ru.ru_stime.tv_sec
                        + (double)ru.ru_stime.tv_usec / 1000000.0;
    }
}

/*
 * Hesaplanmış performans metriklerini, tampon özetlerini ve iş parçacığı
 * bazlı ayrıntılı bloke tablolarını ekrana yazdırır.
 */
void metrics_print(const Simulation *sim)
{
    if (sim == NULL)
        return;

    const MetricsReport *r = &sim->report;
    long long total_transformed = sum_transformer_items(sim);
    double cpu_total_sec = r->cpu_user_sec + r->cpu_sys_sec;

    printf("\n================================================================================\n");
    printf("                          PERFORMANS RAPORU (OZET)\n");
    printf("================================================================================\n");
    printf("  Gercek calisma suresi            : %.3f sn (hedef: %d sn)\n",
           r->elapsed_sec, sim->config.duration_sec);
    printf("  Toplam uretilen oge (PRODUCER)   : %lld\n", r->total_produced);
    printf("  Toplam tuketilen oge (CONSUMER)  : %lld\n", r->total_consumed);
    printf("  Donusturucu aktarimi (TRANSFORM) : %lld\n", total_transformed);
    printf("  Verim (Throughput)               : %.2f oge/sn\n", r->throughput);
    printf("  Ortalama oge bekleme suresi      : %.3f ms\n", r->avg_item_wait_ms);
    printf("  Toplam bloke olma suresi         : %.3f ms\n", r->total_block_ms);
    printf("  Thread basina ort. bloke suresi  : %.3f ms\n", r->avg_thread_block_ms);
    printf("  Tespit edilen kilitlenme sayisi  : %d\n", r->deadlock_count);
    printf("  CPU kullanimi (user / sys / top) : %.3f sn / %.3f sn / %.3f sn\n",
           r->cpu_user_sec, r->cpu_sys_sec, cpu_total_sec);

    /* Kilitlenme tespit edildiyse döngüdeki iş parçacıklarını listele */
    if (sim->last_deadlock.found && sim->last_deadlock.cycle_len > 0) {
        printf("  Son kilitlenme dongusu           : ");
        for (int i = 0; i < sim->last_deadlock.cycle_len; i++) {
            int idx = sim->last_deadlock.cycle[i];
            const char *name = (idx >= 0 && idx < sim->config.thread_count)
                             ? sim->config.threads[idx].id
                             : "?";
            printf("%s%s", (i > 0) ? " -> " : "", name);
        }
        printf("\n");
    }

    /* Tampon bazlı istatistik tablosu */
    printf("\n--------------------------------------------------------------------------------\n");
    printf("  TAMPON ISTATISTIKLERI\n");
    printf("--------------------------------------------------------------------------------\n");
    printf("  %-8s %8s %10s %10s %8s %10s %14s\n",
           "Tampon", "Kapasite", "Eklenen", "Cikarilan", "Kalan", "MaksDol", "OrtBekleme(ms)");

    for (int b = 0; b < sim->config.buffer_count; b++) {
        const BoundedBuffer *buf = &sim->buffers[b];
        double avg_wait = (buf->stats.get_count > 0)
                        ? (ns_to_ms(buf->stats.total_item_wait_ns) / (double)buf->stats.get_count)
                        : 0.0;

        printf("  %-8s %8d %10lld %10lld %8d %10d %14.3f\n",
               buf->name,
               buf->capacity,
               buf->stats.put_count,
               buf->stats.get_count,
               buf->count,
               buf->stats.max_occupancy,
               avg_wait);
    }

    /* İş parçacığı bazlı istatistik tablosu */
    printf("\n--------------------------------------------------------------------------------\n");
    printf("  IS PARCACIGI ISTATISTIKLERI\n");
    printf("--------------------------------------------------------------------------------\n");
    printf("  %-6s %-12s %8s %8s %11s %11s %11s %11s\n",
           "ID", "Rol", "Oge", "Bloke#", "Kilit(ms)", "Sem(ms)", "TopBlk(ms)", "MaksBlk(ms)");

    for (int i = 0; i < sim->config.thread_count; i++) {
        const ThreadCtx *t = &sim->threads[i];
        if (t->cfg == NULL)
            continue;

        double lock_ms  = ns_to_ms(t->stats.lock_wait_ns);
        double sem_ms   = ns_to_ms(t->stats.sem_wait_ns);
        double total_ms = lock_ms + sem_ms;
        double max_ms   = ns_to_ms(t->stats.max_block_ns);

        printf("  %-6s %-12s %8lld %8lld %11.3f %11.3f %11.3f %11.3f\n",
               t->cfg->id,
               thread_type_str(t->cfg->type),
               t->stats.items_done,
               t->stats.block_count,
               lock_ms,
               sem_ms,
               total_ms,
               max_ms);
    }
    printf("================================================================================\n\n");
}

/*
 * Hesaplanmış metrikleri belirtilen CSV dosyasına tek satır olarak ekler.
 * Dosya yeni oluşturulduysa (boşsa) önce sütun başlıklarını yazar.
 * Başarılıysa 0, dosya hatasında -1 döner.
 */
int metrics_write_csv(const Simulation *sim, const char *path, const char *exp_name)
{
    if (sim == NULL || path == NULL || path[0] == '\0')
        return -1;

    FILE *fp = fopen(path, "a+");
    if (fp == NULL)
        return -1;

    /* Dosya boşsa CSV başlık satırını ekle */
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return -1;
    }

    long size = ftell(fp);
    if (size == 0) {
        fprintf(fp,
                "experiment,elapsed_sec,total_produced,total_consumed,"
                "total_transformed,throughput_per_sec,avg_item_wait_ms,"
                "total_block_ms,avg_thread_block_ms,deadlock_count,"
                "cpu_user_sec,cpu_sys_sec\n");
    }

    const MetricsReport *r = &sim->report;
    const char *label = (exp_name != NULL && exp_name[0] != '\0') ? exp_name : "unknown";
    long long total_transformed = sum_transformer_items(sim);

    fprintf(fp,
            "%s,%.3f,%lld,%lld,%lld,%.2f,%.3f,%.3f,%.3f,%d,%.3f,%.3f\n",
            label,
            r->elapsed_sec,
            r->total_produced,
            r->total_consumed,
            total_transformed,
            r->throughput,
            r->avg_item_wait_ms,
            r->total_block_ms,
            r->avg_thread_block_ms,
            r->deadlock_count,
            r->cpu_user_sec,
            r->cpu_sys_sec);

    if (fclose(fp) != 0)
        return -1;

    return 0;
}
