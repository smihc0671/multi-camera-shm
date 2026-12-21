#ifndef RAW_MONITOR_WINDOW_H
#define RAW_MONITOR_WINDOW_H

#include "debug_tap.h"

#include <QString>
#include <QWidget>

#include <cstdint>
#include <vector>

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTimer;

class RawMonitorWindow : public QWidget
{
public:
    explicit RawMonitorWindow(QWidget *parent = nullptr);
    ~RawMonitorWindow() override;

private:
    enum InspectionMode {
        InspectionRows = 0,
        InspectionBytes = 1,
        InspectionSummary = 2
    };

    void refreshSnapshot();
    void toggleFreeze();
    void reconnect();
    void clearDisplay();
    void updateInspectionControls();
    void showHelp();

    QString formatBytes(
        const uint8_t *data,
        uint32_t count,
        uint32_t baseOffset,
        uint32_t stride
    ) const;

    QString formatHex(
        const uint8_t *data,
        uint32_t count,
        uint32_t baseOffset
    ) const;

    QString formatUyvy(
        const uint8_t *data,
        uint32_t count,
        uint32_t baseOffset,
        uint32_t stride
    ) const;

    QString formatFrameSummary(
        const uint8_t *data,
        uint32_t count,
        const FrameDescriptor &descriptor
    ) const;

    QString pixelFormatName(uint32_t value) const;

    void showDescriptor(
        const FrameDescriptor &descriptor,
        uint32_t copiedBytes,
        uint32_t writerAlive
    );

    void showSelectionRange(
        const FrameDescriptor &descriptor,
        uint32_t offset,
        uint32_t copiedBytes
    );

    DebugTap m_tap;
    bool m_attached;
    bool m_frozen;

    QComboBox *m_segmentCombo;
    QComboBox *m_inspectionCombo;
    QComboBox *m_viewCombo;

    QLabel *m_rowLabel;
    QLabel *m_rowCountLabel;
    QLabel *m_offsetLabel;
    QLabel *m_lengthLabel;
    QLabel *m_viewLabel;

    QSpinBox *m_rowSpin;
    QSpinBox *m_rowCountSpin;
    QSpinBox *m_offsetSpin;
    QSpinBox *m_lengthSpin;

    QPushButton *m_freezeButton;
    QPushButton *m_reconnectButton;
    QPushButton *m_clearButton;
    QPushButton *m_helpButton;

    QLabel *m_statusLabel;
    QLabel *m_infoLabel;
    QLabel *m_rangeLabel;
    QPlainTextEdit *m_textEdit;
    QTimer *m_timer;

    std::vector<uint8_t> m_buffer;
};

#endif
