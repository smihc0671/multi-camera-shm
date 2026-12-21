#ifndef MAIN_WINDOW_H
#define MAIN_WINDOW_H

#include "app_config.h"
#include "frame_protocol.h"

#include <QElapsedTimer>
#include <QImage>
#include <QWidget>

#include <cstdint>

class QLabel;
class QPushButton;
class QTimer;
class QCloseEvent;
class QResizeEvent;
class QGridLayout;
class ReaderThread;

/*
 * MainWindow
 * ----------
 * Yalnizca Qt goruntuleme katmanidir.
 * Shared memory veya V4L2 detayi bilmez.
 * Ekranda HER ZAMAN 4 kamera yuvasi vardir.
 */
class MainWindow : public QWidget
{
    Q_OBJECT

public:
    explicit MainWindow(const AppConfig &config, QWidget *parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private slots:
    void onStartClicked();
    void onStopClicked();
    void onReaderFinished();
    void onReaderConnected(quint32 activeCameraCount, quint32 activeCameraMask, quint32 width, quint32 height);
    void refreshLatestFrame();
    void onReaderStatus(const QString &message);
    void onReaderError(const QString &message);

private:
    void buildCameraTiles(QWidget *parent);
    void setCameraState(uint32_t cameraId, const QString &text);
    void displayImage(uint32_t cameraId);
    void resetDisplayStats();

    AppConfig m_config;

    QWidget *m_tiles[MAX_CAMERA_COUNT];
    QLabel *m_frameLabels[MAX_CAMERA_COUNT];
    QImage m_lastImages[MAX_CAMERA_COUNT];
    QGridLayout *m_grid;
    uint32_t m_activeMask;

    QPushButton *m_startButton;
    QPushButton *m_stopButton;
    QLabel *m_statusLabel;
    ReaderThread *m_readerThread;
    QTimer *m_displayTimer;

    bool m_displayPaused;
    bool m_readerErrorOccurred;

    QElapsedTimer m_displayStatsTimer;
    quint64 m_displayedInWindow;
    double m_displayFps;
};

#endif
