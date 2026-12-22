/*
 * buffer.c - Sınırlı tampon (bounded buffer) ve izlenen kilitler.
 *
 * SENKRONİZASYON TASARIMI (klasik üretici-tüketici çözümü):
 *   - mutex        : tamponun iç durumunu (head, tail, count) korur;
 *                    karşılıklı dışlamayı ve kritik bölge korumasını sağlar.
 *   - empty_slots  : boş yer sayısını sayan semafor. Tampon doluyken
 *                    üreticiler burada bekler.
 *   - full_slots   : dolu yer sayısını sayan semafor. Tampon boşken
 *                    tüketiciler burada bekler.
 *
 * Sıra her zaman şudur: önce semafor (yer/veri ayır), sonra mutex.
 * Beklerken mutex tutulmadığı için üretici ile tüketici birbirini tıkamaz.
 *
 * KAPANMA GÜVENLİĞİ: Tüm beklemeler WAIT_SLICE_MS'lik dilimlerle yapılır.
 * Her dilimde sim->running kontrol edilir; süre dolunca veya kilitlenme
 * tespit edilince bekleyen thread'ler sonsuza kadar takılmadan çıkar.
 *
 * DEADLOCK DEDEKTÖRÜ İÇİN İZLEME: Thread bir şey beklerken state ve
 * waiting_buffer alanlarını, bir kilidi tutarken ilgili tamponun
 * lock_owner alanını günceller; dedektör bu bilgilerle bekleme grafiği kurar.
 */

#include "utils.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* ====================================================================
 * Küçük yardımcılar (modül içi)
 * ==================================================================== */

/* Beklemeye girerken: önce hangi tamponu beklediğini, sonra durumu yaz. */
static void set_wait_state(ThreadCtx *t, ThreadState state, int buffer_index)
{
    atomic_store(&t->waiting_buffer, buffer_index);
    atomic_store(&t->state, state);
}

/* Beklemeden çıkarken: önce durumu, sonra tampon bilgisini temizle. */
static void clear_wait_state(ThreadCtx *t)
{
    atomic_store(&t->state, STATE_RUNNING);
    atomic_store(&t->waiting_buffer, -1);
}

/* Şimdi + ms zamanını mutlak (CLOCK_REALTIME) olarak üretir; timedwait için. */
static void make_deadline(struct timespec *ts, int ms)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec  += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000L;
    }
}

/* Bir bloke olayını iş parçacığının istatistiklerine işler. */
static void account_block(ThreadCtx *t, long long ns, int is_lock_wait)
{
    if (is_lock_wait)
        t->stats.lock_wait_ns += ns;
    else
        t->stats.sem_wait_ns += ns;

    t->stats.block_count++;
    if (ns > t->stats.max_block_ns)
        t->stats.max_block_ns = ns;
}

/*
 * Semaforu bekler. Önce beklemeden almayı dener (hızlı yol); alamazsa
 * "bloke" olur, durumunu dedektöre bildirir ve dilim dilim bekler.
 * Dönüş: 0 semafor alındı, -1 sistem kapanıyor/hata.
 */
static int wait_semaphore(Simulation *sim, ThreadCtx *t, sem_t *sem,
                          BoundedBuffer *b, ThreadState wait_state)
{
    if (sem_trywait(sem) == 0)
        return 0;

    set_wait_state(t, wait_state, b->index);
    log_event(sim, LOG_WAIT, t->cfg->id, "%s tamponu %s, bekliyor",
              b->name, wait_state == STATE_WAIT_FULL ? "dolu" : "bos");

    long long start = now_ns();
    int rc = -1;

    while (atomic_load(&sim->running)) {
        struct timespec deadline;
        make_deadline(&deadline, WAIT_SLICE_MS);

        if (sem_timedwait(sem, &deadline) == 0) {
            rc = 0;
            break;
        }
        if (errno != ETIMEDOUT && errno != EINTR) {
            log_event(sim, LOG_ERROR, t->cfg->id, "sem_timedwait hatasi: %s", strerror(errno));
            break;
        }
    }

    account_block(t, now_ns() - start, 0);
    clear_wait_state(t);
    return rc;
}

/* ====================================================================
 * Tampon yaşam döngüsü
 * ==================================================================== */

int buffer_init(BoundedBuffer *b, const char *name, int index, int capacity)
{
    memset(b, 0, sizeof *b);

    if (capacity <= 0) {
        fprintf(stderr, "[HATA] tampon %s: gecersiz boyut %d\n", name, capacity);
        return -1;
    }

    b->items = calloc((size_t)capacity, sizeof(Item));
    if (b->items == NULL) {
        perror("tampon belleği ayrilamadi");
        return -1;
    }

    snprintf(b->name, sizeof b->name, "%s", name);
    b->index    = index;
    b->capacity = capacity;
    atomic_init(&b->lock_owner, -1);

    /*
     * Hata denetimli (errorcheck) mutex: bir thread kendi tuttuğu kilidi tekrar
     * almaya kalkarsa sessizce takılmak yerine EDEADLK hatası döner.
     */
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    int rc = pthread_mutex_init(&b->mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    if (rc != 0) {
        fprintf(stderr, "[HATA] tampon %s: mutex olusturulamadi: %s\n", name, strerror(rc));
        free(b->items);
        b->items = NULL;
        return -1;
    }

    /* Başlangıçta: tüm yerler boş, hiç veri yok */
    if (sem_init(&b->empty_slots, 0, (unsigned)capacity) != 0 ||
        sem_init(&b->full_slots, 0, 0) != 0) {
        perror("semafor olusturulamadi");
        pthread_mutex_destroy(&b->mutex);
        free(b->items);
        b->items = NULL;
        return -1;
    }
    return 0;
}

void buffer_destroy(BoundedBuffer *b)
{
    if (b->items == NULL)
        return;                     /* hiç kurulmamış veya zaten yok edilmiş */

    sem_destroy(&b->empty_slots);
    sem_destroy(&b->full_slots);
    pthread_mutex_destroy(&b->mutex);
    free(b->items);
    b->items = NULL;
}

/* Not: Aşağıdaki iki kontrol, tamponun iç durumunu okur; çağıran mutex'i tutmalıdır. */
int buffer_is_full(BoundedBuffer *b)  { return b->count >= b->capacity; }
int buffer_is_empty(BoundedBuffer *b) { return b->count == 0; }

/* ====================================================================
 * İzlenen kilitler
 * ==================================================================== */

/*
 * Tamponun mutex'ini alır. Kilit doluysa thread STATE_WAIT_LOCK durumuna
 * geçer; dedektör "kim kimi bekliyor" bilgisini buradan okur.
 * Dönüş: 0 kilit alındı, -1 sistem kapanıyor/hata (kilit ALINMADI).
 */
int tracked_lock(Simulation *sim, ThreadCtx *t, BoundedBuffer *b)
{
    int rc = pthread_mutex_trylock(&b->mutex);

    if (rc == EBUSY) {
        /* Kilit başkasında: bloke ol ve dilim dilim bekle */
        set_wait_state(t, STATE_WAIT_LOCK, b->index);
        long long start = now_ns();

        while (rc == EBUSY || rc == ETIMEDOUT) {
            if (!atomic_load(&sim->running))
                break;              /* kapanıyoruz: vazgeç */
            struct timespec deadline;
            make_deadline(&deadline, WAIT_SLICE_MS);
            rc = pthread_mutex_timedlock(&b->mutex, &deadline);
        }

        account_block(t, now_ns() - start, 1);
        clear_wait_state(t);
    }

    if (rc != 0) {
        if (rc != EBUSY && rc != ETIMEDOUT)
            log_event(sim, LOG_ERROR, t->cfg->id, "%s kilidi alinamadi: %s",
                      b->name, strerror(rc));
        return -1;
    }

    atomic_store(&b->lock_owner, t->index);
    log_event(sim, LOG_LOCK_ACQUIRE, t->cfg->id, "%s kilidini aldi", b->name);
    return 0;
}

/*
 * Kilidi bırakır. Log, mutex bırakılmadan ÖNCE yazılır; böylece başka bir
 * thread'in "kilidi aldı" satırı bizim "bıraktı" satırımızdan önce görünmez.
 */
void tracked_unlock(Simulation *sim, ThreadCtx *t, BoundedBuffer *b)
{
    log_event(sim, LOG_LOCK_RELEASE, t->cfg->id, "%s kilidini birakti", b->name);
    atomic_store(&b->lock_owner, -1);

    int rc = pthread_mutex_unlock(&b->mutex);
    if (rc != 0)
        log_event(sim, LOG_ERROR, t->cfg->id, "%s kilidi birakilamadi: %s",
                  b->name, strerror(rc));
}

/* ====================================================================
 * Kritik bölge içi ham işlemler (çağıran ilgili mutex'i TUTUYOR olmalı)
 * ==================================================================== */

/* Kuyruğun sonuna öğe ekler. Dolu ise -1 (semafor doğruysa asla olmamalı). */
static int insert_locked(Simulation *sim, ThreadCtx *t, BoundedBuffer *b, int value)
{
    if (buffer_is_full(b)) {
        log_event(sim, LOG_ERROR, t->cfg->id, "%s dolu iken ekleme denendi!", b->name);
        return -1;
    }

    Item *slot = &b->items[b->tail];
    slot->value      = value;
    slot->enqueue_ns = now_ns();            /* tamponda bekleme süresi için */

    b->tail = (b->tail + 1) % b->capacity;  /* dairesel kuyruk */
    b->count++;
    b->stats.put_count++;
    if (b->count > b->stats.max_occupancy)
        b->stats.max_occupancy = b->count;
    return 0;
}

/* Kuyruğun başındaki öğeyi okur (silmez). Boş ise -1. */
static int peek_locked(Simulation *sim, ThreadCtx *t, BoundedBuffer *b, Item *out)
{
    if (buffer_is_empty(b)) {
        log_event(sim, LOG_ERROR, t->cfg->id, "%s bos iken okuma denendi!", b->name);
        return -1;
    }
    *out = b->items[b->head];
    return 0;
}

/* Kuyruğun başındaki öğeyi siler ve tamponda bekleme süresini kaydeder. */
static void drop_head_locked(BoundedBuffer *b)
{
    b->stats.total_item_wait_ns += now_ns() - b->items[b->head].enqueue_ns;
    b->head = (b->head + 1) % b->capacity;
    b->count--;
    b->stats.get_count++;
}

/* ====================================================================
 * Genel ekleme / çıkarma
 * ==================================================================== */

/* Tampona öğe ekler; tampon doluysa yer açılana kadar bekler. */
int buffer_put(Simulation *sim, ThreadCtx *t, BoundedBuffer *b, int value)
{
    /* 1) Boş yer ayır (doluysa burada bekler) */
    if (wait_semaphore(sim, t, &b->empty_slots, b, STATE_WAIT_FULL) != 0)
        return -1;

    /* 2) Kritik bölge: ekleme */
    if (tracked_lock(sim, t, b) != 0) {
        sem_post(&b->empty_slots);          /* ayırdığımız yeri geri ver */
        return -1;
    }
    int rc = insert_locked(sim, t, b, value);
    if (rc == 0)    /* Log, kilit bırakılmadan yazılır: tüketim logundan önce görünür */
        log_event(sim, LOG_PRODUCE, t->cfg->id, "uretti: %d -> %s", value, b->name);
    tracked_unlock(sim, t, b);

    /* 3) Tüketicilere "yeni veri var" haberi */
    if (rc == 0) {
        sem_post(&b->full_slots);
        atomic_fetch_add(&t->progress, 1);
    } else {
        sem_post(&b->empty_slots);
    }
    return rc;
}

/* Tampondan öğe çıkarır; tampon boşsa veri gelene kadar bekler. */
int buffer_get(Simulation *sim, ThreadCtx *t, BoundedBuffer *b, Item *out)
{
    /* 1) Bir öğe ayır (boşsa burada bekler) */
    if (wait_semaphore(sim, t, &b->full_slots, b, STATE_WAIT_EMPTY) != 0)
        return -1;

    /* 2) Kritik bölge: okuma + silme */
    if (tracked_lock(sim, t, b) != 0) {
        sem_post(&b->full_slots);           /* ayırdığımız öğeyi geri ver */
        return -1;
    }
    int rc = peek_locked(sim, t, b, out);
    if (rc == 0) {
        drop_head_locked(b);
        log_event(sim, LOG_CONSUME, t->cfg->id, "tuketti: %d <- %s", out->value, b->name);
    }
    tracked_unlock(sim, t, b);

    /* 3) Üreticilere "yer açıldı" haberi */
    if (rc == 0) {
        sem_post(&b->empty_slots);
        atomic_fetch_add(&t->progress, 1);
    } else {
        sem_post(&b->full_slots);
    }
    return rc;
}

/* ====================================================================
 * Dönüştürücü için atomik aktarım (girdi -> çıktı)
 * ==================================================================== */

/*
 * Aktarım, iki tamponun kilidi birlikte tutularak yapılır. Öğe çıktıya
 * yazıldıktan sonra girdiden silinir; aktarım ya tamamen olur ya hiç olmaz.
 *
 * KİLİT SIRASI:
 *   Varsayılan (ordered_locks=0): önce girdi, sonra çıktı tamponunun kilidi.
 *     "A>C1>B" ile "B>C2>A" birlikte çalışırsa kilitler zıt sırada alınır:
 *       C1: A'yı tutar, B'yi ister      C2: B'yi tutar, A'yı ister
 *     Bu, Deney 3'ün döngüsel bekleme (deadlock) senaryosudur.
 *   --ordered-locks (ordered_locks=1): her dönüştürücü, yönünden bağımsız
 *     olarak önce küçük indeksli tamponun kilidini alır (küresel kilit sırası).
 *     Döngüsel kilit beklemesi imkânsız olur; Deney 5 böylece 60 sn çalışır.
 */
int buffer_transfer(Simulation *sim, ThreadCtx *t,
                    BoundedBuffer *in, BoundedBuffer *out, Item *moved)
{
    if (in == out) {
        /* Aynı tamponun kilidini iki kez almak kendi kendine kilitlenmedir */
        log_event(sim, LOG_ERROR, t->cfg->id, "girdi ve cikti ayni tampon (%s)", in->name);
        return -1;
    }

    /* 1) Girdiden bir öğe, çıktıda bir yer ayır (gerekirse bekle) */
    if (wait_semaphore(sim, t, &in->full_slots, in, STATE_WAIT_EMPTY) != 0)
        return -1;
    if (wait_semaphore(sim, t, &out->empty_slots, out, STATE_WAIT_FULL) != 0) {
        sem_post(&in->full_slots);
        return -1;
    }

    /* 2) Kilit sırasını belirle (varsayılan: girdi önce; küresel sırada: küçük indeks önce) */
    BoundedBuffer *first  = in;
    BoundedBuffer *second = out;
    if (sim->ordered_locks && out->index < in->index) {
        first  = out;
        second = in;
    }

    /* 3) İlk kilit, kritik bölgedeki "dönüştürme" gecikmesi, ardından ikinci kilit */
    if (tracked_lock(sim, t, first) != 0) {
        sem_post(&in->full_slots);
        sem_post(&out->empty_slots);
        return -1;
    }
    sleep_ms(NESTED_LOCK_DELAY_MS);

    int rc = -1;
    if (tracked_lock(sim, t, second) == 0) {
        rc = peek_locked(sim, t, in, moved);
        if (rc == 0)
            rc = insert_locked(sim, t, out, moved->value);
        if (rc == 0) {
            drop_head_locked(in);           /* yalnızca çıktıya yazıldıysa sil */
            log_event(sim, LOG_CONSUME, t->cfg->id, "tuketti: %d <- %s",
                      moved->value, in->name);
            log_event(sim, LOG_PRODUCE, t->cfg->id, "uretti: %d -> %s",
                      moved->value, out->name);
        }
        tracked_unlock(sim, t, second);
    }
    tracked_unlock(sim, t, first);

    /* 4) Semaforları sonuca göre güncelle */
    if (rc == 0) {
        sem_post(&in->empty_slots);         /* girdide yer açıldı   */
        sem_post(&out->full_slots);         /* çıktıda veri oluştu  */
        atomic_fetch_add(&t->progress, 1);
    } else {
        sem_post(&in->full_slots);          /* ayırdıklarımızı geri ver */
        sem_post(&out->empty_slots);
    }
    return rc;
}
