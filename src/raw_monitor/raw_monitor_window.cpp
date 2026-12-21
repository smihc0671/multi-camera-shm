#include "raw_monitor_window.h"

#include "frame_protocol.h"

#include <QComboBox>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QScrollBar>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace {
constexpr int kRefreshIntervalMs = 100;
constexpr int kBytesPerLine = 16;

void setPlainTextPreservingScroll(QPlainTextEdit *edit, const QString &text)
{
    if (edit == nullptr) return;

    QScrollBar *vertical = edit->verticalScrollBar();
    QScrollBar *horizontal = edit->horizontalScrollBar();

    /*
     * Raw monitor 100 ms'de bir yenileniyor. setPlainText() tek basina
     * kullanilirsa scroll her yenilemede basa doner ve kullanici asagi
     * kaydiramaz. Mevcut konumu saklayip yeni metinden sonra geri koyuyoruz.
     *
     * Kullanici scrollbar'i o anda surukluyorsa text'i degistirmiyoruz.
     * Boylece slider mouse'un altindan kacmaz. Bir sonraki timer turunda
     * yeni frame normal sekilde yazilir.
     */
    if (vertical != nullptr && vertical->isSliderDown()) return;

    const int oldVerticalValue = vertical != nullptr ? vertical->value() : 0;
    const int oldHorizontalValue = horizontal != nullptr ? horizontal->value() : 0;
    const bool hadTextBeforeRefresh = !edit->toPlainText().isEmpty();

    edit->setPlainText(text);

    if (vertical != nullptr) {
        if (!hadTextBeforeRefresh)
            vertical->setValue(vertical->minimum());
        else
            vertical->setValue(std::clamp(
                oldVerticalValue, vertical->minimum(), vertical->maximum()));
    }

    if (horizontal != nullptr)
        horizontal->setValue(std::min(oldHorizontalValue, horizontal->maximum()));
}

}

RawMonitorWindow::RawMonitorWindow(QWidget *parent)
    : QWidget(parent),
      m_attached(false),
      m_frozen(false),
      m_segmentCombo(new QComboBox(this)),
      m_inspectionCombo(new QComboBox(this)),
      m_viewCombo(new QComboBox(this)),
      m_rowLabel(new QLabel(QStringLiteral("Satir No:"), this)),
      m_rowCountLabel(new QLabel(QStringLiteral("Satir sayisi:"), this)),
      m_offsetLabel(new QLabel(QStringLiteral("Baslangic byte:"), this)),
      m_lengthLabel(new QLabel(QStringLiteral("Byte sayisi:"), this)),
      m_viewLabel(new QLabel(QStringLiteral("Gorunum:"), this)),
      m_rowSpin(new QSpinBox(this)),
      m_rowCountSpin(new QSpinBox(this)),
      m_offsetSpin(new QSpinBox(this)),
      m_lengthSpin(new QSpinBox(this)),
      m_freezeButton(new QPushButton(QStringLiteral("Dondur"), this)),
      m_reconnectButton(new QPushButton(QStringLiteral("Yeniden Baglan"), this)),
      m_clearButton(new QPushButton(QStringLiteral("Temizle"), this)),
      m_helpButton(new QPushButton(QStringLiteral("?"), this)),
      m_statusLabel(new QLabel(this)),
      m_infoLabel(new QLabel(this)),
      m_rangeLabel(new QLabel(this)),
      m_textEdit(new QPlainTextEdit(this)),
      m_timer(new QTimer(this)),
      m_buffer(DEBUG_TAP_MAX_VIEW_BYTES, 0u)
{
    debug_tap_init(&m_tap);

    setWindowTitle(QStringLiteral("Raw Frame Inspector"));
    resize(1220, 800);

    auto *mainLayout = new QVBoxLayout(this);

    /*
    auto *title = new QLabel(QStringLiteral("RAW FRAME INSPECTOR"), this);
    QFont titleFont = title->font();
    titleFont.setPointSize(titleFont.pointSize() + 4);
    titleFont.setBold(true);
    title->setFont(titleFont);
    mainLayout->addWidget(title);
    */
    auto *controls = new QGridLayout();
    controls->setHorizontalSpacing(10);
    controls->setVerticalSpacing(8);
    controls->setColumnStretch(8, 1);

    for (uint32_t camera = 0u; camera < MAX_CAMERA_COUNT; ++camera) {
        m_segmentCombo->addItem(
            QStringLiteral("Camera %1").arg(camera),
            static_cast<int>(camera));
    }

    /*
     * Satir bazli inceleme normal kullanici icin en anlasilir secenektir.
     * Byte bazli mod daha teknik debug icindir.
     * Frame Ozeti tum frame'i metne dokmeden istatistik verir.
     */
    m_inspectionCombo->addItem(QStringLiteral("Satir Bazli"), InspectionRows);
    m_inspectionCombo->addItem(QStringLiteral("Byte Bazli"), InspectionBytes);
    m_inspectionCombo->addItem(QStringLiteral("Tum Frame Ozeti"), InspectionSummary);

    m_viewCombo->addItem(QStringLiteral("UYVY Piksel Ciftleri"));
    m_viewCombo->addItem(QStringLiteral("HEX Byte"));

    m_rowSpin->setRange(0, 511);
    m_rowSpin->setValue(0);
    m_rowSpin->setToolTip(QStringLiteral(
        "Goruntunun hangi satirindan baslanacagini secer. "
        "616x512 frame'de satir numaralari 0-511 arasindadir."));

    m_rowCountSpin->setRange(1, 512);
    m_rowCountSpin->setValue(1);
    m_rowCountSpin->setToolTip(QStringLiteral(
        "Secilen satirdan itibaren kac tam goruntu satirinin incelenecegini belirler."));

    m_offsetSpin->setRange(0, 630783);
    m_offsetSpin->setSingleStep(4);
    m_offsetSpin->setValue(0);
    m_offsetSpin->setToolTip(QStringLiteral(
        "Frame baslangicindan itibaren kac byte ileriden okumaya baslanacagini belirtir. "
        "UYVY icin 4 byte hizali degerler tercih edilir."));

    m_lengthSpin->setRange(1, static_cast<int>(DEBUG_TAP_MAX_VIEW_BYTES));
    m_lengthSpin->setSingleStep(4);
    m_lengthSpin->setValue(1232);
    m_lengthSpin->setToolTip(QStringLiteral(
        "Byte bazli modda kac byte'in incelenecegini belirler. "
        "Frame'in tamami shared memory'de kalir."));

    m_segmentCombo->setMinimumWidth(135);
    m_inspectionCombo->setMinimumWidth(150);
    m_viewCombo->setMinimumWidth(210);
    m_viewCombo->setToolTip(QStringLiteral(
        "UYVY Piksel Ciftleri: U/Y0/V/Y1 degerlerini piksel cifti olarak gosterir. "
        "HEX Byte: secilen ham byte araligini 16'lik sistemde gosterir."));
    m_rowSpin->setMinimumWidth(100);
    m_rowCountSpin->setMinimumWidth(100);
    m_offsetSpin->setMinimumWidth(130);
    m_lengthSpin->setMinimumWidth(130);
    m_helpButton->setFixedWidth(34);
    m_helpButton->setToolTip(QStringLiteral("Raw monitor alanlarini acikla"));

    controls->addWidget(new QLabel(QStringLiteral("Kamera:"), this), 0, 0);
    controls->addWidget(m_segmentCombo, 0, 1);
    controls->addWidget(new QLabel(QStringLiteral("Inceleme:"), this), 0, 2);
    controls->addWidget(m_inspectionCombo, 0, 3);

    controls->addWidget(m_rowLabel, 0, 4);
    controls->addWidget(m_rowSpin, 0, 5);
    controls->addWidget(m_rowCountLabel, 0, 6);
    controls->addWidget(m_rowCountSpin, 0, 7);

    controls->addWidget(m_offsetLabel, 0, 4);
    controls->addWidget(m_offsetSpin, 0, 5);
    controls->addWidget(m_lengthLabel, 0, 6);
    controls->addWidget(m_lengthSpin, 0, 7);

    controls->addWidget(m_viewLabel, 1, 0);
    controls->addWidget(m_viewCombo, 1, 1, 1, 2);

    auto *buttonLayout = new QHBoxLayout();
    buttonLayout->setSpacing(8);
    buttonLayout->addWidget(m_freezeButton);
    buttonLayout->addWidget(m_reconnectButton);
    buttonLayout->addWidget(m_clearButton);
    buttonLayout->addWidget(m_helpButton);
    buttonLayout->addStretch(1);
    controls->addLayout(buttonLayout, 1, 3, 1, 6);

    mainLayout->addLayout(controls);

    m_statusLabel->setText(QStringLiteral("Writer / debug shared memory bekleniyor..."));
    mainLayout->addWidget(m_statusLabel);

    m_infoLabel->setText(QStringLiteral("Henuz frame yok."));
    m_infoLabel->setWordWrap(true);
    m_infoLabel->setToolTip(QStringLiteral(
        "Bu satir secili frame'in kamera kimligi, frame sirasi, boyutu, formati ve "
        "incelenen veri miktarini gosterir. Ham capture timestamp bilgisi bu monitor ekraninda "
        "gosterilmez; surucunun saat tabani host saatiyle guvenilir bicimde karsilastirilamadigi "
        "icin yaniltici bir gecikme degeri uretmiyoruz."));
    mainLayout->addWidget(m_infoLabel);

    m_rangeLabel->setText(QStringLiteral(
        "Incelenen bolum: frame geldikten sonra secilen satir/byte araligi burada aciklanacak."));
    m_rangeLabel->setWordWrap(true);
    mainLayout->addWidget(m_rangeLabel);

    m_textEdit->setReadOnly(true);
    m_textEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_textEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_textEdit->setPlaceholderText(QStringLiteral(
        "Writer frame yazdiginda secilen raw veri veya frame ozeti burada gorunecek."));
    mainLayout->addWidget(m_textEdit, 1);

    connect(m_freezeButton, &QPushButton::clicked, this, [this]() { toggleFreeze(); });
    connect(m_reconnectButton, &QPushButton::clicked, this, [this]() { reconnect(); });
    connect(m_clearButton, &QPushButton::clicked, this, [this]() { clearDisplay(); });
    connect(m_helpButton, &QPushButton::clicked, this, [this]() { showHelp(); });

    connect(m_segmentCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { if (!m_frozen) refreshSnapshot(); });

    connect(m_inspectionCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                updateInspectionControls();
                if (!m_frozen) refreshSnapshot();
            });

    connect(m_viewCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { if (!m_frozen) refreshSnapshot(); });

    connect(m_rowSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int) { if (!m_frozen) refreshSnapshot(); });
    connect(m_rowCountSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int) { if (!m_frozen) refreshSnapshot(); });
    connect(m_offsetSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int) { if (!m_frozen) refreshSnapshot(); });
    connect(m_lengthSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int) { if (!m_frozen) refreshSnapshot(); });

    updateInspectionControls();

    m_timer->setInterval(kRefreshIntervalMs);
    connect(m_timer, &QTimer::timeout, this, [this]() { refreshSnapshot(); });
    m_timer->start();
}

RawMonitorWindow::~RawMonitorWindow()
{
    if (m_attached) {
        (void)debug_tap_detach(&m_tap);
        m_attached = false;
    }
}

void RawMonitorWindow::updateInspectionControls()
{
    const InspectionMode mode = static_cast<InspectionMode>(
        m_inspectionCombo->currentData().toInt());

    const bool rowMode = mode == InspectionRows;
    const bool byteMode = mode == InspectionBytes;
    const bool summaryMode = mode == InspectionSummary;

    m_rowLabel->setVisible(rowMode);
    m_rowSpin->setVisible(rowMode);
    m_rowCountLabel->setVisible(rowMode);
    m_rowCountSpin->setVisible(rowMode);

    m_offsetLabel->setVisible(byteMode);
    m_offsetSpin->setVisible(byteMode);
    m_lengthLabel->setVisible(byteMode);
    m_lengthSpin->setVisible(byteMode);

    m_viewLabel->setVisible(!summaryMode);
    m_viewCombo->setVisible(!summaryMode);
}

void RawMonitorWindow::refreshSnapshot()
{
    if (m_frozen) return;

    if (!m_attached) {
        if (debug_tap_attach_read_only(&m_tap) == -1) {
            const int errorNumber = errno;
            if (errorNumber == ENOENT) {
                m_statusLabel->setText(QStringLiteral(
                    "Writer / debug shared memory bekleniyor..."));
            } else {
                m_statusLabel->setText(QStringLiteral("Baglanti hatasi: %1")
                    .arg(QString::fromLocal8Bit(std::strerror(errorNumber))));
            }
            return;
        }

        m_attached = true;
        m_statusLabel->setText(QStringLiteral(
            "Debug shared memory baglantisi kuruldu. shmid=%1")
            .arg(debug_tap_shmid(&m_tap)));
    }

    const uint32_t cameraId = static_cast<uint32_t>(m_segmentCombo->currentData().toInt());

    /*
     * Once yalnizca 1 byte okuyarak guncel descriptor'i aliyoruz.
     * Boylece satir/stride/data_size degerlerini sabit varsaymak zorunda kalmiyoruz.
     */
    FrameDescriptor probeDescriptor {};
    uint32_t probeCopied = 0u;
    uint32_t writerAlive = 0u;

    if (debug_tap_snapshot(
            &m_tap,
            cameraId,
            0u,
            1u,
            &probeDescriptor,
            m_buffer.data(),
            &probeCopied,
            &writerAlive) == -1) {

        const int errorNumber = errno;
        if (errorNumber == ENODATA) {
            m_statusLabel->setText(QStringLiteral(
                "Bagli, fakat secili kamera icin henuz frame yazilmadi."));
            return;
        }
        if (errorNumber == EAGAIN) return;
        m_statusLabel->setText(QStringLiteral("Snapshot hatasi: %1")
            .arg(QString::fromLocal8Bit(std::strerror(errorNumber))));
        return;
    }

    if (probeDescriptor.data_size == 0u || probeDescriptor.stride == 0u) {
        m_statusLabel->setText(QStringLiteral("Frame descriptor gecersiz."));
        return;
    }

    /* Kontrol araliklarini gercek frame geometrisine gore guncelle. */
    {
        const QSignalBlocker b1(m_rowSpin);
        const QSignalBlocker b2(m_rowCountSpin);
        const QSignalBlocker b3(m_offsetSpin);
        const QSignalBlocker b4(m_lengthSpin);

        m_rowSpin->setMaximum(static_cast<int>(probeDescriptor.height > 0u
            ? probeDescriptor.height - 1u : 0u));
        m_rowCountSpin->setMaximum(static_cast<int>(probeDescriptor.height));
        m_offsetSpin->setMaximum(static_cast<int>(probeDescriptor.data_size - 1u));
        m_lengthSpin->setMaximum(static_cast<int>(std::min<uint32_t>(
            probeDescriptor.data_size, DEBUG_TAP_MAX_VIEW_BYTES)));
    }

    const InspectionMode mode = static_cast<InspectionMode>(
        m_inspectionCombo->currentData().toInt());

    uint32_t offset = 0u;
    uint32_t requestedBytes = 1u;

    if (mode == InspectionRows) {
        const uint32_t startRow = static_cast<uint32_t>(m_rowSpin->value());
        const uint32_t requestedRows = static_cast<uint32_t>(m_rowCountSpin->value());
        const uint32_t availableRows = probeDescriptor.height - startRow;
        const uint32_t rows = std::min(requestedRows, availableRows);

        offset = startRow * probeDescriptor.stride;
        const uint64_t wanted = static_cast<uint64_t>(rows) * probeDescriptor.stride;
        requestedBytes = static_cast<uint32_t>(std::min<uint64_t>(
            wanted, DEBUG_TAP_MAX_VIEW_BYTES));
    } else if (mode == InspectionBytes) {
        offset = static_cast<uint32_t>(m_offsetSpin->value());
        const uint32_t available = probeDescriptor.data_size - offset;
        requestedBytes = std::min<uint32_t>(
            static_cast<uint32_t>(m_lengthSpin->value()), available);
    } else {
        offset = 0u;
        requestedBytes = probeDescriptor.data_size;
        if (requestedBytes > DEBUG_TAP_MAX_VIEW_BYTES) {
            setPlainTextPreservingScroll(m_textEdit, QStringLiteral(
                "Tum frame ozeti icin frame boyutu monitorun tek snapshot sinirini asiyor.\n"
                "Frame: %1 byte | Limit: %2 byte")
                .arg(probeDescriptor.data_size)
                .arg(DEBUG_TAP_MAX_VIEW_BYTES));
            return;
        }
    }

    if (requestedBytes == 0u) return;

    FrameDescriptor descriptor {};
    uint32_t copiedBytes = 0u;

    if (debug_tap_snapshot(
            &m_tap,
            cameraId,
            offset,
            requestedBytes,
            &descriptor,
            m_buffer.data(),
            &copiedBytes,
            &writerAlive) == -1) {

        const int errorNumber = errno;
        if (errorNumber == EAGAIN) return;
        if (errorNumber == ERANGE) {
            m_statusLabel->setText(QStringLiteral(
                "Secilen bolge frame sinirinin disinda."));
            return;
        }
        m_statusLabel->setText(QStringLiteral("Snapshot hatasi: %1")
            .arg(QString::fromLocal8Bit(std::strerror(errorNumber))));
        return;
    }

    showDescriptor(descriptor, copiedBytes, writerAlive);

    if (mode == InspectionSummary) {
        m_rangeLabel->setText(QStringLiteral(
            "Incelenen bolum: TUM FRAME | %1 byte | %2 x %3 = %4 piksel")
            .arg(descriptor.data_size)
            .arg(descriptor.width)
            .arg(descriptor.height)
            .arg(static_cast<qulonglong>(descriptor.width) * descriptor.height));
        setPlainTextPreservingScroll(m_textEdit, formatFrameSummary(
            m_buffer.data(), copiedBytes, descriptor));
    } else {
        showSelectionRange(descriptor, offset, copiedBytes);
        setPlainTextPreservingScroll(m_textEdit, formatBytes(
            m_buffer.data(), copiedBytes, offset, descriptor.stride));
    }
}

void RawMonitorWindow::toggleFreeze()
{
    m_frozen = !m_frozen;
    if (m_frozen) {
        m_freezeButton->setText(QStringLiteral("Devam"));
        m_statusLabel->setText(QStringLiteral(
            "GORUNTU DONDURULDU - ekrandaki frame degismeyecek."));
    } else {
        m_freezeButton->setText(QStringLiteral("Dondur"));
        refreshSnapshot();
    }
}

void RawMonitorWindow::reconnect()
{
    m_frozen = false;
    m_freezeButton->setText(QStringLiteral("Dondur"));

    if (m_attached) {
        (void)debug_tap_detach(&m_tap);
        m_attached = false;
    }

    m_statusLabel->setText(QStringLiteral("Yeniden baglanti kuruluyor..."));
    refreshSnapshot();
}

void RawMonitorWindow::clearDisplay()
{
    m_textEdit->clear();
}

void RawMonitorWindow::showHelp()
{
    QMessageBox::information(
        this,
        QStringLiteral("Raw Frame Inspector - Kisa Aciklama"),
        QStringLiteral(
            "SATIR BAZLI\n"
            "Goruntuyu satir satir incelemek icin kullanilir. 616x512 UYVY frame'de "
            "bir tam satir 1232 byte'tir.\n\n"
            "BYTE BAZLI\n"
            "Frame icindeki belirli bir byte araligini teknik olarak incelemek icindir.\n\n"
            "TUM FRAME OZETI\n"
            "315 bin pikseli metin olarak basmak yerine tum frame'in Y/U/V min, max ve "
            "ortalama degerlerini hesaplar.\n\n"
            "0x000001A0 GIBI SOLDaki DEGERLER\n"
            "Bunlar piksel veya renk degeri degildir. Frame baslangicindan itibaren byte "
            "konumunu hexadecimal (16'lik) olarak gosterir. Ornegin 0x000001A0 = 416. byte.\n\n"
            "GORUNUM SECENEKLERI\n"
            "UYVY Piksel Ciftleri: U/Y0/V/Y1 degerlerini piksel cifti olarak anlamli sekilde gosterir.\n"
            "HEX Byte: Secilen ham byte araligini 16'lik sistemde gosterir.\n\n"
            "UYVY\n"
            "Her 4 byte iki piksel tasir: [U | Y0 | V | Y1]. Y parlaklik, U/V renk bilgisidir.\n\n"
            "ZAMAN BILGISI\n"
            "Bu Raw Frame Inspector ham capture timestamp veya Capture -> Uygulama gecikmesi gostermez. "
            "Mevcut gelistirme kamerasinin V4L2 capture timestamp'i host saat tabaniyla guvenilir bicimde "
            "karsilastirilamadigi icin yaniltici bir sayi vermek yerine bu bilgi arayuzden kaldirilmistir. "
            "Ana Qt penceresindeki Goruntu Gecikmesi, guvenli timestamp/fallback mantigiyla ayrica hesaplanir."));
}

QString RawMonitorWindow::formatBytes(
    const uint8_t *data,
    uint32_t count,
    uint32_t baseOffset,
    uint32_t stride) const
{
    /*
     * Kullaniciya yalnizca iki gorunum sunuyoruz:
     *   1) UYVY piksel ciftleri -> goruntu verisini anlamlandirmak icin
     *   2) HEX byte            -> ham bellekteki byte'lari teknik olarak gormek icin
     */
    if (m_viewCombo->currentText() == QStringLiteral("HEX Byte")) {
        return formatHex(data, count, baseOffset);
    }

    return formatUyvy(data, count, baseOffset, stride);
}

QString RawMonitorWindow::formatHex(
    const uint8_t *data,
    uint32_t count,
    uint32_t baseOffset) const
{
    QString output;
    output += QStringLiteral(
        "HEX BYTE GORUNUMU\n"
        "BYTE KONUMU, frame baslangicindan itibaren verinin bellekteki yerini gosterir.\n"
        "Ornek: 0x000001A0 = 416. byte. Bu bir renk veya piksel degeri degildir.\n\n"
        "BYTE KONUMU  | HAM BYTE'LAR\n"
        "------------ | -------------------------------------------------\n");

    for (uint32_t lineStart = 0u; lineStart < count; lineStart += kBytesPerLine) {
        const QString address = QStringLiteral("0x%1")
            .arg(static_cast<qulonglong>(baseOffset + lineStart), 8, 16, QLatin1Char('0'))
            .toUpper();

        output += QStringLiteral("%1 | ").arg(address, -12);

        for (int column = 0; column < kBytesPerLine; ++column) {
            const uint32_t index = lineStart + static_cast<uint32_t>(column);
            if (index < count) {
                output += QStringLiteral("%1 ")
                    .arg(static_cast<unsigned int>(data[index]), 2, 16, QLatin1Char('0'))
                    .toUpper();
            } else {
                output += QStringLiteral("   ");
            }
            if (column == 7) output += QLatin1Char(' ');
        }
        output += QLatin1Char('\n');
    }

    return output;
}

QString RawMonitorWindow::formatUyvy(
    const uint8_t *data,
    uint32_t count,
    uint32_t baseOffset,
    uint32_t stride) const
{
    QString output;

    output += QStringLiteral(
        "UYVY 4:2:2 PIKSEL GORUNUMU\n"
        "Her 4 byte iki piksel tasir: [ U | Y0 | V | Y1 ]\n"
        "Y0/Y1 = piksel parlakligi, U/V = iki pikselin ortak renk bilgisidir.\n"
        "BYTE KONUMU = frame baslangicindan itibaren bellekteki byte konumudur.\n"
        "Ornek: 0x000001A0 = frame'in 416. byte konumu.\n\n"
        "BYTE KONUMU  | SATIR | PIKSEL CIFTI   |   U |  Y0 |   V |  Y1\n"
        "------------ | ----- | -------------- | --- | --- | --- | ---\n");

    if ((baseOffset % 4u) != 0u) {
        output += QStringLiteral(
            "UYARI: Baslangic byte'i 4 byte hizali degil. UYVY gruplarini dogru "
            "yorumlamak icin 0, 4, 8, 12... gibi bir deger kullan.\n\n");
    }

    const uint32_t completeBytes = count - (count % 4u);

    for (uint32_t index = 0u; index < completeBytes; index += 4u) {
        const uint32_t absoluteOffset = baseOffset + index;
        const uint32_t row = stride > 0u ? absoluteOffset / stride : 0u;
        const uint32_t byteInRow = stride > 0u ? absoluteOffset % stride : absoluteOffset;
        const uint32_t pixel0 = byteInRow / 2u;
        const uint32_t pixel1 = pixel0 + 1u;

        const unsigned int u  = data[index + 0u];
        const unsigned int y0 = data[index + 1u];
        const unsigned int v  = data[index + 2u];
        const unsigned int y1 = data[index + 3u];

        const QString address = QStringLiteral("0x%1")
            .arg(static_cast<qulonglong>(absoluteOffset), 8, 16, QLatin1Char('0'))
            .toUpper();
        const QString pixelPair = QStringLiteral("px %1-%2").arg(pixel0).arg(pixel1);

        /*
         * Tum sutunlar sabit genislikte yaziliyor. QPlainTextEdit de monospace
         * font kullandigi icin 1, 2 veya 3 haneli degerler sutunlari kaydirmaz.
         */
        output += QStringLiteral("%1 | %2 | %3 | %4 | %5 | %6 | %7\n")
            .arg(address, -12)
            .arg(row, 5)
            .arg(pixelPair, -14)
            .arg(u, 3)
            .arg(y0, 3)
            .arg(v, 3)
            .arg(y1, 3);
    }

    if (completeBytes != count) {
        output += QStringLiteral(
            "\nNot: Sondaki %1 byte tam bir UYVY grubu olusturmadigi icin yorumlanmadi.\n")
            .arg(count - completeBytes);
    }

    return output;
}

QString RawMonitorWindow::formatFrameSummary(
    const uint8_t *data,
    uint32_t count,
    const FrameDescriptor &descriptor) const
{
    QString output;

    if (descriptor.pixel_format != PIXEL_FORMAT_UYVY || count < 4u) {
        return QStringLiteral("Frame Ozeti su an yalnizca UYVY frame icin destekleniyor.");
    }

    const uint32_t completeBytes = count - (count % 4u);
    uint32_t yMin = 255u, yMax = 0u;
    uint32_t uMin = 255u, uMax = 0u;
    uint32_t vMin = 255u, vMax = 0u;
    uint64_t ySum = 0u, uSum = 0u, vSum = 0u;
    uint64_t yCount = 0u, uvCount = 0u;

    for (uint32_t i = 0u; i < completeBytes; i += 4u) {
        const uint32_t u  = data[i + 0u];
        const uint32_t y0 = data[i + 1u];
        const uint32_t v  = data[i + 2u];
        const uint32_t y1 = data[i + 3u];

        yMin = std::min(yMin, std::min(y0, y1));
        yMax = std::max(yMax, std::max(y0, y1));
        uMin = std::min(uMin, u);
        uMax = std::max(uMax, u);
        vMin = std::min(vMin, v);
        vMax = std::max(vMax, v);

        ySum += y0 + y1;
        uSum += u;
        vSum += v;
        yCount += 2u;
        uvCount += 1u;
    }

    const double yAvg = yCount != 0u ? static_cast<double>(ySum) / yCount : 0.0;
    const double uAvg = uvCount != 0u ? static_cast<double>(uSum) / uvCount : 0.0;
    const double vAvg = uvCount != 0u ? static_cast<double>(vSum) / uvCount : 0.0;

    const uint64_t pixelCount = static_cast<uint64_t>(descriptor.width) * descriptor.height;
    const uint64_t pairCount = completeBytes / 4u;

    output += QStringLiteral(
        "TUM FRAME OZETI\n"
        "================\n\n"
        "Bu mod 315 bin pikseli tek tek metne basmak yerine frame'in TAMAMINI okuyup ozetler.\n\n"
        "Boyut                 : %1 x %2\n"
        "Toplam piksel         : %3\n"
        "UYVY piksel cifti     : %4\n"
        "Frame verisi          : %5 byte\n"
        "Satir belleği/stride  : %6 byte\n\n"
        "KANAL ISTATISTIKLERI (0-255)\n"
        "--------------------------------\n"
        "Y - Parlaklik   min=%7   max=%8   ortalama=%9\n"
        "U - Renk        min=%10  max=%11  ortalama=%12\n"
        "V - Renk        min=%13  max=%14  ortalama=%15\n\n"
        "Not: U ve V tek basina 'kirmizi/mavi seviyesi' degildir; UYVY renk farki bilesenleridir.\n"
        "Y ortalamasi genel parlaklik hakkinda hizli fikir verir.\n")
        .arg(descriptor.width)
        .arg(descriptor.height)
        .arg(static_cast<qulonglong>(pixelCount))
        .arg(static_cast<qulonglong>(pairCount))
        .arg(descriptor.data_size)
        .arg(descriptor.stride)
        .arg(yMin)
        .arg(yMax)
        .arg(yAvg, 0, 'f', 2)
        .arg(uMin)
        .arg(uMax)
        .arg(uAvg, 0, 'f', 2)
        .arg(vMin)
        .arg(vMax)
        .arg(vAvg, 0, 'f', 2);

    return output;
}

QString RawMonitorWindow::pixelFormatName(uint32_t value) const
{
    if (value == PIXEL_FORMAT_UYVY) return QStringLiteral("UYVY");
    return QStringLiteral("0x%1")
        .arg(static_cast<qulonglong>(value), 8, 16, QLatin1Char('0'))
        .toUpper();
}

void RawMonitorWindow::showSelectionRange(
    const FrameDescriptor &descriptor,
    uint32_t offset,
    uint32_t copiedBytes)
{
    if (descriptor.data_size == 0u || copiedBytes == 0u) {
        m_rangeLabel->setText(QStringLiteral("Incelenen bolum: veri yok."));
        return;
    }

    const uint64_t firstByte = offset;
    const uint64_t lastByte = static_cast<uint64_t>(offset) + copiedBytes - 1u;
    const double percent = 100.0 * static_cast<double>(copiedBytes) /
        static_cast<double>(descriptor.data_size);

    QString locationText;
    if (descriptor.pixel_format == PIXEL_FORMAT_UYVY && descriptor.stride >= 2u) {
        const uint64_t startRow = firstByte / descriptor.stride;
        const uint64_t endRow = lastByte / descriptor.stride;
        const uint64_t startPixel = (firstByte % descriptor.stride) / 2u;
        const uint64_t endPixel = (lastByte % descriptor.stride) / 2u;

        if (startRow == endRow) {
            locationText = QStringLiteral("Satir %1, piksel %2-%3")
                .arg(static_cast<qulonglong>(startRow))
                .arg(static_cast<qulonglong>(startPixel))
                .arg(static_cast<qulonglong>(endPixel));
        } else {
            locationText = QStringLiteral("Satir %1 / piksel %2 -> satir %3 / piksel %4")
                .arg(static_cast<qulonglong>(startRow))
                .arg(static_cast<qulonglong>(startPixel))
                .arg(static_cast<qulonglong>(endRow))
                .arg(static_cast<qulonglong>(endPixel));
        }

        if ((offset % descriptor.stride) == 0u &&
            (copiedBytes % descriptor.stride) == 0u) {
            locationText += QStringLiteral(" | %1 tam goruntu satiri")
                .arg(copiedBytes / descriptor.stride);
        }
    }

    m_rangeLabel->setText(QStringLiteral(
        "Incelenen bolum: byte %1-%2 / %3 | Frame'in %4%'i | %5")
        .arg(static_cast<qulonglong>(firstByte))
        .arg(static_cast<qulonglong>(lastByte))
        .arg(descriptor.data_size)
        .arg(percent, 0, 'f', 3)
        .arg(locationText));
}

void RawMonitorWindow::showDescriptor(
    const FrameDescriptor &descriptor,
    uint32_t copiedBytes,
    uint32_t writerAlive)
{
    m_statusLabel->setText(
        writerAlive != 0u
            ? QStringLiteral("LIVE - writer aktif, son frame snapshot'i okunuyor.")
            : QStringLiteral(
                "Writer durdu. Son yayinlanan snapshot gosteriliyor. "
                "Yeni writer baslatirsan 'Yeniden Baglan' kullan."));

    /*
     * Raw monitorun ust bilgi satiri yalnizca kullanici icin guvenilir ve anlamli
     * frame bilgilerini gosterir. Capture timestamp mevcut olsa bile bu gelistirme
     * kamerasi tarafinda host saatiyle guvenilir bicimde karsilastirilamadigi icin
     * burada gecikme hesabi yapmiyoruz.
     */
    m_infoLabel->setText(QStringLiteral(
        "Kamera %1 | Frame No: %2 | Akis Sira No: %3 | Boyut: %4 x %5 | "
        "Format: %6 | Bir satir: %7 byte | Tum frame: %8 byte | "
        "Secilen veri: %9 byte")
        .arg(descriptor.segment_id)
        .arg(static_cast<qulonglong>(descriptor.frame_sequence))
        .arg(static_cast<qulonglong>(descriptor.global_sequence))
        .arg(descriptor.width)
        .arg(descriptor.height)
        .arg(pixelFormatName(descriptor.pixel_format))
        .arg(descriptor.stride)
        .arg(descriptor.data_size)
        .arg(copiedBytes));
}
