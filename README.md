# Didotrio — İşletim Sistemleri 2026 Dönem Projesi

Sakarya Üniversitesi Bilgisayar Mühendisliği Bölümü 2026-2027 Güz İşletim Sistemleri dersi kapsamında C dilinde geliştirilmiş çoklu iş parçacıklı **Üretici-Tüketici (Producer-Consumer)**, **kilitlenme (deadlock) tespiti** ve **performans analizi** uygulamasıdır.

## Derleme ve Çalıştırma

Projeyi derlemek için kök dizinde `make` komutunu çalıştırın (çalıştırılabilir dosya: `./didotrio`):

~~~bash
make            # Projeyi derler (./didotrio)
make rebuild    # Temizleyip yeniden derler
make clean      # build/ klasörünü ve ./didotrio dosyasını siler
~~~

### Deneyleri Çalıştırma

Hazır 5 deney senaryosu `Makefile` hedefleriyle doğrudan çalıştırılabilir. Çıktılar `tee` ile hem ekrana yazdırılır hem `logs/expN.log` dosyasına kaydedilir:

~~~bash
make run-exp1   # Deney 1: Düşük yük
make run-exp2   # Deney 2: Yüksek yük
make run-exp3   # Deney 3: Kilitlenme (Deadlock)
make run-exp4   # Deney 4: Darboğaz
make run-exp5   # Deney 5: Döngüsel bağımlılık
make run-all    # Tüm deneyleri sırayla çalıştırır
~~~

### Doğrudan Komut Satırı Kullanımı

~~~bash
./didotrio <yapilandirma_dosyasi> [secenekler]
~~~

Seçenekler:
- `-l, --log <dosya>`: Olay loglarını ek olarak belirtilen dosyaya yazar (varsayılan kapalıdır; `make run-expN` çıktıyı `tee` ile kaydeder).
- `-c, --csv <dosya>`: Performans özetini belirtilen CSV dosyasına ekler.
- `-v, --verbose`: Kilit alma/bırakma dahil tüm olayları ekrana yazar.
- `--compact`: Yalnızca üretim, tüketim, kilitlenme, bilgi ve hata olaylarını ekrana yazar.
- `-q, --quiet`: Yalnızca bilgi, kilitlenme ve hata olaylarını ekrana yazar.
- `-h, --help`: Yardım mesajını gösterir.

Varsayılan (otomatik) modda düşük yükte (Deney 1) tüm kilit logları, yüksek yükte (Deney 2–5) ise ekranı aşırı şişirmemek için üretim, tüketim ve kilitlenme olayları gösterilir. Uygulama kilitlenme tespit edildiğinde temiz kapanır ve çıkış kodu `0` döner (yalnızca argüman, yapılandırma veya başlatma hatasında `1` döner).

## Yapılandırma Dosyası Söz Dizimi

Yapılandırma dosyaları metin tabanlıdır ve `//` ile başlayan yorum kısımları yoksayılır:

~~~text
A[22]           // A tamponunun kapasitesi (22 öğe)
B[12]           // B tamponunun kapasitesi (12 öğe)
t:60            // Çalışma süresi (saniye)

P1>A            // Üretici (PRODUCER): A tamponuna üretir
A>C1            // Tüketici (CONSUMER): A tamponundan tüketir
B>C3>A          // Dönüştürücü (TRANSFORMER): B'den tüketir, A'ya üretir

P1:10           // P1 iş parçacığının üretim aralığı (10 ms)
C1:10           // C1 iş parçacığının tüketim süresi (10 ms)
C3:10           // C3 iş parçacığının işleme süresi (10 ms)
~~~

- Geçerli bir yapılandırmada en az 3 iş parçacığı bulunmalıdır.

## Kilit Sırası Kuralı (Kilitlenme Senaryosu)

Kilitlenme oluşturmak için yapılandırma dosyasında ek bir anahtar bulunmaz. `TRANSFORMER` türündeki iş parçacıkları atomik aktarım sırasında **önce girdi tamponunun kilidini alır, bu kilidi bırakmadan çıktı tamponunun kilidini ister**.

Dolayısıyla aynı yapılandırmada `A>C1>B` (önce `A`, sonra `B`) ve `B>C2>A` (önce `B`, sonra `A`) birlikte tanımlandığında kilitler zıt sırada alınır ve doğal olarak döngüsel bekleme (kilitlenme) oluşur.

## Klasör Yapısı

~~~text
Didotrio/
├── Makefile                # Derleme ve deney hedefleri
├── README.md               # Proje dokümantasyonu
├── configs/                # 5 deney yapılandırma dosyası (exp1.conf .. exp5.conf)
├── src/
│   ├── main.c              # Komut satırı arayüzü ve program giriş noktası
│   ├── simulation.c        # Sistem yaşam döngüsü (başlatma, çalıştırma, kapatma)
│   ├── config.c            # Yapılandırma dosyası ayrıştırıcısı ve doğrulayıcı
│   ├── buffer.c            # Sınırlı tampon (bounded buffer) ve izlenen kilitler
│   ├── producer.c          # Üretici iş parçacığı gövdesi
│   ├── consumer.c          # Tüketici ve dönüştürücü iş parçacığı gövdesi
│   ├── deadlock.c          # Bekleme grafiği (Wait-for Graph) ile kilitlenme tespiti
│   ├── metrics.c           # Performans ölçümleri, özet rapor ve CSV çıktısı
│   ├── logger.c            # İş parçacığı güvenli (thread-safe) loglama
│   └── common/
│       ├── utils.h         # Ortak sabitler, veri yapıları ve prototipler
│       └── utils.c         # Zaman ve yardımcı fonksiyonlar
├── logs/                   # Deney çalıştırma çıktıları (make run-expN)
└── docs/                   # Teknik rapor (REPORT.pdf)
~~~
