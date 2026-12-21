#define _POSIX_C_SOURCE 200809L

#include "app_config.h"
#include "camera_source.h"
#include "debug_tap.h"
#include "frame_protocol.h"
#include "ring_buffer.h"
#include "transport_sysv.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

/*
 * Final transport sabitimiz.
 * Hedef 4 kamera bu formati dogrudan verebiliyor.
 */
constexpr uint32_t kOutputWidth = 616u;
constexpr uint32_t kOutputHeight = 512u;
constexpr uint32_t kBufferGroups = 4u;
constexpr uint64_t kSyncToleranceNs = 10ULL * 1000ULL * 1000ULL;
constexpr uint32_t kRingTimeoutMs = 250u;

volatile sig_atomic_t g_signalStop = 0;

struct CameraRuntime {
    uint32_t cameraId = 0u;
    std::unique_ptr<CameraSource> source;
    std::thread thread;

    std::mutex mutex;
    CameraFrame latest;
    bool hasFrame = false;
    bool failed = false;
    std::string error;

    uint64_t lastUsedSourceSequence = UINT64_MAX;
};

void signalHandler(int)
{
    g_signalStop = 1;
}

bool installSignalHandlers()
{
    struct sigaction action {};
    action.sa_handler = signalHandler;
    sigemptyset(&action.sa_mask);
    return sigaction(SIGINT, &action, nullptr) == 0 &&
        sigaction(SIGTERM, &action, nullptr) == 0;
}

std::array<std::string, MAX_CAMERA_COUNT> selectDevices(const AppConfig &config)
{
    std::array<std::string, MAX_CAMERA_COUNT> selected {};

    if (!config.autoDevices) return config.devices;

    const std::vector<std::string> found = discoverCameraDevices();
    for (size_t i = 0u; i < found.size() && i < selected.size(); ++i) {
        selected[i] = found[i];
    }
    return selected;
}

bool frameIsNew(const CameraRuntime &camera)
{
    return camera.hasFrame && camera.latest.sourceSequence != camera.lastUsedSourceSequence;
}

bool allCamerasReady(
    const std::array<std::unique_ptr<CameraRuntime>, MAX_CAMERA_COUNT> &cameras,
    uint32_t activeMask)
{
    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        if ((activeMask & (1u << id)) == 0u) continue;
        CameraRuntime &camera = *cameras[id];
        std::lock_guard<std::mutex> lock(camera.mutex);
        if (camera.failed || !frameIsNew(camera)) return false;
    }
    return true;
}

bool anyCameraFailed(
    const std::array<std::unique_ptr<CameraRuntime>, MAX_CAMERA_COUNT> &cameras,
    uint32_t activeMask,
    std::string &message)
{
    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        if ((activeMask & (1u << id)) == 0u) continue;
        CameraRuntime &camera = *cameras[id];
        std::lock_guard<std::mutex> lock(camera.mutex);
        if (camera.failed) {
            message = "Camera " + std::to_string(id) + ": " + camera.error;
            return true;
        }
    }
    return false;
}

int writeFrame(
    SharedRing *ring,
    const FrameDescriptor &descriptor,
    const uint8_t *payload)
{
    while (g_signalStop == 0) {
        if (ring_write_frame(ring, &descriptor, payload, kRingTimeoutMs) == 0) return 0;
        if (errno != ETIMEDOUT) return -1;
    }
    errno = ECANCELED;
    return -1;
}

} // namespace

int main(int argc, char *argv[])
{
    const char *configPath = nullptr;
    bool simulate4 = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--simulate-4") == 0) {
            simulate4 = true;
            continue;
        }

        if (configPath == nullptr) {
            configPath = argv[i];
            continue;
        }

        std::fprintf(stderr, "Kullanim: %s [config/app.ini] [--simulate-4]\n", argv[0]);
        return EXIT_FAILURE;
    }

    AppConfig config;
    std::string configError;

    if (!loadAppConfig(configPath, config, configError)) {
        std::fprintf(stderr, "Config hatasi: %s\n", configError.c_str());
        return EXIT_FAILURE;
    }

    if (!installSignalHandlers()) {
        std::perror("sigaction");
        return EXIT_FAILURE;
    }

    std::setvbuf(stdout, nullptr, _IONBF, 0);

    const std::array<std::string, MAX_CAMERA_COUNT> devices = selectDevices(config);
    std::array<std::unique_ptr<CameraRuntime>, MAX_CAMERA_COUNT> cameras;

    uint32_t activeCount = 0u;
    uint32_t activeMask = 0u;
    uint32_t captureMask = 0u;

    std::printf("MultiCameraShm Writer\n");
    std::printf("=====================\n");
    const std::string resolutionText = config.captureWidth == 0u
        ? std::string("auto")
        : std::to_string(config.captureWidth) + "x" + std::to_string(config.captureHeight);
    const std::string formatText = config.captureFormat.empty()
        ? std::string("auto")
        : config.captureFormat;
    const std::string fpsText = config.captureFps == 0u
        ? std::string("auto")
        : std::to_string(config.captureFps);

    std::printf("\nCalisma Modu\n");
    std::printf("------------\n");
    std::printf("Kamera secimi   : %s\n", config.autoDevices ? "AUTO" : "CONFIG");
    std::printf(
        "Capture ayari   : resolution=%s | format=%s | fps=%s\n",
        resolutionText.c_str(),
        formatText.c_str(),
        fpsText.c_str());

    std::printf(
        "Test modu       : %s\n",
        simulate4
            ? "SIMULATE-4 (1 fiziksel kamera -> 4 logical kamera)"
            : "KAPALI");

    /*
     * NORMAL: her fiziksel kamera kendi logical ID'sine acilir.
     * SIMULATE-4: tek fiziksel kamera acilir, ayni frame Camera 0..3
     * olarak SHM'e yazilir.
     */
    std::printf("\nKamera Kaynaklari\n");
    std::printf("-----------------\n");

    if (!simulate4) {
        for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
            if (devices[id].empty()) {
                std::printf("Camera %u       : NO CAMERA\n", id);
                continue;
            }

            auto runtime = std::make_unique<CameraRuntime>();
            runtime->cameraId = id;
            runtime->source = std::make_unique<CameraSource>();

            std::string error;
            if (!runtime->source->open(
                    devices[id],
                    kOutputWidth,
                    kOutputHeight,
                    config.captureWidth,
                    config.captureHeight,
                    config.captureFormat,
                    config.captureFps,
                    error)) {
                std::fprintf(stderr, "Camera %u       : kullanilamiyor (%s)\n", id, error.c_str());
                continue;
            }

            std::printf("Kamera %-2u       : %s\n", id, runtime->source->description().c_str());

            activeMask |= (1u << id);
            captureMask |= (1u << id);
            ++activeCount;
            cameras[id] = std::move(runtime);
        }
    } else {
        bool sourceOpened = false;

        for (uint32_t slot = 0u; slot < MAX_CAMERA_COUNT && !sourceOpened; ++slot) {
            if (devices[slot].empty()) continue;

            auto runtime = std::make_unique<CameraRuntime>();
            runtime->cameraId = 0u;
            runtime->source = std::make_unique<CameraSource>();

            std::string error;
            if (!runtime->source->open(
                    devices[slot],
                    kOutputWidth,
                    kOutputHeight,
                    config.captureWidth,
                    config.captureHeight,
                    config.captureFormat,
                    config.captureFps,
                    error)) {
                std::fprintf(
                    stderr,
                    "SIMULATE-4 kaynak adayi %s kullanilamiyor (%s)\n",
                    devices[slot].c_str(),
                    error.c_str());
                continue;
            }

            std::printf("Fiziksel kaynak : %s\n", runtime->source->description().c_str());
            std::printf("Logical cikis   : Kamera 0, 1, 2, 3 (ayni fiziksel frame)\n");

            cameras[0] = std::move(runtime);
            captureMask = 0x1u;
            activeMask = (1u << MAX_CAMERA_COUNT) - 1u;
            activeCount = MAX_CAMERA_COUNT;
            sourceOpened = true;
        }
    }

    if (activeCount == 0u) {
        std::fprintf(
            stderr,
            simulate4
                ? "SIMULATE-4 icin kullanilabilir fiziksel kamera bulunamadi. Kontrol: v4l2-ctl --list-devices\n"
                : "Aktif kamera bulunamadi. Kontrol: v4l2-ctl --list-devices\n");
        return EXIT_FAILURE;
    }

    const uint32_t frameStride = frame_uyvy_stride(kOutputWidth);
    const uint32_t frameSize = frame_uyvy_data_size(kOutputWidth, kOutputHeight);

    SysVTransport transport {};
    sysv_transport_init(&transport);

    if (sysv_transport_create(
            &transport,
            activeCount,
            activeMask,
            kBufferGroups,
            kOutputWidth,
            kOutputHeight,
            frameStride,
            frameSize,
            PIXEL_FORMAT_UYVY,
            kSyncToleranceNs) == -1) {
        std::fprintf(stderr,
            "Shared memory olusturulamadi: %s\n"
            "Eski writer crash olduysa 'ipcs -m' ile kontrol et.\n",
            std::strerror(errno));
        return EXIT_FAILURE;
    }

    DebugTap debugTap {};
    debug_tap_init(&debugTap);
    bool debugReady = debug_tap_create(&debugTap, activeMask, frameSize) == 0;
    if (!debugReady) {
        std::fprintf(stderr,
            "UYARI: Raw monitor debug SHM acilamadi (%s). Ana akis devam edecek.\n",
            std::strerror(errno));
    }

    std::printf("\nShared Memory\n");
    std::printf("-------------\n");
    std::printf("Ana ring shmid   : %d\n", transport.shmid);
    std::printf("Aktif kameralar  : %u / 4 (mask=0x%X)\n", activeCount, activeMask);

    if (simulate4) {
        std::printf("Fiziksel capture : 1 kamera\n");
        std::printf("Logical stream   : 4 kamera (simule)\n");
    }

    std::printf("Frame            : %ux%u UYVY\n", kOutputWidth, kOutputHeight);
    std::printf("Stride           : %u byte\n", frameStride);
    std::printf("Frame boyutu     : %u byte\n", frameSize);
    std::printf(
        "Ring kapasitesi : %u slot = %u tam grup\n",
        transport.ring->slot_count,
        activeCount > 0u ? transport.ring->slot_count / activeCount : 0u);
    std::printf("Ana SHM boyutu   : %zu byte\n", transport.mapped_size);

    if (debugReady) {
        std::printf("Debug shmid      : %d\n", debugTap.shmid);
        std::printf("Debug SHM boyutu : %zu byte\n", debugTap.mapped_size);
    } else {
        std::printf("Debug SHM        : KAPALI\n");
    }


    std::printf("\nAkis\n");
    std::printf("----\n");

    std::atomic_bool stopRequested(false);
    std::mutex newFrameMutex;
    std::condition_variable newFrameCv;

    /* Her GERCEK fiziksel kamera kendi capture thread'inde calisir. */
    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        if ((captureMask & (1u << id)) == 0u) continue;
        CameraRuntime *camera = cameras[id].get();

        camera->thread = std::thread([camera, &stopRequested, &newFrameCv]() {
            while (!stopRequested.load()) {
                CameraFrame frame;
                std::string error;

                if (!camera->source->readLatest(frame, 250u, error)) {
                    if (errno == ETIMEDOUT) continue;
                    if (stopRequested.load()) break;

                    {
                        std::lock_guard<std::mutex> lock(camera->mutex);
                        camera->failed = true;
                        camera->error = error.empty() ? std::strerror(errno) : error;
                    }
                    newFrameCv.notify_all();
                    break;
                }

                {
                    std::lock_guard<std::mutex> lock(camera->mutex);
                    camera->latest = std::move(frame);  // latest-frame-wins
                    camera->hasFrame = true;
                }
                newFrameCv.notify_all();
            }
        });
    }

    uint64_t groupSequence = 1u;
    uint64_t globalSequence = 0u;
    int exitCode = EXIT_SUCCESS;

    auto rateWindowStart = std::chrono::steady_clock::now();
    uint64_t rateWindowGroups = 0u;
    double publishFps = 0.0;

    while (g_signalStop == 0) {
        /*
         * Yeni grup icin her aktif kameradan en az bir yeni frame beklenir.
         * Hizi yuksek kamera bu arada birden fazla frame uretirse slotunda
         * sadece en yenisi kalir. Boylece kuyruk gecikmesi birikmez.
         */
        {
            std::unique_lock<std::mutex> waitLock(newFrameMutex);
            newFrameCv.wait_for(waitLock, std::chrono::milliseconds(500), [&]() {
                if (g_signalStop != 0) return true;
                std::string ignored;
                return allCamerasReady(cameras, captureMask) ||
                    anyCameraFailed(cameras, captureMask, ignored);
            });
        }

        if (g_signalStop != 0) break;

        std::string failure;
        if (anyCameraFailed(cameras, captureMask, failure)) {
            std::fprintf(stderr, "Capture hatasi: %s\n", failure.c_str());
            exitCode = EXIT_FAILURE;
            break;
        }
        if (!allCamerasReady(cameras, captureMask)) continue;

        std::array<CameraFrame, MAX_CAMERA_COUNT> group;
        CameraFrame simulatedFrame;
        uint64_t earliest = UINT64_MAX;
        uint64_t latest = 0u;

        if (simulate4) {
            CameraRuntime &camera = *cameras[0];
            {
                std::lock_guard<std::mutex> lock(camera.mutex);
                simulatedFrame = camera.latest;
                camera.lastUsedSourceSequence = camera.latest.sourceSequence;
            }

            earliest = simulatedFrame.captureTimestampNs;
            latest = simulatedFrame.captureTimestampNs;
        } else {
            for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
                if ((activeMask & (1u << id)) == 0u) continue;

                CameraRuntime &camera = *cameras[id];
                std::lock_guard<std::mutex> lock(camera.mutex);
                group[id] = camera.latest;
                camera.lastUsedSourceSequence = camera.latest.sourceSequence;

                earliest = std::min(earliest, group[id].captureTimestampNs);
                latest = std::max(latest, group[id].captureTimestampNs);
            }
        }

        const uint64_t syncDeltaNs = latest >= earliest ? latest - earliest : 0u;
        const bool syncOk = syncDeltaNs <= kSyncToleranceNs;

        /* Reader her grupte aktif kamera ID'lerini artan sirayla bekliyor. */
        for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
            if ((activeMask & (1u << id)) == 0u) continue;

            const CameraFrame &frame = simulate4 ? simulatedFrame : group[id];

            /*
             * SHM'e yazmadan ONCE payload boyutunu kontrol ediyoruz.
             * 616x512 UYVY icin beklenen deger her zaman 630784 byte.
             * Eksik/fazla vector ile ring_write_frame cagirmiyoruz.
             */
            if (frame.data.size() != static_cast<size_t>(frameSize)) {
                std::fprintf(
                    stderr,
                    "Payload boyut hatasi: Kamera %u | Global %llu | "
                    "Gelen %zu B | Beklenen %u B\n",
                    id,
                    static_cast<unsigned long long>(globalSequence),
                    frame.data.size(),
                    frameSize);

                exitCode = EXIT_FAILURE;
                g_signalStop = 1;
                break;
            }

            FrameDescriptor descriptor {};
            descriptor.segment_id = id;
            descriptor.width = kOutputWidth;
            descriptor.height = kOutputHeight;
            descriptor.stride = frameStride;
            descriptor.data_size = frameSize;
            descriptor.pixel_format = PIXEL_FORMAT_UYVY;
            descriptor.memory_type = MEMORY_TYPE_SYSTEM_V_SHM;
            descriptor.flags = frame.flags;
            descriptor.frame_sequence = groupSequence;
            descriptor.global_sequence = globalSequence++;
            descriptor.capture_timestamp_ns = frame.captureTimestampNs;
            descriptor.arrival_timestamp_ns = frame.arrivalTimestampNs;

            if (writeFrame(transport.ring, descriptor, frame.data.data()) == -1) {
                if (errno != ECANCELED)
                    std::fprintf(stderr, "Ring write hatasi: %s\n", std::strerror(errno));
                exitCode = errno == ECANCELED ? EXIT_SUCCESS : EXIT_FAILURE;
                g_signalStop = 1;
                break;
            }

            if (debugReady) {
                (void)debug_tap_publish(&debugTap, &descriptor, frame.data.data());
            }
        }

        if (g_signalStop != 0) break;

        ++rateWindowGroups;

        {
            const auto now = std::chrono::steady_clock::now();
            const double elapsedSeconds =
                std::chrono::duration<double>(now - rateWindowStart).count();

            if (elapsedSeconds >= 1.0) {
                publishFps =
                    static_cast<double>(rateWindowGroups) / elapsedSeconds;

                rateWindowStart = now;
                rateWindowGroups = 0u;
            }
        }

        if (groupSequence <= 10u || (groupSequence % 31u) == 0u) {
            const uint64_t firstGlobal =
                globalSequence >= activeCount
                    ? globalSequence - activeCount
                    : 0u;

            const uint64_t lastGlobal =
                globalSequence > 0u
                    ? globalSequence - 1u
                    : 0u;

            if (publishFps > 0.0) {
                std::printf(
                    "Frame %-7llu | Global %llu-%llu | Yayin %5.1f grup/s | "
                    "Payload %u B SIZE OK | Sync %6.3f ms | %s\n",
                    static_cast<unsigned long long>(groupSequence),
                    static_cast<unsigned long long>(firstGlobal),
                    static_cast<unsigned long long>(lastGlobal),
                    publishFps,
                    frameSize,
                    static_cast<double>(syncDeltaNs) / 1000000.0,
                    simulate4
                        ? "SIMULATED-4"
                        : (syncOk ? "OK" : "SYNC WARN"));
            } else {
                std::printf(
                    "Frame %-7llu | Global %llu-%llu | Yayin  hesaplanıyor | "
                    "Payload %u B SIZE OK | Sync %6.3f ms | %s\n",
                    static_cast<unsigned long long>(groupSequence),
                    static_cast<unsigned long long>(firstGlobal),
                    static_cast<unsigned long long>(lastGlobal),
                    frameSize,
                    static_cast<double>(syncDeltaNs) / 1000000.0,
                    simulate4
                        ? "SIMULATED-4"
                        : (syncOk ? "OK" : "SYNC WARN"));
            }
        }

        ++groupSequence;
    }

    /* Thread'leri ve SHM'i temiz kapat. */
    stopRequested.store(true);
    newFrameCv.notify_all();
    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        if (cameras[id] && cameras[id]->thread.joinable()) cameras[id]->thread.join();
    }

    (void)ring_set_writer_finished(transport.ring);
    if (debugReady) {
        (void)debug_tap_set_writer_alive(&debugTap, 0u);
        (void)debug_tap_destroy(&debugTap);
    }
    (void)sysv_transport_destroy(&transport);

    std::printf(
        "\nWriter kapandi. Toplam yayinlanan grup: %llu\n",
        static_cast<unsigned long long>(groupSequence - 1u));
    return exitCode;
}
