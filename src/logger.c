/*
 * logger.c - Thread-safe loglama.
 *
 * Tüm iş parçacıkları tek bir mutex ile korunan aynı akışa yazar; böylece
 * satırlar birbirine karışmaz. Her satırın başına, başlangıçtan itibaren
 * geçen süre (ms) eklenir. Dosyaya her olay yazılır; ekrana yalnızca
 * console_mask ile seçilen olaylar yazılır (yoğun deneylerde ekranı
 * boğmamak için).
 */

#include "utils.h"

#include <stdarg.h>
#include <string.h>

#define LOG_MSG_LEN 384     /* Tek bir mesajın azami uzunluğu */

/* Olay türünün satırda görünecek kısa adı (hizalı olsun diye ASCII) */
static const char *event_name(LogEvent ev)
{
    switch (ev) {
    case LOG_INFO:         return "BILGI";
    case LOG_PRODUCE:      return "URETIM";
    case LOG_CONSUME:      return "TUKETIM";
    case LOG_LOCK_ACQUIRE: return "KILIT+";
    case LOG_LOCK_RELEASE: return "KILIT-";
    case LOG_WAIT:         return "BEKLE";
    case LOG_DEADLOCK:     return "DEADLOCK";
    case LOG_ERROR:        return "HATA";
    default:               return "?";
    }
}

int logger_init(Simulation *sim, const char *path)
{
    sim->log_file     = NULL;
    sim->console_mask = LOG_MASK_ALL;

    if (pthread_mutex_init(&sim->log_mutex, NULL) != 0) {
        perror("log mutex olusturulamadi");
        return -1;
    }

    if (path != NULL) {
        sim->log_file = fopen(path, "w");
        if (sim->log_file == NULL) {
            perror(path);
            pthread_mutex_destroy(&sim->log_mutex);
            return -1;
        }
    }
    return 0;
}

void logger_close(Simulation *sim)
{
    fflush(stdout);
    if (sim->log_file != NULL) {
        fclose(sim->log_file);
        sim->log_file = NULL;
    }
    pthread_mutex_destroy(&sim->log_mutex);
}

/*
 * who: olayı üreten iş parçacığının kimliği ("P1"); sistem olayları için NULL.
 * Zaman damgası mutex içinde alınır; böylece log satırları zaman sırasıyla yazılır.
 */
void log_event(Simulation *sim, LogEvent ev, const char *who, const char *fmt, ...)
{
    char msg[LOG_MSG_LEN];

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&sim->log_mutex);

    double ms = (sim->start_ns != 0) ? ns_to_ms(now_ns() - sim->start_ns) : 0.0;

    char line[LOG_MSG_LEN + 64];
    snprintf(line, sizeof line, "[%10.3f ms] %-8s %-5s %s\n",
             ms, event_name(ev), who ? who : "SYS", msg);

    if (sim->console_mask & LOG_BIT(ev))
        fputs(line, stdout);
    if (sim->log_file != NULL)
        fputs(line, sim->log_file);

    /* Kritik olaylar (kilitlenme/hata) tamponda kalmasın, hemen yazılsın */
    if (ev == LOG_DEADLOCK || ev == LOG_ERROR) {
        fflush(stdout);
        if (sim->log_file != NULL)
            fflush(sim->log_file);
    }

    pthread_mutex_unlock(&sim->log_mutex);
}
