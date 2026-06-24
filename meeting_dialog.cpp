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
#include <QFileDialog>
#include <QDesktopServices>
#include <QUrl>
#include <QDir>
#include "VideoApi/media_recorder.h"

using namespace std;

MeetingDialog::MeetingDialog(QWidget *parent)
    : QWidget(parent), ui(new Ui::MeetingDialog),
      m_pTimer(nullptr), m_elapsedSec(0), m_meetingId(0), m_isCreator(false),
      m_isVideoOn(false), m_isScreenSharing(false), m_hasRemoteScreen(false),
      m_isMicMuted(false),
      m_pRecordTimer(nullptr), m_recordSec(0),
      m_isSidebarVisible(true),
      m_selectedMemberId(0), m_isMutedByHost(false)
{
    ui->setupUi(this);

    // 结束会议按钮（仅主持人可见）→ .ui 中默认隐藏
    connect(ui->pb_endMeeting, &QPushButton::clicked, this, &MeetingDialog::sig_meetingEnd);

    // 萌拍下拉框 → 已在 .ui 中定义
    ui->cb_funnyPic->setCurrentIndex(0);
    connect(ui->cb_funnyPic, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int index) {
        if (m_pVideoCap) {
            QMetaObject::invokeMethod(m_pVideoCap.get(), "slot_setFunnyPic", Qt::QueuedConnection, Q_ARG(int, index));
            QMetaObject::invokeMethod(m_pVideoCap.get(), "slot_faceDetect", Qt::QueuedConnection, Q_ARG(bool, index != 0));
        }
    });

    //屏幕共享按钮 → 已在 .ui 中定义，auto-connect 通过 on_pb_screenShare_clicked

    //录制/回放按钮 → 已在 .ui 中定义，auto-connect 通过 on_pb_record_clicked / on_pb_playRecording_clicked

    //禁止 pb_send 被 Enter 键触发（避免和 le_input 的 returnPressed 重复）
    ui->pb_send->setAutoDefault(false);

    //计时器
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &MeetingDialog::slot_timerTick);

    // 音视频录制器（独立 Worker 线程，不传 parent 避免 moveToThread 冲突）
    m_pMediaRecorder = std::make_unique<MediaRecorder>(nullptr);
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingStarted, this,
            [this](const QString &) {
        appendSystemMsg(QString::fromUtf8("开始录制"));
    });
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingStopped, this,
            [this](const QString &) {
        appendSystemMsg(QString::fromUtf8("录制已停止"));
    });
    connect(m_pMediaRecorder.get(), &MediaRecorder::sig_recordingError, this,
            [this](const QString &err) {
        appendSystemMsg(QString::fromUtf8("录制错误: ") + err);
    });

    // 录制时长计时器
    m_pRecordTimer = new QTimer(this);
    connect(m_pRecordTimer, &QTimer::timeout, this,
            &MeetingDialog::slot_recordTimerTick);

    //回车发送
    connect(ui->le_input, &QLineEdit::returnPressed, this, &MeetingDialog::on_pb_send_clicked);

    // 成员列表右键菜单
    ui->lw_memberList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->lw_memberList, &QListWidget::customContextMenuRequested,
            this, &MeetingDialog::slot_memberListContextMenu);
}

MeetingDialog::~MeetingDialog()
{
    // 先停录制计时器，避免 tick 触发无意义 UI 更新
    if (m_pRecordTimer) m_pRecordTimer->stop();

    // MediaRecorder 无 parent，需手动清理
    // 使用 BlockingQueuedConnection 确保 Worker 线程完成 drain+close 后才 delete
    if (m_pMediaRecorder) {
        if (m_pMediaRecorder->isRecording()) {
            QMetaObject::invokeMethod(m_pMediaRecorder.get(), "slot_stopRecording",
                                      Qt::BlockingQueuedConnection);
        }
        m_pMediaRecorder.reset();
    }
    delete ui;
}

void MeetingDialog::requestCameraKeyFrame()
{
    if (m_pVideoCap) {
        QMetaObject::invokeMethod(m_pVideoCap.get(), "slot_requestKeyFrame",
                                  Qt::QueuedConnection);
    }
}

void MeetingDialog::requestScreenKeyFrame()
{
    if (m_pScreenShare) {
        QMetaObject::invokeMethod(m_pScreenShare.get(), "slot_requestKeyFrame",
                                  Qt::QueuedConnection);
    }
}

void MeetingDialog::setCameraBitrate(int bitrate)
{
    if (m_pVideoCap) {
        m_pVideoCap->setBitrate(bitrate);
    }
}

void MeetingDialog::setScreenBitrate(int bitrate)
{
    if (m_pScreenShare) {
        m_pScreenShare->setBitrate(bitrate);
    }
}

void MeetingDialog::setSessionClock(QElapsedTimer* pClock)
{
    m_pSessionClock = pClock;
    // 将时钟指针传递给各采集类
    if (m_pAudioCap)    m_pAudioCap->setCaptureClock(audioCapturePtr(), pClock);
    if (m_pVideoCap)       m_pVideoCap->setCaptureClock(cameraCapturePtr(), pClock);
    if (m_pScreenShare)     m_pScreenShare->setCaptureClock(screenCapturePtr(), pClock);
}

qint64 MeetingDialog::audioPlaybackTimeMs() const
{
    if (m_pAudioPlay)
        return m_pAudioPlay->currentPlaybackTimeMs();
    return 0;
}


void MeetingDialog::setUserName(const QString& name)
{
    setWindowTitle(QString::fromUtf8("会议 - %1").arg(name));
}

//设置会议信息
void MeetingDialog::setMeetingInfo(int meetingId, bool isCreator)
{
    m_meetingId = meetingId;
    m_isCreator = isCreator;
    ui->lb_meetingId->setText(QString::number(meetingId));
    ui->lw_memberList->clear();
    m_mapUserIdToItem.clear();
    m_mapMemberIsCreator.clear();
    m_mutedUserIds.clear();
    m_isMutedByHost = false;
    ui->tb_messages->clear();
    m_elapsedSec = 0;
    ui->lb_timer->setText("00:00");
    ui->cb_funnyPic->setCurrentIndex(0);
    m_remoteAudioBufs.clear();

    initAudioPipe();
    initVideoPipe();
    initMeetingLayout();

    if (StatsCollector::isEnabled()) {
        QString path = QString("C:/temp/stats_%1_%2.jsonl")
            .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"))
            .arg(QCoreApplication::applicationPid());
        StatsCollector::instance()->startSession(path);
    }
}

void MeetingDialog::initAudioPipe()
{
    if (m_pAudioPlay) m_pAudioPlay.reset();
    if (m_pAudioCap) {
        m_pAudioCap->stop();
        m_pAudioCap.reset();
    }
    m_pOpusEnc.reset();

    m_pAudioCap = std::make_unique<AudioCapture>(this);
    m_pAudioPlay = std::make_unique<AudioPlayback>(this);
    m_pAudioPlay->start();
    m_pOpusEnc = std::make_unique<OpusEnc>(this);

    if (m_pAudioDSP) m_pAudioDSP.reset();
    m_pAudioDSP = std::make_unique<AudioDSP>(this);
    if (m_pAudioDSP->init(48000, 960)) {
        m_pAudioCap->setAudioDSP(m_pAudioDSP.get());
        m_pAudioPlay->setAudioDSP(m_pAudioDSP.get());
        qDebug() << "[MEETING] AudioDSP 已启用: AEC + 降噪 + 残余回声抑制 + AGC（保守参数）";
    } else {
        qWarning() << "[MEETING] AudioDSP 初始化失败，回退到原始音频";
        m_pAudioDSP.reset();
    }

    connect(m_pAudioCap.get(), &AudioCapture::sig_sendAudioFrame,
            m_pOpusEnc.get(), &OpusEnc::slot_encode);
    // 静音时音频仍录制，但不上报网络
    connect(m_pOpusEnc.get(), &OpusEnc::sig_encodedData, this,
            [this](QByteArray data) {
        if (!m_isMicMuted) Q_EMIT sig_meetingAudio(data);
    });

    connect(m_pAudioCap.get(), &AudioCapture::sig_sendAudioFrame,
            this, &MeetingDialog::mixAudioFrames);
    if (m_pAudioPlay) {
        connect(m_pAudioPlay.get(), &AudioPlayback::sig_remotePcmForMix, this,
                [this](QByteArray data, unsigned int ssrc, qint64 /*captureMs*/) {
            auto& buf = m_remoteAudioBufs[ssrc];
            buf.pcm = data;
            buf.lastUpdateMs = m_pSessionClock ? m_pSessionClock->elapsed() : 0;
        });
    }
    // 入会即开采集（保障录制有音频），静音按钮仅控制网络上报
    m_pAudioCap->start();

    // ──── StatsCollector 接线 ────
    if (StatsCollector::isEnabled()) {
        connect(this, &MeetingDialog::sig_meetingAudio,
                StatsCollector::instance(), &StatsCollector::onAudioSent);
        connect(m_pAudioPlay.get(), &AudioPlayback::sig_remotePcmForMix,
                StatsCollector::instance(), &StatsCollector::onAudioRecv);
    }
}

void MeetingDialog::initVideoPipe()
{
    if (m_pVideoCap) {
        QMetaObject::invokeMethod(m_pVideoCap.get(), "slot_closeCamera", Qt::BlockingQueuedConnection);
        m_pVideoCap.reset();
    }
    if (m_pScreenShare) {
        m_pScreenShare->shutdown(3000);
        m_pScreenShare.reset();
    }
    m_pVideoDec.reset();
    m_pVideoDecScreen.reset();
    m_pVideoWrite.reset();
    m_pVideoWriteLocal.reset();

    m_pVideoCap = std::make_unique<VideoCapture>(nullptr);
    m_pScreenShare = std::make_unique<ScreenShare>(nullptr);
    m_pVideoDec = std::make_unique<VideoDec>(nullptr);
    m_pVideoDecScreen = std::make_unique<VideoDec>(nullptr);
    m_hasRemoteScreen = false;
    m_remoteScreenStopped = false;
    m_pVideoWrite = std::make_unique<OpenGLRender>(ui->wdg_videoArea);
    m_pVideoWriteLocal = std::make_unique<OpenGLRender>(ui->wdg_videoArea);

    // 远端摄像头解码 → 音频同步 → 节拍器统一渲染
    connect(m_pVideoDec.get(), &VideoDec::sig_decodedFrame, this,
            [this](QImage img, qint64 captureMs) {
        if (!syncCameraFrame(img, captureMs)) return;
        m_pendingCameraImg = img;
    });

    // 远端屏幕共享解码 → 音频同步 → 帧间隔控制 → 渲染
    connect(m_pVideoDecScreen.get(), &VideoDec::sig_decodedFrame, this,
            [this](QImage img, qint64 captureMs) {
        if (m_remoteScreenStopped) m_remoteScreenStopped = false;  // 新流首帧解除阻塞
        if (!syncScreenFrame(img, captureMs)) return;
        qint64 now = m_renderClock.elapsed();
        if (m_lastScreenRenderMs > 0 && (now - m_lastScreenRenderMs) < kScreenFrameIntervalMs) {
            m_pendingScreenImg = img;
            return;
        }
        m_lastScreenRenderMs = now;
        m_pendingScreenImg = QImage();
        if (!m_hasRemoteScreen) {
            m_pVideoWriteLocal->setVisible(true);
            m_pVideoWriteLocal->raise();
            m_hasRemoteScreen = true;
        }
        m_pVideoWrite->slot_updateFrame(img);
        recordVideoFrame(img, true);  // 屏幕共享源
    });

    m_isVideoOn = false;
    m_isScreenSharing = false;
    m_isMicMuted = true;
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->wdg_videoArea->setVisible(true);
    m_pVideoWriteLocal->setVisible(false);

    // 视频帧路由 → 网络发送（按 videoSource 分流）
    connect(m_pVideoCap.get(), &VideoCapture::sig_videoFrame, this,
            [this](QByteArray data) { Q_EMIT sig_videoFrame(data, STREAM_CAMERA); });
    connect(m_pScreenShare.get(), &ScreenShare::sig_videoFrame, this,
            [this](QByteArray data) { Q_EMIT sig_videoFrame(data, STREAM_SCREEN); });

    // 屏幕共享本地预览 → 主视频区
    connect(m_pScreenShare.get(), &ScreenShare::sig_localPreviewFrame,
            m_pVideoWrite.get(), &OpenGLRender::slot_updateFrame);
    connect(m_pScreenShare.get(), &ScreenShare::sig_localPreviewFrame, this,
            [this](QImage img) {
        recordVideoFrame(img, true);  // 本地屏幕共享源
    });

    // 本地摄像头预览 → 画中画（QImage 直通，绕过 H.264 色度丢失）
    connect(m_pVideoCap.get(), &VideoCapture::sig_localPreviewFrame,
            m_pVideoWriteLocal.get(), &OpenGLRender::slot_updateFrame);
    // 本地摄像头预览 → 录制器（仅无远端流时启用，限 25fps 防 PTS 冲突）
    connect(m_pVideoCap.get(), &VideoCapture::sig_localPreviewFrame, this,
            [this](QImage img) {
        qint64 now = m_renderClock.elapsed();
        if (now - m_lastLocalRecMs < 38) return;  // ~25fps 节拍
        m_lastLocalRecMs = now;
        // 有远端摄像头或屏幕共享时不录本地预览（远端路径已覆盖）
        bool hasRemoteVideo = !m_pendingCameraImg.isNull() || m_hasRemoteScreen;
        if (!hasRemoteVideo) recordVideoFrame(img, false);
    });

    // ──── StatsCollector 接线 ────
    if (StatsCollector::isEnabled()) {
        connect(this, &MeetingDialog::sig_videoFrame,
                StatsCollector::instance(), &StatsCollector::onVideoSent);
        connect(m_pVideoDec.get(), &VideoDec::sig_decodedFrame,
                StatsCollector::instance(), &StatsCollector::onCameraFrameRecv);
        connect(m_pVideoDecScreen.get(), &VideoDec::sig_decodedFrame,
                StatsCollector::instance(), &StatsCollector::onScreenFrameRecv);
    }

}

void MeetingDialog::initMeetingLayout()
{
    QHBoxLayout* videoLayout = ui->wdg_videoArea->findChild<QHBoxLayout*>("videoLayout");
    videoLayout->addWidget(m_pVideoWrite.get());

    m_pVideoWriteLocal->setParent(ui->wdg_videoArea);
    m_pVideoWriteLocal->setFixedSize(160, 120);
    m_pVideoWriteLocal->raise();
    m_pVideoWriteLocal->setVisible(false);

    QString recordsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/records/";
    QDir().mkpath(recordsDir);

    if (ui->pb_endMeeting) ui->pb_endMeeting->setVisible(m_isCreator);

    ui->wdg_videoArea->installEventFilter(this);
    if (m_pVideoWrite) m_pVideoWrite->installEventFilter(this);
    if (m_pVideoWriteLocal) m_pVideoWriteLocal->installEventFilter(this);

    m_pTimer->start(1000);

    // 渲染节拍器：每 33ms 检查暂存帧是否到释放时间
    m_renderTimer = new QTimer(this);
    connect(m_renderTimer, &QTimer::timeout, this, &MeetingDialog::slot_renderTick);
    m_renderTimer->start(33);
    m_renderClock.start();
}

// ── 音频主时钟同步 ──
// 以音频播放位置为主时钟，视频帧对齐到音频。NTP 映射优先，退化到直接比较。
// 窗口内 → 渲染；超前 → 暂存；落后 → 丢弃。暂存超时 → 强制渲染。
// 音频停滞（丢包排空）→ 直通旁路。

static bool audioSyncDiff(RtcpManager* pRtcp, unsigned int audioSsrc, unsigned int videoSsrc,
                           qint64 captureMs, qint64 audioPos, qint64 bufDelay,
                           qint64& diff, qint64& lo, qint64& hi, int windowMs)
{
    if (pRtcp && audioSsrc && videoSsrc) {
        qint64 audioRcv = pRtcp->senderToReceiverMs(audioSsrc, audioPos);
        qint64 videoRcv = pRtcp->senderToReceiverMs(videoSsrc, captureMs);
        if (audioRcv >= 0 && videoRcv >= 0) {
            diff = videoRcv - audioRcv;
            lo = -windowMs;
            hi =  windowMs;
            return true;
        }
    }
    diff = captureMs - audioPos;
    lo = bufDelay - windowMs;
    hi = bufDelay + windowMs;
    return false;
}

bool MeetingDialog::isAudioStalled(qint64 audioPos)
{
    if (audioPos == m_lastAudioPos) {
        if (++m_audioStallFrames >= kAudioStallMax)
            return true;
    } else {
        m_audioStallFrames = 0;
        m_lastAudioPos = audioPos;
    }
    return false;
}

bool MeetingDialog::syncCameraFrame(QImage& img, qint64& captureMs)
{
    if (captureMs == 0)
        return true;

    qint64 audioPos = audioPlaybackTimeMs();
    if (audioPos == 0)
        return true;

    if (isAudioStalled(audioPos))
        return true;

    qint64 bufDelay = m_pAudioPlay ? m_pAudioPlay->bufferedDelayMs() : 0;
    qint64 diff, lo, hi;
    audioSyncDiff(m_pRtcpManager, m_remoteAudioSsrc, m_remoteCameraSsrc,
                  captureMs, audioPos, bufDelay, diff, lo, hi, kSyncWindowMs);

    // ① 暂存超时 → 强制渲染
    if (!m_heldFrames.empty() && m_pSessionClock) {
        auto& front = m_heldFrames.front();
        if (m_pSessionClock->elapsed() - front.heldSinceMs > kHeldTimeoutMs) {
            img = front.img;
            captureMs = front.captureMs;
            m_heldFrames.pop_front();
            return true;
        }
    }

    // ② 暂存帧进入窗口 → 出队渲染
    if (!m_heldFrames.empty()) {
        auto& front = m_heldFrames.front();
        qint64 fDiff, fLo, fHi;
        audioSyncDiff(m_pRtcpManager, m_remoteAudioSsrc, m_remoteCameraSsrc,
                      front.captureMs, audioPos, bufDelay, fDiff, fLo, fHi, kSyncWindowMs);
        if (fDiff >= fLo && fDiff <= fHi) {
            img = front.img;
            captureMs = front.captureMs;
            m_heldFrames.pop_front();
            return true;
        }
    }

    // ③ 当前帧在窗口内 → 渲染 + 清空暂存
    if (diff >= lo && diff <= hi) {
        m_heldFrames.clear();
        return true;
    }

    // ④ 超前 → 暂存
    if (diff > hi) {
        while (m_heldFrames.size() >= kMaxHeldFrames)
            m_heldFrames.pop_front();
        HeldFrame hf;
        hf.img = img;
        hf.captureMs = captureMs;
        hf.heldSinceMs = m_pSessionClock ? m_pSessionClock->elapsed() : 0;
        m_heldFrames.push_back(hf);
        return false;
    }

    // ⑤ 落后 → 丢弃
    return false;
}

bool MeetingDialog::syncScreenFrame(QImage img, qint64 captureMs)
{
    (void)img;
    if (captureMs == 0) return true;

    qint64 audioPos = audioPlaybackTimeMs();
    if (audioPos == 0) return true;

    if (isAudioStalled(audioPos)) return true;

    qint64 bufDelay = m_pAudioPlay ? m_pAudioPlay->bufferedDelayMs() : 0;
    qint64 diff, lo, hi;
    audioSyncDiff(m_pRtcpManager, m_remoteAudioSsrc, m_remoteScreenSsrc,
                  captureMs, audioPos, bufDelay, diff, lo, hi, kSyncWindowScreenMs);

    return diff >= lo && diff <= hi;
}

// 渲染节拍器：每 33ms 触发，释放到时间的暂存帧
void MeetingDialog::slot_renderTick()
{
    qint64 now = m_renderClock.elapsed();

    // 摄像头暂存帧：距上次渲染 ≥40ms(25fps) 则释放
    if (!m_pendingCameraImg.isNull() && (now - m_lastCameraRenderMs) >= kCameraFrameIntervalMs) {
        m_lastCameraRenderMs = now;
        QImage frame = m_pendingCameraImg;
        m_pendingCameraImg = QImage();
        if (m_hasRemoteScreen) {
            m_pVideoWriteLocal->setVisible(true);
            m_pVideoWriteLocal->slot_updateFrame(frame);
            updateVideoLayout();
        } else {
            m_pVideoWriteLocal->setVisible(false);
            m_pVideoWrite->slot_updateFrame(frame);
            recordVideoFrame(frame);
        }
    }

    // 屏幕暂存帧：距上次渲染 ≥67ms(15fps) 则释放
    if (!m_pendingScreenImg.isNull() && (now - m_lastScreenRenderMs) >= kScreenFrameIntervalMs) {
        m_lastScreenRenderMs = now;
        QImage frame = m_pendingScreenImg;
        m_pendingScreenImg = QImage();
        m_pVideoWrite->slot_updateFrame(frame);
        recordVideoFrame(frame, true);  // 屏幕暂存帧
    }
}

//添加成员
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

    // 头像圆片：主持人金色，普通成员蓝色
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
    //远端视频画面清空（两路解码器）
    if (m_pVideoWrite) m_pVideoWrite->slot_clearFrame();
    m_hasRemoteScreen = false;
    if (m_pVideoDecScreen)
        QMetaObject::invokeMethod(m_pVideoDecScreen.get(), "slot_reset", Qt::QueuedConnection);
}

//清空远端摄像头视频
void MeetingDialog::clearRemoteVideo()
{
    m_heldFrames.clear();
    m_pendingCameraImg = QImage();
    m_pVideoWriteLocal->setVisible(false);
    if (!m_hasRemoteScreen && m_pVideoWrite) {
        m_pVideoWrite->slot_clearFrame();
    }
    // 同步排空解码器（对标 clearRemoteScreenVideo）
    if (m_pVideoDec) {
        QMetaObject::invokeMethod(m_pVideoDec.get(), "slot_reset", Qt::BlockingQueuedConnection);
    }
    // 吸收 reset 前已发射的残留 sig_decodedFrame
    QCoreApplication::processEvents();
    // 残留帧可能已设置 m_pendingCameraImg 并渲染，再次清空
    m_pendingCameraImg = QImage();
    if (!m_hasRemoteScreen && m_pVideoWrite) {
        m_pVideoWrite->slot_clearFrame();
    }
    TRACE("VIDEO clearRemoteVideo DONE");
}
void MeetingDialog::clearRemoteScreenVideo()
{
    TRACE("VIDEO clearRemoteScreenVideo begin m_isScreenSharing=%d", m_isScreenSharing);
    // 1. 同步排空屏幕解码器（阻塞主线程直到解码线程完成 reset）
    //    FFmpeg 操作必须在解码线程执行，所以用 BlockingQueuedConnection
    if (m_pVideoDecScreen) {
        TRACE("VIDEO clearRemoteScreenVideo invoking slot_reset on decoder thread");
        QMetaObject::invokeMethod(m_pVideoDecScreen.get(), "slot_reset",
                                  Qt::BlockingQueuedConnection);
        TRACE("VIDEO clearRemoteScreenVideo slot_reset done");
    }

    // 2. 解码器已完全清空，标记屏幕共享结束
    m_hasRemoteScreen = false;

    // 3. 吸收主线程事件队列中在 reset 之前已发射的残留屏幕帧
    //    屏幕 lambda 会直接渲染到 m_pVideoWrite，必须再次清屏
    TRACE("VIDEO clearRemoteScreenVideo before processEvents");
    QCoreApplication::processEvents();
    TRACE("VIDEO clearRemoteScreenVideo after processEvents");

    // 4. 覆盖残留帧的直接渲染结果
    m_pendingScreenImg = QImage();
    if (m_pVideoWrite) m_pVideoWrite->slot_clearFrame();
    m_hasRemoteScreen = false;
    m_remoteScreenStopped = true;
    TRACE("VIDEO remote screen stream ended, restored single layout");
}

//添加系统消息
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

    if (!isEmpty) {
        cursor.insertBlock(blockFmt, charFmt);
    } else {
        cursor.setBlockFormat(blockFmt);
        cursor.setCharFormat(charFmt);
    }

    cursor.insertText(msg, charFmt);

    QScrollBar* sb = ui->tb_messages->verticalScrollBar();
    if (sb) sb->setValue(sb->maximum());
}

//添加聊天消息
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

    if (!isEmpty) {
        cursor.insertBlock(blockFmt, defaultFmt);
    } else {
        cursor.setBlockFormat(blockFmt);
        cursor.setCharFormat(defaultFmt);
    }

    cursor.insertText(userName, nameFmt);
    cursor.insertText(": " + content, defaultFmt);

    QScrollBar* sb = ui->tb_messages->verticalScrollBar();
    if (sb) sb->setValue(sb->maximum());
}

//发送消息
void MeetingDialog::on_pb_send_clicked()
{
    QString text = ui->le_input->text().trimmed();
    if (text.isEmpty()) return;
    ui->le_input->clear();
    Q_EMIT sig_meetingChat(text);
}

//退出会议
void MeetingDialog::on_pb_exit_clicked()
{
    m_pTimer->stop();
    if (StatsCollector::isEnabled()) StatsCollector::instance()->stopSession();
    // 正在录制则自动停止
    if (m_pMediaRecorder->isRecording()) {
        m_pMediaRecorder->stopRecording();
        m_pRecordTimer->stop();
        ui->lb_recordTimer->setText("");
    }
    ui->pb_record->setText(QString::fromUtf8("开始录制"));
    ui->pb_record->setStyleSheet(
        "QPushButton { background: #E5E6EB; color: #333; border-radius: 8px; font-size: 14px;"
        "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
        "QPushButton:hover { background: #D3D4D9; }");
    Q_EMIT sig_meetingExit();
}

//复制会议号
void MeetingDialog::on_pb_copy_clicked()
{
    QClipboard* clipboard = QApplication::clipboard();
    clipboard->setText(QString::number(m_meetingId));
    ui->pb_copy->setText("已复制");
    QTimer::singleShot(2000, this, [this]() {
        ui->pb_copy->setText("复制");
    });
}

//麦克风
void MeetingDialog::on_pb_microphone_clicked()
{
    // 被主持人禁言时不允许开启麦克风
    if (m_isMutedByHost && m_isMicMuted) {
        return;
    }
    // 采集始终运行（保障录制有音频），按钮仅控制是否发送到网络
    if (m_isMicMuted) {
        ui->pb_microphone->setText(QString::fromUtf8("关闭麦克风"));
        m_isMicMuted = false;
    } else {
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        m_isMicMuted = true;
    }
}

//摄像头
void MeetingDialog::on_pb_camera_clicked()
{
    if (m_isVideoOn) {
        // 跨线程调用：VideoCapture 在 Worker 线程
        QMetaObject::invokeMethod(m_pVideoCap.get(), "slot_closeCamera", Qt::BlockingQueuedConnection);
        // 排空主线程事件队列中残留的编码完成信号（QueuedConnection），
        // 确保所有 UDP RTP 帧先于 TCP 空帧发出，消除跨协议竞态
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        // 若屏幕共享仍在则保持画中画，否则隐藏
        if (!m_isScreenSharing)
            m_pVideoWriteLocal->setVisible(false);
        else
            m_pVideoWriteLocal->slot_clearFrame();  // 清空本地预览残留，远端摄像头帧会重填
        ui->pb_camera->setText(QString::fromUtf8("摄像头"));
        m_isVideoOn = false;
        Q_EMIT sig_videoFrame(QByteArray(), STREAM_CAMERA);
    } else {
        // 不再关屏幕共享，两者可同时使用
        QMetaObject::invokeMethod(m_pVideoCap.get(), "slot_openCamera", Qt::QueuedConnection);
        m_pVideoWriteLocal->setVisible(true);
        updateVideoLayout();  // 画中画定位到右上角
        ui->pb_camera->setText(QString::fromUtf8("关闭摄像头"));
        m_isVideoOn = true;
    }
}

//屏幕共享
void MeetingDialog::on_pb_screenShare_clicked()
{
    if (m_isScreenSharing) {
        TRACE("SCREEN_SHARE stop begin");
        m_pScreenShare->slot_stop();
        // 阻塞等待编码器排空（确保 Worker 线程中所有在编码的帧全部完成）
        if (auto* enc = m_pScreenShare->encoder()) {
            QMetaObject::invokeMethod(enc, "slot_flush", Qt::BlockingQueuedConnection);
        }
        // 排空主线程事件队列中残留的编码完成信号（QueuedConnection），
        // 确保所有 UDP RTP 帧先于 TCP 空帧发出
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        m_pVideoWrite->slot_clearFrame();
        if (!m_isVideoOn) m_pVideoWriteLocal->setVisible(false);
        m_isScreenSharing = false;
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(
            "QPushButton { background: #E5E6EB; color: #333; border-radius: 8px; font-size: 14px;"
            "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
            "QPushButton:hover { background: #D3D4D9; }");
        TRACE("SCREEN_SHARE emitting empty STREAM_SCREEN frame");
        Q_EMIT sig_videoFrame(QByteArray(), STREAM_SCREEN);
        TRACE("SCREEN_SHARE stop done");
    } else {
        m_pVideoWriteLocal->setVisible(m_isVideoOn);
        if (m_isVideoOn) updateVideoLayout();
        // 先改状态再调用，防止重入
        m_isScreenSharing = true;
        m_pScreenShare->slot_start();
        ui->pb_screenShare->setText(QString::fromUtf8("停止共享"));
        ui->pb_screenShare->setStyleSheet(
            "QPushButton { background: #1677FF; color: white; border-radius: 8px; font-size: 14px;"
            "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
            "QPushButton:hover { background: #4096FF; }");
    }
}

//计时器
void MeetingDialog::slot_timerTick()
{
    m_elapsedSec++;
    int min = m_elapsedSec / 60;
    int sec = m_elapsedSec % 60;
    ui->lb_timer->setText(QString("%1:%2")
        .arg(min, 2, 10, QChar('0'))
        .arg(sec, 2, 10, QChar('0')));
}

//录制切换（音视频 MP4 → MediaRecorder）
void MeetingDialog::on_pb_record_clicked()
{
    if (!m_pMediaRecorder) return;

    if (m_pMediaRecorder->isRecording()) {
        m_pMediaRecorder->stopRecording();
        m_pRecordTimer->stop();
        ui->lb_recordTimer->setText("");
        ui->pb_record->setText(QString::fromUtf8("开始录制"));
        ui->pb_record->setStyleSheet(
            "QPushButton { background: #E5E6EB; color: #333; border-radius: 8px; font-size: 14px;"
            "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
            "QPushButton:hover { background: #D3D4D9; }");
    } else {
        QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        QString filePath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                           + "/records/recording_" + timestamp + ".mp4";
        int recW, recH, recFps;
        if (m_isScreenSharing) {
            recW = SCREEN_WIDTH; recH = SCREEN_HEIGHT; recFps = SCREEN_FRAME_RATE;
        } else {
            recW = IMAGE_WIDTH; recH = IMAGE_HEIGHT; recFps = FRAME_RATE;
        }
        m_pMediaRecorder->startRecording(filePath, recW, recH, recFps);
        m_remoteAudioBufs.clear();
        // 录制计时器
        m_recordSec = 0;
        ui->lb_recordTimer->setText("00:00");
        m_pRecordTimer->start(1000);
        // 按钮样式变红
        ui->pb_record->setText(QString::fromUtf8("停止录制"));
        ui->pb_record->setStyleSheet(
            "QPushButton { background: #FF4D4F; color: white; border-radius: 8px; font-size: 14px;"
            "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
            "QPushButton:hover { background: #FF7875; }");
    }
}

//播放录制文件
void MeetingDialog::on_pb_playRecording_clicked()
{
    QString recordsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                         + "/records/";
    RecordingFilesDialog dlg(recordsDir, this);
    dlg.exec();
}

// 录制时长计时器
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

// 音频混合：本地 + 所有远端 → MediaRecorder（信号直连，数据由参数传入）
void MeetingDialog::mixAudioFrames(QByteArray localPcm)
{
    if (!m_pMediaRecorder->isRecording()) return;

    const int frameSize = 1920;
    const int frameSamples = frameSize / 2;

    // 收集有效远端指针 + 超时清理
    const int16_t* remotePtrs[16];
    int remoteCount = 0;
    qint64 now = m_pSessionClock ? m_pSessionClock->elapsed() : 0;
    for (auto it = m_remoteAudioBufs.begin(); it != m_remoteAudioBufs.end(); ) {
        if (now - it->second.lastUpdateMs > kRemoteAudioTimeoutMs)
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

    m_pMediaRecorder->writeAudioFrame(mixed);
}

// 录制视频帧，isScreenSource 区分来源，内部按"共享时录屏幕、否则录摄像头"策略过滤
void MeetingDialog::recordVideoFrame(QImage img, bool isScreenSource)
{
    if (m_isScreenSharing != isScreenSource) return;
    if (m_pMediaRecorder->isRecording())
        m_pMediaRecorder->writeVideoFrame(img);
}

bool MeetingDialog::eventFilter(QObject* obj, QEvent* event)
{
    if (event->type() == QEvent::MouseButtonDblClick) {
        // 双击视频区（含 OpenGL 子控件）切换侧边栏显隐
        m_isSidebarVisible = !m_isSidebarVisible;
        ui->wdg_sidebar->setVisible(m_isSidebarVisible);
        return true;
    }
    if (obj == ui->wdg_videoArea && event->type() == QEvent::Resize) {
        // 画中画随父容器大小变化重新定位到右上角
        updateVideoLayout();
    }
    return QWidget::eventFilter(obj, event);
}

//画中画覆盖层定位：右上角 10px margin
void MeetingDialog::updateVideoLayout()
{
    if (!m_pVideoWriteLocal || !ui->wdg_videoArea) return;
    int margin = 10;
    int x = ui->wdg_videoArea->width() - m_pVideoWriteLocal->width() - margin;
    int y = margin;
    m_pVideoWriteLocal->move(x, y);
    m_pVideoWriteLocal->raise();
}

// ---- 会议管理：成员列表右键菜单 ----
void MeetingDialog::slot_memberListContextMenu(const QPoint& pos)
{
    QListWidgetItem* item = ui->lw_memberList->itemAt(pos);
    if (!item || !m_isCreator) return;  // 仅主持人可操作

    // 查找该 item 对应的 userId
    int userId = -1;
    for (auto& pair : m_mapUserIdToItem) {
        if (pair.second == item) {
            userId = pair.first;
            break;
        }
    }
    if (userId == -1) return;

    // 不能对自己操作
    // 注：Kernel 中的 m_myId 此处不可访问，通过 isCreator 和自身判断
    // 简单策略：如果该成员也是主持人（m_mapMemberIsCreator[userId]==true）则不显示菜单
    if (m_mapMemberIsCreator.count(userId) && m_mapMemberIsCreator[userId]) return;

    m_selectedMemberId = userId;

    QMenu menu(this);
    menu.setStyleSheet(
        QString(kMenuBase) + " font-size: 14px; font-family: Microsoft YaHei; }"
        "QMenu::item { padding: 8px 24px; border-radius: 4px; }"
        "QMenu::item:selected { background: #F0F2F5; }");

    QAction* kickAction = menu.addAction(QString::fromUtf8("踢出会议"));
    connect(kickAction, &QAction::triggered, this, &MeetingDialog::slot_kickAction);

    bool isMuted = m_mutedUserIds.count(userId) > 0;
    QAction* muteAction = menu.addAction(isMuted
        ? QString::fromUtf8("解除禁言")
        : QString::fromUtf8("禁言"));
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

// 设置成员的禁言标识（更新成员项 UI）
void MeetingDialog::setMemberMuted(int userId, bool muted)
{
    if (muted) {
        m_mutedUserIds.insert(userId);
    } else {
        m_mutedUserIds.erase(userId);
    }

    // 更新成员列表项显示
    if (m_mapUserIdToItem.count(userId) == 0) return;
    QListWidgetItem* item = m_mapUserIdToItem[userId];
    QWidget* w = ui->lw_memberList->itemWidget(item);
    if (!w) return;

    // 查找 nameLabel 并追加/移除禁言标记
    QList<QLabel*> labels = w->findChildren<QLabel*>();
    for (QLabel* label : labels) {
        // 通过样式判断是否是 nameLabel（非 avatar）
        if (label->styleSheet().contains("color: #333") ||
            label->styleSheet().contains("color: #999")) {
            // 获取原始用户名：移除已有的 🔇 后缀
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

// 被主持人禁言/解除：控制麦克风 + 输入框
void MeetingDialog::setMutedByHost(bool muted)
{
    TRACE("MEETING_UI setMutedByHost muted=%d", muted);
    m_isMutedByHost = muted;
    if (muted) {
        // 强制静音（采集继续保录制），锁定按钮
        m_isMicMuted = true;
        ui->pb_microphone->setText(QString::fromUtf8("麦克风(已被禁言)"));
        ui->pb_microphone->setEnabled(false);
        // 禁用聊天输入
        ui->le_input->setEnabled(false);
        ui->le_input->setPlaceholderText(QString::fromUtf8("已被主持人禁言"));
        ui->pb_send->setEnabled(false);
    } else {
        ui->pb_microphone->setEnabled(true);
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        // 恢复聊天输入
        ui->le_input->setEnabled(true);
        ui->le_input->setPlaceholderText(QString::fromUtf8("输入消息..."));
        ui->pb_send->setEnabled(true);
    }
}
