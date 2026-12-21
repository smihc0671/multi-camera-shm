#ifndef CAMERA_SOURCE_H
#define CAMERA_SOURCE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/*
 * CameraFrame
 * -----------
 * CameraSource disariya HER ZAMAN ayni transport formatini verir:
 *   616x512 UYVY 4:2:2
 *
 * Kaynak kamera BA10, RGGB, YUYV vb. olsa bile bu detay writer'a tasinmaz.
 */
struct CameraFrame {
    std::vector<uint8_t> data;
    uint64_t sourceSequence = 0u;
    uint64_t captureTimestampNs = 0u;
    uint64_t arrivalTimestampNs = 0u;
    uint32_t flags = 0u;
};

/*
 * CameraSource
 * ------------
 * Tek fiziksel V4L2 kameradan sorumludur:
 *   1) kamerayi acar,
 *   2) desteklenen modlari sorgular,
 *   3) kullanici override vermediyse en uygun modu otomatik secer,
 *   4) gerekiyorsa OpenCV ile 616x512 UYVY'ye cevirir,
 *   5) en guncel frame'i dondurur.
 *
 * requestedWidth / requestedHeight == 0  -> cozunurluk AUTO
 * requestedFormat bos string              -> format AUTO
 * requestedFps == 0                       -> FPS AUTO
 */
class CameraSource {
public:
    CameraSource();
    ~CameraSource();

    CameraSource(const CameraSource &) = delete;
    CameraSource &operator=(const CameraSource &) = delete;

    bool open(
        const std::string &device,
        uint32_t outputWidth,
        uint32_t outputHeight,
        uint32_t requestedWidth,
        uint32_t requestedHeight,
        const std::string &requestedFormat,
        uint32_t requestedFps,
        std::string &error);

    bool readLatest(CameraFrame &frame, uint32_t timeoutMs, std::string &error);
    void close();

    const std::string &device() const { return m_device; }
    std::string description() const;
    bool isOpen() const { return m_fd >= 0; }

private:
    struct MappedBuffer {
        void *address = nullptr;
        size_t length = 0u;
    };

    bool convertToUyvy(
        const uint8_t *source,
        size_t sourceBytes,
        std::vector<uint8_t> &output,
        std::string &error);

    int m_fd;
    bool m_streaming;
    std::array<MappedBuffer, 4> m_buffers;
    uint32_t m_bufferCount;

    std::string m_device;
    uint32_t m_outputWidth;
    uint32_t m_outputHeight;
    uint32_t m_captureWidth;
    uint32_t m_captureHeight;
    uint32_t m_captureStride;
    uint32_t m_captureFourcc;
    uint32_t m_captureFps;
    bool m_directUyvy;

    /* Bayer 10/12-bit driver'lar bazen 16-bit araliga genisletir. */
    uint32_t m_bayerNominalMax;
    uint32_t m_bayerValueMax;
    bool m_bayerValueMaxResolved;
    int m_bayerCode;
};

/* /dev/video* altindaki gercek capture+streaming cihazlarini bulur. */
std::vector<std::string> discoverCameraDevices();

/* CLOCK_MONOTONIC nanosaniye. */
uint64_t monotonicNowNs();

#endif
