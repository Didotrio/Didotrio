/*
 * config.c - Yapılandırma dosyası ayrıştırıcısı.
 *
 * Desteklenen söz dizimi (satır başına bir tanım, "//" veya "#" ile yorum):
 *   A[22]        tampon tanımı (ad ve boyut)
 *   t:20         çalışma süresi (saniye)
 *   P1>A         üretici:  P1, A tamponuna üretir
 *   A>C1         tüketici: C1, A tamponundan tüketir
 *   B>C3>A       dönüştürücü: C3, B'den tüketir ve A'ya üretir
 *   P1:2         P1'in üretim aralığı (ms); C1:2 tüketim süresi (ms)
 *
 * Dosya üç geçişte okunur; böylece satırların sırası önemli olmaz:
 *   Geçiş 1: tamponlar ve t
 *   Geçiş 2: iş parçacığı bağlantıları (>)
 *   Geçiş 3: aralıklar (ID:ms)
 */

#include "utils.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TOKENS 3    /* Bir bağlantı satırında en fazla 3 parça: B>C3>A */

/* Bir satırın türü */
typedef enum {
    KIND_DURATION,      /* t:20     */
    KIND_BUFFER,        /* A[22]    */
    KIND_LINK,          /* P1>A ... */
    KIND_INTERVAL,      /* P1:2     */
    KIND_INVALID
} LineKind;

/* ---- Yardımcılar ------------------------------------------------------ */

/* Satır numarasıyla birlikte hata mesajı yazar. */
static void config_error(int line_no, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[YAPILANDIRMA HATASI] satir %d: ", line_no);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* Ad geçerli mi: harf/rakam/alt çizgi, 1..MAX_NAME_LEN-1 karakter. */
static int is_valid_name(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= MAX_NAME_LEN)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '_')
            return 0;
    return 1;
}

/* Tamamı pozitif bir tamsayı olan dizeyi çevirir; geçersizse -1. */
static int parse_positive_int(const char *s, int *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (s[0] == '\0' || *end != '\0' || errno != 0 || v <= 0 || v > INT_MAX)
        return -1;
    *out = (int)v;
    return 0;
}

/* Satırdaki yorumu ("//" veya "#" sonrası) siler. */
static void strip_comment(char *line)
{
    char *p = strstr(line, "//");
    if (p) *p = '\0';
    p = strchr(line, '#');
    if (p) *p = '\0';
}

/*
 * Satırı delim karakterinden böler (yerinde), her parçayı kırpar.
 * Dönüş: parça sayısı; max'tan fazla parça varsa max+1.
 */
static int split_tokens(char *line, char delim, char *tok[], int max)
{
    int n = 0;
    char *p = line;

    while (n < max) {
        tok[n++] = p;
        char *d = strchr(p, delim);
        if (d == NULL) {
            for (int i = 0; i < n; i++)
                tok[i] = trim(tok[i]);
            return n;
        }
        *d = '\0';
        p = d + 1;
    }
    return max + 1;     /* fazladan parça var */
}

/* Satırın hangi türde olduğunu sözdizimine bakarak belirler. */
static LineKind classify_line(const char *line)
{
    if (strncmp(line, "t:", 2) == 0) return KIND_DURATION;
    if (strchr(line, '['))           return KIND_BUFFER;
    if (strchr(line, '>'))           return KIND_LINK;
    if (strchr(line, ':'))           return KIND_INTERVAL;
    return KIND_INVALID;
}

/* ---- Geçiş 1: tampon ve süre ----------------------------------------- */

/* "A[22]" satırını işler. */
static int parse_buffer(char *line, int ln, SystemConfig *cfg)
{
    char  *lb  = strchr(line, '[');
    size_t len = strlen(line);

    if (line[len - 1] != ']') {
        config_error(ln, "tampon tanimi ']' ile bitmeli (ornek: A[22])");
        return -1;
    }
    *lb = '\0';
    line[len - 1] = '\0';

    char *name = trim(line);
    char *size = trim(lb + 1);
    int   n;

    if (!is_valid_name(name)) {
        config_error(ln, "gecersiz tampon adi '%s'", name);
        return -1;
    }
    if (parse_positive_int(size, &n) != 0) {
        config_error(ln, "tampon boyutu pozitif tamsayi olmali: '%s'", size);
        return -1;
    }
    if (buffer_index_by_name(cfg, name) >= 0) {
        config_error(ln, "'%s' tamponu birden fazla tanimlanmis", name);
        return -1;
    }
    if (cfg->buffer_count >= MAX_BUFFERS) {
        config_error(ln, "en fazla %d tampon tanimlanabilir", MAX_BUFFERS);
        return -1;
    }

    BufferConfig *b = &cfg->buffers[cfg->buffer_count++];
    snprintf(b->name, sizeof b->name, "%s", name);
    b->size = n;
    return 0;
}

/* "t:20" satırını işler. */
static int parse_duration(char *line, int ln, SystemConfig *cfg, int *has_t)
{
    int n;
    if (*has_t) {
        config_error(ln, "t: birden fazla kez tanimlanmis");
        return -1;
    }
    if (parse_positive_int(trim(line + 2), &n) != 0) {
        config_error(ln, "calisma suresi pozitif tamsayi (sn) olmali");
        return -1;
    }
    cfg->duration_sec = n;
    *has_t = 1;
    return 0;
}

/* ---- Geçiş 2: iş parçacığı bağlantıları ------------------------------- */

/* Yeni iş parçacığı ekler; kimlik çakışmalarını denetler. */
static int add_thread(SystemConfig *cfg, int ln, const char *id, ThreadType type,
                      int in_buf, int out_buf)
{
    if (!is_valid_name(id)) {
        config_error(ln, "gecersiz is parcacigi kimligi '%s'", id);
        return -1;
    }
    if (buffer_index_by_name(cfg, id) >= 0) {
        config_error(ln, "'%s' hem tampon hem is parcacigi adi olamaz", id);
        return -1;
    }
    if (thread_index_by_id(cfg, id) >= 0) {
        config_error(ln, "'%s' is parcacigi birden fazla tanimlanmis", id);
        return -1;
    }
    if (cfg->thread_count >= MAX_THREADS) {
        config_error(ln, "en fazla %d is parcacigi tanimlanabilir", MAX_THREADS);
        return -1;
    }

    ThreadConfig *t = &cfg->threads[cfg->thread_count++];
    snprintf(t->id, sizeof t->id, "%s", id);
    t->type          = type;
    t->input_buffer  = in_buf;
    t->output_buffer = out_buf;
    t->interval_ms   = 0;       /* Geçiş 3'te atanacak */
    return 0;
}

/* "P1>A", "A>C1" ve "B>C3>A" satırlarını işler. */
static int parse_link(char *line, int ln, SystemConfig *cfg)
{
    char *tok[MAX_TOKENS];
    int   n = split_tokens(line, '>', tok, MAX_TOKENS);

    if (n < 2 || n > MAX_TOKENS) {
        config_error(ln, "baglanti 'X>Y' veya 'X>Y>Z' biciminde olmali");
        return -1;
    }

    if (n == 2) {
        int l = buffer_index_by_name(cfg, tok[0]);
        int r = buffer_index_by_name(cfg, tok[1]);

        if (l < 0 && r >= 0)                 /* P1>A : üretici   */
            return add_thread(cfg, ln, tok[0], THREAD_PRODUCER, -1, r);
        if (l >= 0 && r < 0)                 /* A>C1 : tüketici  */
            return add_thread(cfg, ln, tok[1], THREAD_CONSUMER, l, -1);

        if (l >= 0 && r >= 0)
            config_error(ln, "iki tampon dogrudan baglanamaz ('%s>%s')", tok[0], tok[1]);
        else
            config_error(ln, "'%s>%s' satirinda tanimli bir tampon yok", tok[0], tok[1]);
        return -1;
    }

    /* n == 3 : tampon > iş parçacığı > tampon (dönüştürücü) */
    int in  = buffer_index_by_name(cfg, tok[0]);
    int out = buffer_index_by_name(cfg, tok[2]);

    if (in < 0 || out < 0 || buffer_index_by_name(cfg, tok[1]) >= 0) {
        config_error(ln, "'B>C>A' bicimi: bastaki ve sondaki tanimli tampon, ortadaki is parcacigi olmali");
        return -1;
    }
    if (in == out) {
        /* Aynı tamponun kilidini iki kez almak kendi kendine kilitlenme olur */
        config_error(ln, "donusturucunun girdi ve cikti tamponu ayni olamaz ('%s>%s>%s')",
                     tok[0], tok[1], tok[2]);
        return -1;
    }
    return add_thread(cfg, ln, tok[1], THREAD_TRANSFORMER, in, out);
}

/* ---- Geçiş 3: aralıklar ----------------------------------------------- */

/* "P1:2" satırını işler. */
static int parse_interval(char *line, int ln, SystemConfig *cfg)
{
    char *tok[MAX_TOKENS];
    int   n = split_tokens(line, ':', tok, 2);
    int   ms;

    if (n != 2) {
        config_error(ln, "aralik 'ID:ms' biciminde olmali");
        return -1;
    }
    int ti = thread_index_by_id(cfg, tok[0]);
    if (ti < 0) {
        config_error(ln, "'%s' adinda tanimli bir is parcacigi yok", tok[0]);
        return -1;
    }
    if (parse_positive_int(tok[1], &ms) != 0) {
        config_error(ln, "aralik pozitif tamsayi (ms) olmali: '%s'", tok[1]);
        return -1;
    }
    if (cfg->threads[ti].interval_ms != 0) {
        config_error(ln, "'%s' icin aralik birden fazla kez verilmis", tok[0]);
        return -1;
    }
    cfg->threads[ti].interval_ms = ms;
    return 0;
}

/* ---- Dosyayı gezme ---------------------------------------------------- */

/* Dosyayı baştan okuyup yalnızca ilgili geçişin satır türlerini işler. */
static int run_pass(FILE *f, int pass, SystemConfig *cfg, int *has_t)
{
    char line[MAX_LINE_LEN];
    int  ln = 0;

    rewind(f);
    while (fgets(line, sizeof line, f) != NULL) {
        ln++;

        /* Satır tampona sığmadıysa (sonunda '\n' yok ve dosya bitmedi) */
        if (strchr(line, '\n') == NULL && !feof(f)) {
            config_error(ln, "satir cok uzun (en fazla %d karakter)", MAX_LINE_LEN - 1);
            return -1;
        }

        strip_comment(line);
        char *s = trim(line);
        if (*s == '\0')
            continue;           /* boş satır */

        LineKind kind = classify_line(s);
        int rc = 0;

        if (kind == KIND_INVALID) {
            /* Tanınmayan satırı yalnızca ilk geçişte bildir ve dur */
            if (pass == 1) {
                config_error(ln, "taninmayan satir: '%s'", s);
                return -1;
            }
            continue;
        }

        if (pass == 1 && kind == KIND_BUFFER)        rc = parse_buffer(s, ln, cfg);
        else if (pass == 1 && kind == KIND_DURATION) rc = parse_duration(s, ln, cfg, has_t);
        else if (pass == 2 && kind == KIND_LINK)     rc = parse_link(s, ln, cfg);
        else if (pass == 3 && kind == KIND_INTERVAL) rc = parse_interval(s, ln, cfg);

        if (rc != 0)
            return -1;
    }
    return 0;
}

/* ---- Genel arayüz ----------------------------------------------------- */

int config_load(const char *path, SystemConfig *cfg)
{
    memset(cfg, 0, sizeof *cfg);

    FILE *f = fopen(path, "r");
    if (f == NULL) {
        fprintf(stderr, "[YAPILANDIRMA HATASI] '%s' acilamadi: %s\n", path, strerror(errno));
        return -1;
    }

    int has_t = 0;
    int rc = 0;
    for (int pass = 1; pass <= 3 && rc == 0; pass++)
        rc = run_pass(f, pass, cfg, &has_t);
    fclose(f);

    if (rc != 0)
        return -1;

    if (!has_t) {
        fprintf(stderr, "[YAPILANDIRMA HATASI] 't:' (calisma suresi) satiri eksik\n");
        return -1;
    }

    /* Her iş parçacığının aralığı verilmiş olmalı */
    for (int i = 0; i < cfg->thread_count; i++) {
        if (cfg->threads[i].interval_ms <= 0) {
            fprintf(stderr, "[YAPILANDIRMA HATASI] '%s' icin aralik ('%s:ms') tanimlanmamis\n",
                    cfg->threads[i].id, cfg->threads[i].id);
            return -1;
        }
    }
    return config_validate(cfg);
}

/* Anlamsal denetim: ödevin istediği koşullar ve tutarlılık. */
int config_validate(const SystemConfig *cfg)
{
    int producers = 0, consumers = 0;

    if (cfg->buffer_count < 1) {
        fprintf(stderr, "[YAPILANDIRMA HATASI] en az bir tampon tanimlanmali\n");
        return -1;
    }
    if (cfg->thread_count < 3) {
        fprintf(stderr, "[YAPILANDIRMA HATASI] en az 3 is parcacigi gerekli (bulunan: %d)\n",
                cfg->thread_count);
        return -1;
    }

    for (int i = 0; i < cfg->thread_count; i++) {
        ThreadType t = cfg->threads[i].type;
        if (t == THREAD_PRODUCER) producers++;
        if (t == THREAD_CONSUMER) consumers++;
    }
    if (producers == 0 || consumers == 0) {
        fprintf(stderr, "[YAPILANDIRMA HATASI] en az bir uretici ve bir tuketici gerekli\n");
        return -1;
    }

    /* Hiç üreticisi veya tüketicisi olmayan tampon bir uyarı sebebidir (hata değil) */
    for (int b = 0; b < cfg->buffer_count; b++) {
        int in = 0, out = 0;
        for (int i = 0; i < cfg->thread_count; i++) {
            if (cfg->threads[i].output_buffer == b) in++;
            if (cfg->threads[i].input_buffer  == b) out++;
        }
        if (in == 0 || out == 0)
            fprintf(stderr, "[UYARI] '%s' tamponunun %s yok\n",
                    cfg->buffers[b].name, in == 0 ? "ureticisi" : "tuketicisi");
    }
    return 0;
}

/* Okunan yapılandırmanın özetini ekrana yazar. */
void config_print(const SystemConfig *cfg)
{
    printf("Yapilandirma: sure=%d sn, tampon=%d, is parcacigi=%d\n",
           cfg->duration_sec, cfg->buffer_count, cfg->thread_count);

    for (int i = 0; i < cfg->buffer_count; i++)
        printf("  Tampon %-4s boyut=%d\n", cfg->buffers[i].name, cfg->buffers[i].size);

    for (int i = 0; i < cfg->thread_count; i++) {
        const ThreadConfig *t = &cfg->threads[i];
        const char *in  = t->input_buffer  >= 0 ? cfg->buffers[t->input_buffer].name  : "-";
        const char *out = t->output_buffer >= 0 ? cfg->buffers[t->output_buffer].name : "-";
        const char *type = t->type == THREAD_PRODUCER ? "URETICI"
                         : t->type == THREAD_CONSUMER ? "TUKETICI" : "DONUSTURUCU";

        printf("  %-5s %-11s %s -> %s  aralik=%d ms\n", t->id, type, in, out, t->interval_ms);
    }
}
