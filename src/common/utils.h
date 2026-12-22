/*
 * utils.h - Didotrio Grubu | İşletim Sistemleri 2026 Dönem Projesi
 *
 * Tüm modüllerin (buffer, config, producer, consumer, deadlock, metrics,
 * logger, simulation) ortak kullandığı sabitler, veri yapıları ve fonksiyon
 * prototipleri bu dosyadadır.
 *
 * Modül -> dosya eşlemesi:
 *   utils.c      : zaman ve yardımcı fonksiyonlar
 *   logger.c     : thread-safe loglama
 *   config.c     : yapılandırma dosyası ayrıştırıcısı
 *   buffer.c     : sınırlı tampon + izlenen kilitler
 *   producer.c   : üretici iş parçacığı
 *   consumer.c   : tüketici (ve dönüştürücü) iş parçacığı
 *   deadlock.c   : bekleme grafiği (wait-for graph) ile kilitlenme tespiti
 *   metrics.c    : performans ölçümleri ve rapor
 *   simulation.c : sistemin kurulumu, başlatılması ve kapatılması
 *   main.c       : komut satırı ve giriş noktası
 */

#ifndef UTILS_H
#define UTILS_H

#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdint.h>
#include <time.h>

/* ========================================================================
 * 1. SABİTLER
 * ======================================================================== */

#define MAX_BUFFERS     8      /* Yapılandırmadaki en fazla tampon sayısı (A, B, ...) */
#define MAX_THREADS     64     /* En fazla iş parçacığı (Deney 2'de 20 gerekir)       */
#define MAX_NAME_LEN    16     /* Tampon / iş parçacığı kimliği uzunluğu              */
#define MAX_LINE_LEN    256    /* Yapılandırma dosyasında tek satırın azami uzunluğu  */

/*
 * Bekleme dilimi: iş parçacıkları kilit/semafor beklerken sonsuza dek
 * takılmaz; her WAIT_SLICE_MS'de bir "çalışmaya devam edilmeli mi?" diye
 * bakar. Böylece süre dolunca (veya kilitlenmede) program temiz kapanır.
 */
#define WAIT_SLICE_MS   100

/*
 * Dönüştürücü (B>C>A) girdi kilidini tutarken çıktı kilidini almadan önce
 * bu kadar bekler (kritik bölgedeki "dönüştürme işlemi" simülasyonu).
 * İki kilit arasındaki pencereyi genişletir; böylece Deney 3'te zıt sıralı
 * kilit alma tutarlı biçimde döngüsel beklemeye yol açar.
 */
#define NESTED_LOCK_DELAY_MS 2

/* Kilitlenme dedektörünün tarama aralığı (ms) */
#define DEADLOCK_SCAN_MS 500

/* Kilitlenme için "durum değişmedi" kabul edilen ardışık tarama sayısı */
#define DEADLOCK_CONFIRM_SCANS 2

/* ========================================================================
 * 2. SABİT TİPLİ SAYIMLAR (enum)
 * ======================================================================== */

/* İş parçacığı rolü */
typedef enum {
    THREAD_PRODUCER,        /* Yalnızca üretir:   P1>A          */
    THREAD_CONSUMER,        /* Yalnızca tüketir:  A>C1          */
    THREAD_TRANSFORMER      /* Tüketir + üretir:  B>C3>A        */
} ThreadType;

/* İş parçacığının anlık durumu (deadlock dedektörü bunu okur) */
typedef enum {
    STATE_INIT = 0,         /* Henüz başlamadı                              */
    STATE_RUNNING,          /* İş yapıyor                                   */
    STATE_SLEEPING,         /* sleep ile bekliyor (üretim/tüketim süresi)   */
    STATE_WAIT_LOCK,        /* Bir tamponun mutex'ini bekliyor              */
    STATE_WAIT_FULL,        /* Tampon dolu -> yer açılmasını bekliyor       */
    STATE_WAIT_EMPTY,       /* Tampon boş  -> veri gelmesini bekliyor       */
    STATE_FINISHED          /* Sonlandı                                     */
} ThreadState;

/* Log olay türleri (ödevin istediği en az 4 olay türü + bilgi/hata) */
typedef enum {
    LOG_INFO,
    LOG_PRODUCE,            /* Üretici bir öğe üretti                */
    LOG_CONSUME,            /* Tüketici bir öğe tüketti              */
    LOG_LOCK_ACQUIRE,       /* Kilit alındı                          */
    LOG_LOCK_RELEASE,       /* Kilit bırakıldı                       */
    LOG_WAIT,               /* Tampon dolu/boş nedeniyle beklemeye girdi */
    LOG_DEADLOCK,           /* Kilitlenme tespit edildi              */
    LOG_ERROR
} LogEvent;

/* Log olay türünü bit maskesine çevirir; ekran çıktısını süzmek için */
#define LOG_BIT(ev)    (1u << (ev))
#define LOG_MASK_ALL   0xFFFFFFFFu

/* ========================================================================
 * 3. VERİ YAPILARI
 * ======================================================================== */

/* ---- 3.1 Tamponda taşınan öğe ---------------------------------------- */
typedef struct {
    int       value;        /* Üretilen tamsayı                          */
    long long enqueue_ns;   /* Tampona girdiği an (bekleme süresi için)  */
} Item;

/* ---- 3.2 Tampon istatistikleri --------------------------------------- */
typedef struct {
    long long put_count;            /* Eklenen toplam öğe                 */
    long long get_count;            /* Çıkarılan toplam öğe               */
    long long total_item_wait_ns;   /* Öğelerin tamponda geçirdiği toplam süre */
    int       max_occupancy;        /* Görülen en yüksek doluluk          */
} BufferStats;

/* ---- 3.3 Sınırlı tampon (bounded buffer) -----------------------------
 * Klasik çözüm: mutex (karşılıklı dışlama) + empty/full semaforları.
 *   empty : boş yer sayısı  (üretici bekler)
 *   full  : dolu yer sayısı (tüketici bekler)
 * Dairesel kuyruk (head/tail) kullanılır.
 */
typedef struct {
    char            name[MAX_NAME_LEN]; /* "A", "B", ...                  */
    int             index;              /* buffers[] dizisindeki sırası   */
    int             capacity;           /* Yapılandırmadaki boyut         */
    Item           *items;              /* Dairesel kuyruk verisi         */
    int             head;               /* Okunacak sıradaki konum        */
    int             tail;               /* Yazılacak sıradaki konum       */
    int             count;              /* Anlık öğe sayısı              */

    pthread_mutex_t mutex;              /* Kritik bölge koruması          */
    sem_t           empty_slots;        /* Boş yer semaforu               */
    sem_t           full_slots;         /* Dolu yer semaforu              */

    atomic_int      lock_owner;         /* Mutex'i tutan thread indeksi (-1: yok) */
    BufferStats     stats;              /* Sadece mutex altında güncellenir */
} BoundedBuffer;

/* ---- 3.4 Yapılandırma ------------------------------------------------- */

/* Yapılandırmadaki tek bir tampon tanımı:  A[22] */
typedef struct {
    char name[MAX_NAME_LEN];
    int  size;
} BufferConfig;

/*
 * Yapılandırmadaki tek bir iş parçacığı tanımı.
 *   P1>A      -> PRODUCER,    input=-1, output=A
 *   A>C1      -> CONSUMER,    input=A,  output=-1
 *   B>C3>A    -> TRANSFORMER, input=B,  output=A
 *   P1:2      -> interval_ms = 2
 *
 * KİLİT SIRASI KURALI (Deney 3 için ek yapılandırma anahtarı YOKTUR):
 *   TRANSFORMER, girdi tamponunun kilidini tutarken çıktı tamponunun kilidini
 *   de alır (önce girdi, sonra çıktı). Dolayısıyla "A>C1>B" ile "B>C2>A"
 *   birlikte kullanılırsa kilitler zıt sırada alınır ve döngüsel bekleme
 *   oluşur. --ordered-locks seçeneğinde (sim->ordered_locks=1) ise iki tampon
 *   da küçük indeksliden başlayarak alınır; döngüsel kilit beklemesi olmaz.
 */
typedef struct {
    char       id[MAX_NAME_LEN];    /* "P1", "C3", ...                    */
    ThreadType type;
    int        input_buffer;        /* buffers[] indeksi, yoksa -1        */
    int        output_buffer;       /* buffers[] indeksi, yoksa -1        */
    int        interval_ms;         /* Üretim/tüketim süresi (ms)         */
} ThreadConfig;

/* Ayrıştırılmış tüm yapılandırma */
typedef struct {
    BufferConfig buffers[MAX_BUFFERS];
    int          buffer_count;
    ThreadConfig threads[MAX_THREADS];
    int          thread_count;
    int          duration_sec;      /* t:20 -> 20                         */
} SystemConfig;

/* ---- 3.5 İş parçacığı istatistikleri ---------------------------------- */
typedef struct {
    long long items_done;       /* Üretilen veya tüketilen öğe sayısı     */
    long long block_count;      /* Kaç kez bloke olundu                   */
    long long lock_wait_ns;     /* Mutex beklemesinde geçen toplam süre   */
    long long sem_wait_ns;      /* Semafor (dolu/boş) beklemesi toplamı   */
    long long max_block_ns;     /* En uzun tek bloke süresi               */
} ThreadStats;

/* ---- 3.6 Çalışma zamanı iş parçacığı bağlamı --------------------------
 * Her iş parçacığı pthread_create'e bu yapının adresiyle başlar.
 */
struct Simulation;  /* ileri bildirim */

typedef struct {
    int                index;       /* threads[] dizisindeki sırası       */
    const ThreadConfig *cfg;        /* Yapılandırma (salt okunur)         */
    struct Simulation *sim;         /* Ortak sisteme işaretçi             */
    pthread_t          tid;

    /* Deadlock dedektörünün okuduğu anlık durum (atomik) */
    atomic_int         state;           /* ThreadState                    */
    atomic_int         waiting_buffer;  /* Beklenen tampon indeksi (-1)   */
    atomic_llong       progress;        /* Her başarılı işlemde artar     */

    ThreadStats        stats;           /* Yalnızca sahibi yazar          */
} ThreadCtx;

/* ---- 3.7 Bekleme grafiği (Wait-for Graph) -----------------------------
 * Düğüm: iş parçacığı. Kenar  T1 -> T2 : "T1, T2'nin bir şey yapmasını bekliyor".
 *   - Kilit beklemesi : T -> kilidi tutan thread
 *   - Tampon dolu     : T -> o tamponu tüketen (aktif) thread'ler
 *   - Tampon boş      : T -> o tamponu üreten (aktif) thread'ler
 */
typedef struct {
    int n;                                      /* Düğüm sayısı           */
    unsigned char adj[MAX_THREADS][MAX_THREADS];/* Komşuluk matrisi       */
    unsigned char blocked[MAX_THREADS];         /* Düğüm bloke mu?        */
} WaitForGraph;

/* Tespit edilen kilitlenmenin özeti */
typedef struct {
    int found;                          /* 1: kilitlenme var              */
    int cycle[MAX_THREADS];             /* Döngüdeki thread indeksleri    */
    int cycle_len;
} DeadlockInfo;

/* ---- 3.8 Genel performans sonuçları ----------------------------------- */
typedef struct {
    double elapsed_sec;             /* Gerçek çalışma süresi              */
    long long total_produced;
    long long total_consumed;
    double throughput;              /* Tüketilen öğe / saniye             */
    double avg_item_wait_ms;        /* Öğenin tamponda ortalama bekleme   */
    double avg_thread_block_ms;     /* Thread başına toplam bloke süresi (ort.) */
    double total_block_ms;          /* Tüm thread'lerin toplam bloke süresi */
    int    deadlock_count;          /* Tespit edilen kilitlenme sayısı    */
    double cpu_user_sec;            /* (İsteğe bağlı) CPU kullanıcı süresi */
    double cpu_sys_sec;             /* (İsteğe bağlı) CPU sistem süresi   */
} MetricsReport;

/* ---- 3.9 Tüm sistemi tutan ana yapı ----------------------------------- */
typedef struct Simulation {
    SystemConfig   config;
    BoundedBuffer  buffers[MAX_BUFFERS];
    ThreadCtx      threads[MAX_THREADS];

    pthread_t      deadlock_tid;        /* Dedektör thread'i              */
    DeadlockInfo   last_deadlock;
    atomic_int     deadlock_count;

    atomic_int     running;             /* 0 olunca herkes çıkış yapar    */
    long long      start_ns;            /* Başlangıç zamanı (monotonik)   */
    int            ordered_locks;       /* 1: dönüştürücüler kilitleri küresel sırayla alır (--ordered-locks) */

    FILE          *log_file;            /* NULL ise yalnızca ekran        */
    unsigned       console_mask;        /* Ekrana yazılacak olay türleri (LOG_BIT) */
    pthread_mutex_t log_mutex;          /* Log satırlarının bölünmemesi için */

    MetricsReport  report;
} Simulation;

/* ========================================================================
 * 4. FONKSİYON PROTOTİPLERİ
 * ======================================================================== */

/* ---- 4.1 utils.c : yardımcılar --------------------------------------- */
long long now_ns(void);                         /* Monotonik saat (ns)    */
void      sleep_ms(int ms);                     /* nanosleep ile ms bekleme */
double    ns_to_ms(long long ns);
double    ns_to_sec(long long ns);
void      fatal_error(const char *fmt, ...);    /* Mesaj yaz + exit(1)    */
char     *trim(char *s);                        /* Baştaki/sondaki boşluğu at */
int       thread_index_by_id(const SystemConfig *cfg, const char *id);
int       buffer_index_by_name(const SystemConfig *cfg, const char *name);

/* ---- 4.2 logger.c : loglama ------------------------------------------ */
/* path NULL ise dosyaya yazılmaz. console_mask varsayılan olarak LOG_MASK_ALL. */
int  logger_init(Simulation *sim, const char *path);   /* 0: başarılı     */
void logger_close(Simulation *sim);
void log_event(Simulation *sim, LogEvent ev, const char *who,
               const char *fmt, ...) __attribute__((format(printf, 4, 5)));

/* ---- 4.3 config.c : yapılandırma ayrıştırıcısı ----------------------- */
int  config_load(const char *path, SystemConfig *cfg);     /* 0: başarılı */
int  config_validate(const SystemConfig *cfg);             /* >=3 thread vb. */
void config_print(const SystemConfig *cfg);

/* ---- 4.4 buffer.c : sınırlı tampon ve izlenen kilitler ---------------- */
int  buffer_init(BoundedBuffer *b, const char *name, int index, int capacity);
void buffer_destroy(BoundedBuffer *b);
int  buffer_is_full(BoundedBuffer *b);
int  buffer_is_empty(BoundedBuffer *b);

/* Başarılıysa 0, sistem kapanırken beklemeden çıkıldıysa -1 döner. */
int  buffer_put(Simulation *sim, ThreadCtx *t, BoundedBuffer *b, int value);
int  buffer_get(Simulation *sim, ThreadCtx *t, BoundedBuffer *b, Item *out);

/*
 * Dönüştürücü için atomik aktarım: girdi tamponunun kilidini tutarken çıktı
 * tamponunun kilidini alır (önce girdi, sonra çıktı), öğeyi girdiden çıktıya
 * taşır. moved: taşınan öğe. 0: başarılı, -1: kapanma/hata.
 */
int  buffer_transfer(Simulation *sim, ThreadCtx *t,
                     BoundedBuffer *in, BoundedBuffer *out, Item *moved);

/* Durumu dedektöre bildiren mutex sarmalayıcıları (log + sahip takibi) */
int  tracked_lock(Simulation *sim, ThreadCtx *t, BoundedBuffer *b);
void tracked_unlock(Simulation *sim, ThreadCtx *t, BoundedBuffer *b);

/* ---- 4.5 producer.c / consumer.c : iş parçacığı gövdeleri ------------ */
void *producer_thread(void *arg);       /* arg: ThreadCtx*                */
void *consumer_thread(void *arg);       /* CONSUMER ve TRANSFORMER        */


/* ---- 4.6 deadlock.c : kilitlenme tespiti ----------------------------- */
void *deadlock_thread(void *arg);       /* arg: Simulation*               */
void  deadlock_build_wfg(Simulation *sim, WaitForGraph *g);
int   deadlock_find_cycle(const WaitForGraph *g, DeadlockInfo *out);
void  deadlock_report(Simulation *sim, const DeadlockInfo *info);

/* ---- 4.7 metrics.c : performans -------------------------------------- */
void metrics_compute(Simulation *sim);                  /* report'u doldurur */
void metrics_print(const Simulation *sim);              /* Ekrana yazdırır   */
int  metrics_write_csv(const Simulation *sim, const char *path, const char *exp_name);

/* ---- 4.8 simulation.c : yaşam döngüsü -------------------------------- */
int  simulation_init(Simulation *sim, const char *config_path, const char *log_path);
int  simulation_run(Simulation *sim);       /* thread'leri başlat, süre bekle, kapat */
void simulation_cleanup(Simulation *sim);

#endif /* UTILS_H */
