#define _POSIX_C_SOURCE 200809L

#include "main_window.h"
#include "reader_thread.h"

#include <QCloseEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QResizeEvent>
#include <QSizePolicy>
#include <QTimer>
#include <QVBoxLayout>

#include <time.h>

namespace {

quint64 monotonicNowNs()
{
    timespec now {};
    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) return 0u;
    return static_cast<quint64>(now.tv_sec) * 1000000000ULL +
        static_cast<quint64>(now.tv_nsec);
}

}

MainWindow::MainWindow(const AppConfig &config, QWidget *parent)
    : QWidget(parent),
      m_config(config),
      m_grid(nullptr),
      m_activeMask(0u),
      m_startButton(nullptr),
      m_stopButton(nullptr),
      m_statusLabel(nullptr),
      m_readerThread(nullptr),
      m_displayTimer(nullptr),
      m_displayPaused(false),
      m_readerErrorOccurred(false),
      m_displayedInWindow(0u),
      m_displayFps(0.0)
{
    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        m_tiles[id] = nullptr;
        m_frameLabels[id] = nullptr;
    }

    setWindowTitle(QStringLiteral("Camera Shared Memory Viewer"));

    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(4, 4, 4, 4);
    mainLayout->setSpacing(4);

    auto *framesContainer = new QWidget(this);
    framesContainer->setStyleSheet("background-color: black;");
    m_grid = new QGridLayout(framesContainer);
    m_grid->setContentsMargins(0, 0, 0, 0);
    m_grid->setSpacing(0);

    buildCameraTiles(framesContainer);
    mainLayout->addWidget(framesContainer, 1);

    auto *controls = new QHBoxLayout();
    controls->addStretch(1);
    m_startButton = new QPushButton(QStringLiteral("Baslat"), this);
    m_stopButton = new QPushButton(QStringLiteral("Durdur"), this);
    m_startButton->setMinimumWidth(120);
    m_stopButton->setMinimumWidth(120);
    m_stopButton->setEnabled(false);
    controls->addWidget(m_startButton);
    controls->addWidget(m_stopButton);
    controls->addStretch(1);
    mainLayout->addLayout(controls);

    /*
     * Alt bilgi satirinda teknik kisaltmalar yerine kullanicinin daha kolay
     * anlayacagi Turkce isimler kullaniyoruz. Sag taraftaki ? butonu ise
     * bu degerlerin ne anlama geldigini kisa bir pencerede aciklar.
     */
    auto *statusRow = new QHBoxLayout();

    m_statusLabel = new QLabel(QStringLiteral("Hazır. Başlat butonuna basın."), this);
    m_statusLabel->setAlignment(Qt::AlignCenter);
    m_statusLabel->setToolTip(QStringLiteral(
        "Frame No: Ekranda kullanılan son frame/grup numarası.\n"
        "Görüntü Gecikmesi: Frame'in yakalanması/uygulamaya gelmesi ile ekranda gösterilmesi arasındaki yaklaşık süre.\n"
        "SHM Okuma: Reader'ın shared memory'den aldığı frame/grup hızı.\n"
        "QImage Hazırlama: Qt için görüntüye dönüştürülen frame hızı.\n"
        "Ekran Yenileme: Gerçekte ekrana basılan görüntü hızı.\n"
        "Atlanan Frame: Düşük gecikme için arayüzde bilerek gösterilmeyen eski frame'lerin toplam sayısı.\n"
        "Kamera Zaman Farkı: Aktif kameraların capture zamanları arasındaki fark."));

    auto *infoButton = new QPushButton(QStringLiteral("?"), this);
    infoButton->setFixedSize(28, 24);
    infoButton->setToolTip(QStringLiteral("Performans değerleri ne anlama geliyor?"));

    statusRow->addWidget(m_statusLabel, 1);
    statusRow->addWidget(infoButton, 0, Qt::AlignRight);
    mainLayout->addLayout(statusRow);

    connect(infoButton, &QPushButton::clicked, this, [this]() {
        QMessageBox::information(
            this,
            QStringLiteral("Görüntü Performans Bilgileri"),
            QStringLiteral(
                "Frame No: Ekranda kullanılan son frame/grup numarasıdır.\n\n"
                "Görüntü Gecikmesi: Frame'in yakalanması veya uygulamaya ulaşması ile ekranda gösterilmesi arasındaki yaklaşık süredir.\n\n"
                "SHM Okuma: Reader'ın shared memory'den saniyede kaç frame/grup aldığıdır. Writer/ring hattının hızını gösterir.\n\n"
                "QImage Hazırlama: Reader'ın UYVY veriden Qt'de gösterilecek QImage'i saniyede kaç kez hazırladığıdır.\n\n"
                "Ekran Yenileme: Qt penceresine saniyede gerçekten kaç yeni görüntü basıldığını gösterir.\n\n"
                "Atlanan Frame: Düşük gecikme için eski görüntülerin bilerek gösterilmediği toplam frame sayısıdır. "
                "Bu değerin zamanla artması tek başına hata değildir.\n\n"
                "Kamera Zaman Farkı: Aktif kameraların capture zamanları arasındaki farktır. "
                "Tek kamerada 0.000 ms olması normaldir; çoklu kamerada küçük olması istenir."));
    });

    resize(1600, m_config.displayRows == 1u ? 520 : 900);

    /*
     * Reader shared memory'yi surekli tuketir.
     * Qt ise en yeni hazir goruntuyu ~30 FPS ile alir.
     * Boylece eski QImage'lar GUI kuyrugunda birikmez.
     */
    m_readerThread = new ReaderThread(30u, this);
    m_displayTimer = new QTimer(this);
    m_displayTimer->setTimerType(Qt::PreciseTimer);
    m_displayTimer->setInterval(33);

    connect(m_displayTimer, &QTimer::timeout, this, &MainWindow::refreshLatestFrame);
    connect(m_startButton, &QPushButton::clicked, this, &MainWindow::onStartClicked);
    connect(m_stopButton, &QPushButton::clicked, this, &MainWindow::onStopClicked);
    connect(m_readerThread, &ReaderThread::readerConnected, this, &MainWindow::onReaderConnected);
    connect(m_readerThread, &ReaderThread::readerStatus, this, &MainWindow::onReaderStatus);
    connect(m_readerThread, &ReaderThread::readerError, this, &MainWindow::onReaderError);
    connect(m_readerThread, &QThread::finished, this, &MainWindow::onReaderFinished);
}

MainWindow::~MainWindow()
{
    if (m_displayTimer) m_displayTimer->stop();
    if (m_readerThread && m_readerThread->isRunning()) {
        m_readerThread->requestStop();
        m_readerThread->wait();
    }
}

void MainWindow::buildCameraTiles(QWidget *parent)
{
    /*
     * DORT YUVA SABIT.
     * Kamera yoksa layout kuculmez; ilgili alan siyah kalir.
     */
    for (uint32_t position = 0u; position < MAX_CAMERA_COUNT; ++position) {
        /*
         * displayOrder sadece ekrandaki YERI degistirir.
         * Kamera ID'si degismez; SHM / reader tarafina dokunmuyoruz.
         */
        const uint32_t id = m_config.displayOrder[position];

        auto *tile = new QWidget(parent);
        tile->setStyleSheet("background-color: black;");

        auto *layout = new QVBoxLayout(tile);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);

        auto *title = new QLabel(QString("CAMERA %1").arg(id), tile);
        title->setAlignment(Qt::AlignCenter);
        title->setStyleSheet(
            "background-color: #f0f0f0; color: black; font-weight: bold; font-size: 14px; padding: 4px;");
        layout->addWidget(title);

        /* Diziler kamera ID'sine gore tutulmaya devam eder. */
        m_frameLabels[id] = new QLabel(tile);
        m_frameLabels[id]->setAlignment(Qt::AlignCenter);
        m_frameLabels[id]->setMinimumSize(160, 120);
        m_frameLabels[id]->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        m_frameLabels[id]->setStyleSheet(
            "background-color: black; color: #808080; border: none; margin: 0px; padding: 0px;");
        layout->addWidget(m_frameLabels[id], 1);

        m_tiles[id] = tile;

        const uint32_t row = position / m_config.displayColumns;
        const uint32_t column = position % m_config.displayColumns;
        m_grid->addWidget(tile, static_cast<int>(row), static_cast<int>(column));
        setCameraState(id, QStringLiteral("WAITING"));
    }
}

void MainWindow::setCameraState(uint32_t cameraId, const QString &text)
{
    if (cameraId >= MAX_CAMERA_COUNT || m_frameLabels[cameraId] == nullptr) return;
    m_lastImages[cameraId] = QImage();
    m_frameLabels[cameraId]->clear();
    m_frameLabels[cameraId]->setText(text);
}

void MainWindow::displayImage(uint32_t cameraId)
{
    if (cameraId >= MAX_CAMERA_COUNT ||
        m_frameLabels[cameraId] == nullptr ||
        m_lastImages[cameraId].isNull()) return;

    /* Aspect ratio korunur; frame kesilmez. */
    const QPixmap pixmap = QPixmap::fromImage(m_lastImages[cameraId]);
    m_frameLabels[cameraId]->setPixmap(
        pixmap.scaled(
            m_frameLabels[cameraId]->size(),
            Qt::KeepAspectRatio,
            Qt::FastTransformation));
}

void MainWindow::resetDisplayStats()
{
    m_displayedInWindow = 0u;
    m_displayFps = 0.0;
    m_displayStatsTimer.start();
}

void MainWindow::onStartClicked()
{
    if (!m_readerThread) return;

    m_displayPaused = false;
    resetDisplayStats();

    if (m_readerThread->isRunning()) {
        m_readerThread->setDisplayEnabled(true);
        m_startButton->setEnabled(false);
        m_stopButton->setEnabled(true);
        m_displayTimer->start();
        m_statusLabel->setText(QStringLiteral("Görüntü devam ediyor..."));
        return;
    }

    m_readerErrorOccurred = false;
    m_readerThread->prepareForStart();
    m_startButton->setEnabled(false);
    m_stopButton->setEnabled(true);
    m_statusLabel->setText(QStringLiteral("Writer / shared memory bekleniyor..."));
    m_displayTimer->start();
    m_readerThread->start();
}

void MainWindow::onStopClicked()
{
    if (!m_readerThread || !m_readerThread->isRunning()) return;

    /*
     * UI Durdur reader'i oldurmez.
     * Ring tuketilmeye devam eder; writer bloke olmaz.
     */
    m_readerThread->setDisplayEnabled(false);
    m_displayPaused = true;
    m_displayTimer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    m_statusLabel->setText(QStringLiteral("Görüntü durduruldu."));
}

void MainWindow::onReaderConnected(
    quint32 activeCameraCount,
    quint32 activeCameraMask,
    quint32 width,
    quint32 height)
{
    Q_UNUSED(width);
    Q_UNUSED(height);

    m_activeMask = activeCameraMask;

    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        if ((m_activeMask & (1u << id)) == 0u)
            setCameraState(id, QStringLiteral("NO CAMERA"));
        else
            setCameraState(id, QStringLiteral("NO FRAME"));
    }

    m_statusLabel->setText(
        QString("Shared memory bağlandı: %1/4 kamera aktif").arg(activeCameraCount));
}

void MainWindow::refreshLatestFrame()
{
    if (m_displayPaused || !m_readerThread) return;

    ReaderLatestFrameGroup latest;
    if (!m_readerThread->takeLatestFrameGroup(&latest)) return;

    m_activeMask = latest.activeCameraMask;

    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) {
        if ((m_activeMask & (1u << id)) == 0u) {
            setCameraState(id, QStringLiteral("NO CAMERA"));
            continue;
        }

        if (latest.images[id].isNull()) {
            setCameraState(id, QStringLiteral("NO FRAME"));
            continue;
        }

        m_lastImages[id] = latest.images[id];
        m_frameLabels[id]->setText(QString());
        displayImage(id);
    }

    ++m_displayedInWindow;
    const qint64 elapsedMs = m_displayStatsTimer.elapsed();
    if (elapsedMs >= 1000) {
        const double seconds = static_cast<double>(elapsedMs) / 1000.0;
        m_displayFps = seconds > 0.0
            ? static_cast<double>(m_displayedInWindow) / seconds
            : 0.0;
        m_displayedInWindow = 0u;
        m_displayStatsTimer.restart();
    }

    QString delayText = QStringLiteral("ölçülemiyor");
    if (latest.captureTimestampMonotonic && latest.latestCaptureTimestampNs != 0u) {
        const quint64 now = monotonicNowNs();
        if (now >= latest.latestCaptureTimestampNs) {
            delayText = QString::number(
                static_cast<double>(now - latest.latestCaptureTimestampNs) / 1000000.0,
                'f', 1) + QStringLiteral(" ms");
        }
    }

    const quint64 uiSkipped = latest.rateLimitedFrames + latest.overwrittenFrames;
    m_statusLabel->setText(
        QString("Frame No: %1 | Görüntü Gecikmesi: %2 | SHM Okuma: %3 FPS | QImage Hazırlama: %4 FPS | Ekran Yenileme: %5 FPS | Atlanan Frame: %6 | Kamera Zaman Farkı: %7 ms | %8")
            .arg(latest.frameNumber)
            .arg(delayText)
            .arg(latest.inputFps, 0, 'f', 1)
            .arg(latest.preparedFps, 0, 'f', 1)
            .arg(m_displayFps, 0, 'f', 1)
            .arg(uiSkipped)
            .arg(latest.syncMilliseconds, 0, 'f', 3)
            .arg(latest.syncOk ? QStringLiteral("OK") : QStringLiteral("SENKRON UYARISI")));
}

void MainWindow::onReaderFinished()
{
    m_displayTimer->stop();
    m_startButton->setEnabled(true);
    m_stopButton->setEnabled(false);
    m_displayPaused = false;
    if (!m_readerErrorOccurred)
        m_statusLabel->setText(QStringLiteral("Akış tamamlandı."));
}

void MainWindow::onReaderStatus(const QString &message)
{
    if (!m_displayPaused) m_statusLabel->setText(message);
}

void MainWindow::onReaderError(const QString &message)
{
    m_readerErrorOccurred = true;
    m_displayTimer->stop();
    m_startButton->setEnabled(false);
    m_stopButton->setEnabled(false);
    m_statusLabel->setText(QString("HATA: %1").arg(message));
    QMessageBox::critical(this, QStringLiteral("Reader Hatası"), message);
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    for (uint32_t id = 0u; id < MAX_CAMERA_COUNT; ++id) displayImage(id);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_readerThread && m_readerThread->isRunning()) {
        m_readerThread->requestStop();
        m_readerThread->wait();
    }
    event->accept();
}
