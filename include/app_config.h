#ifndef APP_CONFIG_H
#define APP_CONFIG_H

#include <array>
#include <cstdint>
#include <string>

/*
 * AppConfig
 * ---------
 * Kullaniciya sadece gercekten anlamli olan ayarlari aciyoruz.
 * Tum alanlar opsiyoneldir; "auto" kullanildiginda program kendi secimini yapar.
 *
 * Dikkat:
 *   - captureWidth / captureHeight kameradan ALINAN cozunurluktur.
 *   - Shared memory transport formati bu projede 616x512 UYVY olarak sabittir.
 *   - captureFormat bos string ise AUTO demektir.
 *   - captureFps 0 ise AUTO demektir.
 */
struct AppConfig {
    /* Kamera secimi -------------------------------------------------------- */
    bool autoDevices = true;
    std::array<std::string, 4> devices {};

    /* Kamera capture tercihi. 0 / bos = AUTO. */
    uint32_t captureWidth = 0u;
    uint32_t captureHeight = 0u;
    std::string captureFormat;   /* Ornek: UYVY, YUYV, BA10 */
    uint32_t captureFps = 0u;

    /* Qt gorunum ayarlari -------------------------------------------------- */
    uint32_t displayRows = 1u;
    uint32_t displayColumns = 4u;

    /* Ekrandaki kamera sirasi. Varsayilan: 0,1,2,3 */
    std::array<uint32_t, 4> displayOrder {0u, 1u, 2u, 3u};
};

/*
 * path == nullptr ise config/app.ini okunmaya calisilir.
 * Varsayilan config dosyasi yoksa hata sayilmaz; varsayilanlarla devam edilir.
 */
bool loadAppConfig(const char *path, AppConfig &config, std::string &error);

#endif

