#ifndef READER_THREAD_H
#define READER_THREAD_H

#include <QImage>
#include <QMutex>
#include <QThread>

#include <atomic>
#include <cstdint>

#include "reader_core.h"

struct ReaderLatestFrameGroup {
    QImage images[READER_CORE_MAX_CAMERA_COUNT];
    quint64 frameNumber = 0u;
    quint64 latestCaptureTimestampNs = 0u;
    bool captureTimestampMonotonic = false;
    double syncMilliseconds = 0.0;
    bool syncOk = true;
    uint32_t activeCameraCount = 0u;
    uint32_t activeCameraMask = 0u;
    double inputFps = 0.0;
    double preparedFps = 0.0;
    quint64 rateLimitedFrames = 0u;
    quint64 overwrittenFrames = 0u;
};

class ReaderThread : public QThread
{
    Q_OBJECT

public:
    explicit ReaderThread(uint32_t prepareFps, QObject *parent = nullptr);
    ~ReaderThread() override;

    void prepareForStart();
    void setDisplayEnabled(bool enabled);
    void requestStop();
    bool takeLatestFrameGroup(ReaderLatestFrameGroup *group);

signals:
    void readerConnected(quint32 activeCameraCount, quint32 activeCameraMask, quint32 width, quint32 height);
    void readerStatus(QString message);
    void readerError(QString message);

protected:
    void run() override;

private:
    static QImage convertUyvyToRgb(
        const uint8_t *uyvy,
        uint32_t width,
        uint32_t height,
        uint32_t stride
    );

    void publishLatest(const ReaderLatestFrameGroup &group);

    uint32_t m_prepareFps;
    std::atomic_bool m_stopRequested;
    std::atomic_bool m_displayEnabled;

    QMutex m_coreMutex;
    ReaderCore *m_core;

    QMutex m_latestMutex;
    ReaderLatestFrameGroup m_latest;
    bool m_latestAvailable;
};

#endif
