#include "meeting_dialog.h"
#include "ui_meeting_dialog.h"
#include "recording_files_dialog.h"
#include "Net/def.h"
#include "Net/rtcp_manager.h"
#include "tracelog.h"
#include "qt_utils.h"
#include "stats_collector.h"
#include <QClipboard>
#include <QCoreApplication>
#include <QDebug>
#include <QStandardPaths>
#include <QApplication>
#include <QScrollBar>
#include <QHBoxLayout>
#include <QMenu>
#include <QDateTime>
#include <QTextCursor>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <cmath>
#include <QTextDocument>
#include <QComboBox>
#include <QDir>
#include "VideoApi/media_recorder.h"

using namespace std;

static constexpr const char* btnGray =
    "QPushButton { background: #E5E6EB; color: #333; border-radius: 8px; font-size: 14px;"
    "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
    "QPushButton:hover { background: #D3D4D9; }";

MeetingDialog::MeetingDialog(QWidget *parent)
    : QWidget(parent), ui(new Ui::MeetingDialog),
      m_pTimer(nullptr), m_elapsedSec(0), m_meetingId(0), m_isCreator(false),
      m_selectedMemberId(0),
      m_isSidebarVisible(true),
      m_isCameraOn(false), m_isScreenOn(false), m_hasRemoteScreen(false),
      m_isSelfOff(false), m_isHostOff(false),
      m_pRecordTimer(nullptr), m_recordSec(0)
{
    ui->setupUi(this);

    // ---- 会议管理按钮 ----
    connect(ui->pb_endMeeting, &QPushButton::clicked, this, &MeetingDialog::sig_meetingEnd);

    // ---- 音频/摄像头/屏幕共享 → 手动连接（取代 auto-connect）----
    connect(ui->pb_microphone, &QPushButton::clicked, this, &MeetingDialog::slot_handleAudio);
    connect(ui->pb_camera, &QPushButton::clicked, this, &MeetingDialog::slot_handleCamera);
    connect(ui->pb_screenShare, &QPushButton::clicked, this, &MeetingDialog::slot_handleScreen);

    // ---- 萌拍下拉框 ----
    ui->cb_funnyPic->setCurrentIndex(0);
    connect(ui->cb_funnyPic, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int index) {
        if (m_pCameraCapture) {
            QMetaObject::invokeMethod(m_pCameraCapture.get(), "slot_setEffect", Qt::QueuedConnection, Q_ARG(int, index));
            QMetaObject::invokeMethod(m_pCameraCapture.get(), "slot_setFaceDetect", Qt::QueuedConnection, Q_ARG(bool, index != 0));
        }
    });

    // ---- 聊天输入 ----
    ui->pb_send->setAutoDefault(false);

    // ---- 计时器 ----
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &MeetingDialog::slot_timerTick);

    // ---- 录制器（独立 Worker 线程，不传 parent）----
    m_pMediaRecorder = make_unique<MediaRecorder>(nullptr);
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingStart, this,
            [this](const QString &) { appendSystemMsg(QString::fromUtf8("开始录制")); });
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingStop, this,
            [this](const QString &) { appendSystemMsg(QString::fromUtf8("录制已停止")); });
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingError, this,
            [this](const QString &err) { appendSystemMsg(QString::fromUtf8("录制错误: ") + err); });

    m_pRecordTimer = new QTimer(this);
    connect(m_pRecordTimer, &QTimer::timeout, this, &MeetingDialog::slot_recordTimerTick);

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
    if (m_renderTimer)  m_renderTimer->stop();
    if (m_pRecordTimer) m_pRecordTimer->stop();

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
    ui->pb_microphone->setText(QString::fromUtf8("关闭麦克风"));
}

void MeetingDialog::stopAudio()
{
    m_isSelfOff = true;
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
}

// =========================================================================
// [视频管理] — Camera
// =========================================================================

void MeetingDialog::slot_handleCamera()
{
    if (!m_pCameraCapture) return;

    if (m_isCameraOn)
        stopCamera();
    else
        startCamera();
}

void MeetingDialog::startCamera()
{
    QMetaObject::invokeMethod(m_pCameraCapture.get(), "slot_open", Qt::QueuedConnection);
    m_pPipRenderer->setVisible(true);
    updateVideoLayout();
    m_isCameraOn = true;
    ui->pb_camera->setText(QString::fromUtf8("关闭摄像头"));
}

void MeetingDialog::stopCamera()
{
    QMetaObject::invokeMethod(m_pCameraCapture.get(), "slot_close", Qt::BlockingQueuedConnection);

    // 清空暂存队列，防止 slot_renderTick 继续渲染过期摄像头帧
    m_pendingFrames.clear();
    m_pendingCameraImg = QImage();

    if (!m_isScreenOn)
        m_pPipRenderer->setVisible(false);
    else
        m_pPipRenderer->slot_clear();

    m_isCameraOn = false;
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));

    // 空帧排到所有待处理事件之后发出，确保 UDP RTP 帧先于 TCP 空帧到达服务端
    QMetaObject::invokeMethod(this, [this]() {
        Q_EMIT sig_videoFrame(QByteArray(), STREAM_CAMERA);
    }, Qt::QueuedConnection);
}

// =========================================================================
// [视频管理] — Screen
// =========================================================================

void MeetingDialog::slot_handleScreen()
{
    if (!m_pScreenCapture) return;

    if (m_isScreenOn)
        stopScreen();
    else
        startScreen();
}

void MeetingDialog::startScreen()
{
    m_pPipRenderer->setVisible(m_isCameraOn);
    if (m_isCameraOn) updateVideoLayout();

    m_isScreenOn = true;
    m_pScreenCapture->slot_start();

    ui->pb_screenShare->setText(QString::fromUtf8("停止共享"));
    ui->pb_screenShare->setStyleSheet(
        "QPushButton { background: #1677FF; color: white; border-radius: 8px; font-size: 14px;"
        "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
        "QPushButton:hover { background: #4096FF; }");
}

void MeetingDialog::stopScreen()
{
    TRACE("SCREEN_SHARE stop begin");
    m_pScreenCapture->slot_stop();

    if (auto* enc = m_pScreenCapture->encoder()) {
        QMetaObject::invokeMethod(enc, "slot_flush", Qt::BlockingQueuedConnection);
    }

    m_pMainRenderer->slot_clear();
    if (!m_isCameraOn) m_pPipRenderer->setVisible(false);

    m_isScreenOn = false;
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->pb_screenShare->setStyleSheet(btnGray);

    TRACE("SCREEN_SHARE emitting empty STREAM_SCREEN frame");
    QMetaObject::invokeMethod(this, [this]() {
        Q_EMIT sig_videoFrame(QByteArray(), STREAM_SCREEN);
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

void MeetingDialog::on_pb_exit_clicked()
{
    m_pTimer->stop();
    if (StatsCollector::isEnabled()) StatsCollector::instance()->stop();

    if (m_pMediaRecorder->isRecording()) {
        m_pMediaRecorder->stop();
        m_pRecordTimer->stop();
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
        m_pMediaRecorder->stop();
        m_pRecordTimer->stop();
        ui->lb_recordTimer->setText("");
        ui->pb_record->setText(QString::fromUtf8("开始录制"));
        ui->pb_record->setStyleSheet(btnGray);
    } else {
        QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        QString filePath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                           + "/records/recording_" + timestamp + ".mp4";
        int recW, recH, recFps;
        if (m_isScreenOn) {
            recW = SCREEN_WIDTH; recH = SCREEN_HEIGHT; recFps = SCREEN_FRAME_RATE;
        } else {
            recW = CameraCapture::IMAGE_WIDTH; recH = CameraCapture::IMAGE_HEIGHT; recFps = CAMERA_FRAME_RATE;
        }
        m_pMediaRecorder->start(filePath, recW, recH, recFps);
        m_remoteAudioBufs.clear();

        m_recordSec = 0;
        ui->lb_recordTimer->setText("00:00");
        m_pRecordTimer->start(1000);

        ui->pb_record->setText(QString::fromUtf8("停止录制"));
        ui->pb_record->setStyleSheet(
            "QPushButton { background: #FF4D4F; color: white; border-radius: 8px; font-size: 14px;"
            "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
            "QPushButton:hover { background: #FF7875; }");
    }
}

void MeetingDialog::on_pb_playRecording_clicked()
{
    QString recordsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                         + "/records/";
    RecordingFilesDialog dlg(recordsDir, this);
    dlg.exec();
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
    item->setSizeHint(QSize(0, 44));

    QWidget* memberWidget = new QWidget();
    QVBoxLayout* outerLayout = new QVBoxLayout(memberWidget);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->addStretch();

    QHBoxLayout* innerLayout = new QHBoxLayout();
    innerLayout->setContentsMargins(8, 0, 8, 0);
    innerLayout->setSpacing(12);

    QLabel* avatar = new QLabel(memberWidget);
    avatar->setFixedSize(32, 32);
    avatar->setAlignment(Qt::AlignCenter);
    QString firstChar = userName.isEmpty() ? QString("?") : QString(userName.at(0));
    QString avatarText = isCreator ? QString::fromUtf8("\U0001F451") : firstChar;
    avatar->setText(avatarText);
    if (isCreator) {
        avatar->setStyleSheet(
            "background: #FFD700; color: white; border-radius: 16px;"
            "font-size: 16px; font-weight: bold; font-family: Microsoft YaHei;");
    } else {
        avatar->setStyleSheet(
            "background: #1677FF; color: white; border-radius: 16px;"
            "font-size: 14px; font-weight: bold; font-family: Microsoft YaHei;");
    }

    QLabel* nameLabel = new QLabel(userName, memberWidget);
    nameLabel->setStyleSheet("font-size: 14px; color: #333; font-family: Microsoft YaHei;");

    innerLayout->addWidget(avatar);
    innerLayout->addWidget(nameLabel);
    innerLayout->addStretch();
    outerLayout->addLayout(innerLayout);
    outerLayout->addStretch();

    ui->lw_memberList->setItemWidget(item, memberWidget);
    m_mapUserIdToItem[userId] = item;
    m_mapMemberIsCreator[userId] = isCreator;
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

    if (m_pMainRenderer) m_pMainRenderer->slot_clear();
    m_hasRemoteScreen = false;
    if (m_pScreenDecoder)
        QMetaObject::invokeMethod(m_pScreenDecoder.get(), "slot_reset", Qt::QueuedConnection);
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
    m_pendingFrames.clear();
    m_pendingCameraImg = QImage();
    m_pPipRenderer->setVisible(false);
    if (!m_hasRemoteScreen && m_pMainRenderer)
        m_pMainRenderer->slot_clear();

    if (m_pCameraDecoder) {
        QMetaObject::invokeMethod(m_pCameraDecoder.get(), "slot_reset", Qt::BlockingQueuedConnection);
    }

    m_pendingCameraImg = QImage();
    if (!m_hasRemoteScreen && m_pMainRenderer)
        m_pMainRenderer->slot_clear();

    // 排空待处理事件后再清一次，吸收 slot_reset 前已发射的残留 sig_decodedFrame
    QMetaObject::invokeMethod(this, [this]() {
        m_pendingCameraImg = QImage();
        if (!m_hasRemoteScreen && m_pMainRenderer)
            m_pMainRenderer->slot_clear();
    }, Qt::QueuedConnection);

    TRACE("VIDEO clearRemoteCameraVideo DONE");
}

void MeetingDialog::clearRemoteScreenVideo()
{
    TRACE("VIDEO clearRemoteScreenVideo begin");

    if (m_pScreenDecoder) {
        QMetaObject::invokeMethod(m_pScreenDecoder.get(), "slot_reset",
                                  Qt::BlockingQueuedConnection);
    }

    m_hasRemoteScreen = false;
    m_pendingScreenImg = QImage();
    if (m_pMainRenderer) m_pMainRenderer->slot_clear();
    m_remoteScreenStopped = true;

    // 排空待处理事件后再清一次，吸收 reset 前已发射的残留屏幕帧
    QMetaObject::invokeMethod(this, [this]() {
        m_pendingScreenImg = QImage();
        if (m_pMainRenderer) m_pMainRenderer->slot_clear();
    }, Qt::QueuedConnection);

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

void MeetingDialog::slot_renderTick()
{
    qint64 now = m_renderClock.elapsed();

    // 摄像头暂存帧：距上次渲染 ≥40ms(25fps) 则释放
    if (!m_pendingCameraImg.isNull() && (now - m_lastCameraRenderMs) >= CAMERA_FRAME_INTERVAL_MS) {
        m_lastCameraRenderMs = now;
        QImage frame = m_pendingCameraImg;
        m_pendingCameraImg = QImage();
        if (m_hasRemoteScreen) {
            m_pPipRenderer->setVisible(true);
            m_pPipRenderer->slot_setFrame(frame);
            updateVideoLayout();
        } else {
            m_pPipRenderer->setVisible(false);
            m_pMainRenderer->slot_setFrame(frame);
            recordVideoFrame(frame);
        }
    }

    // 屏幕暂存帧
    if (!m_pendingScreenImg.isNull() && (now - m_lastScreenRenderMs) >= SCREEN_FRAME_INTERVAL_MS) {
        m_lastScreenRenderMs = now;
        QImage frame = m_pendingScreenImg;
        m_pendingScreenImg = QImage();
        m_pMainRenderer->slot_setFrame(frame);
        recordVideoFrame(frame, true);
    }
}

bool MeetingDialog::eventFilter(QObject* obj, QEvent* event)
{
    if (event->type() == QEvent::MouseButtonDblClick) {
        m_isSidebarVisible = !m_isSidebarVisible;
        ui->wdg_sidebar->setVisible(m_isSidebarVisible);
        return true;
    }
    if (obj == ui->wdg_videoArea && event->type() == QEvent::Resize) {
        updateVideoLayout();
    }
    return QWidget::eventFilter(obj, event);
}

void MeetingDialog::updateVideoLayout()
{
    if (!m_pPipRenderer || !ui->wdg_videoArea) return;
    int margin = 10;
    int x = ui->wdg_videoArea->width() - m_pPipRenderer->width() - margin;
    int y = margin;
    m_pPipRenderer->move(x, y);
    m_pPipRenderer->raise();
}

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

void MeetingDialog::recordVideoFrame(QImage img, bool isScreenSource)
{
    if (m_isScreenOn != isScreenSource) return;
    if (m_pMediaRecorder->isRecording())
        m_pMediaRecorder->pushVideo(img);
}

// =========================================================================
// 音视频同步 & 管线初始化
// =========================================================================

void MeetingDialog::requestCameraKeyFrame()
{
    if (m_pCameraCapture) {
        QMetaObject::invokeMethod(m_pCameraCapture.get(), "slot_requestKeyFrame", Qt::QueuedConnection);
    }
}

void MeetingDialog::requestScreenKeyFrame()
{
    if (m_pScreenCapture) {
        QMetaObject::invokeMethod(m_pScreenCapture.get(), "slot_requestKeyFrame", Qt::QueuedConnection);
    }
}

void MeetingDialog::setCameraBitrate(int bitrate)
{
    if (m_pCameraCapture) m_pCameraCapture->setBitrate(bitrate);
}

void MeetingDialog::setScreenBitrate(int bitrate)
{
    if (m_pScreenCapture) m_pScreenCapture->setBitrate(bitrate);
}

void MeetingDialog::setSessionClock(QElapsedTimer* pClock)
{
    m_pSessionClock = pClock;
    if (m_pAudioCapture)    m_pAudioCapture->setCaptureClock(audioCapturePtr(), pClock);
    if (m_pCameraCapture)       m_pCameraCapture->setCaptureClock(cameraCapturePtr(), pClock);
    if (m_pScreenCapture)     m_pScreenCapture->setCaptureClock(screenCapturePtr(), pClock);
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
    ui->cb_funnyPic->setCurrentIndex(0);
    m_remoteAudioBufs.clear();

    initAudioPipe();
    initCameraPipe();
    initMeetingLayout();

    if (StatsCollector::isEnabled()) {
        QString path = QString("C:/temp/stats_%1_%2.jsonl")
            .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"))
            .arg(QCoreApplication::applicationPid());
        StatsCollector::instance()->start(path);
    }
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

    m_pAudioCapture = make_unique<AudioCapture>(this);
    m_pAudioPlayer = make_unique<AudioPlayback>(this);
    m_pAudioPlayer->start();
    m_pAudioEncoder = make_unique<OpusEnc>(this);

    if (m_pAudioDSP) m_pAudioDSP.reset();
    m_pAudioDSP = make_unique<AudioDSP>(this);
    if (m_pAudioDSP->init(48000, 960)) {
        m_pAudioCapture->setAudioDSP(m_pAudioDSP.get());
        m_pAudioPlayer->setAudioDSP(m_pAudioDSP.get());
        qDebug() << "[MEETING] AudioDSP 已启用: AEC + 降噪 + 残余回声抑制 + AGC（保守参数）";
    } else {
        qWarning() << "[MEETING] AudioDSP 初始化失败，回退到原始音频";
        m_pAudioDSP.reset();
    }

    connect(m_pAudioCapture.get(), &AudioCapture::sig_sendAudioFrame,
            m_pAudioEncoder.get(), &OpusEnc::slot_encode);
    connect(m_pAudioEncoder.get(), &OpusEnc::sig_encodedData, this,
            [this](QByteArray data) {
        if (!m_isSelfOff) Q_EMIT sig_meetingAudio(data);
    });

    connect(m_pAudioCapture.get(), &AudioCapture::sig_sendAudioFrame,
            this, &MeetingDialog::mixAudioFrames);
    if (m_pAudioPlayer) {
        connect(m_pAudioPlayer.get(), &AudioPlayback::sig_remotePcmForMix, this,
                [this](QByteArray data, unsigned int ssrc, qint64 /*captureMs*/) {
            auto& buf = m_remoteAudioBufs[ssrc];
            buf.pcm = data;
            buf.lastUpdateMs = m_pSessionClock ? m_pSessionClock->elapsed() : 0;
        });
    }

    m_pAudioCapture->start();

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
        QMetaObject::invokeMethod(m_pCameraCapture.get(), "slot_close", Qt::BlockingQueuedConnection);
        m_pCameraCapture.reset();
    }
    if (m_pScreenCapture) {
        m_pScreenCapture->closeAll(3000);
        m_pScreenCapture.reset();
    }
    m_pCameraDecoder.reset();
    m_pScreenDecoder.reset();
    m_pMainRenderer.reset();
    m_pPipRenderer.reset();

    m_pCameraCapture = make_unique<CameraCapture>(nullptr);
    m_pScreenCapture = make_unique<ScreenCapture>(nullptr);
    m_pCameraDecoder = make_unique<VideoDec>(nullptr);
    m_pScreenDecoder = make_unique<VideoDec>(nullptr);
    m_hasRemoteScreen = false;
    m_remoteScreenStopped = false;
    m_pMainRenderer = make_unique<OpenGLRenderer>(ui->wdg_videoArea);
    m_pPipRenderer = make_unique<OpenGLRenderer>(ui->wdg_videoArea);

    // 远端摄像头解码 → 音频同步 → 节拍器统一渲染
    connect(m_pCameraDecoder.get(), &VideoDec::sig_decodedFrame, this,
            [this](QImage img, qint64 captureMs) {
        if (!syncCameraFrame(img, captureMs)) return;
        m_pendingCameraImg = img;
    });

    // 远端屏幕共享解码
    connect(m_pScreenDecoder.get(), &VideoDec::sig_decodedFrame, this,
            [this](QImage img, qint64 captureMs) {
        if (m_remoteScreenStopped) m_remoteScreenStopped = false;
        if (!syncScreenFrame(captureMs)) return;
        qint64 now = m_renderClock.elapsed();
        if (m_lastScreenRenderMs > 0 && (now - m_lastScreenRenderMs) < SCREEN_FRAME_INTERVAL_MS) {
            m_pendingScreenImg = img;
            return;
        }
        m_lastScreenRenderMs = now;
        m_pendingScreenImg = QImage();
        if (!m_hasRemoteScreen) {
            m_pPipRenderer->setVisible(true);
            m_pPipRenderer->raise();
            m_hasRemoteScreen = true;
        }
        m_pMainRenderer->slot_setFrame(img);
        recordVideoFrame(img, true);
    });

    m_isCameraOn = false;
    m_isScreenOn = false;
    m_isSelfOff = true;
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->wdg_videoArea->setVisible(true);
    m_pPipRenderer->setVisible(false);

    // 视频帧路由 → 网络发送
    connect(m_pCameraCapture.get(), &CameraCapture::sig_videoFrame, this,
            [this](QByteArray data) { Q_EMIT sig_videoFrame(data, STREAM_CAMERA); });
    connect(m_pScreenCapture.get(), &ScreenCapture::sig_videoFrame, this,
            [this](QByteArray data) { Q_EMIT sig_videoFrame(data, STREAM_SCREEN); });

    // 屏幕共享本地预览 → 主视频区
    connect(m_pScreenCapture.get(), &ScreenCapture::sig_localPreviewFrame,
            m_pMainRenderer.get(), &OpenGLRenderer::slot_setFrame);
    connect(m_pScreenCapture.get(), &ScreenCapture::sig_localPreviewFrame, this,
            [this](QImage img) { recordVideoFrame(img, true); });

    // 本地摄像头预览 → 画中画
    connect(m_pCameraCapture.get(), &CameraCapture::sig_localPreviewFrame,
            m_pPipRenderer.get(), &OpenGLRenderer::slot_setFrame);
    connect(m_pCameraCapture.get(), &CameraCapture::sig_localPreviewFrame, this,
            [this](QImage img) {
        qint64 now = m_renderClock.elapsed();
        if (now - m_lastLocalRecMs < 38) return;
        m_lastLocalRecMs = now;
        bool hasRemoteVideo = !m_pendingCameraImg.isNull() || m_hasRemoteScreen;
        if (!hasRemoteVideo) recordVideoFrame(img, false);
    });

    if (StatsCollector::isEnabled()) {
        connect(this, &MeetingDialog::sig_videoFrame,
                StatsCollector::instance(), &StatsCollector::countSentVideo);
        connect(m_pCameraDecoder.get(), &VideoDec::sig_decodedFrame,
                StatsCollector::instance(), &StatsCollector::countCameraFrame);
        connect(m_pScreenDecoder.get(), &VideoDec::sig_decodedFrame,
                StatsCollector::instance(), &StatsCollector::countScreenFrame);
    }
}

// ---- 布局初始化 ----

void MeetingDialog::initMeetingLayout()
{
    QHBoxLayout* videoLayout = ui->wdg_videoArea->findChild<QHBoxLayout*>("videoLayout");
    videoLayout->addWidget(m_pMainRenderer.get());

    m_pPipRenderer->setParent(ui->wdg_videoArea);
    m_pPipRenderer->setFixedSize(160, 120);
    m_pPipRenderer->raise();
    m_pPipRenderer->setVisible(false);

    QString recordsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/records/";
    QDir().mkpath(recordsDir);

    if (ui->pb_endMeeting) ui->pb_endMeeting->setVisible(m_isCreator);

    ui->wdg_videoArea->installEventFilter(this);
    m_pMainRenderer->installEventFilter(this);
    m_pPipRenderer->installEventFilter(this);

    m_pTimer->start(1000);

    m_renderTimer = new QTimer(this);
    connect(m_renderTimer, &QTimer::timeout, this, &MeetingDialog::slot_renderTick);
    m_renderTimer->start(33);
    m_renderClock.start();
}

// =========================================================================
// 音视频同步 — 音频主时钟
// =========================================================================

static bool audioSyncDiff(RtcpManager* pRtcp, unsigned int audioSsrc, unsigned int videoSsrc,
                           qint64 captureMs, qint64 audioPlayTime, qint64 bufferMs,
                           qint64& offset, qint64& minOffset, qint64& maxOffset, int limit)
{
    if (pRtcp && audioSsrc && videoSsrc) {
        qint64 audioArrival = pRtcp->senderToReceiverMs(audioSsrc, audioPlayTime);
        qint64 videoArrival = pRtcp->senderToReceiverMs(videoSsrc, captureMs);
        if (audioArrival >= 0 && videoArrival >= 0) {
            offset    = videoArrival - audioArrival;
            minOffset = -limit;
            maxOffset =  limit;
            return true;
        }
    }
    offset    = captureMs - audioPlayTime;
    minOffset = bufferMs - limit;
    maxOffset = bufferMs + limit;
    return false;
}

bool MeetingDialog::isAudioStalled(qint64 audioPlayTime)
{
    if (audioPlayTime == m_lastAudioPlayTime) {
        if (++m_audioStallFrames >= AUDIO_STALL_MAX) return true;
    } else {
        m_audioStallFrames = 0;
        m_lastAudioPlayTime = audioPlayTime;
    }
    return false;
}

bool MeetingDialog::syncCameraFrame(QImage& img, qint64& captureMs)
{
    if (captureMs == 0) return true;

    qint64 audioPlayTime = audioPlaybackTimeMs();
    if (audioPlayTime == 0) return true;
    if (isAudioStalled(audioPlayTime)) return true;

    qint64 bufferMs = m_pAudioPlayer ? m_pAudioPlayer->bufferTimeMs() : 0;
    qint64 offset, minOffset, maxOffset;
    audioSyncDiff(m_pRtcpManager, m_remoteAudioSsrc, m_remoteCameraSsrc,
                  captureMs, audioPlayTime, bufferMs, offset, minOffset, maxOffset, SYNC_WINDOW_CAMERA_MS);

    // 暂存超时 → 强制渲染
    if (!m_pendingFrames.empty() && m_pSessionClock) {
        auto& front = m_pendingFrames.front();
        if (m_pSessionClock->elapsed() - front.queueTimeMs > PENDING_TIMEOUT_MS) {
            img = front.img;
            captureMs = front.captureMs;
            m_pendingFrames.pop_front();
            return true;
        }
    }

    // 暂存帧进入窗口 → 出队渲染
    if (!m_pendingFrames.empty()) {
        auto& front = m_pendingFrames.front();
        qint64 frameOffset, frameMin, frameMax;
        audioSyncDiff(m_pRtcpManager, m_remoteAudioSsrc, m_remoteCameraSsrc,
                      front.captureMs, audioPlayTime, bufferMs, frameOffset, frameMin, frameMax, SYNC_WINDOW_CAMERA_MS);
        if (frameOffset >= frameMin && frameOffset <= frameMax) {
            img = front.img;
            captureMs = front.captureMs;
            m_pendingFrames.pop_front();
            return true;
        }
    }

    // 当前帧在窗口内
    if (offset >= minOffset && offset <= maxOffset) {
        m_pendingFrames.clear();
        return true;
    }

    // 超前 → 暂存
    if (offset > maxOffset) {
        while (m_pendingFrames.size() >= MAX_PENDING_FRAMES)
            m_pendingFrames.pop_front();
        PendingFrame hf;
        hf.img = img;
        hf.captureMs = captureMs;
        hf.queueTimeMs = m_pSessionClock ? m_pSessionClock->elapsed() : 0;
        m_pendingFrames.push_back(hf);
        return false;
    }

    // 落后 → 丢弃
    return false;
}

bool MeetingDialog::syncScreenFrame(qint64 captureMs)
{
    if (captureMs == 0) return true;

    qint64 audioPlayTime = audioPlaybackTimeMs();
    if (audioPlayTime == 0) return true;
    if (isAudioStalled(audioPlayTime)) return true;

    qint64 bufferMs = m_pAudioPlayer ? m_pAudioPlayer->bufferTimeMs() : 0;
    qint64 offset, minOffset, maxOffset;
    audioSyncDiff(m_pRtcpManager, m_remoteAudioSsrc, m_remoteScreenSsrc,
                  captureMs, audioPlayTime, bufferMs, offset, minOffset, maxOffset, SYNC_WINDOW_SCREEN_MS);

    return offset >= minOffset && offset <= maxOffset;
}
