#include "meeting_dialog.h"
#include "ui_meeting_dialog.h"
#include "recording_files_dialog.h"
#include "network/def.h"
#include "network/rtcp_manager.h"
#include "tracelog.h"
#include "qt_utils.h"
#include "stats_collector.h"
#include <QClipboard>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDebug>
#include <QStandardPaths>
#include <QApplication>
#include <QPainter>
#include <QScrollBar>
#include <QHBoxLayout>
#include <QMenu>
#include <QDateTime>
#include <QTextCursor>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <cmath>
#include <QTextDocument>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QPen>
#include <functional>
#include "video/media_recorder.h"

using namespace std;

static constexpr const char* btnGray =
    "QPushButton { background: #E5E6EB; color: #333; border-radius: 8px; font-size: 14px;"
    "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
    "QPushButton:hover { background: #D3D4D9; }";

MeetingDialog::MeetingDialog(QWidget *parent)
    : QWidget(parent), ui(new Ui::MeetingDialog),
      m_pTimer(nullptr), m_elapsedSec(0), m_meetingId(0), m_isCreator(false),
      m_selectedMemberId(0),
      m_isCameraOn(false), m_isScreenOn(false), m_hasRemoteScreen(false),
      m_isSelfOff(false), m_isHostOff(false),
      m_pRecordTimer(nullptr), m_recordSec(0)
{
    ui->setupUi(this);

    // 固定窗口：720(屏幕)+120(摄像头)+280(聊天)=1120，600 高度
    resize(1120, 600);
    ui->wdg_sidebar->setFixedWidth(280);

    // ---- 会议管理按钮 ----
    connect(ui->pb_endMeeting, &QPushButton::clicked, this, &MeetingDialog::sig_meetingEnd);

    // ---- 音频/摄像头/屏幕共享 → 手动连接（取代 auto-connect）----
    connect(ui->pb_microphone, &QPushButton::clicked, this, &MeetingDialog::slot_handleAudio);
    connect(ui->pb_camera, &QPushButton::clicked, this, &MeetingDialog::slot_handleCamera);
    connect(ui->pb_screenShare, &QPushButton::clicked, this, &MeetingDialog::slot_handleScreen);

    // ---- 聊天输入 ----
    ui->pb_send->setAutoDefault(false);

    // ---- 计时器 ----
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &MeetingDialog::slot_timerTick);

    // ---- 录制器（独立 Worker 线程，不传 parent）----
    m_pMediaRecorder = make_unique<MediaRecorder>(nullptr);
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingStart, this,
            [this](const QString &filePath) {
        appendSystemMsg(QString::fromUtf8("开始录制"));
#ifdef FEATURE_TEST_AUTOMATION
        Q_EMIT sig_automationRecordingStarted(filePath);
#endif
    });
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingStop, this,
            [this](const QString &filePath) {
        appendSystemMsg(QString::fromUtf8("录制已停止"));
#ifdef FEATURE_TEST_AUTOMATION
        Q_EMIT sig_automationRecordingStopped(filePath);
#endif
    });

    m_pRecordTimer = new QTimer(this);
    connect(m_pRecordTimer, &QTimer::timeout, this, &MeetingDialog::slot_recordTimerTick);

    m_pFrameTimer = new QTimer(this);
    connect(m_pFrameTimer, &QTimer::timeout, this, &MeetingDialog::recordFrame);

    // ---- 回车发送 ----
    connect(ui->le_input, &QLineEdit::returnPressed, this, &MeetingDialog::on_pb_send_clicked);

    // ---- 成员列表右键 ----
    ui->lw_memberList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->lw_memberList, &QListWidget::customContextMenuRequested,
            this, &MeetingDialog::slot_memberListContextMenu);
}

MeetingDialog::~MeetingDialog()
{
    if (m_pTimer)       m_pTimer->stop();
    if (m_pRecordTimer) m_pRecordTimer->stop();
    if (m_pFrameTimer)   m_pFrameTimer->stop();
#ifdef FEATURE_LAST_N
    if (m_pLastNTimer)  m_pLastNTimer->stop();
#endif

    if (m_pMediaRecorder) {
        if (m_pMediaRecorder->isRecording()) {
            QMetaObject::invokeMethod(m_pMediaRecorder.get(), "slot_stop",
                                      Qt::BlockingQueuedConnection);
        }
        m_pMediaRecorder.reset();
    }
    delete ui;
}

// =========================================================================
// [音频管理]
// =========================================================================

void MeetingDialog::slot_handleAudio()
{
    if (!m_pAudioCapture) return;
    if (m_isHostOff) return;

    if (m_isSelfOff)
        startAudio();
    else
        stopAudio();
}

void MeetingDialog::startAudio()
{
    m_isSelfOff = false;
#ifdef FEATURE_TEST_AUTOMATION
    if (m_automationSyntheticMode && m_pSyntheticAudioTimer)
        m_pSyntheticAudioTimer->start();
#endif
    ui->pb_microphone->setText(QString::fromUtf8("关闭麦克风"));
}

void MeetingDialog::stopAudio()
{
    m_isSelfOff = true;
#ifdef FEATURE_TEST_AUTOMATION
    if (m_automationSyntheticMode && m_pSyntheticAudioTimer)
        m_pSyntheticAudioTimer->stop();
#endif
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
}

// =========================================================================
// [视频管理] — Camera
// =========================================================================

void MeetingDialog::slot_handleCamera()
{
    if (m_isCameraOn)
        stopCamera();
    else
        startCamera();
}

void MeetingDialog::connectCameraSignals()
{
    if (!m_pCameraCapture) return;
    // 本地摄像头预览 → 本地卡片渲染器(每次重建 CameraCapture 后需重连)
    connect(m_pCameraCapture.get(), &CameraCapture::sig_localPreviewFrame, this,
            [this](QImage img) {
        if (m_pLocalRenderer) {
            m_pLocalRenderer->slot_setFrame(
                OpenGLRenderer::fromQImage(img), img.width(), img.height());
        }
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        m_localFrame = img;
#else
        m_localFrame = img.copy();
#endif
    });
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    if (StatsCollector::isEnabled()) {
        connect(m_pCameraCapture.get(), &CameraCapture::sig_qualityReferenceFrame,
                StatsCollector::instance(), &StatsCollector::recordReferenceCameraFrame,
                Qt::QueuedConnection);
    }
#endif
}

void MeetingDialog::startCamera()
{
#ifdef FEATURE_TEST_AUTOMATION
    if (m_automationSyntheticMode) {
        m_isCameraOn = true;
        createLocalCard();
        ui->pb_camera->setText(QString::fromUtf8("关闭摄像头"));
        requestKeyFrame(0);
        if (m_pSyntheticCameraTimer) m_pSyntheticCameraTimer->start();
        return;
    }
#endif
    m_pCameraCapture.reset(new CameraCapture(nullptr));
    m_pCameraCapture->setEncoder(m_pCameraEncoder.get());
    m_pCameraCapture->setCaptureClock(cameraCapturePtr(), m_pSessionClock);
    m_pCameraCapture->init();
    connectCameraSignals();

    m_isCameraOn = true;
    createLocalCard();
    ui->pb_camera->setText(QString::fromUtf8("关闭摄像头"));

    // 强制下一帧为 IDR：接收端解码器可能已被销毁（懒加载重建），需关键帧初始化
    requestKeyFrame(0);
}

void MeetingDialog::stopCamera()
{
#ifdef FEATURE_TEST_AUTOMATION
    if (m_automationSyntheticMode && m_pSyntheticCameraTimer)
        m_pSyntheticCameraTimer->stop();
#endif
    m_pCameraCapture.reset();

    m_pMainRenderer->slot_clear();
    destroyLocalCard();

    m_isCameraOn = false;
    m_localFrame = QImage();
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));

    QMetaObject::invokeMethod(this, [this]() {
        Q_EMIT sig_videoFrame(QByteArray(), STREAM_CAMERA, 0, 0);
    }, Qt::QueuedConnection);
}

// =========================================================================
// [视频管理] — Screen
// =========================================================================

void MeetingDialog::slot_handleScreen()
{
    if (!m_pScreenCapture) return;

    // 远端优先：远端正在共享屏幕时，本地不能开启共享
    if (!m_isScreenOn && m_hasRemoteScreen) {
        QString msg = m_remoteScreenSharerName.isEmpty()
            ? QString::fromUtf8("远端正在共享屏幕")
            : QString::fromUtf8("%1 正在共享屏幕").arg(m_remoteScreenSharerName);
        appendSystemMsg(msg);
        return;
    }

    if (m_isScreenOn)
        stopScreen();
    else
        startScreen();
}

void MeetingDialog::startScreen()
{
    m_isScreenOn = true;

#ifdef FEATURE_TEST_AUTOMATION
    if (m_automationSyntheticMode) {
        if (m_pSyntheticScreenTimer) m_pSyntheticScreenTimer->start();
    } else
#endif
    {
    m_pScreenCapture->setCaptureClock(screenCapturePtr(), m_pSessionClock);
    m_pScreenCapture->slot_start();
    }
    updateScreenLayout();

    ui->pb_screenShare->setText(QString::fromUtf8("停止共享"));
    ui->pb_screenShare->setStyleSheet(
        "QPushButton { background: #1677FF; color: white; border-radius: 8px; font-size: 14px;"
        "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
        "QPushButton:hover { background: #4096FF; }");

    // 强制下一帧为 IDR：接收端解码器可能刚被 reset，需关键帧初始化
    TRACE("SCREEN_SHARE restart: requesting IDR keyframe");
    requestKeyFrame(1);
}

void MeetingDialog::stopScreen()
{
    TRACE("SCREEN_SHARE stop begin");
#ifdef FEATURE_TEST_AUTOMATION
    if (m_automationSyntheticMode) {
        if (m_pSyntheticScreenTimer) m_pSyntheticScreenTimer->stop();
    } else
#endif
    {
    m_pScreenCapture->slot_stop();
    }

    m_pMainRenderer->slot_clear();

    m_isScreenOn = false;
    updateScreenLayout();
    m_screenFrame = QImage();
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->pb_screenShare->setStyleSheet(btnGray);

    TRACE("SCREEN_SHARE emitting empty STREAM_SCREEN frame");
    QMetaObject::invokeMethod(this, [this]() {
        Q_EMIT sig_videoFrame(QByteArray(), STREAM_SCREEN, 0, 0);
    }, Qt::QueuedConnection);
    TRACE("SCREEN_SHARE stop done");
}

// =========================================================================
// [会议管理]
// =========================================================================

void MeetingDialog::on_pb_send_clicked()
{
    QString text = ui->le_input->text().trimmed();
    if (text.isEmpty()) return;
    ui->le_input->clear();
    Q_EMIT sig_meetingChat(text);
}

void MeetingDialog::closeEvent(QCloseEvent* event)
{
    event->ignore();
    QTimer::singleShot(0, this, [this]() {
        on_pb_exit_clicked();
    });
}

void MeetingDialog::on_pb_exit_clicked()
{
    // 立即释放硬件设备，防止 deleteLater 异步销毁期间新旧管线并存
    if (m_isCameraOn) stopCamera();
    if (m_isScreenOn) stopScreen();
    stopAudio();

    m_pTimer->stop();
    if (StatsCollector::isEnabled()) StatsCollector::instance()->stop();

    if (m_pMediaRecorder->isRecording()) {
        m_pMediaRecorder->stop();
        m_pRecordTimer->stop();
        m_pFrameTimer->stop();
        ui->lb_recordTimer->setText("");
    }
    ui->pb_record->setText(QString::fromUtf8("开始录制"));
    ui->pb_record->setStyleSheet(btnGray);

    Q_EMIT sig_meetingExit();
}

void MeetingDialog::on_pb_copy_clicked()
{
    QClipboard* clipboard = QApplication::clipboard();
    clipboard->setText(QString::number(m_meetingId));
    ui->pb_copy->setText("已复制");
    QTimer::singleShot(2000, this, [this]() { ui->pb_copy->setText("复制"); });
}

void MeetingDialog::slot_timerTick()
{
    m_elapsedSec++;
    int min = m_elapsedSec / 60;
    int sec = m_elapsedSec % 60;
    ui->lb_timer->setText(QString("%1:%2")
        .arg(min, 2, 10, QChar('0'))
        .arg(sec, 2, 10, QChar('0')));
}

// ---- 录制 ----

void MeetingDialog::on_pb_record_clicked()
{
    if (!m_pMediaRecorder) return;

    if (m_pMediaRecorder->isRecording()) {
        stopRecording();
    } else {
        QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        QString filePath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                           + "/records/recording_" + timestamp + ".mp4";
        startRecording(filePath);
    }
}

void MeetingDialog::startRecording(const QString& filePath)
{
    if (!m_pMediaRecorder || filePath.isEmpty() || m_pMediaRecorder->isRecording()) return;
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    m_pMediaRecorder->setClock(m_pSessionClock);
    m_pMediaRecorder->start(filePath, 1280, 720, 25);
    m_recordSec = 0;
    m_pRecordTimer->start(1000);
    m_pFrameTimer->start(40);
    ui->pb_record->setText(QString::fromUtf8("停止录制"));
    ui->pb_record->setStyleSheet(
        "QPushButton { background: #FF4D4F; color: white; border-radius: 8px; font-size: 14px;"
        "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
        "QPushButton:hover { background: #FF7875; }");
}

void MeetingDialog::stopRecording()
{
    if (!m_pMediaRecorder) return;
    if (m_pMediaRecorder->isRecording()) m_pMediaRecorder->stop();
    m_pRecordTimer->stop();
    m_pFrameTimer->stop();
    ui->lb_recordTimer->setText("");
    ui->pb_record->setText(QString::fromUtf8("开始录制"));
    ui->pb_record->setStyleSheet(btnGray);
}

#ifdef FEATURE_TEST_AUTOMATION
bool MeetingDialog::automationSetAudio(bool enabled)
{
    if ((!m_pAudioCapture && !m_automationSyntheticMode) || (enabled && m_isHostOff)) return false;
    enabled ? startAudio() : stopAudio();
    return enabled ? !m_isSelfOff : m_isSelfOff;
}

bool MeetingDialog::automationSetCamera(bool enabled)
{
    if (enabled != m_isCameraOn) enabled ? startCamera() : stopCamera();
    return m_isCameraOn == enabled;
}

bool MeetingDialog::automationSetScreen(bool enabled)
{
    if ((!m_pScreenCapture && !m_automationSyntheticMode) || (enabled && m_hasRemoteScreen)) return false;
    if (enabled != m_isScreenOn) enabled ? startScreen() : stopScreen();
    return m_isScreenOn == enabled;
}

bool MeetingDialog::automationStartRecording(const QString& filePath)
{
    if (!m_pMediaRecorder || filePath.isEmpty()) return false;
    startRecording(filePath);
    return true;
}

bool MeetingDialog::automationStopRecording()
{
    if (!m_pMediaRecorder) return false;
    stopRecording();
    return true;
}

bool MeetingDialog::automationIsRecording() const
{
    return m_pMediaRecorder && m_pMediaRecorder->isRecording();
}

void MeetingDialog::initAutomationSyntheticSources()
{
    auto replaceTimer = [this](QTimer*& timer, int interval, const std::function<void()>& callback) {
        if (timer) {
            timer->stop();
            delete timer;
        }
        timer = new QTimer(this);
        timer->setTimerType(Qt::PreciseTimer);
        timer->setInterval(interval);
        connect(timer, &QTimer::timeout, this, callback);
    };
    replaceTimer(m_pSyntheticAudioTimer, 20,
                 [this]() { produceSyntheticAudioFrame(); });
    replaceTimer(m_pSyntheticCameraTimer, 40,
                 [this]() { produceSyntheticCameraFrame(); });
    replaceTimer(m_pSyntheticScreenTimer, 40,
                 [this]() { produceSyntheticScreenFrame(); });
    m_syntheticAudioPhase = 0.0;
    m_syntheticCameraFrame = 0;
    m_syntheticScreenFrame = 0;
    TRACE("AUTOMATION synthetic sources initialized");
}

void MeetingDialog::produceSyntheticAudioFrame()
{
    if (m_isSelfOff || !m_pAudioEncoder) return;
    QByteArray pcm(AudioCapture::FRAME_BYTES, Qt::Uninitialized);
    auto* samples = reinterpret_cast<qint16*>(pcm.data());
    constexpr double kTwoPi = 6.28318530717958647692;
    constexpr double kFrequency = 440.0;
    constexpr double kAmplitude = 6000.0;
    const double phaseStep = kTwoPi * kFrequency / AudioCapture::SAMPLE_RATE;
    for (int i = 0; i < AudioCapture::SAMPLES; ++i) {
        samples[i] = static_cast<qint16>(std::sin(m_syntheticAudioPhase) * kAmplitude);
        m_syntheticAudioPhase += phaseStep;
        if (m_syntheticAudioPhase >= kTwoPi) m_syntheticAudioPhase -= kTwoPi;
    }
    const qint64 captureMs = m_pSessionClock ? m_pSessionClock->elapsed() : 0;
    m_pAudioEncoder->encode(pcm, captureMs);
    mixAudioFrames(pcm);
}

void MeetingDialog::produceSyntheticCameraFrame()
{
    if (!m_isCameraOn || !m_pCameraEncoder) return;
    QImage image(CameraCapture::IMAGE_WIDTH, CameraCapture::IMAGE_HEIGHT,
                 QImage::Format_RGB888);
    image.fill(QColor(28, 38, 68));
    QPainter painter(&image);
    painter.setPen(QPen(QColor(90, 120, 180), 2));
    for (int x = 0; x < image.width(); x += 80) painter.drawLine(x, 0, x, image.height());
    for (int y = 0; y < image.height(); y += 60) painter.drawLine(0, y, image.width(), y);
    const int boxX = (m_syntheticCameraFrame * 9) % (image.width() - 96);
    const int boxY = (m_syntheticCameraFrame * 5) % (image.height() - 96);
    painter.fillRect(boxX, boxY, 96, 96, QColor(240, 90, 70));
    painter.setPen(Qt::white);
    painter.setFont(QFont(QStringLiteral("Arial"), 18, QFont::Bold));
    painter.drawText(QRect(18, 18, image.width() - 36, 40),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     QStringLiteral("CAM %1").arg(m_syntheticCameraFrame));
    painter.end();

    const qint64 captureMs = m_pSessionClock ? m_pSessionClock->elapsed()
                                              : m_syntheticCameraFrame * 40LL;
    m_cameraCaptureMs.store(captureMs, std::memory_order_release);
    m_localFrame = image.copy();
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    if (StatsCollector::isEnabled())
        StatsCollector::instance()->recordReferenceCameraFrame(image, captureMs);
#endif
    if (m_pLocalRenderer) {
        m_pLocalRenderer->slot_setFrame(OpenGLRenderer::fromQImage(image),
                                        image.width(), image.height(), captureMs);
    }
    m_pCameraEncoder->slot_encodeFrameWithMs(image, captureMs);
    ++m_syntheticCameraFrame;
}

void MeetingDialog::produceSyntheticScreenFrame()
{
    if (!m_isScreenOn || !m_pScreenEncoder) return;
    QImage image(ScreenCapture::SCREEN_WIDTH, ScreenCapture::SCREEN_HEIGHT,
                 QImage::Format_RGB888);
    image.fill(QColor(245, 247, 250));
    QPainter painter(&image);
    painter.fillRect(0, 0, image.width(), 72, QColor(35, 61, 95));
    painter.setPen(QColor(70, 80, 95));
    painter.setFont(QFont(QStringLiteral("Arial"), 16));
    painter.drawText(36, 120, QStringLiteral("WeMeet deterministic screen source"));
    for (int row = 0; row < 7; ++row) {
        const int y = 160 + row * 68;
        painter.fillRect(36, y, 760 + (row % 3) * 90, 24,
                         QColor(170 + row * 8, 190, 215));
    }
    const int boxX = 820 + (m_syntheticScreenFrame * 11) % 320;
    const int boxY = 170 + (m_syntheticScreenFrame * 7) % 380;
    painter.fillRect(boxX, boxY, 120, 90, QColor(60, 170, 120));
    painter.setPen(Qt::white);
    painter.setFont(QFont(QStringLiteral("Arial"), 20, QFont::Bold));
    painter.drawText(QRect(28, 12, image.width() - 56, 48),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     QStringLiteral("SCREEN %1").arg(m_syntheticScreenFrame));
    painter.end();

    const qint64 captureMs = m_pSessionClock ? m_pSessionClock->elapsed()
                                              : m_syntheticScreenFrame * 40LL;
    m_screenCaptureMs.store(captureMs, std::memory_order_release);
    m_screenFrame = image.copy();
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    if (StatsCollector::isEnabled())
        StatsCollector::instance()->recordReferenceScreenFrame(image, captureMs);
#endif
    if (m_pMainRenderer) {
        m_pMainRenderer->slot_setFrame(OpenGLRenderer::fromQImage(image),
                                       image.width(), image.height(), captureMs);
    }
    m_pScreenEncoder->slot_encodeFrameWithMs(image, captureMs);
    ++m_syntheticScreenFrame;
}
#endif

void MeetingDialog::on_pb_playRecording_clicked()
{
    QString recordsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                         + "/records/";
    RecordingFilesDialog dlg(recordsDir, this);
    dlg.exec();
}

int MeetingDialog::findUserIdBySsrc(unsigned int ssrc) const
{
    for (auto it = m_userAudioSsrc.begin(); it != m_userAudioSsrc.end(); ++it) {
        if (it->second == ssrc) return it->first;
    }
    return 0;
}

void MeetingDialog::slot_recordTimerTick()
{
    m_recordSec++;
    int h = m_recordSec / 3600;
    int m = (m_recordSec % 3600) / 60;
    int s = m_recordSec % 60;
    ui->lb_recordTimer->setText(QString("%1:%2:%3")
        .arg(h, 2, 10, QChar('0'))
        .arg(m, 2, 10, QChar('0'))
        .arg(s, 2, 10, QChar('0')));
}

// ---- 成员列表右键 ----

void MeetingDialog::slot_memberListContextMenu(const QPoint& pos)
{
    QListWidgetItem* item = ui->lw_memberList->itemAt(pos);
    if (!item || !m_isCreator) return;

    int userId = -1;
    for (auto& pair : m_mapUserIdToItem) {
        if (pair.second == item) { userId = pair.first; break; }
    }
    if (userId == -1) return;
    if (m_mapMemberIsCreator.count(userId) && m_mapMemberIsCreator[userId]) return;

    m_selectedMemberId = userId;

    QMenu menu(this);
    menu.setStyleSheet(
        QString(MENU_STYLE_BASE) + " font-size: 14px; font-family: Microsoft YaHei; }"
        "QMenu::item { padding: 8px 24px; border-radius: 4px; }"
        "QMenu::item:selected { background: #F0F2F5; }");

    QAction* kickAction = menu.addAction(QString::fromUtf8("踢出会议"));
    connect(kickAction, &QAction::triggered, this, &MeetingDialog::slot_kickAction);

    bool isMuted = m_mutedUserIds.count(userId) > 0;
    QAction* muteAction = menu.addAction(isMuted
        ? QString::fromUtf8("解除禁言") : QString::fromUtf8("禁言"));
    connect(muteAction, &QAction::triggered, this, &MeetingDialog::slot_muteAction);
#ifdef FEATURE_LAST_N
    bool isPinned = m_pinnedUsers.count(userId) > 0;
    QAction* pinAction = menu.addAction(isPinned
        ? QString::fromUtf8("取消固定画面") : QString::fromUtf8("固定画面"));
    connect(pinAction, &QAction::triggered, this, &MeetingDialog::slot_pinMember);
#endif

    menu.exec(ui->lw_memberList->viewport()->mapToGlobal(pos));
}

void MeetingDialog::slot_kickAction()
{
    if (m_selectedMemberId == 0) return;
    Q_EMIT sig_kickMember(m_meetingId, m_selectedMemberId);
    m_selectedMemberId = 0;
}

void MeetingDialog::slot_muteAction()
{
    if (m_selectedMemberId == 0) return;
    bool isMuted = m_mutedUserIds.count(m_selectedMemberId) > 0;
    Q_EMIT sig_muteMember(m_meetingId, m_selectedMemberId, isMuted ? 0 : 1);
    m_selectedMemberId = 0;
}

// ---- 成员管理 ----

void MeetingDialog::addMember(int userId, QString userName, bool isCreator)
{
    TRACE("MEETING_UI addMember userId=%d name=%s isCreator=%d count=%d",
          userId, userName.toStdString().c_str(), isCreator, m_mapUserIdToItem.size());
    if (m_mapUserIdToItem.count(userId) > 0) {
        TRACE("MEETING_UI addMember skip duplicate userId=%d", userId);
        return;
    }

    QListWidgetItem* item = new QListWidgetItem(ui->lw_memberList);
    item->setSizeHint(QSize(0, 32));

    QWidget* memberWidget = new QWidget();
    QHBoxLayout* innerLayout = new QHBoxLayout(memberWidget);
    innerLayout->setContentsMargins(8, 0, 8, 0);
    innerLayout->setSpacing(8);

    QLabel* avatar = new QLabel(memberWidget);
    avatar->setFixedSize(24, 24);
    avatar->setAlignment(Qt::AlignCenter);
    QString firstChar = userName.isEmpty() ? QString("?") : QString(userName.at(0));
    QString avatarText = isCreator ? QString::fromUtf8("\U0001F451") : firstChar;
    avatar->setText(avatarText);
    if (isCreator) {
        avatar->setStyleSheet(
            "background: #FFD700; color: white; border-radius: 12px;"
            "font-size: 12px; font-weight: bold; font-family: Microsoft YaHei;");
    } else {
        avatar->setStyleSheet(
            "background: #1677FF; color: white; border-radius: 12px;"
            "font-size: 12px; font-weight: bold; font-family: Microsoft YaHei;");
    }

    QLabel* nameLabel = new QLabel(userName, memberWidget);
    nameLabel->setStyleSheet("font-size: 12px; color: #333; font-family: Microsoft YaHei;");

    innerLayout->addWidget(avatar);
    innerLayout->addWidget(nameLabel);
    innerLayout->addStretch();

    ui->lw_memberList->setItemWidget(item, memberWidget);
    m_mapUserIdToItem[userId] = item;
    m_mapMemberIsCreator[userId] = isCreator;
    adjustBitrateForMemberCount();
}

void MeetingDialog::removeMember(int userId)
{
    if (m_mapUserIdToItem.count(userId) == 0) return;
    QListWidgetItem* item = m_mapUserIdToItem[userId];
    int row = ui->lw_memberList->row(item);
    ui->lw_memberList->takeItem(row);
    delete item;
    m_mapUserIdToItem.erase(userId);
    m_mapMemberIsCreator.erase(userId);
    m_mutedUserIds.erase(userId);
    m_userAudioSsrc.erase(userId);
    m_userScreenSsrc.erase(userId);
#ifdef FEATURE_LAST_N
    m_lastSpeechMs.erase(userId);
    m_pinnedUsers.erase(userId);
#endif

    destroyDecoder(userId);
    adjustBitrateForMemberCount();
}

void MeetingDialog::setMemberMuted(int userId, bool muted)
{
    if (muted) m_mutedUserIds.insert(userId);
    else       m_mutedUserIds.erase(userId);

    if (m_mapUserIdToItem.count(userId) == 0) return;
    QListWidgetItem* item = m_mapUserIdToItem[userId];
    QWidget* w = ui->lw_memberList->itemWidget(item);
    if (!w) return;

    QList<QLabel*> labels = w->findChildren<QLabel*>();
    for (QLabel* label : labels) {
        if (label->styleSheet().contains("color: #333") ||
            label->styleSheet().contains("color: #999")) {
            QString text = label->text();
            if (muted && !text.contains(QString::fromUtf8("\U0001F507"))) {
                label->setText(text + QString::fromUtf8(" \U0001F507"));
                label->setStyleSheet("font-size: 14px; color: #999; font-family: Microsoft YaHei;");
            } else if (!muted && text.contains(QString::fromUtf8("\U0001F507"))) {
                text.replace(QString::fromUtf8(" \U0001F507"), "");
                label->setText(text);
                label->setStyleSheet("font-size: 14px; color: #333; font-family: Microsoft YaHei;");
            }
            break;
        }
    }
}

void MeetingDialog::setMutedByHost(bool muted)
{
    TRACE("MEETING_UI setMutedByHost muted=%d", muted);
    m_isHostOff = muted;
    if (muted) {
        m_isSelfOff = true;
        ui->pb_microphone->setText(QString::fromUtf8("麦克风(已被禁言)"));
        ui->pb_microphone->setEnabled(false);
        ui->le_input->setEnabled(false);
        ui->le_input->setPlaceholderText(QString::fromUtf8("已被主持人禁言"));
        ui->pb_send->setEnabled(false);
    } else {
        ui->pb_microphone->setEnabled(true);
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        ui->le_input->setEnabled(true);
        ui->le_input->setPlaceholderText(QString::fromUtf8("输入消息..."));
        ui->pb_send->setEnabled(true);
    }
}

// ---- 远端视频清理 ----

void MeetingDialog::clearRemoteCameraVideo()
{
    destroyAllDecoders();
    if (!m_hasRemoteScreen && m_pMainRenderer)
        m_pMainRenderer->slot_clear();
    TRACE("VIDEO clearRemoteCameraVideo DONE");
}

void MeetingDialog::clearRemoteCameraVideo(int userId)
{
    destroyDecoder(userId);
    if (!m_hasRemoteScreen && m_userDecoders.empty() && m_pMainRenderer)
        m_pMainRenderer->slot_clear();
    TRACE("VIDEO clearRemoteCameraVideo userId=%d DONE", userId);
}

void MeetingDialog::clearRemoteScreenVideo()
{
    TRACE("VIDEO clearRemoteScreenVideo begin");

    // 重置解码器（直接调用，同线程无需 BlockingQueuedConnection）
    if (m_pScreenDecoder) {
        m_pScreenDecoder->slot_reset();
    }

    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    if (m_pMainRenderer) m_pMainRenderer->slot_clear();
    m_remoteScreenStopped = true;

    // 恢复屏幕共享按钮（屏幕共享互斥：远端流结束后释放按钮）
    if (!m_isScreenOn) {
        ui->pb_screenShare->setEnabled(true);
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(btnGray);
    }

    TRACE("VIDEO remote screen stream ended");
}

// ---- 消息 ----

void MeetingDialog::appendSystemMsg(QString msg)
{
    TRACE("MEETING_UI appendSystemMsg msg=%s", msg.toStdString().c_str());
    QTextCursor cursor = ui->tb_messages->textCursor();
    cursor.movePosition(QTextCursor::End);

    bool isEmpty = ui->tb_messages->document()->isEmpty();

    QTextBlockFormat blockFmt;
    blockFmt.setAlignment(Qt::AlignCenter);
    blockFmt.setTopMargin(3);
    blockFmt.setBottomMargin(3);
    blockFmt.setLineHeight(160, QTextBlockFormat::ProportionalHeight);

    QTextCharFormat charFmt;
    charFmt.setForeground(QColor("#999999"));
    charFmt.setFontPointSize(12);

    if (!isEmpty) cursor.insertBlock(blockFmt, charFmt);
    else { cursor.setBlockFormat(blockFmt); cursor.setCharFormat(charFmt); }

    cursor.insertText(msg, charFmt);

    QScrollBar* sb = ui->tb_messages->verticalScrollBar();
    if (sb) sb->setValue(sb->maximum());
}

void MeetingDialog::appendChatMsg(int userId, QString userName, QString content)
{
    TRACE("MEETING_UI appendChatMsg userId=%d name=%s content=%s", userId, userName.toStdString().c_str(), content.toStdString().c_str());
    QTextCursor cursor = ui->tb_messages->textCursor();
    cursor.movePosition(QTextCursor::End);

    bool isEmpty = ui->tb_messages->document()->isEmpty();

    QTextBlockFormat blockFmt;
    blockFmt.setAlignment(Qt::AlignLeft);
    blockFmt.setTopMargin(3);
    blockFmt.setBottomMargin(3);
    blockFmt.setLineHeight(160, QTextBlockFormat::ProportionalHeight);

    QTextCharFormat nameFmt;
    nameFmt.setForeground(QColor("#1677FF"));
    nameFmt.setFontWeight(QFont::Bold);

    QTextCharFormat defaultFmt;

    if (!isEmpty) cursor.insertBlock(blockFmt, defaultFmt);
    else { cursor.setBlockFormat(blockFmt); cursor.setCharFormat(defaultFmt); }

    cursor.insertText(userName, nameFmt);
    cursor.insertText(": " + content, defaultFmt);

    QScrollBar* sb = ui->tb_messages->verticalScrollBar();
    if (sb) sb->setValue(sb->maximum());
}

// =========================================================================
// [UI 交互]
// =========================================================================

// =========================================================================
// 音频混合 & 视频录制
// =========================================================================

void MeetingDialog::mixAudioFrames(QByteArray localPcm)
{
    if (!m_pMediaRecorder->isRecording()) return;

    const int frameSize = 1920;
    const int frameSamples = frameSize / 2;

    const int16_t* remotePtrs[16];
    int remoteCount = 0;
    qint64 now = m_pSessionClock ? m_pSessionClock->elapsed() : 0;
    for (auto it = m_remoteAudioBufs.begin(); it != m_remoteAudioBufs.end(); ) {
        if (now - it->second.lastUpdateMs > REMOTE_AUDIO_TIMEOUT_MS)
            it = m_remoteAudioBufs.erase(it);
        else if (remoteCount < 16 && it->second.pcm.size() >= frameSize)
            remotePtrs[remoteCount++] = reinterpret_cast<const int16_t*>(it->second.pcm.constData()), ++it;
        else
            ++it;
    }

    const int16_t *localPtr = localPcm.size() >= frameSize
        ? reinterpret_cast<const int16_t*>(localPcm.constData()) : nullptr;

    if (!localPtr && remoteCount == 0) return;

    QByteArray mixed(frameSize, Qt::Uninitialized);
    int16_t *mixedPtr = reinterpret_cast<int16_t*>(mixed.data());

    for (int i = 0; i < frameSamples; i++) {
        double sum = localPtr ? static_cast<double>(localPtr[i]) : 0.0;
        for (int r = 0; r < remoteCount; r++) sum += static_cast<double>(remotePtrs[r][i]);
        mixedPtr[i] = static_cast<int16_t>(tanh(sum / 32768.0) * 32767.0);
    }

    m_pMediaRecorder->pushAudio(mixed);
}

// 录制：快照拼图 → 送编码（画布 1280×720，视频区布局等比映射）
void MeetingDialog::recordFrame()
{
    if (!m_pMediaRecorder || !m_pMediaRecorder->isRecording()) return;

    const int cw = 1280, ch = 720;
    QSize area = ui->wdg_videoArea->size();
    if (area.width() <= 0 || area.height() <= 0) return;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    QVector<QPair<QImage, QRect>> tiles;
    auto appendTile = [&](const QImage& src, OpenGLRenderer* renderer) {
        if (!renderer || src.isNull()) return;
        const QPoint pos = renderer->mapTo(ui->wdg_videoArea, QPoint(0, 0));
        const QRect dst(pos.x() * cw / area.width(),
                        pos.y() * ch / area.height(),
                        renderer->width() * cw / area.width(),
                        renderer->height() * ch / area.height());
        tiles.append(qMakePair(src, dst));
    };
    appendTile(m_screenFrame, m_pMainRenderer.get());
    appendTile(m_localFrame, m_pLocalRenderer);
    for (auto& kv : m_userDecoders)
        appendTile(m_remoteFrames[kv.first], kv.second.pRenderer);
    m_pMediaRecorder->pushCompositeVideo(tiles);
#else
    QPixmap canvas(cw, ch);
    canvas.fill(QColor(30, 30, 50));
    QPainter p(&canvas);
    p.setRenderHint(QPainter::SmoothPixmapTransform);

    auto draw = [&](const QImage& src, OpenGLRenderer* r) {
        if (!r || src.isNull()) return;
        QPoint pos = r->mapTo(ui->wdg_videoArea, QPoint(0, 0));
        QRect dst(pos.x() * cw / area.width(),
                  pos.y() * ch / area.height(),
                  r->width()  * cw / area.width(),
                  r->height() * ch / area.height());
        p.drawImage(dst, src);
    };

    draw(m_screenFrame, m_pMainRenderer.get());
    draw(m_localFrame, m_pLocalRenderer);
    for (auto& kv : m_userDecoders)
        draw(m_remoteFrames[kv.first], kv.second.pRenderer);

    p.end();
    m_pMediaRecorder->pushVideo(canvas.toImage());
#endif
}

// =========================================================================
// 音视频同步 & 管线初始化
// =========================================================================

void MeetingDialog::requestKeyFrame(int videoSource)
{
    auto* enc = (videoSource == STREAM_SCREEN) ? m_pScreenEncoder.get() : m_pCameraEncoder.get();
    if (enc) enc->slot_requestKeyFrame();
}

void MeetingDialog::setEncoderBitrate(int videoSource, int bitrate)
{
    auto* enc = (videoSource == STREAM_SCREEN) ? m_pScreenEncoder.get() : m_pCameraEncoder.get();
    if (enc) enc->setLayerBitrate(1, bitrate);
}

#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
void MeetingDialog::setEncoderLayerBitrate(int videoSource, int layer, int bitrate)
{
    auto* enc = (videoSource == STREAM_SCREEN) ? m_pScreenEncoder.get() : m_pCameraEncoder.get();
    if (enc) enc->setLayerBitrate(layer, bitrate);
}
#endif

void MeetingDialog::setSessionClock(QElapsedTimer* pClock)
{
    m_pSessionClock = pClock;
    if (m_pCameraCapture)       m_pCameraCapture->setCaptureClock(cameraCapturePtr(), pClock);
    if (m_pScreenCapture)     m_pScreenCapture->setCaptureClock(screenCapturePtr(), pClock);
    if (m_pAudioCapture)      m_pAudioCapture->setSessionClock(pClock);
}

qint64 MeetingDialog::audioPlaybackTimeMs() const
{
    if (m_pAudioPlayer) return m_pAudioPlayer->currentPlaybackTimeMs();
    return 0;
}

void MeetingDialog::setUserName(const QString& name)
{
    setWindowTitle(QString::fromUtf8("会议 - %1").arg(name));
}

void MeetingDialog::setMeetingInfo(int meetingId, bool isCreator)
{
    m_meetingId = meetingId;
    m_isCreator = isCreator;
    ui->lb_meetingId->setText(QString::number(meetingId));
    ui->lw_memberList->clear();
    m_mapUserIdToItem.clear();
    m_mapMemberIsCreator.clear();
    m_mutedUserIds.clear();
    m_isHostOff = false;
    ui->tb_messages->clear();
    m_elapsedSec = 0;
    ui->lb_timer->setText("00:00");
    m_remoteAudioBufs.clear();
#ifdef FEATURE_LAST_N
    m_lastSpeechMs.clear();
    m_pinnedUsers.clear();
#endif

    initAudioPipe();
    initCameraPipe();
    initMeetingLayout();

    if (StatsCollector::isEnabled()) {
        QString path;
#ifdef FEATURE_TEST_AUTOMATION
        path = StatsCollector::instance()->outputPath();
#endif
        if (path.isEmpty()) {
            path = QString("C:/temp/stats_%1_%2.jsonl")
                .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"))
                .arg(QCoreApplication::applicationPid());
        }
        StatsCollector::instance()->start(path);
    }
}

// rejoin 轻量刷新：只清成员列表/聊天/计时器，不动采集管线
void MeetingDialog::refreshForRejoin(int meetingId, bool isCreator)
{
    m_meetingId = meetingId;
    m_isCreator = isCreator;
    ui->lb_meetingId->setText(QString::number(meetingId));

    // 清远端解码器（rejoin 后由远端帧触发 getOrCreateDecoder 重建）
    destroyAllDecoders();
    // 清成员列表（MEMBER_INFO 会重建）
    ui->lw_memberList->clear();
    m_mapUserIdToItem.clear();
    m_mapMemberIsCreator.clear();
    m_mutedUserIds.clear();
    m_isHostOff = false;
    // 清远端 SSRC 映射（MEMBER_INFO 中 registerRemoteSsrc 重新注册）
    m_userAudioSsrc.clear();
    m_userScreenSsrc.clear();
    // 清屏幕共享互斥状态（MEMBER_INFO 中 onRemoteScreenData 重新设置）
    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    m_remoteScreenStopped = false;

    // 清聊天记录 + 重置计时器 + 远端音频缓冲
    ui->tb_messages->clear();
    m_elapsedSec = 0;
    ui->lb_timer->setText("00:00");
    m_remoteAudioBufs.clear();

#ifdef FEATURE_LAST_N
    m_lastSpeechMs.clear();
    m_pinnedUsers.clear();
#endif
    // 不调 initAudioPipe / initCameraPipe / initMeetingLayout
    // 采集/编码/渲染管线保持运行，发送已由 m_tcpDisconnected=false 恢复
    TRACE("REJOIN refresh meetingId=%d isCreator=%d (pipelines preserved)", meetingId, isCreator);
}

// ---- 音频管线 ----

void MeetingDialog::initAudioPipe()
{
    if (m_pAudioPlayer) m_pAudioPlayer.reset();
    if (m_pAudioCapture) {
        m_pAudioCapture->stop();
        m_pAudioCapture.reset();
    }
    m_pAudioEncoder.reset();

    TRACE("AUDIO_PIPE init start");
#ifdef FEATURE_TEST_AUTOMATION
    if (!m_automationSyntheticMode)
#endif
    {
    m_pAudioCapture = make_unique<AudioCapture>(this);
    if (m_pSessionClock) m_pAudioCapture->setSessionClock(m_pSessionClock);
    bool capOk = m_pAudioCapture->init();
    TRACE("AUDIO_PIPE capture init=%d", capOk);
    }
    m_pAudioPlayer = make_unique<AudioPlayback>(this);
#ifdef FEATURE_TEST_AUTOMATION
    bool playOk = m_automationSyntheticMode
            ? m_pAudioPlayer->initSynthetic() : m_pAudioPlayer->init();
    if (m_automationSyntheticMode)
        TRACE("AUDIO_PIPE synthetic mode: hardware capture/playback bypassed");
#else
    bool playOk = m_pAudioPlayer->init();   // 打开 SDL 音频播放设备（必须先 init 再 start）
#endif
    TRACE("AUDIO_PIPE playback init=%d", playOk);
    m_pAudioEncoder = make_unique<AudioEncoder>(this);
    m_pAudioEncoder->init(48000, 960);

    if (m_pAudioDsp) m_pAudioDsp.reset();
#ifdef FEATURE_TEST_AUTOMATION
    if (!m_automationSyntheticMode)
#endif
    {
    m_pAudioDsp = make_unique<AudioDsp>(this);
    if (m_pAudioDsp->init(48000, 960)) {
        m_pAudioPlayer->setAudioDsp(m_pAudioDsp.get());
        TRACE("AUDIO_PIPE AudioDsp 已启用: AEC + 降噪 + 残余回声抑制 + AGC");
    } else {
        TRACE("AUDIO_PIPE AudioDsp 初始化失败，回退到原始音频");
        m_pAudioDsp.reset();
    }
    }

    // 音频采集→DSP处理→编码/混音（DSP在信号链中插入，AEC+降噪+AGC）
#ifdef FEATURE_TEST_AUTOMATION
    if (m_pAudioCapture)
#endif
    {
    connect(m_pAudioCapture.get(), &AudioCapture::sig_audioFrame, this,
            [this](QByteArray frame, qint64 captureMs) {
        // 仅处理标准 1920 字节帧（960 samples × 1ch × 16bit），跳过异常大小
        if (frame.size() != AudioCapture::FRAME_BYTES) return;
        if (m_pAudioDsp) {
            m_pAudioDsp->processCapture(reinterpret_cast<spx_int16_t*>(frame.data()));
        }
        m_pAudioEncoder->encode(frame, captureMs);
        mixAudioFrames(frame);
    });
    }
    connect(m_pAudioEncoder.get(), &AudioEncoder::sig_encodedData, this,
            [this](QByteArray data, qint64 captureMs) {
        if (!m_isSelfOff) Q_EMIT sig_meetingAudio(data, captureMs);
    });
    if (m_pAudioPlayer) {
        connect(m_pAudioPlayer.get(), &AudioPlayback::sig_remotePcmForMix, this,
                [this](QByteArray data, unsigned int ssrc, qint64 /*captureMs*/) {
            auto& buf = m_remoteAudioBufs[ssrc];
            buf.pcm = data;
            buf.lastUpdateMs = m_pSessionClock ? m_pSessionClock->elapsed() : 0;
#ifdef FEATURE_LAST_N
            int userId = findUserIdBySsrc(ssrc);
            if (userId > 0) recordSpeechActivity(userId);
#endif
        });
    }

    if (StatsCollector::isEnabled()) {
        connect(this, &MeetingDialog::sig_meetingAudio,
                StatsCollector::instance(), &StatsCollector::countSentAudio);
        connect(m_pAudioPlayer.get(), &AudioPlayback::sig_remotePcmForMix,
                StatsCollector::instance(), &StatsCollector::countReceivedAudio);
    }
}

// ---- 视频管线 ----

void MeetingDialog::initCameraPipe()
{
    if (m_pCameraCapture) {
        m_pCameraCapture.reset();
    }
    if (m_pScreenCapture) {
        m_pScreenCapture->closeAll();
        m_pScreenCapture.reset();
    }
    destroyAllDecoders();
    m_pScreenDecoder.reset();
    m_pMainRenderer.reset();

#ifdef FEATURE_TEST_AUTOMATION
    if (!m_automationSyntheticMode)
#endif
    {
        m_pCameraCapture = make_unique<CameraCapture>(nullptr);
        m_pScreenCapture = make_unique<ScreenCapture>(nullptr);
    }
    m_pMainRenderer = make_unique<OpenGLRenderer>(ui->wdg_videoArea);
    m_pScreenDecoder = make_unique<VideoDecoder>(nullptr);
    m_pScreenDecoder->init(640, 360);  // 与 Simulcast 屏幕低层分辨率一致
    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    m_remoteScreenStopped = false;

    // 远端屏幕共享解码帧 → 音画同步决策 → 渲染（含屏幕共享互斥）
    connect(m_pScreenDecoder.get(), &VideoDecoder::sig_decodedData, this,
            [this](YuvFrame yuv, int w, int h, qint64 captureMs, unsigned int ssrc) {
        static int scrFrameCnt = 0;
        if (++scrFrameCnt % 30 == 0 || scrFrameCnt <= 5)
            TRACE("SCRN_DECODE #%d size=%dx%d capMs=%lld stopped=%d",
                  scrFrameCnt, w, h, captureMs, (int)m_remoteScreenStopped);
        if (m_remoteScreenStopped) m_remoteScreenStopped = false;
        if (!m_hasRemoteScreen) {
            m_hasRemoteScreen = true;
            if (m_isScreenOn) {
                TRACE("SCREEN_MUTEX: local screen stopped, yielding to remote sharer [%s]",
                      m_remoteScreenSharerName.toStdString().c_str());
                stopScreen();
            }
            QString sharer = m_remoteScreenSharerName.isEmpty()
                ? QString::fromUtf8("远端")
                : m_remoteScreenSharerName;
            ui->pb_screenShare->setEnabled(false);
            ui->pb_screenShare->setText(QString::fromUtf8("%1 正在共享").arg(sharer));
            ui->pb_screenShare->setStyleSheet(
                "QPushButton { background: #E5E6EB; color: #999; border-radius: 8px; font-size: 14px;"
                "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }");
        }

        int screenUserId = 0;
        for (const auto& kv : m_userScreenSsrc) { screenUserId = kv.first; break; }
        if (screenUserId > 0 && m_pRtcpManager) {
            auto ssrcIt = m_userAudioSsrc.find(screenUserId);
            if (ssrcIt != m_userAudioSsrc.end()) {
                unsigned int audioSsrc = ssrcIt->second;
#ifdef FEATURE_RTCP_TIMING_FIXES
                AVSyncer::Action act = m_avSyncer.decide(ssrc, audioSsrc, captureMs, true);
#else
                AVSyncer::Action act = m_avSyncer.decide(audioSsrc, audioSsrc, captureMs, true);
#endif
                if (act == AVSyncer::Enqueue) {
                    m_screenFrameHolder = yuv;
                    m_screenHolderW     = w;
                    m_screenHolderH     = h;
                    m_screenHolderMs    = captureMs;
                    return;
                }
                if (act == AVSyncer::Drop) {
                    if (m_screenHolderMs > 0 && !m_screenFrameHolder.y.isEmpty()) {
                        m_pMainRenderer->slot_setFrame(
                            m_screenFrameHolder, m_screenHolderW, m_screenHolderH,
                            m_screenHolderMs, ssrc);
                        m_screenHolderMs = 0;
                    }
                    return;
                }
                m_screenHolderMs = 0;
            }
        }

        m_pMainRenderer->slot_setFrame(yuv, w, h, captureMs, ssrc);
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        // The renderer already consumes YUV directly. Avoid an unconditional
        // full-resolution CPU YUV->RGB conversion on every decoded frame;
        // recording only needs a bounded 10fps snapshot stream.
        const bool recording = m_pMediaRecorder && m_pMediaRecorder->isRecording();
        if (recording && (m_lastScreenSnapshotMs == 0
                          || captureMs - m_lastScreenSnapshotMs >= 100)) {
            m_screenFrame = OpenGLRenderer::yuvToQImage(yuv, w, h);
            m_lastScreenSnapshotMs = captureMs;
        }
#else
        m_screenFrame = OpenGLRenderer::yuvToQImage(yuv, w, h);
#endif
    });
    if (StatsCollector::isEnabled()) {
        connect(m_pScreenDecoder.get(), &VideoDecoder::sig_decodedData,
                StatsCollector::instance(), &StatsCollector::countScreenFrame);
    }

    m_isCameraOn = false;
    m_isScreenOn = false;
    m_isSelfOff = true;
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->wdg_videoArea->setVisible(true);

    // ── 视频编码器创建（Simulcast 双码流：低层+高层）──
    m_pCameraEncoder = make_unique<SimulcastEncoder>(nullptr);
    {
        SimulcastConfig cfg;
        cfg.layerCount = 2;
        cfg.layers[0] = {320, 240, CameraCapture::FRAME_RATE, 500000};             // 低层 320×240@500kbps
        cfg.layers[1] = {CameraCapture::IMAGE_WIDTH, CameraCapture::IMAGE_HEIGHT,
                         CameraCapture::FRAME_RATE,
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
                         7000000};                                                   // v2 高层 640×480@7Mbps
#else
                         5000000};                                                   // 旧路径 640×480@5Mbps
#endif
        m_pCameraEncoder->init(cfg);
        m_pCameraEncoder->start();
    }
    if (m_pCameraCapture) m_pCameraCapture->setEncoder(m_pCameraEncoder.get());

    m_pScreenEncoder = make_unique<SimulcastEncoder>(nullptr);
    {
        SimulcastConfig cfg;
        cfg.layerCount = 2;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        const bool useFixedSyntheticSize =
#ifdef FEATURE_TEST_AUTOMATION
            m_automationSyntheticMode;
#else
            false;
#endif
        const QSize screenHigh = useFixedSyntheticSize
            ? QSize(ScreenCapture::SCREEN_WIDTH, ScreenCapture::SCREEN_HEIGHT)
            : ScreenCapture::preferredHighSize();
        const QSize screenLow = useFixedSyntheticSize
            ? QSize(640, 360)
            : ScreenCapture::preferredLowSize();
        cfg.layers[0] = {screenLow.width(), screenLow.height(),
                         ScreenCapture::SCREEN_FRAME_RATE, 1000000};
        cfg.layers[1] = {screenHigh.width(), screenHigh.height(),
                         ScreenCapture::SCREEN_FRAME_RATE, 6000000};
        TRACE("SCREEN target low=%dx%d high=%dx%d fps=%d preserve-aspect",
              screenLow.width(), screenLow.height(), screenHigh.width(),
              screenHigh.height(), ScreenCapture::SCREEN_FRAME_RATE);
#else
        cfg.layers[0] = {640, 360, ScreenCapture::SCREEN_FRAME_RATE, 1000000};      // 低层 640×360@1Mbps
        cfg.layers[1] = {ScreenCapture::SCREEN_WIDTH, ScreenCapture::SCREEN_HEIGHT,
                         ScreenCapture::SCREEN_FRAME_RATE, ScreenCapture::SCREEN_BITRATE};  // 高层 1280×720@5Mbps
#endif
        m_pScreenEncoder->init(cfg);
        m_pScreenEncoder->start();
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        if (m_pScreenCapture) m_pScreenCapture->setTargetSize(screenHigh);
#endif
    }
    if (m_pScreenCapture) m_pScreenCapture->setEncoder(m_pScreenEncoder.get());

    // SimulcastEncoder 编码输出 → Kernel RTP 发送
    connect(m_pCameraEncoder.get(), &SimulcastEncoder::sig_encodedData, this,
            [this](QByteArray data, int layer, qint64 captureMs) {
        static int camEmit[2] = {};
        int& cnt = camEmit[layer];
        if (++cnt % 50 == 0)
            TRACE("MEETING cam_emit layer=%d #%d len=%d", layer, cnt, data.size());
        Q_EMIT sig_videoFrame(data, STREAM_CAMERA, layer, captureMs);
    });
    connect(m_pScreenEncoder.get(), &SimulcastEncoder::sig_encodedData, this,
            [this](QByteArray data, int layer, qint64 captureMs) {
        static int scrEmit[2] = {};
        int& cnt = scrEmit[layer];
        if (++cnt % 50 == 0)
            TRACE("MEETING scr_emit layer=%d #%d len=%d", layer, cnt, data.size());
        Q_EMIT sig_videoFrame(data, STREAM_SCREEN, layer, captureMs);
    });

    // 屏幕共享本地预览 → 主视频区
    if (m_pScreenCapture) {
        connect(m_pScreenCapture.get(), &ScreenCapture::sig_localPreviewFrame, this,
                [this](QImage img) {
            m_pMainRenderer->slot_setFrame(OpenGLRenderer::fromQImage(img),
                                           img.width(), img.height());
#ifndef FEATURE_RTC_CAPTURE_PIPELINE_V2
            m_screenFrame = img.copy();
#endif
        });
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        connect(m_pScreenCapture.get(), &ScreenCapture::sig_recordingFrameReady,
                this, [this](const QImage& img) { m_screenFrame = img; },
                Qt::QueuedConnection);
#endif
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
        if (StatsCollector::isEnabled()) {
            connect(m_pScreenCapture.get(), &ScreenCapture::sig_qualityReferenceFrame,
                    StatsCollector::instance(), &StatsCollector::recordReferenceScreenFrame,
                    Qt::QueuedConnection);
        }
#endif
    }

    // 本地摄像头预览 → 本地卡片渲染器
    connectCameraSignals();
    if (StatsCollector::isEnabled()) {
        connect(this, &MeetingDialog::sig_videoFrame,
                StatsCollector::instance(), [](QByteArray data, int videoSource, int, qint64) {
            StatsCollector::instance()->countSentVideo(data, videoSource);
        });
    }
#ifdef FEATURE_TEST_AUTOMATION
    if (m_automationSyntheticMode) initAutomationSyntheticSources();
#endif
}

// ---- 布局初始化 ----

void MeetingDialog::initMeetingLayout()
{
    // 重建布局前清理旧的本地卡片（QWidget 树即将重建）
    if (m_pLocalCard) {
        m_pLocalRenderer = nullptr;
        m_pLocalNameLabel = nullptr;
        m_pLocalCard = nullptr;
    }

    // 视频区总布局（水平）
    QHBoxLayout* videoAreaLayout = new QHBoxLayout(ui->wdg_videoArea);
    videoAreaLayout->setContentsMargins(0, 0, 0, 0);
    videoAreaLayout->setSpacing(0);

    // ── 画廊网格容器（多人远端摄像头时使用）──
    m_pGalleryContainer = new QWidget(ui->wdg_videoArea);
    m_pGalleryContainer->setStyleSheet("background: #1A1A2E;");
    m_pGalleryLayout = new QGridLayout(m_pGalleryContainer);
    m_pGalleryLayout->setContentsMargins(8, 8, 8, 8);
    m_pGalleryLayout->setSpacing(6);
    m_pGalleryLayout->setAlignment(Qt::AlignCenter);
    videoAreaLayout->addWidget(m_pGalleryContainer, 1);
    m_pGalleryContainer->setVisible(false);   // 默认隐藏, 有远端参与者时显示

    // ── 屏幕共享区（始终可见，无流时纯黑占位）──
    m_pScreenContainer = new QWidget(ui->wdg_videoArea);
    m_pScreenContainer->setStyleSheet("background: #0D0D1A;");
    m_pScreenContainer->setVisible(true);   // 始终可见
    QVBoxLayout* screenLayout = new QVBoxLayout(m_pScreenContainer);
    screenLayout->setContentsMargins(0, 0, 0, 0);
    screenLayout->addWidget(m_pMainRenderer.get(), 1);
    videoAreaLayout->addWidget(m_pScreenContainer);

    // ── 右侧卡片竖列（始终可见，摄像头卡片放这里）──
    m_pCameraScroll = new QScrollArea(ui->wdg_videoArea);
    m_pCameraScroll->setVisible(true);  // 始终可见
    m_pCameraScroll->setWidgetResizable(true);
    m_pCameraScroll->setFrameShape(QFrame::NoFrame);
    m_pCameraScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_pCameraScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_pCameraScroll->setStyleSheet(
        "QScrollArea { border: none; border-left: 1px solid #2D2D44;"
        "  padding: 0px; background: #1E1E32; }"
        "QScrollArea > QWidget { padding: 0px; margin: 0px; }");
    m_pCameraScroll->setFixedWidth(120);
    videoAreaLayout->addWidget(m_pCameraScroll);

    m_pCardContainer = new QWidget(m_pCameraScroll);
    m_pCardContainer->setStyleSheet("background: #1E1E32;");
    m_pCardLayout = new QVBoxLayout(m_pCardContainer);
    m_pCardLayout->setContentsMargins(4, 4, 4, 4);
    m_pCardLayout->setSpacing(4);
    m_pCardLayout->setAlignment(Qt::AlignTop);
    m_pCameraScroll->setWidget(m_pCardContainer);

    QString recordsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/records/";
    QDir().mkpath(recordsDir);

    if (ui->pb_endMeeting) ui->pb_endMeeting->setVisible(m_isCreator);

    m_pTimer->start(1000);

    m_avSyncer.setAudioClock([this]() { return audioPlaybackTimeMs(); });
    m_avSyncer.setBufferTime([this]() {
        return m_pAudioPlayer ? m_pAudioPlayer->bufferTimeMs() : 0;
    });
    m_avSyncer.setRtcpManager(m_pRtcpManager);
    m_avSyncer.setIdrCallback([this](unsigned int videoSsrc, bool isScreen) {
        // 连续丢帧 → 反向查 userId → 请求远端发送 IDR（非本地编码器）
        for (const auto& kv : m_userAudioSsrc) {
#ifdef FEATURE_RTCP_TIMING_FIXES
            // The protocol allocates camera/screen SSRCs at audio+1..audio+4.
            // The synchronizer now reports the real video SSRC so each layer
            // has independent drop/IDR state.
            if (videoSsrc > kv.second && videoSsrc <= kv.second + 4) {
#else
            if (kv.second == videoSsrc) {
#endif
                Q_EMIT sig_requestRemoteIdr(kv.first, isScreen ? 1 : 0);
                break;
            }
        }
    });

#ifdef FEATURE_LAST_N
    m_pLastNTimer = new QTimer(this);
    connect(m_pLastNTimer, &QTimer::timeout, this, &MeetingDialog::slot_lastNThrottle);
    m_pLastNTimer->start(LAST_N_THROTTLE_MS);
#endif
}

// ---- 多人摄像头：按 userId 创建/销毁解码器+卡片 ----

VideoDecoder* MeetingDialog::getOrCreateDecoder(int userId, const QString& userName)
{
    auto it = m_userDecoders.find(userId);
    if (it != m_userDecoders.end()) {
#ifdef FEATURE_LAST_N
        // 冻结态：解码器已销毁，卡片保留。重新说话时自动重建解码器
        if (it->second.isFrozen && !it->second.pDecoder) {
            unfreezeDecoderIfNeeded(userId);
        }
#endif
        return it->second.pDecoder;
    }

    MemberDecoderInfo info;

    // 1. 创建解码器
    info.pDecoder = new VideoDecoder(nullptr);
    info.pDecoder->init(640, 480);

    // 2. 卡片 132×119：宽=140-8(左右margin各4)，高=132*3/4+20(标签)
    info.pCard = new QWidget(m_pCardContainer);
    info.pCard->setFixedSize(LOCAL_CARD_WIDTH, LOCAL_CARD_HEIGHT);
    info.pCard->setStyleSheet("background: #2A2A3E; border-radius: 8px;");
    QVBoxLayout* cardLayout = new QVBoxLayout(info.pCard);
    cardLayout->setContentsMargins(0, 0, 0, 0);
    cardLayout->setSpacing(0);

    // 3. 渲染器 stretch=1，占据 132×99（严格 4:3）
    info.pRenderer = new OpenGLRenderer(info.pCard);
    cardLayout->addWidget(info.pRenderer, 1);

    // 4. 用户名标签（固定 20px）
    info.pNameLabel = new QLabel(userName, info.pCard);
    info.pNameLabel->setFixedHeight(20);
    info.pNameLabel->setAlignment(Qt::AlignCenter);
    info.pNameLabel->setStyleSheet(
        "font-size:12px; color:#CCC; font-family:Microsoft YaHei; background:transparent;");
    cardLayout->addWidget(info.pNameLabel);

    // 5. 连接解码帧 → 音画同步决策 → 渲染
    connect(info.pDecoder, &VideoDecoder::sig_decodedData, this,
            [this, userId](YuvFrame yuv, int w, int h, qint64 captureMs,
                           unsigned int ssrc) {
        auto dit = m_userDecoders.find(userId);
        if (dit == m_userDecoders.end() || !dit->second.pRenderer) return;

        auto ssrcIt = m_userAudioSsrc.find(userId);
        if (ssrcIt != m_userAudioSsrc.end() && m_pRtcpManager) {
            unsigned int audioSsrc = ssrcIt->second;
#ifdef FEATURE_RTCP_TIMING_FIXES
            AVSyncer::Action act = m_avSyncer.decide(ssrc, audioSsrc, captureMs, false);
#else
            AVSyncer::Action act = m_avSyncer.decide(audioSsrc, audioSsrc, captureMs, false);
#endif
            if (act == AVSyncer::Enqueue) {
                dit->second.heldImg = yuv;
                dit->second.heldW   = w;
                dit->second.heldH   = h;
                dit->second.heldMs  = captureMs;
                return;
            }
            if (act == AVSyncer::Drop) {
                if (dit->second.heldMs > 0 && !dit->second.heldImg.y.isEmpty()) {
                    dit->second.pRenderer->slot_setFrame(
                        dit->second.heldImg, dit->second.heldW, dit->second.heldH,
                        dit->second.heldMs, ssrc);
                    dit->second.heldMs = 0;
                }
                return;
            }
            dit->second.heldMs = 0;
        }

        dit->second.pRenderer->slot_setFrame(yuv, w, h, captureMs, ssrc);
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        const qint64 snapshotPeriod =
            (m_pMediaRecorder && m_pMediaRecorder->isRecording()) ? 100 : 500;
        qint64& lastSnapshot = m_lastRemoteSnapshotMs[userId];
        if (lastSnapshot == 0 || captureMs - lastSnapshot >= snapshotPeriod) {
            m_remoteFrames[userId] = OpenGLRenderer::yuvToQImage(yuv, w, h);
            lastSnapshot = captureMs;
        }
#else
        m_remoteFrames[userId] = OpenGLRenderer::yuvToQImage(yuv, w, h);
#endif
    });

    // 6. StatsCollector
    if (StatsCollector::isEnabled()) {
        connect(info.pDecoder, &VideoDecoder::sig_decodedData,
                StatsCollector::instance(), &StatsCollector::countCameraFrame);
    }

    // 7. 插入卡片 + 存 map
    addCardToLayout(info.pCard);
    m_userDecoders[userId] = info;

    TRACE("VIDEO created decoder for userId=%d name=%s", userId, userName.toStdString().c_str());
    return info.pDecoder;
}

void MeetingDialog::destroyDecoder(int userId)
{
    auto it = m_userDecoders.find(userId);
    if (it == m_userDecoders.end()) return;

    // 销毁解码器资源（冻结态下 pDecoder 已为 nullptr，跳过）
    if (it->second.pDecoder) {
        it->second.pDecoder->destroy();
        delete it->second.pDecoder;
        it->second.pDecoder = nullptr;
    }
    m_remoteFrames.erase(userId);
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    m_lastRemoteSnapshotMs.erase(userId);
#endif

    // 移除卡片
    if (it->second.pCard) {
        removeCardFromLayout(it->second.pCard);
        it->second.pCard = nullptr;
    }

    m_userDecoders.erase(it);
    TRACE("VIDEO destroyed decoder for userId=%d", userId);
}

void MeetingDialog::destroyAllDecoders()
{
    for (auto& pair : m_userDecoders) {
        if (pair.second.pDecoder) {
            pair.second.pDecoder->destroy();
            delete pair.second.pDecoder;
            pair.second.pDecoder = nullptr;
        }
        if (pair.second.pCard) {
            removeCardFromLayout(pair.second.pCard);
            pair.second.pCard = nullptr;
        }
    }
    m_remoteFrames.clear();
    m_userDecoders.clear();
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    m_lastRemoteSnapshotMs.clear();
    m_lastScreenSnapshotMs = 0;
#endif
}

void MeetingDialog::shutdownMedia()
{
#ifdef FEATURE_TEST_AUTOMATION
    if (m_pSyntheticAudioTimer) m_pSyntheticAudioTimer->stop();
    if (m_pSyntheticCameraTimer) m_pSyntheticCameraTimer->stop();
    if (m_pSyntheticScreenTimer) m_pSyntheticScreenTimer->stop();
#endif
    // 1. 停止所有硬件采集（QueuedConnection 发射的空帧需立即清空）
    if (m_isCameraOn) { stopCamera(); QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents); }
    if (m_isScreenOn) { stopScreen(); QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents); }

    // 停止音频采集并销毁音频管线
    if (m_pAudioCapture) {
        disconnect(m_pAudioCapture.get(), nullptr, this, nullptr);
        m_pAudioCapture->stop();
        QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        m_pAudioCapture.reset();
    }
    m_pAudioEncoder.reset();
    if (m_pAudioDsp) m_pAudioDsp.reset();
    if (m_pAudioPlayer) {
        disconnect(m_pAudioPlayer.get(), nullptr, this, nullptr);
        m_pAudioPlayer->stop();
        QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        m_pAudioPlayer.reset();
    }
    m_isSelfOff = true;

    // 2. 先停 Last-N 定时器，再销毁解码器（防止定时器回调访问已释放内存）
#ifdef FEATURE_LAST_N
    if (m_pLastNTimer) { m_pLastNTimer->stop(); delete m_pLastNTimer; m_pLastNTimer = nullptr; }
#endif
    destroyAllDecoders();
    // 屏幕共享解码器
    if (m_pScreenDecoder) {
        m_pScreenDecoder->slot_reset();
        m_pScreenDecoder.reset();
    }
    // Simulcast 编码器
    if (m_pCameraEncoder) m_pCameraEncoder.reset();
    if (m_pScreenEncoder) m_pScreenEncoder.reset();
    // 屏幕采集器（stopScreen 只调 slot_stop，不 reset unique_ptr）
    if (m_pScreenCapture) m_pScreenCapture.reset();

    // 3. 停止录制
    if (m_pMediaRecorder && m_pMediaRecorder->isRecording()) {
        m_pMediaRecorder->stop();
    }
    if (m_pRecordTimer) m_pRecordTimer->stop();
    if (m_pFrameTimer) m_pFrameTimer->stop();

    // 4. 停止所有定时器
    if (m_pTimer) m_pTimer->stop();

    // 5. 断开 RTCP 引用
    m_pRtcpManager = nullptr;
    m_avSyncer.setRtcpManager(nullptr);

    // 6. 释放 Qt 父子树持有的渲染器
    if (m_pMainRenderer) m_pMainRenderer.release();
}

void MeetingDialog::addCardToLayout(QWidget* card)
{
    m_pCardLayout->addWidget(card);
}

void MeetingDialog::removeCardFromLayout(QWidget* card)
{
    // 先尝试侧边栏
    for (int i = 0; i < m_pCardLayout->count(); i++) {
        if (m_pCardLayout->itemAt(i)->widget() == card) {
            QLayoutItem* taken = m_pCardLayout->takeAt(i);
            delete taken;
            card->deleteLater();
            return;
        }
    }
    // 再尝试画廊网格
    if (m_pGalleryLayout) {
        for (int i = 0; i < m_pGalleryLayout->count(); i++) {
            if (m_pGalleryLayout->itemAt(i)->widget() == card) {
                QLayoutItem* taken = m_pGalleryLayout->takeAt(i);
                delete taken;
                card->deleteLater();
                return;
            }
        }
    }
    card->deleteLater();
}

void MeetingDialog::createLocalCard()
{
    if (m_pLocalCard) return;  // 已存在，不重复创建

    // parent=nullptr, 由 addCardToLayout 决定放在画廊或侧边栏(避免父控件隐藏导致不可见)
    m_pLocalCard = new QWidget(nullptr);
    m_pLocalCard->setFixedSize(LOCAL_CARD_WIDTH, LOCAL_CARD_HEIGHT);
    m_pLocalCard->setStyleSheet("background: #2A2A3E; border-radius: 8px;");
    QVBoxLayout* cardLayout = new QVBoxLayout(m_pLocalCard);
    cardLayout->setContentsMargins(0, 0, 0, 0);
    cardLayout->setSpacing(0);

    // 渲染器 stretch=1，填满 112×84 视频区（严格 4:3）
    m_pLocalRenderer = new OpenGLRenderer(m_pLocalCard);
    cardLayout->addWidget(m_pLocalRenderer, 1);

    // 名称标签（固定 20px）
    m_pLocalNameLabel = new QLabel(QString::fromUtf8("\346\210\221"), m_pLocalCard);  // "我"
    m_pLocalNameLabel->setFixedHeight(20);
    m_pLocalNameLabel->setAlignment(Qt::AlignCenter);
    m_pLocalNameLabel->setStyleSheet(
        "font-size:12px; color:#CCC; font-family:Microsoft YaHei; background:transparent;");
    cardLayout->addWidget(m_pLocalNameLabel);

    // 本地摄像头卡片始终在侧边栏(画廊网格是给远端参与者的)
    addCardToLayout(m_pLocalCard);
    TRACE("LOCAL_CARD created");
}

void MeetingDialog::destroyLocalCard()
{
    if (!m_pLocalCard) return;

    m_pLocalRenderer = nullptr;  // QWidget 析构时会递归删除子控件
    m_pLocalNameLabel = nullptr;
    removeCardFromLayout(m_pLocalCard);
    m_pLocalCard = nullptr;
    TRACE("LOCAL_CARD destroyed");
}

void MeetingDialog::updateScreenLayout()
{
    // 屏幕共享开/关时切换布局模式
    bool screenActive = m_isScreenOn || m_hasRemoteScreen;
    if (screenActive && m_galleryMode)
        switchToMainViewMode();
    else if (!screenActive && !m_galleryMode)
        switchToGalleryMode();
}

void MeetingDialog::switchToGalleryMode()
{
    if (m_galleryMode) return;
    m_galleryMode = true;
    // 只迁移远端卡片到画廊(本地卡片始终在侧边栏不动)
    for (auto& kv : m_userDecoders) {
        if (kv.second.pCard) {
            m_pCardLayout->removeWidget(kv.second.pCard);
            int c = (m_userDecoders.size()) % 3;
            int r = 0;
            m_pGalleryLayout->addWidget(kv.second.pCard, r, c, Qt::AlignCenter);
        }
    }
    m_pGalleryContainer->setVisible(true);
    // 屏幕容器始终可见, 不隐藏
}

void MeetingDialog::switchToMainViewMode()
{
    if (!m_galleryMode) return;
    m_galleryMode = false;
    for (auto& kv : m_userDecoders) {
        if (kv.second.pCard) {
            m_pGalleryLayout->removeWidget(kv.second.pCard);
            addCardToLayout(kv.second.pCard);
        }
    }
    m_pGalleryContainer->setVisible(false);
}

QString MeetingDialog::memberName(int userId) const
{
    auto it = m_mapUserIdToItem.find(userId);
    if (it != m_mapUserIdToItem.end()) {
        QWidget* w = ui->lw_memberList->itemWidget(it->second);
        if (w) {
            QList<QLabel*> labels = w->findChildren<QLabel*>();
            for (auto* label : labels) {
                if (!label->text().isEmpty() && label->text() != QString::fromUtf8("\U0001F451"))
                    return label->text();
            }
        }
    }
    return QString::fromUtf8("User%1").arg(userId);
}

// 远端屏幕数据到达时记录共享者名字（屏幕共享互斥：kernel 回调 → 记录首帧发送者）
void MeetingDialog::onRemoteScreenData(int userId)
{
    if (m_remoteScreenSharerName.isEmpty()) {
        m_remoteScreenSharerName = memberName(userId);
        TRACE("SCREEN_MUTEX: remote sharer identified as [%s] (userId=%d)",
              m_remoteScreenSharerName.toStdString().c_str(), userId);
    }
}

void MeetingDialog::onRemoteMemberLeft(int userId)
{
    // 如果离开的成员是当前远端屏幕共享者，清理屏幕显示并恢复按钮
    if (m_userScreenSsrc.count(userId) > 0) {
        m_userScreenSsrc.erase(userId);
        clearRemoteScreenVideo();
        TRACE("SCREEN_MUTEX: remote sharer left (userId=%d), screen cleared", userId);
    }
}

void MeetingDialog::adjustBitrateForMemberCount()
{
    int count = static_cast<int>(m_mapUserIdToItem.size()) + 1;  // +1 = self
    auto setCamBr = [this](int br) { setEncoderBitrate(0,br); };
    auto setScrBr  = [this](int br) { setEncoderBitrate(1,br); };

    int cameraBr, screenBr;
    if (count <= 3) {
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        cameraBr = 7000000;
        screenBr = 6000000;
#else
        cameraBr = 3000000;
        screenBr = 4000000;
#endif
    } else if (count <= 5) {
        cameraBr = 1500000;
        screenBr = 2000000;
    } else {
        cameraBr = 600000;
        screenBr = 1500000;
    }
    setCamBr(cameraBr);
    setScrBr(screenBr);
    TRACE("BITRATE adjusted members=%d camera=%d screen=%d", count, cameraBr, screenBr);
}

// =========================================================================
// [Last-N 视频解码策略] — FEATURE_LAST_N
// =========================================================================

#ifdef FEATURE_LAST_N

void MeetingDialog::recordSpeechActivity(int userId)
{
    if (!m_pSessionClock) return;
    m_lastSpeechMs[userId] = m_pSessionClock->elapsed();
}

// 节流定时器槽函数：每 500ms 触发 applyLastN 决策
void MeetingDialog::slot_lastNThrottle()
{
    applyLastN();
}

void MeetingDialog::applyLastN()
{
    if (!m_pSessionClock) return;
    qint64 now = m_pSessionClock->elapsed();

    // 1. 清理超时语音记录（>60s 无语音 → 移除）
    for (auto it = m_lastSpeechMs.begin(); it != m_lastSpeechMs.end(); ) {
        if (now - it->second > LAST_N_CLEANUP_MS)
            it = m_lastSpeechMs.erase(it);
        else
            ++it;
    }

    // 2. 构建排序列表：(userId, lastSpeechMs)，排除固定用户
    std::vector<std::pair<int, qint64>> ranked;
    for (const auto& kv : m_lastSpeechMs) {
        if (m_pinnedUsers.count(kv.first)) continue;
        ranked.push_back(kv);
    }
    std::sort(ranked.begin(), ranked.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });

    // 3. 取前 N 个 → 应保持活跃的用户集合
    std::set<int> activeSet;
    for (size_t i = 0; i < ranked.size() && i < static_cast<size_t>(LAST_N_MAX); i++)
        activeSet.insert(ranked[i].first);
    // 固定用户始终在活跃集合
    for (int uid : m_pinnedUsers) activeSet.insert(uid);

    // 4. 遍历所有解码器：不在活跃集合则冻结
    for (auto it = m_userDecoders.begin(); it != m_userDecoders.end(); ) {
        int userId = it->first;
        if (activeSet.count(userId)) {
            // 在活跃集合中：若是冻结态则解冻
            if (it->second.isFrozen && !it->second.pDecoder) {
                unfreezeDecoderIfNeeded(userId);
            }
            ++it;
        } else {
            // 不在活跃集合中 → 检查静默时长
            auto spIt = m_lastSpeechMs.find(userId);
            qint64 lastMs;
            if (spIt != m_lastSpeechMs.end()) {
                lastMs = spIt->second;
            } else {
                // 无语音记录但有解码器：视为刚加入，记录当前时间给保护期
                lastMs = now;
                m_lastSpeechMs[userId] = now;
            }
            if (now - lastMs > LAST_N_SILENCE_FREEZE_MS) {
                // 超过静默阈值 → 冻结解码器，保留卡片和快照
                freezeDecoder(userId);
            }
            ++it;
        }
    }
}

void MeetingDialog::freezeDecoder(int userId)
{
    auto it = m_userDecoders.find(userId);
    if (it == m_userDecoders.end()) return;
    if (it->second.isFrozen) return;   // 已冻结，跳过

    // 1. 保留最后一帧静态快照到渲染器
    auto frameIt = m_remoteFrames.find(userId);
    if (frameIt != m_remoteFrames.end() && !frameIt->second.isNull() && it->second.pRenderer) {
        it->second.pRenderer->slot_setFrame(
            OpenGLRenderer::fromQImage(frameIt->second),
            frameIt->second.width(), frameIt->second.height());
    }

    // 2. 销毁解码器（释放 ~10-20MB DPB 内存）
    if (it->second.pDecoder) {
        it->second.pDecoder->destroy();
        delete it->second.pDecoder;
        it->second.pDecoder = nullptr;
    }

    // 3. 名字变灰，标记冻结
    if (it->second.pNameLabel) {
        it->second.pNameLabel->setStyleSheet(
            "font-size:12px; color:#666; font-family:Microsoft YaHei; background:transparent;");
    }
    it->second.isFrozen = true;

    TRACE("LAST_N freezeDecoder userId=%d", userId);
}

void MeetingDialog::unfreezeDecoderIfNeeded(int userId)
{
    auto it = m_userDecoders.find(userId);
    if (it == m_userDecoders.end()) return;
    if (!it->second.isFrozen) return;

    // 防御：若已有残留解码器，先销毁
    if (it->second.pDecoder) {
        it->second.pDecoder->destroy();
        delete it->second.pDecoder;
        it->second.pDecoder = nullptr;
    }

    // 1. 重建解码器
    it->second.pDecoder = new VideoDecoder(nullptr);
    it->second.pDecoder->init(640, 480);

    // 2. 重连信号：解码帧 → 音画同步决策 → 渲染 + 快照
    connect(it->second.pDecoder, &VideoDecoder::sig_decodedData, this,
            [this, userId](YuvFrame yuv, int w, int h, qint64 captureMs,
                           unsigned int ssrc) {
        auto dit = m_userDecoders.find(userId);
        if (dit == m_userDecoders.end() || !dit->second.pRenderer) return;

        auto ssrcIt = m_userAudioSsrc.find(userId);
        if (ssrcIt != m_userAudioSsrc.end() && m_pRtcpManager) {
            unsigned int audioSsrc = ssrcIt->second;
#ifdef FEATURE_RTCP_TIMING_FIXES
            AVSyncer::Action act = m_avSyncer.decide(ssrc, audioSsrc, captureMs, false);
#else
            AVSyncer::Action act = m_avSyncer.decide(audioSsrc, audioSsrc, captureMs, false);
#endif
            if (act == AVSyncer::Enqueue) {
                dit->second.heldImg = yuv;
                dit->second.heldW   = w;
                dit->second.heldH   = h;
                dit->second.heldMs  = captureMs;
                return;
            }
            if (act == AVSyncer::Drop) {
                if (dit->second.heldMs > 0 && !dit->second.heldImg.y.isEmpty()) {
                    dit->second.pRenderer->slot_setFrame(
                        dit->second.heldImg, dit->second.heldW, dit->second.heldH,
                        dit->second.heldMs, ssrc);
                    dit->second.heldMs = 0;
                }
                return;
            }
            dit->second.heldMs = 0;
        }

        dit->second.pRenderer->slot_setFrame(yuv, w, h, captureMs, ssrc);
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        const qint64 snapshotPeriod =
            (m_pMediaRecorder && m_pMediaRecorder->isRecording()) ? 100 : 500;
        qint64& lastSnapshot = m_lastRemoteSnapshotMs[userId];
        if (lastSnapshot == 0 || captureMs - lastSnapshot >= snapshotPeriod) {
            m_remoteFrames[userId] = OpenGLRenderer::yuvToQImage(yuv, w, h);
            lastSnapshot = captureMs;
        }
#else
        m_remoteFrames[userId] = OpenGLRenderer::yuvToQImage(yuv, w, h);
#endif
    });

    // 3. StatsCollector 重连
    if (StatsCollector::isEnabled()) {
        connect(it->second.pDecoder, &VideoDecoder::sig_decodedData,
                StatsCollector::instance(), &StatsCollector::countCameraFrame);
    }

    // 4. 重建解码器后请求远端发送 IDR 关键帧，确保首帧即可解码
    Q_EMIT sig_requestRemoteIdr(userId, 0);

    // 5. 名字恢复颜色，清除冻结标记
    if (it->second.pNameLabel) {
        it->second.pNameLabel->setStyleSheet(
            "font-size:12px; color:#CCC; font-family:Microsoft YaHei; background:transparent;");
    }
    it->second.isFrozen = false;

    TRACE("LAST_N unfreezeDecoder userId=%d", userId);
}

void MeetingDialog::slot_pinMember()
{
    int userId = m_selectedMemberId;
    if (userId == 0) return;

    if (m_pinnedUsers.count(userId)) {
        m_pinnedUsers.erase(userId);
        TRACE("LAST_N unpin userId=%d", userId);
    } else {
        m_pinnedUsers.insert(userId);
        // 固定后立刻解冻（若是冻结态）
        auto it = m_userDecoders.find(userId);
        if (it != m_userDecoders.end() && it->second.isFrozen && !it->second.pDecoder) {
            unfreezeDecoderIfNeeded(userId);
        }
        TRACE("LAST_N pin userId=%d", userId);
    }
}

#endif  // FEATURE_LAST_N
