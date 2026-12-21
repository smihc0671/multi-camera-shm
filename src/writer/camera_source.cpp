#define _POSIX_C_SOURCE 200809L

#include "camera_source.h"
#include "frame_protocol.h"

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <glob.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr uint32_t kMmapBufferCount = 4u;

struct CaptureMode {
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t fps = 0u;
    uint32_t fourcc = 0u;
    double score = -1e30;
};

int xioctl(int fd, unsigned long request, void *argument)
{
    int result;
    do {
        result = ioctl(fd, request, argument);
    } while (result == -1 && errno == EINTR);
    return result;
}

std::string fourccText(uint32_t value)
{
    char text[5];
    text[0] = static_cast<char>(value & 0xFFu);
    text[1] = static_cast<char>((value >> 8) & 0xFFu);
    text[2] = static_cast<char>((value >> 16) & 0xFFu);
    text[3] = static_cast<char>((value >> 24) & 0xFFu);
    text[4] = '\0';
    return text;
}

uint32_t fourccFromText(const std::string &text)
{
    if (text.empty()) return 0u;
    if (text.size() != 4u) return 0u;

    return v4l2_fourcc(
        static_cast<unsigned char>(text[0]),
        static_cast<unsigned char>(text[1]),
        static_cast<unsigned char>(text[2]),
        static_cast<unsigned char>(text[3]));
}

/*
 * Destekledigimiz kaynak formatlari bilerek sinirli ve anlasilir tuttuk.
 * Final 4 kamera zaten UYVY veriyor. Gelistirme kamerasi BA10 veriyor.
 * YUYV ve yaygin Bayer varyantlari da fallback olarak destekleniyor.
 */
bool isSupportedFormat(uint32_t fourcc)
{
    if (fourcc == V4L2_PIX_FMT_UYVY || fourcc == V4L2_PIX_FMT_YUYV) return true;
#ifdef V4L2_PIX_FMT_SRGGB8
    if (fourcc == V4L2_PIX_FMT_SRGGB8) return true;
#endif
#ifdef V4L2_PIX_FMT_SGRBG8
    if (fourcc == V4L2_PIX_FMT_SGRBG8) return true;
#endif
#ifdef V4L2_PIX_FMT_SGBRG8
    if (fourcc == V4L2_PIX_FMT_SGBRG8) return true;
#endif
#ifdef V4L2_PIX_FMT_SBGGR8
    if (fourcc == V4L2_PIX_FMT_SBGGR8) return true;
#endif
#ifdef V4L2_PIX_FMT_SRGGB10
    if (fourcc == V4L2_PIX_FMT_SRGGB10) return true;
#endif
#ifdef V4L2_PIX_FMT_SGRBG10
    if (fourcc == V4L2_PIX_FMT_SGRBG10) return true;
#endif
#ifdef V4L2_PIX_FMT_SGBRG10
    if (fourcc == V4L2_PIX_FMT_SGBRG10) return true;
#endif
#ifdef V4L2_PIX_FMT_SBGGR10
    if (fourcc == V4L2_PIX_FMT_SBGGR10) return true;
#endif
#ifdef V4L2_PIX_FMT_SRGGB12
    if (fourcc == V4L2_PIX_FMT_SRGGB12) return true;
#endif
#ifdef V4L2_PIX_FMT_SGRBG12
    if (fourcc == V4L2_PIX_FMT_SGRBG12) return true;
#endif
#ifdef V4L2_PIX_FMT_SGBRG12
    if (fourcc == V4L2_PIX_FMT_SGBRG12) return true;
#endif
#ifdef V4L2_PIX_FMT_SBGGR12
    if (fourcc == V4L2_PIX_FMT_SBGGR12) return true;
#endif
    return false;
}

int formatPriority(uint32_t fourcc)
{
    /* Exact UYVY final sistemin en ucuz yoludur. */
    if (fourcc == V4L2_PIX_FMT_UYVY) return 1000;
    if (fourcc == V4L2_PIX_FMT_YUYV) return 850;

    /* 8-bit Bayer, 10/12-bit Bayer'dan daha ucuzdur. */
#ifdef V4L2_PIX_FMT_SRGGB8
    if (fourcc == V4L2_PIX_FMT_SRGGB8) return 650;
#endif
#ifdef V4L2_PIX_FMT_SGRBG8
    if (fourcc == V4L2_PIX_FMT_SGRBG8) return 649;
#endif
#ifdef V4L2_PIX_FMT_SGBRG8
    if (fourcc == V4L2_PIX_FMT_SGBRG8) return 648;
#endif
#ifdef V4L2_PIX_FMT_SBGGR8
    if (fourcc == V4L2_PIX_FMT_SBGGR8) return 647;
#endif
#ifdef V4L2_PIX_FMT_SRGGB10
    if (fourcc == V4L2_PIX_FMT_SRGGB10) return 600;
#endif
#ifdef V4L2_PIX_FMT_SGRBG10
    if (fourcc == V4L2_PIX_FMT_SGRBG10) return 599;
#endif
#ifdef V4L2_PIX_FMT_SGBRG10
    if (fourcc == V4L2_PIX_FMT_SGBRG10) return 598;
#endif
#ifdef V4L2_PIX_FMT_SBGGR10
    if (fourcc == V4L2_PIX_FMT_SBGGR10) return 597;
#endif
#ifdef V4L2_PIX_FMT_SRGGB12
    if (fourcc == V4L2_PIX_FMT_SRGGB12) return 560;
#endif
#ifdef V4L2_PIX_FMT_SGRBG12
    if (fourcc == V4L2_PIX_FMT_SGRBG12) return 559;
#endif
#ifdef V4L2_PIX_FMT_SGBRG12
    if (fourcc == V4L2_PIX_FMT_SGBRG12) return 558;
#endif
#ifdef V4L2_PIX_FMT_SBGGR12
    if (fourcc == V4L2_PIX_FMT_SBGGR12) return 557;
#endif
    return -1;
}

uint32_t fpsFromInterval(const v4l2_fract &interval)
{
    if (interval.numerator == 0u) return 0u;
    const double fps = static_cast<double>(interval.denominator) /
        static_cast<double>(interval.numerator);
    return fps > 0.0 ? static_cast<uint32_t>(std::lround(fps)) : 0u;
}

void appendUniqueFps(std::vector<uint32_t> &values, uint32_t fps)
{
    if (fps == 0u) return;
    if (std::find(values.begin(), values.end(), fps) == values.end())
        values.push_back(fps);
}

std::string fpsListText(std::vector<uint32_t> values)
{
    if (values.empty()) return "bilinmiyor";

    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());

    std::ostringstream os;
    for (size_t i = 0u; i < values.size(); ++i) {
        if (i != 0u) os << ", ";
        os << values[i];
    }
    return os.str();
}

/*
 * Bir format + cozumurluk icin FPS secimi.
 *
 * requestedFps != 0:
 *   Kamera DISCRETE FPS listesi veriyorsa TAM eslesme zorunludur.
 *   Yani fps=10 yazip kamera sadece 31 FPS sunuyorsa 31'e sessizce gecmeyiz.
 *
 * requestedFps == 0:
 *   AUTO modunda kameranin ilan ettigi FPS'lerden preferredFps'e en yakin
 *   olani seceriz. Alvium listesinde bu 31 FPS'tir.
 *
 * CONTINUOUS / STEPWISE interval veren kameralarda tek tek bir liste olmadigi
 * icin requested deger driver'a birakilir. Final Alvium kameralar DISCRETE
 * interval verdigi icin ana proje yolunda tam dogrulama yapilir.
 */
bool selectFpsForMode(
    int fd,
    uint32_t fourcc,
    uint32_t width,
    uint32_t height,
    uint32_t requestedFps,
    uint32_t preferredFps,
    uint32_t &selectedFps,
    std::vector<uint32_t> &advertisedFps)
{
    bool sawInterval = false;
    bool sawDiscrete = false;
    uint32_t nearest = 0u;
    uint32_t nearestDistance = UINT32_MAX;

    for (uint32_t index = 0u;; ++index) {
        v4l2_frmivalenum interval {};
        interval.index = index;
        interval.pixel_format = fourcc;
        interval.width = width;
        interval.height = height;

        if (xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &interval) == -1)
            break;

        sawInterval = true;

        if (interval.type == V4L2_FRMIVAL_TYPE_DISCRETE) {
            sawDiscrete = true;

            const uint32_t fps = fpsFromInterval(interval.discrete);
            if (fps == 0u) continue;

            appendUniqueFps(advertisedFps, fps);

            if (requestedFps != 0u) {
                if (fps == requestedFps) {
                    selectedFps = fps;
                    return true;
                }
                continue;
            }

            const uint32_t distance =
                fps > preferredFps ? fps - preferredFps : preferredFps - fps;

            if (nearest == 0u || distance < nearestDistance) {
                nearest = fps;
                nearestDistance = distance;
            }

            continue;
        }

        /*
         * Continuous/stepwise interval: tek bir sabit FPS listesi yok.
         * Burada requested/auto hedefini driver'a iletiriz.
         */
        selectedFps = requestedFps != 0u ? requestedFps : preferredFps;
        return true;
    }

    if (sawDiscrete) {
        if (requestedFps != 0u)
            return false;

        if (nearest != 0u) {
            selectedFps = nearest;
            return true;
        }
    }

    /*
     * Driver FPS interval bilgisi vermiyorsa AUTO'yu engellemiyoruz.
     * Manuel fps=... ise "destekleniyor" diye tahmin yürütmüyoruz.
     */
    if (!sawInterval) {
        if (requestedFps != 0u)
            return false;

        selectedFps = preferredFps;
        return true;
    }

    return false;
}

double scoreMode(
    uint32_t fourcc,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    uint32_t outputWidth,
    uint32_t outputHeight,
    uint32_t preferredFps)
{
    const int priority = formatPriority(fourcc);
    if (priority < 0) return -1e30;

    const bool exactSize = width == outputWidth && height == outputHeight;
    const bool direct = exactSize && fourcc == V4L2_PIX_FMT_UYVY;

    const double sourceArea = static_cast<double>(width) * height;
    const double outputArea = static_cast<double>(outputWidth) * outputHeight;
    const double areaRatio = sourceArea >= outputArea
        ? sourceArea / outputArea
        : outputArea / sourceArea;

    const double sourceAspect = static_cast<double>(width) / height;
    const double outputAspect = static_cast<double>(outputWidth) / outputHeight;

    double score = static_cast<double>(priority) * 1000.0;

    /*
     * Final Alvium yolu:
     *   616x512 + UYVY -> en yuksek oncelik -> [DIRECT]
     */
    if (exactSize) score += 300000.0;
    if (direct) score += 600000.0;

    score -= (areaRatio - 1.0) * 5000.0;
    score -= std::abs(sourceAspect - outputAspect) * 300.0;
    score -= std::abs(static_cast<double>(fps) - preferredFps) * 2.0;
    return score;
}

bool chooseCaptureMode(
    int fd,
    uint32_t outputWidth,
    uint32_t outputHeight,
    uint32_t requestedWidth,
    uint32_t requestedHeight,
    uint32_t requestedFourcc,
    uint32_t requestedFps,
    CaptureMode &best,
    std::string &error)
{
    /*
     * AUTO icin 30 FPS sadece secim hedefidir.
     * Kamera 30 yerine 31 FPS ilan ediyorsa gercek desteklenen 31 secilir.
     * Alvium kameralarin 616x512 UYVY modu 31 FPS oldugu icin AUTO sonucu:
     *
     *   616x512 UYVY @31 FPS [DIRECT]
     */
    constexpr uint32_t kAutoPreferredFps = 30u;
    const uint32_t preferredFps =
        requestedFps != 0u ? requestedFps : kAutoPreferredFps;

    if (requestedFourcc != 0u && !isSupportedFormat(requestedFourcc)) {
        error = "Istenen format converter tarafinda desteklenmiyor: " +
            fourccText(requestedFourcc);
        errno = ENOTSUP;
        return false;
    }

    bool found = false;
    std::vector<uint32_t> advertisedFps;

    for (uint32_t formatIndex = 0u;; ++formatIndex) {
        v4l2_fmtdesc format {};
        format.index = formatIndex;
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

        if (xioctl(fd, VIDIOC_ENUM_FMT, &format) == -1)
            break;

        if (!isSupportedFormat(format.pixelformat))
            continue;

        /* Format manuel secildiyse sadece tam FOURCC eslesmesi kabul edilir. */
        if (requestedFourcc != 0u &&
            format.pixelformat != requestedFourcc) {
            continue;
        }

        for (uint32_t sizeIndex = 0u;; ++sizeIndex) {
            v4l2_frmsizeenum size {};
            size.index = sizeIndex;
            size.pixel_format = format.pixelformat;

            if (xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &size) == -1)
                break;

            if (size.type != V4L2_FRMSIZE_TYPE_DISCRETE)
                continue;

            const uint32_t width = size.discrete.width;
            const uint32_t height = size.discrete.height;

            if (width == 0u || height == 0u || (width % 2u) != 0u)
                continue;

            /*
             * Cozunurluk manuel secildiyse "en yakin" degil,
             * sadece tam eslesen kamera modu kullanilir.
             */
            if (requestedWidth != 0u &&
                (width != requestedWidth || height != requestedHeight)) {
                continue;
            }

            uint32_t fps = 0u;
            if (!selectFpsForMode(
                    fd,
                    format.pixelformat,
                    width,
                    height,
                    requestedFps,
                    preferredFps,
                    fps,
                    advertisedFps)) {
                continue;
            }

            const double score = scoreMode(
                format.pixelformat,
                width,
                height,
                fps,
                outputWidth,
                outputHeight,
                preferredFps);

            if (!found || score > best.score) {
                best.width = width;
                best.height = height;
                best.fps = fps;
                best.fourcc = format.pixelformat;
                best.score = score;
                found = true;
            }
        }
    }

    if (!found) {
        std::ostringstream os;

        if (requestedFps != 0u && !advertisedFps.empty()) {
            os << "Istenen FPS desteklenmiyor: "
               << requestedFps << " FPS. Desteklenen FPS: "
               << fpsListText(advertisedFps) << ".";
        } else if (requestedFps != 0u) {
            os << "Istenen FPS kamera tarafindan dogrulanamadi: "
               << requestedFps << " FPS.";
        } else {
            os << "Istenen kamera modu bulunamadi.";
        }

        if (requestedWidth != 0u)
            os << " resolution=" << requestedWidth << "x" << requestedHeight;
        else
            os << " resolution=auto";

        if (requestedFourcc != 0u)
            os << " format=" << fourccText(requestedFourcc);
        else
            os << " format=auto";

        if (requestedFps != 0u)
            os << " fps=" << requestedFps;
        else
            os << " fps=auto";

        error = os.str();
        errno = ENOTSUP;
        return false;
    }

    return true;
}

int bayerCode(uint32_t fourcc)
{
#ifdef V4L2_PIX_FMT_SRGGB8
    if (fourcc == V4L2_PIX_FMT_SRGGB8) return cv::COLOR_BayerRG2BGR;
#endif
#ifdef V4L2_PIX_FMT_SRGGB10
    if (fourcc == V4L2_PIX_FMT_SRGGB10) return cv::COLOR_BayerRG2BGR;
#endif
#ifdef V4L2_PIX_FMT_SRGGB12
    if (fourcc == V4L2_PIX_FMT_SRGGB12) return cv::COLOR_BayerRG2BGR;
#endif
#ifdef V4L2_PIX_FMT_SGRBG8
    if (fourcc == V4L2_PIX_FMT_SGRBG8) return cv::COLOR_BayerGR2BGR;
#endif
#ifdef V4L2_PIX_FMT_SGRBG10
    if (fourcc == V4L2_PIX_FMT_SGRBG10) return cv::COLOR_BayerGR2BGR;
#endif
#ifdef V4L2_PIX_FMT_SGRBG12
    if (fourcc == V4L2_PIX_FMT_SGRBG12) return cv::COLOR_BayerGR2BGR;
#endif
#ifdef V4L2_PIX_FMT_SGBRG8
    if (fourcc == V4L2_PIX_FMT_SGBRG8) return cv::COLOR_BayerGB2BGR;
#endif
#ifdef V4L2_PIX_FMT_SGBRG10
    if (fourcc == V4L2_PIX_FMT_SGBRG10) return cv::COLOR_BayerGB2BGR;
#endif
#ifdef V4L2_PIX_FMT_SGBRG12
    if (fourcc == V4L2_PIX_FMT_SGBRG12) return cv::COLOR_BayerGB2BGR;
#endif
#ifdef V4L2_PIX_FMT_SBGGR8
    if (fourcc == V4L2_PIX_FMT_SBGGR8) return cv::COLOR_BayerBG2BGR;
#endif
#ifdef V4L2_PIX_FMT_SBGGR10
    if (fourcc == V4L2_PIX_FMT_SBGGR10) return cv::COLOR_BayerBG2BGR;
#endif
#ifdef V4L2_PIX_FMT_SBGGR12
    if (fourcc == V4L2_PIX_FMT_SBGGR12) return cv::COLOR_BayerBG2BGR;
#endif
    return -1;
}

uint32_t bayerNominalMax(uint32_t fourcc)
{
#ifdef V4L2_PIX_FMT_SRGGB10
    if (fourcc == V4L2_PIX_FMT_SRGGB10 || fourcc == V4L2_PIX_FMT_SGRBG10 ||
        fourcc == V4L2_PIX_FMT_SGBRG10 || fourcc == V4L2_PIX_FMT_SBGGR10) return 1023u;
#endif
#ifdef V4L2_PIX_FMT_SRGGB12
    if (fourcc == V4L2_PIX_FMT_SRGGB12 || fourcc == V4L2_PIX_FMT_SGRBG12 ||
        fourcc == V4L2_PIX_FMT_SGBRG12 || fourcc == V4L2_PIX_FMT_SBGGR12) return 4095u;
#endif
    return 255u;
}

bool isBayer(uint32_t fourcc)
{
    return bayerCode(fourcc) >= 0;
}

uint8_t clampU8(int value)
{
    if (value < 0) return 0u;
    if (value > 255) return 255u;
    return static_cast<uint8_t>(value);
}

void bgrToYuv(const uint8_t *bgr, int &y, int &u, int &v)
{
    const int b = bgr[0];
    const int g = bgr[1];
    const int r = bgr[2];
    y = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
    u = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
    v = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
}

void bgrToUyvy(const cv::Mat &bgr, std::vector<uint8_t> &output)
{
    const uint32_t stride = static_cast<uint32_t>(bgr.cols) * 2u;
    output.resize(static_cast<size_t>(stride) * bgr.rows);

    for (int row = 0; row < bgr.rows; ++row) {
        const uint8_t *src = bgr.ptr<uint8_t>(row);
        uint8_t *dst = output.data() + static_cast<size_t>(row) * stride;
        for (int col = 0; col < bgr.cols; col += 2) {
            int y0, u0, v0, y1, u1, v1;
            bgrToYuv(src + col * 3, y0, u0, v0);
            bgrToYuv(src + (col + 1) * 3, y1, u1, v1);
            dst[0] = clampU8((u0 + u1 + 1) / 2);
            dst[1] = clampU8(y0);
            dst[2] = clampU8((v0 + v1 + 1) / 2);
            dst[3] = clampU8(y1);
            dst += 4;
        }
    }
}

uint64_t timevalToNs(const timeval &value)
{
    return static_cast<uint64_t>(value.tv_sec) * 1000000000ULL +
        static_cast<uint64_t>(value.tv_usec) * 1000ULL;
}

int videoIndex(const std::string &path)
{
    const std::string prefix = "/dev/video";
    if (path.rfind(prefix, 0) != 0) return 1000000;
    try { return std::stoi(path.substr(prefix.size())); }
    catch (...) { return 1000000; }
}

bool usableCaptureDevice(const std::string &path)
{
    const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;

    v4l2_capability capability {};
    const int result = xioctl(fd, VIDIOC_QUERYCAP, &capability);
    ::close(fd);
    if (result == -1) return false;

    const uint32_t caps = (capability.capabilities & V4L2_CAP_DEVICE_CAPS) != 0u
        ? capability.device_caps : capability.capabilities;
    return (caps & V4L2_CAP_VIDEO_CAPTURE) != 0u &&
        (caps & V4L2_CAP_STREAMING) != 0u;
}

} // namespace

uint64_t monotonicNowNs()
{
    timespec now {};
    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) return 0u;
    return static_cast<uint64_t>(now.tv_sec) * 1000000000ULL +
        static_cast<uint64_t>(now.tv_nsec);
}

std::vector<std::string> discoverCameraDevices()
{
    std::vector<std::string> result;
    glob_t matches {};

    if (glob("/dev/video*", 0, nullptr, &matches) != 0) return result;
    for (size_t i = 0u; i < matches.gl_pathc; ++i) {
        const std::string path = matches.gl_pathv[i];
        if (usableCaptureDevice(path)) result.push_back(path);
    }
    globfree(&matches);

    std::sort(result.begin(), result.end(), [](const std::string &a, const std::string &b) {
        return videoIndex(a) < videoIndex(b);
    });
    if (result.size() > 4u) result.resize(4u);
    return result;
}

CameraSource::CameraSource()
    : m_fd(-1),
      m_streaming(false),
      m_bufferCount(0u),
      m_outputWidth(0u),
      m_outputHeight(0u),
      m_captureWidth(0u),
      m_captureHeight(0u),
      m_captureStride(0u),
      m_captureFourcc(0u),
      m_captureFps(0u),
      m_directUyvy(false),
      m_bayerNominalMax(255u),
      m_bayerValueMax(255u),
      m_bayerValueMaxResolved(true),
      m_bayerCode(-1)
{
}

CameraSource::~CameraSource()
{
    close();
}

bool CameraSource::open(
    const std::string &device,
    uint32_t outputWidth,
    uint32_t outputHeight,
    uint32_t requestedWidth,
    uint32_t requestedHeight,
    const std::string &requestedFormat,
    uint32_t requestedFps,
    std::string &error)
{
    close();
    m_device = device;
    m_outputWidth = outputWidth;
    m_outputHeight = outputHeight;

    m_fd = ::open(device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (m_fd == -1) {
        error = "Device acilamadi: " + device + ": " + std::strerror(errno);
        return false;
    }

    auto fail = [&](const std::string &message) {
        const int saved = errno != 0 ? errno : EIO;
        error = message + ": " + std::strerror(saved);
        close();
        errno = saved;
        return false;
    };

    v4l2_capability capability {};
    if (xioctl(m_fd, VIDIOC_QUERYCAP, &capability) == -1) return fail("VIDIOC_QUERYCAP");

    const uint32_t requestedFourcc = fourccFromText(requestedFormat);
    if (!requestedFormat.empty() && requestedFourcc == 0u) {
        error = "Format 4 karakterli FOURCC olmali: " + requestedFormat;
        close();
        errno = EINVAL;
        return false;
    }

    CaptureMode mode;
    if (!chooseCaptureMode(
            m_fd,
            outputWidth,
            outputHeight,
            requestedWidth,
            requestedHeight,
            requestedFourcc,
            requestedFps,
            mode,
            error)) {
        close();
        return false;
    }

    v4l2_format format {};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    format.fmt.pix.width = mode.width;
    format.fmt.pix.height = mode.height;
    format.fmt.pix.pixelformat = mode.fourcc;
    format.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(m_fd, VIDIOC_S_FMT, &format) == -1) return fail("VIDIOC_S_FMT");

    if (!isSupportedFormat(format.fmt.pix.pixelformat)) {
        error = "Driver desteklenmeyen formata gecti: " +
            fourccText(format.fmt.pix.pixelformat);
        close();
        errno = ENOTSUP;
        return false;
    }

    /*
     * Mode seciminde enumerate edilen tam modu istedik.
     * Driver S_FMT sirasinda bunu sessizce baska cozumurluk/formata cevirdiyse
     * devam etmek yerine acik hata veriyoruz.
     */
    if (format.fmt.pix.width != mode.width ||
        format.fmt.pix.height != mode.height ||
        format.fmt.pix.pixelformat != mode.fourcc) {
        std::ostringstream os;
        os << "Driver istenen kamera modunu uygulamadi. Istenen="
           << mode.width << "x" << mode.height << " "
           << fourccText(mode.fourcc)
           << ", uygulanan="
           << format.fmt.pix.width << "x" << format.fmt.pix.height << " "
           << fourccText(format.fmt.pix.pixelformat);
        error = os.str();
        close();
        errno = ENOTSUP;
        return false;
    }

    m_captureWidth = format.fmt.pix.width;
    m_captureHeight = format.fmt.pix.height;
    m_captureStride = format.fmt.pix.bytesperline;
    m_captureFourcc = format.fmt.pix.pixelformat;
    m_captureFps = mode.fps;

    if (m_captureStride == 0u) {
        if (m_captureFourcc == V4L2_PIX_FMT_UYVY || m_captureFourcc == V4L2_PIX_FMT_YUYV)
            m_captureStride = m_captureWidth * 2u;
        else
            m_captureStride = format.fmt.pix.sizeimage /
                (m_captureHeight > 0u ? m_captureHeight : 1u);
    }

    m_directUyvy = m_captureFourcc == V4L2_PIX_FMT_UYVY &&
        m_captureWidth == m_outputWidth &&
        m_captureHeight == m_outputHeight &&
        m_captureStride >= m_outputWidth * 2u;

    m_bayerCode = bayerCode(m_captureFourcc);
    m_bayerNominalMax = bayerNominalMax(m_captureFourcc);
    m_bayerValueMax = m_bayerNominalMax;
    m_bayerValueMaxResolved = m_bayerNominalMax <= 255u;

    /*
     * FPS secimi yukarida VIDIOC_ENUM_FRAMEINTERVALS ile yapildi.
     * Burada sadece secilen GERCEK kamera FPS'ini standard V4L2 yoluyla isteriz.
     *
     * Onemli:
     * - Writer tarafinda software FPS limiti YOK.
     * - fps=10 yazip kamera sadece 31 destekliyorsa buraya zaten gelinmez.
     * - Alvium 616x512 UYVY modu icin beklenen deger 31 FPS'tir.
     */
    if (m_captureFps > 0u) {
        v4l2_streamparm parm {};
        parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        parm.parm.capture.timeperframe.numerator = 1u;
        parm.parm.capture.timeperframe.denominator = m_captureFps;

        if (xioctl(m_fd, VIDIOC_S_PARM, &parm) == 0 &&
            parm.parm.capture.timeperframe.numerator != 0u) {
            const double applied =
                static_cast<double>(parm.parm.capture.timeperframe.denominator) /
                static_cast<double>(parm.parm.capture.timeperframe.numerator);

            if (applied > 0.0) {
                const uint32_t appliedFps =
                    static_cast<uint32_t>(std::lround(applied));

                /*
                 * Manuel FPS verildiyse driver'in baska bir FPS'e sessizce
                 * gecmesini kabul etmiyoruz.
                 */
                if (requestedFps != 0u && appliedFps != requestedFps) {
                    std::ostringstream os;
                    os << "Driver istenen FPS'i uygulamadi. Istenen="
                       << requestedFps << " FPS, uygulanan="
                       << appliedFps << " FPS.";
                    error = os.str();
                    close();
                    errno = ENOTSUP;
                    return false;
                }

                m_captureFps = appliedFps;
            }
        }
    }

    v4l2_requestbuffers request {};
    request.count = kMmapBufferCount;
    request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    request.memory = V4L2_MEMORY_MMAP;
    if (xioctl(m_fd, VIDIOC_REQBUFS, &request) == -1) return fail("VIDIOC_REQBUFS");
    if (request.count < 2u) {
        errno = ENOMEM;
        return fail("Yetersiz V4L2 mmap buffer");
    }

    m_bufferCount = std::min<uint32_t>(request.count, kMmapBufferCount);
    for (uint32_t i = 0u; i < m_bufferCount; ++i) {
        v4l2_buffer buffer {};
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        buffer.index = i;
        if (xioctl(m_fd, VIDIOC_QUERYBUF, &buffer) == -1) return fail("VIDIOC_QUERYBUF");

        m_buffers[i].length = buffer.length;
        m_buffers[i].address = mmap(
            nullptr, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED,
            m_fd, static_cast<off_t>(buffer.m.offset));
        if (m_buffers[i].address == MAP_FAILED) {
            m_buffers[i].address = nullptr;
            return fail("mmap");
        }
        if (xioctl(m_fd, VIDIOC_QBUF, &buffer) == -1) return fail("VIDIOC_QBUF");
    }

    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_STREAMON, &type) == -1) return fail("VIDIOC_STREAMON");
    m_streaming = true;
    return true;
}

bool CameraSource::convertToUyvy(
    const uint8_t *source,
    size_t sourceBytes,
    std::vector<uint8_t> &output,
    std::string &error)
{
    const uint32_t outputStride = m_outputWidth * 2u;
    const size_t outputSize = static_cast<size_t>(outputStride) * m_outputHeight;

    if (m_directUyvy) {
        const size_t required = static_cast<size_t>(m_captureStride) * m_captureHeight;
        if (sourceBytes < required) {
            error = "UYVY buffer beklenenden kisa.";
            return false;
        }
        output.resize(outputSize);
        for (uint32_t row = 0u; row < m_outputHeight; ++row) {
            std::memcpy(
                output.data() + static_cast<size_t>(row) * outputStride,
                source + static_cast<size_t>(row) * m_captureStride,
                outputStride);
        }
        return true;
    }

    cv::Mat bgr;
    cv::Mat resized;

    try {
        if (m_captureFourcc == V4L2_PIX_FMT_UYVY || m_captureFourcc == V4L2_PIX_FMT_YUYV) {
            const size_t required = static_cast<size_t>(m_captureStride) * m_captureHeight;
            if (sourceBytes < required) {
                error = "Packed YUV buffer beklenenden kisa.";
                return false;
            }

            cv::Mat packed(
                static_cast<int>(m_captureHeight),
                static_cast<int>(m_captureWidth),
                CV_8UC2,
                const_cast<uint8_t *>(source),
                m_captureStride);

            cv::cvtColor(
                packed,
                bgr,
                m_captureFourcc == V4L2_PIX_FMT_UYVY
                    ? cv::COLOR_YUV2BGR_UYVY
                    : cv::COLOR_YUV2BGR_YUY2);
        } else if (isBayer(m_captureFourcc)) {
            if (m_bayerNominalMax <= 255u) {
                const size_t required = static_cast<size_t>(m_captureStride) * m_captureHeight;
                if (sourceBytes < required) {
                    error = "8-bit Bayer buffer beklenenden kisa.";
                    return false;
                }
                cv::Mat bayer8(
                    static_cast<int>(m_captureHeight),
                    static_cast<int>(m_captureWidth),
                    CV_8UC1,
                    const_cast<uint8_t *>(source),
                    m_captureStride);
                cv::cvtColor(bayer8, bgr, m_bayerCode);
            } else {
                const size_t required = static_cast<size_t>(m_captureStride) * m_captureHeight;
                if (sourceBytes < required) {
                    error = "10/12-bit Bayer buffer beklenenden kisa.";
                    return false;
                }

                cv::Mat bayer16(
                    static_cast<int>(m_captureHeight),
                    static_cast<int>(m_captureWidth),
                    CV_16UC1,
                    const_cast<uint8_t *>(source),
                    m_captureStride);

                /*
                 * Jetson'daki BA10 testinde 10-bit degerler 16-bit araliga
                 * genisletilmisti. Ilk frame'de bunu otomatik fark ediyoruz.
                 */
                if (!m_bayerValueMaxResolved) {
                    double maxValue = 0.0;
                    cv::minMaxLoc(bayer16, nullptr, &maxValue);
                    m_bayerValueMax = maxValue > static_cast<double>(m_bayerNominalMax) * 1.5
                        ? 65535u
                        : m_bayerNominalMax;
                    m_bayerValueMaxResolved = true;
                }

                cv::Mat bayer8;
                bayer16.convertTo(
                    bayer8,
                    CV_8UC1,
                    255.0 / static_cast<double>(m_bayerValueMax));
                cv::cvtColor(bayer8, bgr, m_bayerCode);
            }
        } else {
            error = "Bu V4L2 formati converter tarafinda desteklenmiyor.";
            return false;
        }

        if (static_cast<uint32_t>(bgr.cols) != m_outputWidth ||
            static_cast<uint32_t>(bgr.rows) != m_outputHeight) {
            cv::resize(
                bgr,
                resized,
                cv::Size(static_cast<int>(m_outputWidth), static_cast<int>(m_outputHeight)),
                0.0,
                0.0,
                cv::INTER_LINEAR);
        } else {
            resized = bgr;
        }

        bgrToUyvy(resized, output);
        if (output.size() != outputSize) {
            error = "UYVY converter beklenmeyen boyut uretti.";
            return false;
        }
    } catch (const cv::Exception &ex) {
        error = std::string("OpenCV donusum hatasi: ") + ex.what();
        return false;
    }

    return true;
}

bool CameraSource::readLatest(CameraFrame &frame, uint32_t timeoutMs, std::string &error)
{
    if (m_fd < 0 || !m_streaming) {
        error = "CameraSource acik degil.";
        errno = ENOTCONN;
        return false;
    }

    pollfd descriptor {};
    descriptor.fd = m_fd;
    descriptor.events = POLLIN;

    int pollResult;
    do {
        pollResult = poll(&descriptor, 1, static_cast<int>(timeoutMs));
    } while (pollResult == -1 && errno == EINTR);

    if (pollResult == 0) {
        errno = ETIMEDOUT;
        return false;
    }
    if (pollResult == -1 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        error = "V4L2 poll hatasi.";
        if (errno == 0) errno = EIO;
        return false;
    }

    v4l2_buffer buffer {};
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_MMAP;
    if (xioctl(m_fd, VIDIOC_DQBUF, &buffer) == -1) {
        if (errno == EAGAIN) { errno = ETIMEDOUT; return false; }
        error = std::string("VIDIOC_DQBUF: ") + std::strerror(errno);
        return false;
    }

    /*
     * Low latency: kuyrukta daha yeni frame hazirsa eski frame'i tekrar
     * driver'a verip en guncel frame'i isliyoruz. Canli goruntude gecikme
     * biriktirmemek icin bilerek yapiliyor.
     */
    uint32_t drained = 0u;
    for (;;) {
        v4l2_buffer newer {};
        newer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        newer.memory = V4L2_MEMORY_MMAP;
        if (xioctl(m_fd, VIDIOC_DQBUF, &newer) == -1) {
            if (errno == EAGAIN) break;
            const int saved = errno;
            (void)xioctl(m_fd, VIDIOC_QBUF, &buffer);
            errno = saved;
            error = "V4L2 kuyruk bosaltma hatasi.";
            return false;
        }
        if (xioctl(m_fd, VIDIOC_QBUF, &buffer) == -1) {
            const int saved = errno;
            (void)xioctl(m_fd, VIDIOC_QBUF, &newer);
            errno = saved;
            error = "V4L2 eski buffer'i geri verme hatasi.";
            return false;
        }
        buffer = newer;
        ++drained;
    }

    if (buffer.index >= m_bufferCount ||
        m_buffers[buffer.index].address == nullptr ||
        buffer.bytesused > m_buffers[buffer.index].length) {
        (void)xioctl(m_fd, VIDIOC_QBUF, &buffer);
        error = "V4L2 buffer metadata gecersiz.";
        errno = EPROTO;
        return false;
    }

    frame.sourceSequence = buffer.sequence;
    frame.arrivalTimestampNs = monotonicNowNs();
    frame.flags = FRAME_FLAG_CAPTURE_TIMESTAMP_VALID |
        FRAME_FLAG_ARRIVAL_TIMESTAMP_VALID |
        FRAME_FLAG_CAPTURE_TIMESTAMP_MONOTONIC;

    bool driverTimestampMonotonic = false;
#ifdef V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC
    driverTimestampMonotonic =
        (buffer.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
#endif

    if (driverTimestampMonotonic) {
        frame.captureTimestampNs = timevalToNs(buffer.timestamp);
    } else {
        /* Timestamp domain belirsizse kendi CLOCK_MONOTONIC zamanimizi kullaniriz. */
        frame.captureTimestampNs = frame.arrivalTimestampNs;
        frame.flags |= FRAME_FLAG_CAPTURE_TIMESTAMP_FALLBACK;
    }

    if (drained > 0u) frame.flags |= FRAME_FLAG_SOURCE_FRAME_DROPPED;

    const bool converted = convertToUyvy(
        static_cast<const uint8_t *>(m_buffers[buffer.index].address),
        buffer.bytesused,
        frame.data,
        error);
    const int saved = errno;

    if (xioctl(m_fd, VIDIOC_QBUF, &buffer) == -1) {
        error = std::string("VIDIOC_QBUF: ") + std::strerror(errno);
        return false;
    }

    if (!converted) {
        errno = saved != 0 ? saved : EPROTO;
        return false;
    }
    return true;
}

void CameraSource::close()
{
    if (m_fd >= 0 && m_streaming) {
        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        (void)xioctl(m_fd, VIDIOC_STREAMOFF, &type);
        m_streaming = false;
    }

    for (uint32_t i = 0u; i < m_bufferCount; ++i) {
        if (m_buffers[i].address != nullptr) {
            (void)munmap(m_buffers[i].address, m_buffers[i].length);
            m_buffers[i].address = nullptr;
            m_buffers[i].length = 0u;
        }
    }
    m_bufferCount = 0u;

    if (m_fd >= 0) {
        (void)::close(m_fd);
        m_fd = -1;
    }
}

std::string CameraSource::description() const
{
    std::ostringstream os;
    os << m_device << " "
       << m_captureWidth << "x" << m_captureHeight << " "
       << fourccText(m_captureFourcc) << " @ " << m_captureFps << " FPS"
       << " -> " << m_outputWidth << "x" << m_outputHeight << " UYVY "
       << (m_directUyvy ? "[DIRECT]" : "[CONVERT]");
    return os.str();
}
