#include "meetingdialog.h"
#include "ui_meetingdialog.h"
#include "Net/def.h"
#include "tracelog.h"
#include <QClipboard>
#include <QCoreApplication>
#include <QApplication>
#include <QScrollBar>
#include <QHBoxLayout>
#include <QFile>
#include <QTextStream>
#include <QDateTime>
#include <QTextCursor>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QComboBox>
#include <QFileDialog>
#include <QDesktopServices>
#include <QUrl>
#include <QDir>
#include "VideoApi/h264_encoder.h"
#include "VideoApi/media_recorder.h"
#include <QMouseEvent>

MeetingDialog::MeetingDialog(QWidget *parent)
    : QWidget(parent), ui(new Ui::MeetingDialog),
      m_pTimer(nullptr), m_elapsedSec(0), m_meetingId(0), m_isCreator(false),
#ifdef USE_SDL2
      m_pSDLAudioRead(nullptr), m_pSDLAudioWrite(nullptr), m_pOpusEncoder(nullptr),
#else
      m_pAudioRead(nullptr), m_pAudioWrite(nullptr),
#endif
      m_pVideoRead(nullptr), m_pVideoWrite(nullptr), m_pVideoWriteLocal(nullptr),
      m_pVideoDecoder(nullptr), m_pVideoDecoderScreen(nullptr), m_pScreenShare(nullptr),
      m_isVideoOn(false), m_isScreenSharing(false), m_hasRemoteScreen(false),
      m_isMicMuted(false),
      m_pMediaRecorder(nullptr),
      m_pRecordTimer(nullptr), m_recordSec(0),
      m_hasLocalAudio(false), m_hasRemoteAudio(false),
      m_pAudioDSP(nullptr), m_isSidebarVisible(true),
      m_selectedMemberId(0), m_isMutedByHost(false)
{
    ui->setupUi(this);

    // 结束会议按钮（仅主持人可见）→ .ui 中默认隐藏
    connect(ui->pb_endMeeting, &QPushButton::clicked, this, &MeetingDialog::sig_meetingEnd);

    // 萌拍下拉框 → 已在 .ui 中定义
    ui->cb_funnyPic->setCurrentIndex(0);
    connect(ui->cb_funnyPic, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int index) {
        if (m_pVideoRead) {
            QMetaObject::invokeMethod(m_pVideoRead, "slot_setFunnyPic", Qt::QueuedConnection, Q_ARG(int, index));
            QMetaObject::invokeMethod(m_pVideoRead, "slot_setFaceDetect", Qt::QueuedConnection, Q_ARG(bool, index != 0));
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
    m_pMediaRecorder = new MediaRecorder(nullptr);
    connect(m_pMediaRecorder, &MediaRecorder::sig_recordingStarted, this,
            [this](const QString &) {
        appendSystemMsg(QString::fromUtf8("开始录制"));
    });
    connect(m_pMediaRecorder, &MediaRecorder::sig_recordingStopped, this,
            [this](const QString &) {
        appendSystemMsg(QString::fromUtf8("录制已停止"));
    });
    connect(m_pMediaRecorder, &MediaRecorder::sig_recordingError, this,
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
            QMetaObject::invokeMethod(m_pMediaRecorder, "slot_stopRecording",
                                      Qt::BlockingQueuedConnection);
        }
        delete m_pMediaRecorder;
        m_pMediaRecorder = nullptr;
    }
    delete ui;
}

void MeetingDialog::requestCameraKeyFrame()
{
    if (m_pVideoRead) {
        QMetaObject::invokeMethod(m_pVideoRead, "slot_requestCameraKeyFrame",
                                  Qt::QueuedConnection);
    }
}

void MeetingDialog::requestScreenKeyFrame()
{
    if (m_pScreenShare) {
        QMetaObject::invokeMethod(m_pScreenShare, "slot_requestKeyFrame",
                                  Qt::QueuedConnection);
    }
}

void MeetingDialog::setCameraBitrate(int bitrate)
{
    if (m_pVideoRead) {
        m_pVideoRead->setBitrate(bitrate);
    }
}

void MeetingDialog::setScreenBitrate(int bitrate)
{
    if (m_pScreenShare) {
        m_pScreenShare->setBitrate(bitrate);
    }
}

void MeetingDialog::bindNetBackpressure(std::atomic<int>* pDepth)
{
    if (m_pScreenShare && pDepth) {
        m_pScreenShare->setNetBackpressure(pDepth);
    }
}

void MeetingDialog::setSessionClock(QElapsedTimer* pClock)
{
    m_pSessionClock = pClock;
    // 将时钟指针传递给各采集类
    if (m_pSDLAudioRead)    m_pSDLAudioRead->setCaptureClock(audioCapturePtr(), pClock);
    if (m_pVideoRead)       m_pVideoRead->setCaptureClock(cameraCapturePtr(), pClock);
    if (m_pScreenShare)     m_pScreenShare->setCaptureClock(screenCapturePtr(), pClock);
}

qint64 MeetingDialog::audioPlaybackTimeMs() const
{
    if (m_pSDLAudioWrite)
        return m_pSDLAudioWrite->currentPlaybackTimeMs();
    return 0;
}

bool MeetingDialog::isSendQueueBackpressured() const
{
    if (!m_pScreenShare) return false;
    // 背压检查在 ScreenShare::slot_captureFrame 中通过 m_pNetQueueDepth 实现
    return false;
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
    // 萌拍重置为"无"
    ui->cb_funnyPic->setCurrentIndex(0);
    // 清空音频混合缓冲（旧音频对象即将销毁，避免 QueuedConnection 残留事件读到野数据）
    m_hasLocalAudio = false;
    m_hasRemoteAudio = false;
    m_localAudioBuf.clear();
    m_remoteAudioBuf.clear();
    //音频采集播放初始化
#ifdef USE_SDL2
    if (m_pSDLAudioRead) {
        m_pSDLAudioRead->slot_closeAudio();
        delete m_pSDLAudioRead;
        m_pSDLAudioRead = nullptr;
    }
    if (m_pSDLAudioWrite) {
        delete m_pSDLAudioWrite;
        m_pSDLAudioWrite = nullptr;
    }
    if (m_pOpusEncoder) {
        delete m_pOpusEncoder;
        m_pOpusEncoder = nullptr;
    }
    m_pSDLAudioRead = new SDLAudioRead(this);
    m_pSDLAudioWrite = new SDLAudioWrite(this);
    m_pSDLAudioWrite->slot_openAudio();  // 播放设备始终打开，随时准备接收远端音频
    m_pOpusEncoder = new OpusEncoder(this);

    // 创建音频 DSP（AEC 回声消除 + 降噪 + AGC）
    if (m_pAudioDSP) { delete m_pAudioDSP; m_pAudioDSP = nullptr; }
    m_pAudioDSP = new AudioDSP(this);
    if (m_pAudioDSP->init(48000, 960)) {
        m_pSDLAudioRead->setAudioDSP(m_pAudioDSP);
        m_pSDLAudioWrite->setAudioDSP(m_pAudioDSP);
        qDebug() << "[MEETING] AudioDSP 已启用: AEC + 降噪 + 残余回声抑制 + AGC（保守参数）";
    } else {
        qWarning() << "[MEETING] AudioDSP 初始化失败，回退到原始音频";
        delete m_pAudioDSP;
        m_pAudioDSP = nullptr;
    }
    // 原始 PCM → Opus 编码 → 网络发送
    connect(m_pSDLAudioRead, &SDLAudioRead::SIG_sendAudioFrame, this,
            [this](QByteArray data) {
        m_pOpusEncoder->slot_encode(data.data(), data.size());
    });
    connect(m_pOpusEncoder, &OpusEncoder::sig_encodedData, this,
            [this](const QByteArray& data) {
        static int sigCount = 0;
        if (++sigCount <= 3 || sigCount % 100 == 0)
            qDebug() << "[AUDIO_SEND] sig_meetingAudio frame#" << sigCount << " len=" << data.size();
        Q_EMIT sig_meetingAudio(data.constData(), data.size());
    });

    // 音频混合：本地麦克风 → 混音缓冲 → MediaRecorder（唯一触发源，保证 20ms 均匀间隔）
    connect(m_pSDLAudioRead, &SDLAudioRead::SIG_sendAudioFrame, this,
            [this](QByteArray data) {
        m_localAudioBuf = data;
        m_hasLocalAudio = true;
        mixAudioFrames();
    });
    // 远端 Opus 解码 PCM → 仅缓冲，不触发混音（由本地音频统一触发，避免双重写入）
    if (m_pSDLAudioWrite && m_pSDLAudioWrite->getOpusDecoder()) {
        connect(m_pSDLAudioWrite->getOpusDecoder(), &OpusDecoder::sig_decodedData, this,
                [this](QByteArray data) {
            m_remoteAudioBuf = data;
            m_hasRemoteAudio = true;
            // 不调 mixAudioFrames()——由本地音频 Path 统一触 发
        });
    }
#else
    if (m_pAudioRead) {
        m_pAudioRead->slot_pauseRecord();
        delete m_pAudioRead;
        m_pAudioRead = nullptr;
    }
    if (m_pAudioWrite) {
        delete m_pAudioWrite;
        m_pAudioWrite = nullptr;
    }
    m_pAudioRead = new Audio_Read(this);
    m_pAudioWrite = new Audio_Write(this);
    connect(m_pAudioRead, &Audio_Read::sig_audioFrame, this,
            [this](const char* data, int len) {
        Q_EMIT sig_meetingAudio(data, len);
    });
#endif

    //视频采集播放初始化
    if (m_pVideoRead) {
        // 跨线程调用：Video_Read 在 Worker 线程，必须通过 invokeMethod
        QMetaObject::invokeMethod(m_pVideoRead, "slot_closeVideo", Qt::BlockingQueuedConnection);
        delete m_pVideoRead;
        m_pVideoRead = nullptr;
    }
    // 释放旧的屏幕共享
    if (m_pScreenShare) {
        m_pScreenShare->forceStop(3000);  // 阻塞清理：确认 Worker 线程退出 + 清空队列
        m_pScreenShare->deleteLater();
        m_pScreenShare = nullptr;
    }
    // 释放旧的远端解码器（摄像头）
    if (m_pVideoDecoder) {
        delete m_pVideoDecoder;
        m_pVideoDecoder = nullptr;
    }
    // 释放第二路解码器（屏幕共享）
    if (m_pVideoDecoderScreen) {
        delete m_pVideoDecoderScreen;
        m_pVideoDecoderScreen = nullptr;
    }
    if (m_pVideoWrite) {
        delete m_pVideoWrite;
        m_pVideoWrite = nullptr;
    }
    if (m_pVideoWriteLocal) {
        delete m_pVideoWriteLocal;
        m_pVideoWriteLocal = nullptr;
    }
    // 不传 parent：Video_Read 通过 moveToThread 移到 Worker 线程，有 parent 会导致 moveToThread 静默失败
    m_pVideoRead = new Video_Read(nullptr);
    // 屏幕共享（独立 Worker 线程，与 Video_Read 平行）
    m_pScreenShare = new ScreenShare(nullptr);
    // 创建远端视频解码器（Worker 线程）
    m_pVideoDecoder = new VideoDecoder(nullptr);  // 不传 parent，自有 Worker 线程
    m_pVideoDecoderScreen = new VideoDecoder(nullptr);  // 第二路解码器：远端屏幕共享
    m_hasRemoteScreen = false;
#ifdef USE_OPENGL
    m_pVideoWrite = new OpenGLRender(ui->wdg_videoArea);
    m_pVideoWriteLocal = new OpenGLRender(ui->wdg_videoArea);
#else
    m_pVideoWrite = new Video_Write(ui->wdg_videoArea);
    m_pVideoWriteLocal = new Video_Write(ui->wdg_videoArea);
#endif
    // 远端摄像头解码 → 无屏幕时占主区域，有屏幕时缩为画中画
    // 音视频同步：根据 captureMs 与音频播放位置决定渲染/暂存/丢弃
    connect(m_pVideoDecoder, &VideoDecoder::sig_decodedImage, this,
            [this](QImage img, qint64 captureMs) {
        qint64 audioPos = audioPlaybackTimeMs();
        qint64 diff = captureMs - audioPos;

        bool shouldRender = false;
        if (captureMs == 0 || audioPos == 0) {
            shouldRender = true;  // TCP 降级或无音频 → 直接渲染
        } else if (diff >= -80 && diff <= 50) {
            shouldRender = true;  // 同步窗口内：视频落后 ≤80ms 或超前 ≤50ms
        } else if (diff > 50) {
            // 视频提前到达 → 暂存，等音频追上
            m_heldCameraImg = img;
            m_heldCameraMs = captureMs;
            return;
        } else {
            // diff < -80：视频严重落后 → 丢弃，检查暂存帧是否可用
            if (m_heldCameraMs > 0) {
                qint64 heldDiff = m_heldCameraMs - audioPos;
                if (heldDiff >= -80 && heldDiff <= 50) {
                    img = m_heldCameraImg;
                    captureMs = m_heldCameraMs;
                    shouldRender = true;
                }
                m_heldCameraMs = 0;
            }
        }

        if (shouldRender) {
            m_heldCameraMs = 0;  // 已渲染，清除暂存
            if (m_hasRemoteScreen) {
                if (m_pVideoWriteLocal) {
                    m_pVideoWriteLocal->setVisible(true);
                    m_pVideoWriteLocal->slot_updateImage(img);
                    updateVideoLayout();
                }
            } else {
                if (m_pVideoWrite) m_pVideoWrite->slot_updateImage(img);
                if (m_pMediaRecorder && m_pMediaRecorder->isRecording())
                    m_pMediaRecorder->writeVideoFrame(img);
            }
        }
    });
    // 远端屏幕共享解码 → 占主区域。首次到达触发双流布局切换
    connect(m_pVideoDecoderScreen, &VideoDecoder::sig_decodedImage, this,
            [this](QImage img, qint64 captureMs) {
        qint64 audioPos = audioPlaybackTimeMs();
        qint64 diff = captureMs - audioPos;

        // 屏幕共享帧率低（8fps），同步窗口放大
        bool shouldRender = (captureMs == 0 || audioPos == 0
                             || (diff >= -160 && diff <= 100));

        if (!shouldRender) return;

        if (!m_hasRemoteScreen) {
            TRACE("VIDEO remote screen stream started, switching to dual layout");
            m_pVideoWrite->slot_clearFrame();
            m_pVideoWriteLocal->setVisible(true);
            m_pVideoWriteLocal->raise();
        }
        m_hasRemoteScreen = true;
        if (m_pVideoWrite) m_pVideoWrite->slot_updateImage(img);
        if (m_pMediaRecorder && m_pMediaRecorder->isRecording())
            m_pMediaRecorder->writeVideoFrame(img);
    });
    m_isVideoOn = false;
    m_isScreenSharing = false;
    m_isMicMuted = true;
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->wdg_videoArea->setVisible(true);
    m_pVideoWriteLocal->setVisible(false);

    // 摄像头视频帧 → STREAM_CAMERA 发送到网络
    connect(m_pVideoRead, &Video_Read::sig_videoFrame, this,
            [this](QByteArray data) { Q_EMIT sig_videoFrame(data, STREAM_CAMERA); });
    // 屏幕共享视频帧 → STREAM_SCREEN 发送到网络
    connect(m_pScreenShare, &ScreenShare::sig_videoFrame, this,
            [this](QByteArray data) { Q_EMIT sig_videoFrame(data, STREAM_SCREEN); });
    // 屏幕共享本地预览：直接显示在主视频区 + 录制
    connect(m_pScreenShare, &ScreenShare::sig_localPreviewFrame,
            m_pVideoWrite, &OpenGLRender::slot_updateImage);
    connect(m_pScreenShare, &ScreenShare::sig_localPreviewFrame, this,
            [this](QImage img) {
        if (m_pMediaRecorder && m_pMediaRecorder->isRecording())
            m_pMediaRecorder->writeVideoFrame(img);
    });

    // 本地预览: QImage 直通, 绕过 H.264 色度丢失
#ifdef USE_OPENGL
    connect(m_pVideoRead, &Video_Read::sig_localPreviewFrame,
            m_pVideoWriteLocal, &OpenGLRender::slot_updateImage);
#else
    connect(m_pVideoRead, &Video_Read::sig_localPreviewFrame,
            m_pVideoWriteLocal, [this](QImage img) {
        m_pVideoWriteLocal->slot_recvVideoFrame(nullptr, 0, 0);  // 先触发 JPEG 路径
        // Video_Write 无直接 setImage, 用 QImage 编码 JPEG 再走 JPEG 路径
        QByteArray ba;
        QBuffer buf(&ba);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "JPG", 90);
        m_pVideoWriteLocal->slot_recvVideoFrame(ba.data(), ba.size(), 0);
    });
#endif

    // 本地摄像头预览 → 录制（无屏幕共享时作为主画面）
    connect(m_pVideoRead, &Video_Read::sig_localPreviewFrame, this,
            [this](QImage img) {
        if (!m_isScreenSharing && m_pMediaRecorder && m_pMediaRecorder->isRecording())
            m_pMediaRecorder->writeVideoFrame(img);
    });

    // 暂停 H.264 本地预览: 改用 sig_localPreviewFrame QImage 直通
    // 网络传输 sig_videoFrame 保持 H.264

    // 主视频区填满 .ui 中预定义的 videoLayout
    QHBoxLayout* videoLayout = ui->wdg_videoArea->findChild<QHBoxLayout*>("videoLayout");
    videoLayout->addWidget(m_pVideoWrite);
    // 画中画改为绝对定位覆盖层（右上角），不再参与布局
    m_pVideoWriteLocal->setParent(ui->wdg_videoArea);
    m_pVideoWriteLocal->setFixedSize(160, 120);
    m_pVideoWriteLocal->raise();  // 保持在最上层
    m_pVideoWriteLocal->setVisible(false);

    // 确保 records 目录存在
    QString recordsDir = QCoreApplication::applicationDirPath() + "/records/";
    QDir().mkpath(recordsDir);

    if (ui->pb_endMeeting) ui->pb_endMeeting->setVisible(m_isCreator);

    // 安装事件过滤器：双击视频区切换侧边栏
    ui->wdg_videoArea->installEventFilter(this);
    if (m_pVideoWrite) m_pVideoWrite->installEventFilter(this);
    if (m_pVideoWriteLocal) m_pVideoWriteLocal->installEventFilter(this);

    m_pTimer->start(1000);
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
    if (m_pVideoDecoderScreen)
        QMetaObject::invokeMethod(m_pVideoDecoderScreen, "slot_flushDecoder", Qt::QueuedConnection);
}

//清空远端摄像头视频
void MeetingDialog::clearRemoteVideo()
{
    m_heldCameraMs = 0;  // 音视频同步：清除暂存帧
    m_pVideoWriteLocal->setVisible(false);
    if (!m_hasRemoteScreen && m_pVideoWrite) {
        m_pVideoWrite->slot_clearFrame();  // 无远端屏幕时才清空主区域
    }
    // 同步清空解码器缓冲区，避免新旧分辨率帧混叠导致雪花
    if (m_pVideoDecoder) {
        QMetaObject::invokeMethod(m_pVideoDecoder, "slot_flushDecoder", Qt::QueuedConnection);
    }
}

//清空远端屏幕共享画面：同步排空解码器 + 吸收事件队列中已发射的残留帧
void MeetingDialog::clearRemoteScreenVideo()
{
    // 1. 同步排空屏幕解码器（阻塞主线程直到解码线程完成 flush）
    //    FFmpeg 操作必须在解码线程执行，所以用 BlockingQueuedConnection
    if (m_pVideoDecoderScreen) {
        QMetaObject::invokeMethod(m_pVideoDecoderScreen, "slot_flushDecoder",
                                  Qt::BlockingQueuedConnection);
    }

    // 2. 解码器已完全清空，标记屏幕共享结束
    m_hasRemoteScreen = false;

    // 3. 吸收主线程事件队列中在 flush 之前已发射的残留屏幕帧
    //    这些帧会进入 screen lambda 把 m_hasRemoteScreen 重新置为 true
    QCoreApplication::processEvents();

    // 4. 残留帧已处理完毕，再次重置标记并恢复单流布局
    m_hasRemoteScreen = false;
    if (m_pVideoWrite) m_pVideoWrite->slot_clearFrame();
    m_pVideoWriteLocal->setVisible(false);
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
    QFile f(QString("C:\\temp\\chat_debug_%1.log").arg(QCoreApplication::applicationPid()));
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        QTextStream s(&f);
        s << QDateTime::currentDateTime().toString("hh:mm:ss.zzz")
          << " APPEND_MSG user=" << userId << " content=" << content << "\n";
        f.close();
    }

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
    // 正在录制则自动停止
    if (m_pMediaRecorder && m_pMediaRecorder->isRecording()) {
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
#ifdef USE_SDL2
    if (m_isMicMuted) {
        m_pSDLAudioRead->slot_openAudio();
        ui->pb_microphone->setText(QString::fromUtf8("关闭麦克风"));
        m_isMicMuted = false;
    } else {
        m_pSDLAudioRead->slot_closeAudio();
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        m_isMicMuted = true;
    }
#else
    if (m_isMicMuted) {
        m_pAudioRead->slot_startRecord();
        ui->pb_microphone->setText(QString::fromUtf8("关闭麦克风"));
        m_isMicMuted = false;
    } else {
        m_pAudioRead->slot_pauseRecord();
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        m_isMicMuted = true;
    }
#endif
}

//摄像头
void MeetingDialog::on_pb_camera_clicked()
{
    if (m_isVideoOn) {
        // 跨线程调用：Video_Read 在 Worker 线程
        QMetaObject::invokeMethod(m_pVideoRead, "slot_closeVideo", Qt::BlockingQueuedConnection);
        // 若屏幕共享仍在则保持画中画，否则隐藏
        if (!m_isScreenSharing) m_pVideoWriteLocal->setVisible(false);
        ui->pb_camera->setText(QString::fromUtf8("摄像头"));
        m_isVideoOn = false;
        Q_EMIT sig_videoFrame(QByteArray(), STREAM_CAMERA); // videoSource=0 通知远端清空摄像头画面
    } else {
        // 不再关屏幕共享，两者可同时使用
        QMetaObject::invokeMethod(m_pVideoRead, "slot_openVideo", Qt::QueuedConnection);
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
        // 停止屏幕共享：纯异步，主线程绝不阻塞
        m_pScreenShare->slot_stopCapture();
        m_pVideoWrite->slot_clearFrame();
        if (!m_isVideoOn) m_pVideoWriteLocal->setVisible(false);
        // 先改状态再改 UI，避免信号槽重入时状态不一致
        m_isScreenSharing = false;
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(
            "QPushButton { background: #E5E6EB; color: #333; border-radius: 8px; font-size: 14px;"
            "  font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
            "QPushButton:hover { background: #D3D4D9; }");
        Q_EMIT sig_videoFrame(QByteArray(), STREAM_SCREEN); // videoSource=1 通知远端清空屏幕
    } else {
        m_pVideoWriteLocal->setVisible(m_isVideoOn);
        if (m_isVideoOn) updateVideoLayout();
        // 先改状态再调用，防止重入
        m_isScreenSharing = true;
        m_pScreenShare->slot_startCapture();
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
        QString filePath = QCoreApplication::applicationDirPath()
                           + "/records/recording_" + timestamp + ".mp4";
        m_pMediaRecorder->startRecording(filePath);
        // 重置音频混合状态
        m_hasLocalAudio = false;
        m_hasRemoteAudio = false;
        m_localAudioBuf.clear();
        m_remoteAudioBuf.clear();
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
    QString filePath = QFileDialog::getOpenFileName(this,
        QString::fromUtf8("选择录制文件"),
        QCoreApplication::applicationDirPath() + "/records/",
        QString::fromUtf8("录制文件 (*.mp4)"));

    if (filePath.isEmpty()) return;

    QDesktopServices::openUrl(QUrl::fromLocalFile(filePath));
    appendSystemMsg(QString::fromUtf8("播放录制: ") + filePath);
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

// 音频混合：本地 + 远端 PCM → MediaRecorder
// 逐采样 int16 相加 + 限幅，生成混合 PCM 帧
void MeetingDialog::mixAudioFrames()
{
    static int mixCallCount = 0;
    static int mixDropCount = 0;
    mixCallCount++;

    if (!m_pMediaRecorder || !m_pMediaRecorder->isRecording()) {
        if (++mixDropCount <= 3 || mixDropCount % 100 == 0)
            TRACE("AUDIO_MIX drop #%d isRecording=%d recorder=%p",
                  mixDropCount,
                  m_pMediaRecorder ? (int)m_pMediaRecorder->isRecording() : -1,
                  (void*)m_pMediaRecorder);
        return;
    }

    // 两路都未就绪时不发送
    if (!m_hasLocalAudio && !m_hasRemoteAudio) {
        if (mixCallCount <= 5)
            TRACE("AUDIO_MIX no audio yet (local=%d remote=%d)",
                  (int)m_hasLocalAudio, (int)m_hasRemoteAudio);
        return;
    }

    const int frameSize = 1920;  // 960 samples × 2 bytes

    QByteArray mixed(frameSize, 0);

    const int16_t *localPtr  = m_hasLocalAudio  && m_localAudioBuf.size()  >= frameSize
                               ? reinterpret_cast<const int16_t*>(m_localAudioBuf.constData()) : nullptr;
    const int16_t *remotePtr = m_hasRemoteAudio && m_remoteAudioBuf.size() >= frameSize
                               ? reinterpret_cast<const int16_t*>(m_remoteAudioBuf.constData()) : nullptr;
    int16_t *mixedPtr = reinterpret_cast<int16_t*>(mixed.data());

    // 计算 RMS 和峰值用于诊断
    int64_t rmsSum = 0;
    int16_t peakAbs = 0;
    int clipCount = 0;
    for (int i = 0; i < frameSize / 2; i++) {
        int32_t sum = (localPtr ? (int32_t)localPtr[i] : 0)
                    + (remotePtr ? (int32_t)remotePtr[i] : 0);
        // 限幅 [-32768, 32767]
        if (sum > 32767) { sum = 32767; clipCount++; }
        else if (sum < -32768) { sum = -32768; clipCount++; }
        mixedPtr[i] = (int16_t)sum;
        int16_t absVal = mixedPtr[i] < 0 ? -mixedPtr[i] : mixedPtr[i];
        if (absVal > peakAbs) peakAbs = absVal;
        rmsSum += (int64_t)mixedPtr[i] * mixedPtr[i];
    }
    int rms = (frameSize > 0) ? (int)sqrt((double)rmsSum / (frameSize / 2)) : 0;

    if (mixCallCount <= 5 || mixCallCount % 50 == 0)
        TRACE("AUDIO_MIX #%d local=%d remote=%d rms=%d peak=%d clip=%d",
              mixCallCount, localPtr ? 1 : 0, remotePtr ? 1 : 0, rms, peakAbs, clipCount);

    m_pMediaRecorder->writeAudioFrame(mixed);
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
        "QMenu { background: white; border: 1px solid #E5E6EB; border-radius: 8px;"
        "  padding: 4px; font-size: 14px; font-family: Microsoft YaHei; }"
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
        // 强制关闭麦克风
#ifdef USE_SDL2
        if (m_pSDLAudioRead && !m_isMicMuted) {
            m_pSDLAudioRead->slot_closeAudio();
            m_isMicMuted = true;
        }
#else
        if (m_pAudioRead && !m_isMicMuted) {
            m_pAudioRead->slot_pauseRecord();
            m_isMicMuted = true;
        }
#endif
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
