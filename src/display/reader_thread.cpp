/*
 * reader_thread.cpp
 * -----------------
 * Shared memory okumasini Qt GUI thread'inden ayirir.
 * Ring'i surekli tuketir ama GUI'ye kuyruk dolusu eski QImage gondermez;
 * sadece en son hazir frame grubunu tutar. Bu dusuk gecikme icindir.
 */

#include "reader_thread.h"
#include "frame_protocol.h"

#include <QElapsedTimer>
#include <QMutexLocker>

#include <cerrno>
#include <cstring>

namespace {

unsigned char clampRgb(int value)
{
    if (value < 0) return 0u;
    if (value > 255) return 255u;
    return static_cast<unsigned char>(value);
}

void yuvToRgb(int y, int u, int v, unsigned char *rgb)
{
    int c = y - 16;
    const int d = u - 128;
    const int e = v - 128;
    if (c < 0) c = 0;
    rgb[0] = clampRgb((298 * c + 409 * e + 128) >> 8);
    rgb[1] = clampRgb((298 * c - 100 * d - 208 * e + 128) >> 8);
    rgb[2] = clampRgb((298 * c + 516 * d + 128) >> 8);
}

} // namespace

ReaderThread::ReaderThread(uint32_t prepareFps, QObject *parent)
    : QThread(parent),
      m_prepareFps(prepareFps == 0u ? 30u : prepareFps),
      m_stopRequested(false),
      m_displayEnabled(false),
      m_core(nullptr),
      m_latestAvailable(false)
{
}

ReaderThread::~ReaderThread()
{
    requestStop();
    wait();
}

void ReaderThread::prepareForStart()
{
    m_stopRequested.store(false);
    m_displayEnabled.store(true);
    QMutexLocker locker(&m_latestMutex);
    m_latest = ReaderLatestFrameGroup {};
    m_latestAvailable = false;
}

void ReaderThread::setDisplayEnabled(bool enabled)
{
    m_displayEnabled.store(enabled);
}

void ReaderThread::requestStop()
{
    m_stopRequested.store(true);
    m_displayEnabled.store(false);
    QMutexLocker locker(&m_coreMutex);
    if (m_core != nullptr) (void)reader_core_request_shutdown(m_core);
}

bool ReaderThread::takeLatestFrameGroup(ReaderLatestFrameGroup *group)
{
    if (group == nullptr) return false;
    QMutexLocker locker(&m_latestMutex);
    if (!m_latestAvailable) return false;
    *group = m_latest;
    m_latestAvailable = false;
    return true;
}

void ReaderThread::publishLatest(const ReaderLatestFrameGroup &group)
{
    QMutexLocker locker(&m_latestMutex);
    ReaderLatestFrameGroup copy = group;
    if (m_latestAvailable) copy.overwrittenFrames += m_latest.overwrittenFrames + 1u;
    else copy.overwrittenFrames += m_latest.overwrittenFrames;
    m_latest = copy;
    m_latestAvailable = true;
}

QImage ReaderThread::convertUyvyToRgb(
    const uint8_t *uyvy,
    uint32_t width,
    uint32_t height,
    uint32_t stride)
{
    if (uyvy == nullptr || width == 0u || height == 0u || (width % 2u) != 0u) return QImage();

    QImage image(static_cast<int>(width), static_cast<int>(height), QImage::Format_RGB888);
    if (image.isNull()) return QImage();

    for (uint32_t row = 0u; row < height; ++row) {
        const uint8_t *source = uyvy + static_cast<size_t>(row) * stride;
        unsigned char *destination = image.scanLine(static_cast<int>(row));
        for (uint32_t col = 0u; col < width; col += 2u) {
            const int u = source[0];
            const int y0 = source[1];
            const int v = source[2];
            const int y1 = source[3];
            yuvToRgb(y0, u, v, destination);
            yuvToRgb(y1, u, v, destination + 3);
            source += 4;
            destination += 6;
        }
    }
    return image;
}

void ReaderThread::run()
{
    ReaderCore *core = reader_core_create();
    QElapsedTimer timer;
    qint64 lastPrepareNs = 0;
    qint64 statsStartNs = 0;
    quint64 inputCount = 0u;
    quint64 preparedCount = 0u;
    quint64 rateLimited = 0u;
    double inputFps = 0.0;
    double preparedFps = 0.0;
    const qint64 prepareIntervalNs = 1000000000LL / static_cast<qint64>(m_prepareFps);

    if (core == nullptr) {
        emit readerError(QStringLiteral("ReaderCore olusturulamadi."));
        return;
    }

    {
        QMutexLocker locker(&m_coreMutex);
        m_core = core;
    }

    emit readerStatus(QStringLiteral("Writer / shared memory bekleniyor..."));

    while (!m_stopRequested.load()) {
        if (reader_core_open(core, 500u) == 0) break;
        const int errorNumber = errno;
        if (errorNumber == ETIMEDOUT) continue;
        emit readerError(QString("Shared memory acilamadi: %1").arg(
            QString::fromLocal8Bit(std::strerror(errorNumber))));
        goto cleanup;
    }

    if (m_stopRequested.load()) goto cleanup;

    emit readerStatus(QString("Shared memory baglandi: %1 kamera, %2x%3 UYVY")
        .arg(reader_core_active_camera_count(core))
        .arg(reader_core_frame_width(core))
        .arg(reader_core_frame_height(core)));

    emit readerConnected(
        reader_core_active_camera_count(core),
        reader_core_active_camera_mask(core),
        reader_core_frame_width(core),
        reader_core_frame_height(core));

    timer.start();
    lastPrepareNs = -prepareIntervalNs;
    statsStartNs = 0;

    while (!m_stopRequested.load()) {
        ReaderGroupInfo group {};
        const int readResult = reader_core_read_group(core, &group);

        if (readResult == 0) {
            emit readerStatus(QStringLiteral("Video akisi tamamlandi."));
            break;
        }

        if (readResult == -1) {
            const int errorNumber = errno;
            if (errorNumber == ECANCELED) break;
            emit readerError(QString("Reader hatasi: %1").arg(
                QString::fromLocal8Bit(std::strerror(errorNumber))));
            break;
        }

        inputCount++;
        const qint64 nowNs = timer.nsecsElapsed();
        const qint64 statsElapsed = nowNs - statsStartNs;
        if (statsElapsed >= 1000000000LL) {
            const double seconds = static_cast<double>(statsElapsed) / 1e9;
            inputFps = seconds > 0.0 ? static_cast<double>(inputCount) / seconds : 0.0;
            preparedFps = seconds > 0.0 ? static_cast<double>(preparedCount) / seconds : 0.0;
            inputCount = 0u;
            preparedCount = 0u;
            statsStartNs = nowNs;
        }

        if (!m_displayEnabled.load()) continue;
        if (nowNs - lastPrepareNs < prepareIntervalNs) {
            rateLimited++;
            continue;
        }
        lastPrepareNs = nowNs;

        ReaderLatestFrameGroup latest;
        latest.frameNumber = group.frame_sequence;
        latest.syncMilliseconds = static_cast<double>(group.sync_delta_ns) / 1000000.0;
        latest.syncOk = group.sync_ok != 0u;
        latest.activeCameraCount = group.active_camera_count;
        latest.activeCameraMask = group.active_camera_mask;
        latest.inputFps = inputFps;
        latest.preparedFps = preparedFps;
        latest.rateLimitedFrames = rateLimited;

        /*
         * Gecikme olcumu icin tek bir saat domain'i kullanmak zorundayiz.
         *
         * Tercih sirasi:
         *   1) Kamera/V4L2 capture timestamp'i CLOCK_MONOTONIC ise onu kullan.
         *   2) Capture timestamp domain'i belirsizse, CameraSource tarafinda
         *      CLOCK_MONOTONIC ile alinmis arrival timestamp'ine geri dus.
         *
         * Boylece tek kamera veya cok kamera olmasindan bagimsiz olarak
         * ekrandaki "Gecikme" degeri hesaplanabilir.
         */
        bool timestampAvailable = true;
        uint64_t latestComparableTimestamp = 0u;

        for (uint32_t id = 0u; id < READER_CORE_MAX_CAMERA_COUNT; ++id) {
            if ((group.active_camera_mask & (1u << id)) == 0u) continue;

            const uint8_t *data = reader_core_frame_data(core, id);
            latest.images[id] = convertUyvyToRgb(
                data,
                reader_core_frame_width(core),
                reader_core_frame_height(core),
                reader_core_frame_stride(core)
            );
            if (latest.images[id].isNull()) {
                emit readerError(QString("Camera %1 UYVY -> RGB donusumu basarisiz.").arg(id));
                goto cleanup;
            }

            const ReaderFrameInfo &info = group.frames[id];
            uint64_t comparableTimestamp = 0u;

            /*
             * Capture timestamp monotonic olarak isaretlenmis olsa bile bazi
             * V4L2 suruculeri farkli bir referans noktasi kullanabiliyor.
             * Arrival timestamp kesin olarak bizim CLOCK_MONOTONIC saatimizdir.
             * Capture ile arrival arasindaki fark canli akis icin makul degilse
             * capture degerini kullanmayip arrival'a geri duseriz.
             */
            constexpr uint64_t kMaxReasonableCaptureAgeNs = 10ULL * 1000000000ULL;
            const bool arrivalValid =
                (info.flags & FRAME_FLAG_ARRIVAL_TIMESTAMP_VALID) != 0u &&
                info.arrival_timestamp_ns != 0u;

            const bool captureLooksComparable =
                (info.flags & FRAME_FLAG_CAPTURE_TIMESTAMP_VALID) != 0u &&
                (info.flags & FRAME_FLAG_CAPTURE_TIMESTAMP_MONOTONIC) != 0u &&
                info.capture_timestamp_ns != 0u &&
                (!arrivalValid ||
                 (info.capture_timestamp_ns <= info.arrival_timestamp_ns &&
                  info.arrival_timestamp_ns - info.capture_timestamp_ns <=
                      kMaxReasonableCaptureAgeNs));

            if (captureLooksComparable) {
                comparableTimestamp = info.capture_timestamp_ns;
            } else if (arrivalValid) {
                /*
                 * Driver capture timestamp'i guvenli degilse uygulamaya gelis
                 * zamani kullanilir. Bu deger de CLOCK_MONOTONIC'tir.
                 */
                comparableTimestamp = info.arrival_timestamp_ns;
            } else {
                timestampAvailable = false;
            }

            if (comparableTimestamp > latestComparableTimestamp)
                latestComparableTimestamp = comparableTimestamp;
        }

        latest.latestCaptureTimestampNs = latestComparableTimestamp;
        latest.captureTimestampMonotonic =
            timestampAvailable && latestComparableTimestamp != 0u;
        preparedCount++;
        publishLatest(latest);
    }

cleanup:
    (void)reader_core_close(core);
    {
        QMutexLocker locker(&m_coreMutex);
        m_core = nullptr;
    }
    reader_core_destroy(core);
}
