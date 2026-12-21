# CameraShmDemo


## 1. Mimari

```text
/dev/video0 ---- CameraSource ---- thread 0 ---\
/dev/video1 ---- CameraSource ---- thread 1 ----\
/dev/video2 ---- CameraSource ---- thread 2 -----+--> writer --> SHM Ring --> ReaderCore --> ReaderThread --> Qt
/dev/video3 ---- CameraSource ---- thread 3 ----/
                                                   \\--> Debug Tap --> Raw Monitor
```

### En onemli fikir

`CameraSource` fiziksel kameranin formatini writer'dan saklar.

- Kamera **616x512 UYVY** verebiliyorsa: `DIRECT` kopya.
- UYVY yoksa ama destekledigimiz YUYV/Bayer modu varsa: uygun mod otomatik secilir ve UYVY'ye cevrilir.
- Gelistirme Arducam'i BA10 oldugu icin OpenCV conversion yolu kullanir.
- Final 4 kamera 616x512 UYVY destekledigi icin conversion gerektirmez.

Shared memory'ye giren veri her zaman:

```text
616 x 512
UYVY 4:2:2
stride = 1232 byte
frame = 630784 byte
```

### `camera_source.cpp`

Tek kamerayla ilgili her sey:

1. `/dev/videoX` acma
2. V4L2 formatlarini sorgulama
3. en uygun modu secme
4. MMAP buffer kurma
5. en yeni frame'i alma
6. gerekiyorsa OpenCV conversion
7. 616x512 UYVY dondurme

### `writer.cpp`

Coklu kamerayla ilgili her sey:

1. 1-4 kamerayi acma
2. her kamera icin bir `std::thread`
3. her thread'de son frame'i tutma (`latest-frame-wins`)
4. yeni frame'leri tek grup yapma
5. timestamp farkini olcme
6. shared memory ring'e yazma

Bu nedenle projeyi okurken ilk bakilacak iki dosya bunlardir.

## 3. Dosya yapisi

```text
MultiCameraShm/
├── CMakeLists.txt
├── README_TR.md
├── config/
│   └── app.ini
├── include/
│   ├── app_config.h
│   ├── camera_source.h
│   ├── frame_protocol.h
│   ├── shared_ring.h
│   ├── ring_buffer.h
│   ├── transport_sysv.h
│   ├── reader_core.h
│   └── debug_tap.h
└── src/
    ├── common/
    │   ├── app_config.cpp
    │   ├── transport_sysv.c
    │   ├── ring_buffer.c
    │   └── debug_tap.c
    ├── writer/
    │   ├── camera_source.cpp
    │   └── writer.cpp
    ├── reader/
    │   ├── reader_core.c
    │   └── reader.c
    ├── display/
    │   ├── main.cpp
    │   ├── main_window.h/.cpp
    │   └── reader_thread.h/.cpp
    └── raw_monitor/
        ├── main.cpp
        └── raw_monitor_window.h/.cpp
```

## 4. Config

Config **zorunlu degildir**.

Normal durumda sadece:

```ini
[cameras]
devices=auto

[display]
layout=1x4
```

### Kamera secimini sabitlemek istersen

```ini
[cameras]
devices=/dev/video0,/dev/video1,/dev/video2,/dev/video3
```

Bir yuvayi bilerek bos birakmak istersen:

```ini
[cameras]
devices=/dev/video0,-,/dev/video2,-
```

Qt'de bos yuvalar siyah `NO CAMERA` gorunur.

### 1x4 ekran

```ini
[display]
layout=1x4
```

Baska kamera formatlari, stride, Bayer max degeri, capture width vb. kullanicinin config'e yazmasi gerekmez.

## 5. Build

Gerekli temel paketler:

```bash
sudo apt update
sudo apt install -y build-essential cmake pkg-config qtbase5-dev libopencv-dev v4l-utils
```

Temiz build:

```bash
cd ~/MultiCameraShm
rm -rf build-cmake
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Debug
cmake --build build-cmake -j$(nproc)
```

## 6. Calistirma

Terminal 1:

```bash
cd ~/MultiCameraShm
./build-cmake/qt_reader
```

Qt'de **Baslat**.

Terminal 2:

```bash
cd ~/MultiCameraShm
./build-cmake/writer
```

Raw monitor istersen:

```bash
./build-cmake/raw_monitor
```

## 7. Qt davranisi

Ekranda her zaman 4 yuva vardir:

```text
CAMERA 0 | CAMERA 1 | CAMERA 2 | CAMERA 3
```

Durumlar:

- `WAITING`   : writer/shared memory bekleniyor
- `NO CAMERA` : bu kamera aktif degil / bulunamadi
- `NO FRAME`  : kamera aktif ama henuz frame gelmedi
- goruntu     : frame geliyor

Pencere buyuyup kuculdukce goruntuler `KeepAspectRatio` ile alana fit edilir.

## 8. Thread mantigi

Dort kamera varsa dort capture thread vardir:

```text
thread0 -> camera0 son frame
thread1 -> camera1 son frame
thread2 -> camera2 son frame
thread3 -> camera3 son frame
```

Writer ana dongusu her aktif kameradan yeni frame geldiginde snapshot alir ve bir grup yazar.

Hizli kamera eski frame'leri biriktirmez. Sadece en yeni frame tutulur. Bu canli goruntude gecikmenin buyumesini engeller.

## 9. Sync

Her grupta en erken ve en gec kamera timestamp'i arasindaki fark olculur.

```text
sync = max(timestamp) - min(timestamp)
```

10 ms altinda `OK`, ustunde `SYNC WARN` yazilir.

Bu olcum fiziksel kameralarin hardware-sync oldugu anlamina gelmez; bize frame'lerin zaman olarak ne kadar yakin geldigini gosterir.

## 10. Hedef 4 kamera

Hedef cihazlarda uygulama sunu otomatik sececektir:

```text
/dev/video0 -> 616x512 UYVY @31 -> DIRECT
/dev/video1 -> 616x512 UYVY @31 -> DIRECT
/dev/video2 -> 616x512 UYVY @31 -> DIRECT
/dev/video3 -> 616x512 UYVY @31 -> DIRECT
```

Arducam gelistirme cihazinda ise ornek yol:

```text
/dev/video0 -> 1280x720 BA10 -> OpenCV -> 616x512 UYVY [CONVERT]
```

## 11. Baska bilgisayara tasima

Kaynak klasorunu tasi. `build-cmake` klasorunu tasima.

Yeni bilgisayarda build'i sifirdan al:

```bash
cd ~/MultiCameraShm
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Debug
cmake --build build-cmake -j$(nproc)
```

## 12. Kodu hangi sirayla oku?

Projeyi anlamak icin onerilen sira:

1. `include/frame_protocol.h`
2. `include/camera_source.h`
3. `src/writer/camera_source.cpp`
4. `src/writer/writer.cpp`
5. `include/shared_ring.h`
6. `src/common/ring_buffer.c`
7. `src/reader/reader_core.c`
8. `src/display/reader_thread.cpp`
9. `src/display/main_window.cpp`