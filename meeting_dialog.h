#ifndef MEETINGDIALOG_H
#define MEETINGDIALOG_H

#include <QWidget>
#include <QListWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <deque>
#include <map>
#include <set>
#include <memory>
#include"VideoApi/camera_capture.h"
#include "AudioApi/audio_capture.h"
#include "AudioApi/audio_playback.h"
#include "AudioApi/opus_enc.h"
#include "AudioApi/audio_dsp.h"
#include "VideoApi/opengl_render.h"
#include "VideoApi/video_dec.h"
#include "VideoApi/screen_capture.h"

namespace Ui {
class MeetingDialog;
}
class MediaRecorder;
class RtcpManager;

// 远端成员摄像头解码器信息（每人独立一套解码器+渲染器+UI卡片）
struct MemberDecoderInfo {
    VideoDec*       pDecoder  = nullptr;
    OpenGLRenderer* pRenderer = nullptr;
    QWidget*        pCard     = nullptr;
    QLabel*         pNameLabel = nullptr;
    QImage          heldImg;          // AV 同步暂存帧
    qint64          heldMs   = 0;     // 暂存帧 captureMs
};

class MeetingDialog : public QWidget
{
    Q_OBJECT
public:
    explicit MeetingDialog(QWidget *parent = nullptr);
    ~MeetingDialog();
    //设置会议信息
    void setMeetingInfo(int meetingId, bool isCreator);
    //设置窗口标题显示用户名
    void setUserName(const QString& name);
    //添加成员（isCreator: 是否为会议主持人）
    void addMember(int userId, QString userName, bool isCreator = false);
    //获取音频播放对象
    AudioPlayback* getAudioPlayback() { return m_pAudioPlayer.get(); }
    //获取视频显示对象
    VideoDec* getScreenDecoder() { return m_pScreenDecoder.get(); }
    // 获取或创建远端成员的摄像头解码器（按 userId 索引）
    VideoDec* getOrCreateDecoder(int userId, const QString& userName);
    // 销毁指定成员的摄像头解码器+UI卡片
    void destroyDecoder(int userId);
    void destroyAllDecoders();
    bool isScreenOn() const { return m_isScreenOn; }
    // 网络层丢帧后：强制摄像头编码器下一帧输出 IDR（修复接收端参考链断裂）
    void requestCameraKeyFrame();
    // 强制屏幕共享编码器下一帧输出 IDR（新成员加入会议时触发）
    void requestScreenKeyFrame();
    // 动态调整码率（RTCP 自适应）
    void setCameraBitrate(int bitrate);
    void setScreenBitrate(int bitrate);
    // 音视频同步：设置会话时钟 + 采集时间戳访问
    void setSessionClock(QElapsedTimer* pClock);
    void setRtcpManager(class RtcpManager* pRtcp) { m_pRtcpManager = pRtcp; }
    void setRemoteAudioSsrc(int userId, unsigned int ssrc)  { m_userAudioSsrc[userId] = ssrc; }
    void setRemoteScreenSsrc(int userId, unsigned int ssrc) { m_userScreenSsrc[userId] = ssrc; }
    QString memberName(int userId) const;
    qint64 audioCaptureMs()   const { return m_audioCaptureMs.load(std::memory_order_acquire); }
    qint64 cameraCaptureMs()  const { return m_cameraCaptureMs.load(std::memory_order_acquire); }
    qint64 screenCaptureMs()  const { return m_screenCaptureMs.load(std::memory_order_acquire); }
    std::atomic<qint64>* audioCapturePtr()  { return &m_audioCaptureMs; }
    std::atomic<qint64>* cameraCapturePtr() { return &m_cameraCaptureMs; }
    std::atomic<qint64>* screenCapturePtr() { return &m_screenCaptureMs; }
    // 音视频同步：获取音频播放位置（供视频帧调度）
    qint64 audioPlaybackTimeMs() const;
    //移除成员
    void removeMember(int userId);
    //设置成员禁言标识（UI 更新）
    void setMemberMuted(int userId, bool muted);
    //被主持人禁言/解除（控制麦克风）
    void setMutedByHost(bool muted);
    //清空远端视频
    void clearRemoteCameraVideo();
    void clearRemoteScreenVideo();
    //添加系统消息
    void appendSystemMsg(QString msg);
    //添加聊天消息
    void appendChatMsg(int userId, QString userName, QString content);

signals:
    //退出会议信号
    void sig_meetingExit();
    //结束会议信号（仅主持人）
    void sig_meetingEnd();
    //发送聊天消息信号
    void sig_meetingChat(QString content);
    //发送音频帧信号
    void sig_meetingAudio(QByteArray data);
    //发送视频帧信号（videoSource: 0=摄像头, 1=屏幕共享）
    void sig_videoFrame(QByteArray data, int videoSource = 0);
    //踢人请求信号（主持人 → Kernel）
    void sig_kickMember(int meetingId, int targetUserId);
    //禁言请求信号（主持人 → Kernel）
    void sig_muteMember(int meetingId, int targetUserId, int isMuted);

private slots:
    // ====== [音频管理] ======
    void slot_handleAudio();

    // ====== [视频管理] ======
    void slot_handleCamera();
    void slot_handleScreen();

    // ====== [会议管理] ======
    void on_pb_send_clicked();
    void on_pb_exit_clicked();
    void on_pb_copy_clicked();
    void slot_timerTick();
    void on_pb_record_clicked();
    void on_pb_playRecording_clicked();
    void slot_recordTimerTick();
    void slot_memberListContextMenu(const QPoint& pos);
    void slot_kickAction();
    void slot_muteAction();

    // ====== [UI 交互] ======
    void slot_renderTick();

    // 音频混合：本地 + 所有远端 PCM → MediaRecorder（信号直连）
    void mixAudioFrames(QByteArray localPcm);
    // 录制：快照拼图 → 送编码
    void recordFrame();

private:
    // ====== [音频管理] 原子函数 ======
    void startAudio();
    void stopAudio();

    // ====== [视频管理] 原子函数 ======
    void startCamera();
    void stopCamera();
    void startScreen();
    void stopScreen();

    // 音视频同步 & 布局
    void updateScreenLayout();  // 屏幕共享显隐切换
    void addCardToLayout(QWidget* card);
    void removeCardFromLayout(QWidget* card);
    void createLocalCard();   // 创建本地摄像头卡片（侧边栏）
    void destroyLocalCard();  // 销毁本地摄像头卡片
    bool isAudioStalled(qint64 audioPlayTime);
    bool syncScreenFrame(qint64 captureMs);

    // 初始化拆分
    void initAudioPipe();
    void initCameraPipe();
    void initMeetingLayout();

    Ui::MeetingDialog *ui;
    QTimer* m_pTimer;
    int m_elapsedSec;
    int m_meetingId;
    bool m_isCreator;
    std::map<int, QListWidgetItem*> m_mapUserIdToItem;
    std::map<int, bool> m_mapMemberIsCreator;
    std::set<int> m_mutedUserIds;
    int m_selectedMemberId;
    std::unique_ptr<AudioCapture>  m_pAudioCapture;
    std::unique_ptr<AudioPlayback> m_pAudioPlayer;
    std::unique_ptr<OpusEnc>   m_pAudioEncoder;
    std::unique_ptr<CameraCapture>  m_pCameraCapture;
    std::unique_ptr<VideoDec> m_pScreenDecoder;
    std::unique_ptr<OpenGLRenderer> m_pMainRenderer;  // 主渲染器（GPU 合成主画面+PIP）
    std::unique_ptr<ScreenCapture> m_pScreenCapture;
    // 远端成员摄像头解码器（按 userId 索引）
    std::map<int, MemberDecoderInfo> m_userDecoders;
    // 屏幕共享容器（始终可见，无流时纯黑占位，自动吃满剩余宽度）
    QWidget* m_pScreenContainer = nullptr;
    // 摄像头卡片滚动区
    QScrollArea* m_pCameraScroll = nullptr;
    QWidget* m_pCardContainer = nullptr;
    QVBoxLayout* m_pCardLayout = nullptr;
    // 画廊网格（默认布局，多人摄像头呈网格排列）
    QWidget* m_pGalleryContainer = nullptr;
    QGridLayout* m_pGalleryLayout = nullptr;
    bool m_galleryMode = false;
    void updateGalleryLayout();
    void switchToGalleryMode();
    void switchToMainViewMode();
    static constexpr int GALLERY_CARD_MAX_W = 260;
    static constexpr int GALLERY_CARD_MAX_H = 195;
    // 每用户渲染限速
    std::map<int, qint64> m_lastCardRender;
    static constexpr int CARD_RENDER_INTERVAL_MS = 66;  // ~15fps
    // 码率自适应
    void adjustBitrateForMemberCount();
    // 本地摄像头卡片（仅无屏幕共享时存在，与远端卡片并列）
    OpenGLRenderer* m_pLocalRenderer = nullptr;
    QWidget* m_pLocalCard     = nullptr;
    QLabel* m_pLocalNameLabel = nullptr;
    static constexpr int LOCAL_CARD_WIDTH  = 112;
    static constexpr int LOCAL_CARD_HEIGHT = 104;
    bool m_isCameraOn;
    bool m_isScreenOn;
    bool m_hasRemoteScreen;
    bool m_remoteScreenStopped = false;
    bool m_isSelfOff;
    bool m_isHostOff;
    // 音视频同步
    QElapsedTimer* m_pSessionClock = nullptr;
    RtcpManager* m_pRtcpManager = nullptr;
    std::map<int, unsigned int> m_userAudioSsrc;   // userId → audio SSRC
    std::map<int, unsigned int> m_userScreenSsrc;  // userId → screen SSRC
    std::atomic<qint64> m_audioCaptureMs{0};
    std::atomic<qint64> m_cameraCaptureMs{0};
    std::atomic<qint64> m_screenCaptureMs{0};
    // 视频帧暂存队列
    struct PendingFrame {
        QImage img;
        qint64 captureMs = 0;
        qint64 queueTimeMs = 0;
    };
    std::deque<PendingFrame> m_pendingFrames;
    static constexpr size_t MAX_PENDING_FRAMES = 12;
    static constexpr int PENDING_TIMEOUT_MS = 1000;
    // 音频停滞检测
    qint64 m_lastAudioPlayTime = 0;
    int m_audioStallFrames = 0;
    static constexpr int AUDIO_STALL_MAX = 15;
    // 渲染节拍器
    QTimer* m_renderTimer = nullptr;
    QElapsedTimer m_renderClock;
    qint64 m_lastCameraRenderMs = 0;
    qint64 m_lastScreenRenderMs = 0;
    QImage m_pendingScreenImg;
    static constexpr int CAMERA_FRAME_INTERVAL_MS = 40;
    static constexpr int SCREEN_FRAME_INTERVAL_MS = 40;
    // 录制
    std::unique_ptr<MediaRecorder> m_pMediaRecorder;
    QTimer* m_pRecordTimer;       // 时长标签更新（1s）
    QTimer* m_pFrameTimer = nullptr;  // 录帧定时器（25fps）
    int m_recordSec;
    QImage m_screenFrame;   // 屏幕快照
    QImage m_localFrame;    // 本地摄像头快照
    std::map<int, QImage> m_remoteFrames;  // 远端摄像头快照
    // 远端音频缓冲
    struct RemoteAudioBuf {
        QByteArray pcm;
        qint64 lastUpdateMs = 0;
    };
    std::map<unsigned int, RemoteAudioBuf> m_remoteAudioBufs;
    static constexpr int REMOTE_AUDIO_TIMEOUT_MS = 500;
    // 音频 DSP
    std::unique_ptr<AudioDsp> m_pAudioDsp;
    // 侧边栏
    static constexpr int SYNC_WINDOW_CAMERA_MS = 200;
    static constexpr int SYNC_WINDOW_SCREEN_MS = 250;

protected:
};

#endif // MEETINGDIALOG_H
