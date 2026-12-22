/*
 * main.c - Didotrio Grubu | İşletim Sistemleri 2026 Dönem Projesi
 *
 * Uygulamanın komut satırı giriş noktası.
 * Yapılandırma dosyasını alır, ekran log maskesini ayarlar, simülasyonu
 * başlatır, performans raporunu yazdırır ve tüm kaynakları temizleyerek çıkar.
 *
 * Kullanım:
 *   ./didotrio <yapilandirma_dosyasi> [secenekler]
 *
 * Seçenekler:
 *   -l, --log <dosya>   Logları ayrıca belirtilen dosyaya yazar (varsayılan: kapalı)
 *   -c, --csv <dosya>   Performans özetini belirtilen CSV dosyasına ekler
 *   -v, --verbose       Tüm log olaylarını (kilit alma/bırakma dahil) ekrana yazar
 *       --compact       Yalnızca üretim, tüketim, kilitlenme, bilgi ve hataları yazar
 *   -q, --quiet         Yalnızca bilgi, kilitlenme ve hata olaylarını ekrana yazar
 *       --ordered-locks Dönüştürücüler kilitleri küresel sırayla alır (kilitlenmeyi önler)
 *   -h, --help          Kullanım bilgisini gösterir
 */

#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Ekran log filtreleme modları */
typedef enum {
    LOG_MODE_AUTO = 0,  /* Düşük yükte (Deney 1) tüm loglar, yüksek yükte özet log */
    LOG_MODE_ALL,       /* Tüm olaylar: LOG_MASK_ALL                               */
    LOG_MODE_COMPACT,   /* Üretim + tüketim + kilitlenme + bilgi + hata            */
    LOG_MODE_QUIET      /* Yalnızca bilgi + kilitlenme + hata                      */
} ConsoleLogMode;

/* Kısa kullanım kılavuzunu yazdırır. */
static void print_usage(const char *prog, FILE *out)
{
    fprintf(out,
            "Kullanim: %s <yapilandirma_dosyasi> [secenekler]\n"
            "\n"
            "Secenekler:\n"
            "  -l, --log <dosya>   Olay loglarini ek olarak dosyaya yazar\n"
            "  -c, --csv <dosya>   Performans metriklerini CSV dosyasina ekler\n"
            "  -v, --verbose       Tum kilit/bekleme loglarini ekrana yazar\n"
            "      --compact       Uretim, tuketim ve kilitlenme loglarini yazar\n"
            "  -q, --quiet         Yalnizca bilgi, kilitlenme ve hata loglarini yazar\n"
            "      --ordered-locks Donusturuculer kilitleri kucuk indeksli tampondan baslayarak alir\n"
            "  -h, --help          Bu yardim mesajini gosterir\n",
            prog);
}

/*
 * Yapılandırma dosyası yolundan deney adını çıkarır.
 * Örnek: "configs/exp1.conf" -> "exp1"
 */
static void extract_exp_name(const char *path, char *out, size_t out_size)
{
    if (out_size == 0)
        return;

    const char *base = strrchr(path, '/');
    base = (base != NULL) ? (base + 1) : path;

    snprintf(out, out_size, "%s", base);

    char *dot = strrchr(out, '.');
    if (dot != NULL)
        *dot = '\0';
}

/* Seçilen log moduna ve yük yoğunluğuna göre console_mask bit maskesini belirler. */
static unsigned resolve_console_mask(ConsoleLogMode mode, int thread_count)
{
    const unsigned compact_mask = LOG_BIT(LOG_INFO)
                                | LOG_BIT(LOG_PRODUCE)
                                | LOG_BIT(LOG_CONSUME)
                                | LOG_BIT(LOG_DEADLOCK)
                                | LOG_BIT(LOG_ERROR);

    const unsigned quiet_mask   = LOG_BIT(LOG_INFO)
                                | LOG_BIT(LOG_DEADLOCK)
                                | LOG_BIT(LOG_ERROR);

    switch (mode) {
    case LOG_MODE_ALL:
        return LOG_MASK_ALL;
    case LOG_MODE_COMPACT:
        return compact_mask;
    case LOG_MODE_QUIET:
        return quiet_mask;
    case LOG_MODE_AUTO:
    default:
        /*
         * Deney 1 gibi düşük yükte (<= 6 thread) tüm kilit alma/bırakma
         * logları görünür; Deney 2-5'te ekranın aşırı şişmemesi için
         * üretim/tüketim/kilitlenme olayları gösterilir.
         */
        return (thread_count <= 6) ? LOG_MASK_ALL : compact_mask;
    }
}

int main(int argc, char **argv)
{
    const char    *config_path = NULL;
    const char    *log_path    = NULL; /* Makefile tee kullandığı için varsayılan NULL */
    const char    *csv_path    = NULL;
    ConsoleLogMode log_mode    = LOG_MODE_AUTO;
    int            ordered_locks = 0;     /* --ordered-locks: küresel kilit sırası */

    /* Komut satırı argümanlarını ayrıştır */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0], stdout);
            return 0;
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) {
            log_mode = LOG_MODE_ALL;
        } else if (strcmp(argv[i], "--compact") == 0) {
            log_mode = LOG_MODE_COMPACT;
        } else if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--quiet") == 0) {
            log_mode = LOG_MODE_QUIET;
        } else if (strcmp(argv[i], "--ordered-locks") == 0) {
            ordered_locks = 1;
        } else if (strcmp(argv[i], "-l") == 0 || strcmp(argv[i], "--log") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Hata: %s secenegi icin dosya yolu belirtilmelidir.\n", argv[i]);
                return 1;
            }
            log_path = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--csv") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Hata: %s secenegi icin dosya yolu belirtilmelidir.\n", argv[i]);
                return 1;
            }
            csv_path = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Hata: Bilinmeyen secenek: %s\n", argv[i]);
            print_usage(argv[0], stderr);
            return 1;
        } else if (config_path == NULL) {
            config_path = argv[i];
        } else {
            fprintf(stderr, "Hata: Fazladan arguman: %s\n", argv[i]);
            print_usage(argv[0], stderr);
            return 1;
        }
    }

    if (config_path == NULL) {
        fprintf(stderr, "Hata: Yapilandirma dosyasi belirtilmedi.\n");
        print_usage(argv[0], stderr);
        return 1;
    }

    /* Ana simülasyon yapısını sıfırlanmış bellek olarak ayır */
    Simulation *sim = calloc(1, sizeof(*sim));
    if (sim == NULL) {
        fprintf(stderr, "Hata: Simulasyon yapisi icin bellek ayrilamadi.\n");
        return 1;
    }

    /* 1) Yapılandırma, loglayıcı, tamponlar ve thread bağlamlarını başlat */
    if (simulation_init(sim, config_path, log_path) != 0) {
        fprintf(stderr, "Hata: Simulasyon baslatilamadi (%s).\n", config_path);
        free(sim);
        return 1;
    }

    /* 2) Ekran log maskesini uygula ve yüklenen yapılandırmayı özetle */
    sim->console_mask = resolve_console_mask(log_mode, sim->config.thread_count);

    /* Kilit sırası seçeneği, thread'ler başlamadan önce (simulation_run öncesi) uygulanır */
    sim->ordered_locks = ordered_locks;
    if (ordered_locks)
        log_event(sim, LOG_INFO, NULL,
                  "--ordered-locks etkin: donusturuculer kilitleri kucuk indeksli tampondan baslayarak alir");

    config_print(&sim->config);

    /* 3) Simülasyonu çalıştır (tüm thread'leri başlat, bekle, join et, metrikleri hesapla) */
    if (simulation_run(sim) != 0) {
        fprintf(stderr, "Hata: Simulasyon calistirilirken beklenmeyen bir sorun olustu.\n");
        simulation_cleanup(sim);
        free(sim);
        return 1;
    }

    /* 4) Performans raporunu yazdır ve istenmişse CSV dosyasına kaydet */
    metrics_print(sim);

    if (csv_path != NULL) {
        char exp_name[64];
        extract_exp_name(config_path, exp_name, sizeof(exp_name));
        if (metrics_write_csv(sim, csv_path, exp_name) != 0)
            fprintf(stderr, "Uyari: CSV raporu yazilamadi (%s).\n", csv_path);
    }

    /* 5) Tüm sistem kaynaklarını temizle (kilitlenme olsa da çıkış kodu 0) */
    simulation_cleanup(sim);
    free(sim);
    return 0;
}
