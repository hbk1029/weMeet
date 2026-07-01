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
            [this](const QString &) { appendSystemMsg(QString::fromUtf8("开始录制")); });
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingStop, this,
            [this](const QString &) { appendSystemMsg(QString::fromUtf8("录制已停止")); });
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingError, this,
            [this](const QString &err) { appendSystemMsg(QString::fromUtf8("录制错误: ") + err); });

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
    if (m_renderTimer)  m_renderTimer->stop();
    if (m_pRecordTimer) m_pRecordTimer->stop();
    if (m_pFrameTimer)   m_pFrameTimer->stop();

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
    m_isCameraOn = true;
    createLocalCard();
    ui->pb_camera->setText(QString::fromUtf8("关闭摄像头"));
}

void MeetingDialog::stopCamera()
{
    QMetaObject::invokeMethod(m_pCameraCapture.get(), "slot_close", Qt::BlockingQueuedConnection);

    m_pendingFrames.clear();
    m_pMainRenderer->slot_clear();
    destroyLocalCard();

    m_isCameraOn = false;
    m_localFrame = QImage();
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));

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

    m_isScreenOn = false;
    m_screenFrame = QImage();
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
        m_pMediaRecorder->stop();
        m_pRecordTimer->stop();
        m_pFrameTimer->stop();
        ui->lb_recordTimer->setText("");
        ui->pb_record->setText(QString::fromUtf8("开始录制"));
        ui->pb_record->setStyleSheet(btnGray);
    } else {
        QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        QString filePath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                           + "/records/recording_" + timestamp + ".mp4";
        m_pMediaRecorder->start(filePath, 1280, 720, 25);
        m_remoteAudioBufs.clear();

        m_recordSec = 0;
        ui->lb_recordTimer->setText("00:00");
        m_pRecordTimer->start(1000);
        m_pFrameTimer->start(40);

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
    m_pendingFrames.clear();
    if (!m_hasRemoteScreen && m_pMainRenderer)
        m_pMainRenderer->slot_clear();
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
    // 屏幕+摄像头帧均由各自的 decoder lambda 直接调用 slot_setYuvFrame 渲染
    // 节拍器保留备用（33ms 定时）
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

// YUV420P → RGB32（BT.601 TV 限幅）
static QImage toRgb(const YuvFrame& f, int width, int height)
{
    QImage img(width, height, QImage::Format_RGB32);
    const uchar* Y = (const uchar*)f.y.constData();
    const uchar* U = (const uchar*)f.u.constData();
    const uchar* V = (const uchar*)f.v.constData();

    for (int row = 0; row < height; row++) {
        uint* dst = (uint*)img.scanLine(row);
        int uvRow = row / 2;
        for (int col = 0; col < width; col++) {
            int y = (Y[row * width + col] - 16) * 298;
            int u = U[uvRow * (width / 2) + col / 2] - 128;
            int v = V[uvRow * (width / 2) + col / 2] - 128;

            int r = (y + v * 409 + 128) >> 8;
            int g = (y - u * 100 - v * 208 + 128) >> 8;
            int b = (y + u * 516 + 128) >> 8;

            auto cut = [](int x) { return x < 0 ? 0 : (x > 255 ? 255 : x); };
            dst[col] = 0xFF000000 | (cut(r) << 16) | (cut(g) << 8) | cut(b);
        }
    }
    return img;
}

// 录制：快照拼图 → 送编码（画布 1280×720，视频区布局等比映射）
void MeetingDialog::recordFrame()
{
    if (!m_pMediaRecorder || !m_pMediaRecorder->isRecording()) return;

    const int cw = 1280, ch = 720;
    QSize area = ui->wdg_videoArea->size();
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

    if (m_pAudioDsp) m_pAudioDsp.reset();
    m_pAudioDsp = make_unique<AudioDsp>(this);
    if (m_pAudioDsp->init(48000, 960)) {
        m_pAudioCapture->setAudioDsp(m_pAudioDsp.get());
        m_pAudioPlayer->setAudioDsp(m_pAudioDsp.get());
        qDebug() << "[MEETING] AudioDsp 已启用: AEC + 降噪 + 残余回声抑制 + AGC（保守参数）";
    } else {
        qWarning() << "[MEETING] AudioDsp 初始化失败，回退到原始音频";
        m_pAudioDsp.reset();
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
    destroyAllDecoders();
    m_pScreenDecoder.reset();
    m_pMainRenderer.reset();

    m_pCameraCapture = make_unique<CameraCapture>(nullptr);
    m_pScreenCapture = make_unique<ScreenCapture>(nullptr);
    m_pScreenDecoder = make_unique<VideoDec>(nullptr);
    m_hasRemoteScreen = false;
    m_remoteScreenStopped = false;
    m_pMainRenderer = make_unique<OpenGLRenderer>(ui->wdg_videoArea);

    // 远端屏幕共享解码
    connect(m_pScreenDecoder.get(), &VideoDec::sig_decodedFrame, this,
            [this](YuvFrame frame, int width, int height, qint64 captureMs) {
        if (m_remoteScreenStopped) m_remoteScreenStopped = false;
        if (!syncScreenFrame(captureMs)) {
            TRACE("SCRN_FRAME syncScreenFrame rejected captureMs=%lld", captureMs);
            return;
        }
        qint64 now = m_renderClock.elapsed();
        if (m_lastScreenRenderMs > 0 && (now - m_lastScreenRenderMs) < SCREEN_FRAME_INTERVAL_MS) {
            TRACE("SCRN_FRAME throttled now=%lld last=%lld", now, m_lastScreenRenderMs);
            return;
        }
        m_lastScreenRenderMs = now;
        if (!m_hasRemoteScreen) {
            m_hasRemoteScreen = true;
            TRACE("SCRN_FRAME first frame: %dx%d container=%d",
                  width, height, m_pScreenContainer ? m_pScreenContainer->isVisible() : -1);
        }
        m_pMainRenderer->slot_setFrame(frame, width, height);
        m_screenFrame = toRgb(frame, width, height);
    });

    m_isCameraOn = false;
    m_isScreenOn = false;
    m_isSelfOff = true;
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->wdg_videoArea->setVisible(true);

    // 视频帧路由 → 网络发送
    connect(m_pCameraCapture.get(), &CameraCapture::sig_videoFrame, this,
            [this](QByteArray data) { Q_EMIT sig_videoFrame(data, STREAM_CAMERA); });
    connect(m_pScreenCapture.get(), &ScreenCapture::sig_videoFrame, this,
            [this](QByteArray data) { Q_EMIT sig_videoFrame(data, STREAM_SCREEN); });

    // 屏幕共享本地预览 → 主视频区
    connect(m_pScreenCapture.get(), &ScreenCapture::sig_localPreviewFrame, this,
            [this](QImage img) {
        m_pMainRenderer->slot_setFrame(OpenGLRenderer::fromQImage(img),
                                       img.width(), img.height());
        m_screenFrame = img.copy();
    });

    // 本地摄像头预览 → 永远路由到侧边栏本地卡片
    connect(m_pCameraCapture.get(), &CameraCapture::sig_localPreviewFrame, this,
            [this](QImage img) {
        if (m_pLocalRenderer) {
            m_pLocalRenderer->slot_setFrame(
                OpenGLRenderer::fromQImage(img), img.width(), img.height());
        }
        m_localFrame = img.copy();
    });
    if (StatsCollector::isEnabled()) {
        connect(this, &MeetingDialog::sig_videoFrame,
                StatsCollector::instance(), &StatsCollector::countSentVideo);
        connect(m_pScreenDecoder.get(), &VideoDec::sig_decodedFrame,
                StatsCollector::instance(), &StatsCollector::countScreenFrame);
    }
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

    // ── 画廊网格容器（默认模式，填充整个视频区）──
    m_pGalleryContainer = new QWidget(ui->wdg_videoArea);
    m_pGalleryContainer->setStyleSheet("background: #1A1A2E;");
    m_pGalleryLayout = new QGridLayout(m_pGalleryContainer);
    m_pGalleryLayout->setContentsMargins(8, 8, 8, 8);
    m_pGalleryLayout->setSpacing(6);
    m_pGalleryLayout->setAlignment(Qt::AlignCenter);
    videoAreaLayout->addWidget(m_pGalleryContainer, 1);
    m_pGalleryContainer->setVisible(true);
    m_galleryMode = true;

    // ── 屏幕共享区（屏幕共享时可见，自动吃满剩余宽度）──
    m_pScreenContainer = new QWidget(ui->wdg_videoArea);
    m_pScreenContainer->setVisible(false);
    QVBoxLayout* screenLayout = new QVBoxLayout(m_pScreenContainer);
    screenLayout->setContentsMargins(0, 0, 0, 0);
    screenLayout->addWidget(m_pMainRenderer.get(), 1);
    videoAreaLayout->addWidget(m_pScreenContainer);

    // ── 右侧卡片竖列（固定 120px，主画面模式下可见）──
    m_pCameraScroll = new QScrollArea(ui->wdg_videoArea);
    m_pCameraScroll->setWidgetResizable(true);
    m_pCameraScroll->setFrameShape(QFrame::NoFrame);
    m_pCameraScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_pCameraScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_pCameraScroll->setStyleSheet(
        "QScrollArea { border: none; border-left: 1px solid #2D2D44;"
        "  padding: 0px; background: #1E1E32; }"
        "QScrollArea > QWidget { padding: 0px; margin: 0px; }");
    m_pCameraScroll->setFixedWidth(120);
    m_pCameraScroll->setVisible(false);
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

bool MeetingDialog::syncScreenFrame(qint64 captureMs)
{
    if (captureMs == 0) return true;

    qint64 audioPlayTime = audioPlaybackTimeMs();
    if (audioPlayTime == 0) return true;
    if (isAudioStalled(audioPlayTime)) return true;

    qint64 bufferMs = m_pAudioPlayer ? m_pAudioPlayer->bufferTimeMs() : 0;
    // 取任意活跃的音频 SSRC 作为时钟参考（多人时所有远端音频在同一时钟域）
    unsigned int audioSsrc = 0, screenSsrc = 0;
    if (!m_userAudioSsrc.empty()) audioSsrc = m_userAudioSsrc.begin()->second;
    if (!m_userScreenSsrc.empty()) screenSsrc = m_userScreenSsrc.begin()->second;
    qint64 offset, minOffset, maxOffset;
    audioSyncDiff(m_pRtcpManager, audioSsrc, screenSsrc,
                  captureMs, audioPlayTime, bufferMs, offset, minOffset, maxOffset, SYNC_WINDOW_SCREEN_MS);

    return offset >= minOffset && offset <= maxOffset;
}

// ---- 多人摄像头：按 userId 创建/销毁解码器+卡片 ----

VideoDec* MeetingDialog::getOrCreateDecoder(int userId, const QString& userName)
{
    auto it = m_userDecoders.find(userId);
    if (it != m_userDecoders.end())
        return it->second.pDecoder;

    MemberDecoderInfo info;

    // 1. 创建解码器
    info.pDecoder = new VideoDec(nullptr);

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

    // 5. 连接解码帧 → 渲染（简版 AV 同步，直通模式）
    int uid = userId;
    connect(info.pDecoder, &VideoDec::sig_decodedFrame, this,
            [this, uid](YuvFrame frame, int width, int height, qint64 captureMs) {
        auto dit = m_userDecoders.find(uid);
        if (dit == m_userDecoders.end()) return;

        // 远端卡片渲染限速（~15fps，避免多路 GPU 过载）
        qint64 now = m_renderClock.elapsed();
        if (now - m_lastCardRender[uid] < CARD_RENDER_INTERVAL_MS) return;
        m_lastCardRender[uid] = now;

        qint64 audioPos = audioPlaybackTimeMs();
        if (captureMs == 0 || audioPos == 0 || isAudioStalled(audioPos)) {
            // 直通
        } else {
            qint64 diff = captureMs - audioPos;
            if (diff < -SYNC_WINDOW_CAMERA_MS) return;  // 落后 → 丢弃
        }

        if (dit->second.pRenderer)
            dit->second.pRenderer->slot_setFrame(frame, width, height);
        m_remoteFrames[uid] = toRgb(frame, width, height);
    });

    // 6. StatsCollector
    if (StatsCollector::isEnabled()) {
        connect(info.pDecoder, &VideoDec::sig_decodedFrame,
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

    // 排空解码器
    QMetaObject::invokeMethod(it->second.pDecoder, "slot_reset",
                              Qt::BlockingQueuedConnection);
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);

    delete it->second.pDecoder;
    it->second.pDecoder = nullptr;
    m_remoteFrames.erase(userId);

    // 移除卡片
    removeCardFromLayout(it->second.pCard);
    it->second.pCard = nullptr;

    m_userDecoders.erase(it);
    TRACE("VIDEO destroyed decoder for userId=%d", userId);
}

void MeetingDialog::destroyAllDecoders()
{
    for (auto& pair : m_userDecoders) {
        if (pair.second.pDecoder) {
            QMetaObject::invokeMethod(pair.second.pDecoder, "slot_reset",
                                      Qt::BlockingQueuedConnection);
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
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
}

void MeetingDialog::addCardToLayout(QWidget* card)
{
    m_pCardLayout->addWidget(card);
}

void MeetingDialog::removeCardFromLayout(QWidget* card)
{
    for (int i = 0; i < m_pCardLayout->count(); i++) {
        if (m_pCardLayout->itemAt(i)->widget() == card) {
            QLayoutItem* taken = m_pCardLayout->takeAt(i);
            delete taken;
            card->deleteLater();
            return;
        }
    }
    // 未在布局中找到，直接销毁
    card->deleteLater();
}

void MeetingDialog::createLocalCard()
{
    if (m_pLocalCard) return;  // 已存在，不重复创建

    // 卡片 112×104（112×84 严格4:3渲染区 + 20px标签），深色圆角背景
    m_pLocalCard = new QWidget(m_pCardContainer);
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
    // 把卡片从侧边栏迁到画廊网格
    if (m_pLocalCard) {
        m_pCardLayout->removeWidget(m_pLocalCard);
        m_pGalleryLayout->addWidget(m_pLocalCard, 0, 0, Qt::AlignCenter);
    }
    int col = m_pLocalCard ? 1 : 0;
    for (auto& kv : m_userDecoders) {
        if (kv.second.pCard) {
            m_pCardLayout->removeWidget(kv.second.pCard);
            int c = col % 3;
            int r = col / 3;
            m_pGalleryLayout->addWidget(kv.second.pCard, r, c, Qt::AlignCenter);
            col++;
        }
    }
    m_pGalleryContainer->setVisible(true);
    m_pScreenContainer->setVisible(false);
    m_pCameraScroll->setVisible(false);
    updateGalleryLayout();
}

void MeetingDialog::switchToMainViewMode()
{
    if (!m_galleryMode) return;
    m_galleryMode = false;
    // 把卡片从画廊迁回侧边栏
    if (m_pLocalCard) {
        m_pGalleryLayout->removeWidget(m_pLocalCard);
        addCardToLayout(m_pLocalCard);
    }
    for (auto& kv : m_userDecoders) {
        if (kv.second.pCard) {
            m_pGalleryLayout->removeWidget(kv.second.pCard);
            addCardToLayout(kv.second.pCard);
        }
    }
    m_pGalleryContainer->setVisible(false);
    m_pScreenContainer->setVisible(true);
    m_pCameraScroll->setVisible(true);
}

void MeetingDialog::updateGalleryLayout()
{
    if (!m_galleryMode) return;

    // 清空 grid 布局（不 delete 卡片 widget）
    while (m_pGalleryLayout->count() > 0) {
        QLayoutItem* item = m_pGalleryLayout->takeAt(0);
        delete item;  // 只删 spacer/item 包装，不删 widget
    }

    // 收集所有卡片
    struct CardEntry { QWidget* card; };
    QVector<CardEntry> cards;
    if (m_pLocalCard) cards.append({m_pLocalCard});
    for (auto& kv : m_userDecoders)
        if (kv.second.pCard) cards.append({kv.second.pCard});

    int count = cards.size();
    if (count == 0) return;

    // 根据人数计算行列
    int cols = (count <= 2) ? count : 3;
    int rows = (count + cols - 1) / cols;

    int availW = ui->wdg_videoArea->width() - 16;
    int availH = ui->wdg_videoArea->height() - 16;
    int cardW = min((availW - (cols - 1) * 6) / cols, GALLERY_CARD_MAX_W);
    int cardH = min((availH - (rows - 1) * 6) / rows, GALLERY_CARD_MAX_H);

    for (int i = 0; i < cards.size(); i++) {
        int r = i / cols;
        int c = i % cols;
        cards[i].card->setFixedSize(cardW, cardH);
        m_pGalleryLayout->addWidget(cards[i].card, r, c, Qt::AlignCenter);
    }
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

void MeetingDialog::adjustBitrateForMemberCount()
{
    int count = static_cast<int>(m_mapUserIdToItem.size()) + 1;  // +1 = self
    auto setCamBr = [this](int br) { setCameraBitrate(br); };
    auto setScrBr  = [this](int br) { setScreenBitrate(br); };

    int cameraBr, screenBr;
    if (count <= 3) {
        cameraBr = 3000000;
        screenBr = 4000000;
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
