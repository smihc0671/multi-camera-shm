#include "app_config.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <vector>

namespace {

std::string trim(std::string text)
{
    auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), notSpace));
    text.erase(std::find_if(text.rbegin(), text.rend(), notSpace).base(), text.end());
    return text;
}

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

std::string upper(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return text;
}

std::vector<std::string> splitCsv(const std::string &text)
{
    std::vector<std::string> result;
    std::stringstream stream(text);
    std::string item;
    while (std::getline(stream, item, ',')) result.push_back(trim(item));
    return result;
}

bool parseLayout(const std::string &text, uint32_t &rows, uint32_t &columns)
{
    const std::string value = lower(trim(text));
    const size_t x = value.find('x');
    if (x == std::string::npos) return false;

    try {
        const unsigned long r = std::stoul(value.substr(0, x));
        const unsigned long c = std::stoul(value.substr(x + 1));

        /* Dört kamera yuvasi her zaman ekranda kalacak. */
        if (r == 0u || c == 0u || r * c < 4u || r > 4u || c > 4u) return false;

        rows = static_cast<uint32_t>(r);
        columns = static_cast<uint32_t>(c);
        return true;
    } catch (...) {
        return false;
    }
}

bool parseResolution(const std::string &text, uint32_t &width, uint32_t &height)
{
    const std::string value = lower(trim(text));
    if (value == "auto") {
        width = 0u;
        height = 0u;
        return true;
    }

    const size_t x = value.find('x');
    if (x == std::string::npos) return false;

    try {
        const unsigned long w = std::stoul(value.substr(0, x));
        const unsigned long h = std::stoul(value.substr(x + 1));

        /* UYVY 4:2:2 iki pikseli birlikte tasidigi icin genislik cift olmali. */
        if (w == 0u || h == 0u || (w % 2u) != 0u || w > 16384u || h > 16384u)
            return false;

        width = static_cast<uint32_t>(w);
        height = static_cast<uint32_t>(h);
        return true;
    } catch (...) {
        return false;
    }
}

bool parseFormat(const std::string &text, std::string &format)
{
    const std::string value = trim(text);
    if (lower(value) == "auto") {
        format.clear();
        return true;
    }

    /* V4L2 format kodlari bu projede 4 karakterli FOURCC olarak kullaniliyor. */
    if (value.size() != 4u) return false;
    format = upper(value);
    return true;
}

bool parseFps(const std::string &text, uint32_t &fps)
{
    const std::string value = lower(trim(text));
    if (value == "auto") {
        fps = 0u;
        return true;
    }

    try {
        const unsigned long parsed = std::stoul(value);
        if (parsed == 0u || parsed > 1000u) return false;
        fps = static_cast<uint32_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

bool parseDisplayOrder(const std::string &text, std::array<uint32_t, 4> &order)
{
    const std::vector<std::string> items = splitCsv(text);
    if (items.size() != order.size()) return false;

    std::array<bool, 4> used {false, false, false, false};
    std::array<uint32_t, 4> parsed {};

    for (size_t i = 0u; i < items.size(); ++i) {
        try {
            const unsigned long id = std::stoul(items[i]);
            if (id >= 4u || used[id]) return false;
            parsed[i] = static_cast<uint32_t>(id);
            used[id] = true;
        } catch (...) {
            return false;
        }
    }

    order = parsed;
    return true;
}

} // namespace

bool loadAppConfig(const char *path, AppConfig &config, std::string &error)
{
    config = AppConfig {};
    error.clear();

    const std::string filePath = path != nullptr ? path : "config/app.ini";
    std::ifstream file(filePath);

    /* Config tamamen opsiyoneldir. Varsayilan dosya yoksa hata saymiyoruz. */
    if (!file.is_open()) {
        if (path == nullptr) return true;
        error = "Config dosyasi acilamadi: " + filePath;
        return false;
    }

    std::string section;
    std::string line;
    uint32_t lineNumber = 0u;

    while (std::getline(file, line)) {
        ++lineNumber;
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;

        if (line.front() == '[' && line.back() == ']') {
            section = lower(trim(line.substr(1, line.size() - 2)));
            continue;
        }

        const size_t equal = line.find('=');
        if (equal == std::string::npos) {
            error = "Config satiri gecersiz, satir " + std::to_string(lineNumber);
            return false;
        }

        const std::string key = lower(trim(line.substr(0, equal)));
        const std::string value = trim(line.substr(equal + 1));

        /* -----------------------------------------------------------------
         * [cameras]
         * ----------------------------------------------------------------- */
        if (section == "cameras" && key == "devices") {
            if (lower(value) == "auto") {
                config.autoDevices = true;
                config.devices.fill(std::string());
                continue;
            }

            const std::vector<std::string> devices = splitCsv(value);
            if (devices.empty() || devices.size() > config.devices.size()) {
                error = "devices en fazla 4 eleman icerebilir.";
                return false;
            }

            config.autoDevices = false;
            config.devices.fill(std::string());
            for (size_t i = 0u; i < devices.size(); ++i) {
                /* '-' veya 'none' yazilirsa o kamera yuvasi bos birakilir. */
                const std::string itemLower = lower(devices[i]);
                if (devices[i].empty() || itemLower == "-" || itemLower == "none") continue;
                config.devices[i] = devices[i];
            }
            continue;
        }

        if (section == "cameras" && key == "resolution") {
            if (!parseResolution(value, config.captureWidth, config.captureHeight)) {
                error = "resolution 'auto' veya 616x512 gibi WIDTHxHEIGHT olmali.";
                return false;
            }
            continue;
        }

        if (section == "cameras" && key == "format") {
            if (!parseFormat(value, config.captureFormat)) {
                error = "format 'auto' veya UYVY / YUYV / BA10 gibi 4 karakterli FOURCC olmali.";
                return false;
            }
            continue;
        }

        if (section == "cameras" && key == "fps") {
            if (!parseFps(value, config.captureFps)) {
                error = "fps 'auto' veya pozitif bir tam sayi olmali.";
                return false;
            }
            continue;
        }

        /* -----------------------------------------------------------------
         * [display]
         * ----------------------------------------------------------------- */
        if (section == "display" && key == "layout") {
            if (!parseLayout(value, config.displayRows, config.displayColumns)) {
                error = "layout ornegi: 1x4 veya 2x2";
                return false;
            }
            continue;
        }

        if (section == "display" && key == "order") {
            if (!parseDisplayOrder(value, config.displayOrder)) {
                error = "order dort farkli kamera ID'si icermeli. Ornek: 0,1,2,3";
                return false;
            }
            continue;
        }

        error = "Bilinmeyen config ayari: [" + section + "] " + key;
        return false;
    }

    return true;
}
