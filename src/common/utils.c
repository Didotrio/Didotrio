/*
 * utils.c - Zaman ölçümü, bekleme ve genel yardımcı fonksiyonlar.
 */

#include "utils.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* Monotonik saat: sistem saati değişse bile geri gitmez; süre ölçümü için uygundur. */
long long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Milisaniye cinsinden uyur; sinyalle yarıda kesilirse kalan süre kadar devam eder. */
void sleep_ms(int ms)
{
    if (ms <= 0)
        return;

    struct timespec req, rem;
    req.tv_sec  = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;

    while (nanosleep(&req, &rem) == -1 && errno == EINTR)
        req = rem;
}

double ns_to_ms(long long ns)  { return (double)ns / 1.0e6; }
double ns_to_sec(long long ns) { return (double)ns / 1.0e9; }

/* Kurtarılamaz hatalarda mesajı stderr'e yazıp programı sonlandırır. */
void fatal_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("[HATA] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(EXIT_FAILURE);
}

/* Dizenin başındaki ve sonundaki boşlukları atar (yerinde değiştirir). */
char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;

    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';

    return s;
}

/* Kimliğe göre iş parçacığı indeksi; bulunamazsa -1. */
int thread_index_by_id(const SystemConfig *cfg, const char *id)
{
    for (int i = 0; i < cfg->thread_count; i++)
        if (strcmp(cfg->threads[i].id, id) == 0)
            return i;
    return -1;
}

/* Ada göre tampon indeksi; bulunamazsa -1. */
int buffer_index_by_name(const SystemConfig *cfg, const char *name)
{
    for (int i = 0; i < cfg->buffer_count; i++)
        if (strcmp(cfg->buffers[i].name, name) == 0)
            return i;
    return -1;
}
