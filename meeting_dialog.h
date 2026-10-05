#ifndef MEETINGDIALOG_H
#define MEETINGDIALOG_H

#include <QWidget>
#include <QListWidget>
#include <QLabel>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <map>
#include <set>
#include <memory>
#include"video/camera_capture.h"
#include "audio/audio_capture.h"
#include "audio/audio_playback.h"
#include "audio/audio_encoder.h"
#include "audio/audio_dsp.h"
#include "video/opengl_render.h"
#include "video/video_decoder.h"
#include "video/screen_capture.h"
#include "video/simulcast_encoder.h"
#include "video/syncer.h"

namespace Ui {
class MeetingDialog;
}
class MediaRecorder;
class RtcpManager;

// 远端成员摄像头解码器信息（每人独立一套解码器+渲染器+UI卡片）
struct MemberDecoderInfo {
    VideoDecoder*   pDecoder  = nullptr;
    OpenGLRenderer* pRenderer = nullptr;
    QWidget*        pCard     = nullptr;
    QLabel*         pNameLabel = nullptr;
    YuvFrame        heldImg;          // AV 同步暂存帧（YUV 直出，零转换给渲染器）
    int             heldW    = 0;     // 暂存帧宽度
    int             heldH    = 0;     // 暂存帧高度
    qint64          heldMs   = 0;     // 暂存帧 captureMs
#ifdef FEATURE_LAST_N
    bool            isFrozen  = false; // Last-N 冻结态：解码器已销毁，卡片保留静态快照
#endif
};

class MeetingDialog : public QWidget
{
    Q_OBJECT
public:
    explicit MeetingDialog(QWidget *parent = nullptr);
    ~MeetingDialog();
    //设置会议信息
    void setMeetingInfo(int meetingId, bool isCreator);
    void refreshForRejoin(int meetingId, bool isCreator);  // rejoin 轻量刷新（不动管线）
    //设置窗口标题显示用户名
    void setUserName(const QString& name);
    void setMyUserId(int userId) { m_myUserId = userId; }
    //添加成员（isCreator: 是否为会议主持人）
    void addMember(int userId, QString userName, bool isCreator = false);
    //获取音频播放对象
    AudioPlayback* getAudioPlayback() { return m_pAudioPlayer.get(); }
    //获取视频显示对象
    VideoDecoder* getScreenDecoder() { return m_pScreenDecoder.get(); }
    // 获取或创建远端成员的摄像头解码器（按 userId 索引）
    VideoDecoder* getOrCreateDecoder(int userId, const QString& userName);
    // 销毁指定成员的摄像头解码器+UI卡片
    void destroyDecoder(int userId);
    void destroyAllDecoders();
    bool isScreenOn() const { return m_isScreenOn; }
    void requestKeyFrame(int videoSource);          // 0=摄像头, 1=屏幕共享
    void setEncoderBitrate(int videoSource, int bitrate);
#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
    void setEncoderLayerBitrate(int videoSource, int layer, int bitrate);
#endif
    // 音视频同步：设置会话时钟 + 采集时间戳访问
    void setSessionClock(QElapsedTimer* pClock);
    void setRtcpManager(class RtcpManager* pRtcp) { m_pRtcpManager = pRtcp; m_avSyncer.setRtcpManager(pRtcp); }
    void setRemoteAudioSsrc(int userId, unsigned int ssrc)  { m_userAudioSsrc[userId] = ssrc; }
    void setRemoteScreenSsrc(int userId, unsigned int ssrc) { m_userScreenSsrc[userId] = ssrc; }
    void onRemoteScreenData(int userId);  // 远端屏幕数据到达时记录共享者（屏幕共享互斥）
    void onRemoteMemberLeft(int userId);  // 远端成员离开时清理屏幕共享状态
    QString memberName(int userId) const;
    qint64 cameraCaptureMs()  const { return m_cameraCaptureMs.load(std::memory_order_acquire); }
    qint64 screenCaptureMs()  const { return m_screenCaptureMs.load(std::memory_order_acquire); }
    std::atomic<qint64>* cameraCapturePtr() { return &m_cameraCaptureMs; }
    std::atomic<qint64>* screenCapturePtr() { return &m_screenCaptureMs; }
    // 音视频同步：获取音频播放位置（供视频帧调度）
    qint64 audioPlaybackTimeMs() const;
#ifdef FEATURE_LAST_N
    // Last-N 视频解码策略：只对最近讲话的前 N 人解码视频，其余定格最后一帧
    void recordSpeechActivity(int userId);
    void applyLastN();
    void freezeDecoder(int userId);
    void unfreezeDecoderIfNeeded(int userId);
#endif
    // SSRC → userId 反向查找
    int findUserIdBySsrc(unsigned int ssrc) const;
    //移除成员
    void removeMember(int userId);
    //设置成员禁言标识（UI 更新）
    void setMemberMuted(int userId, bool muted);
    //被主持人禁言/解除（控制麦克风）
    void setMutedByHost(bool muted);
    //关闭所有媒体管线（硬件采集+解码器+录制+定时器），用于退出会议时立即释放
    void shutdownMedia();
    //清空远端视频
    void clearRemoteCameraVideo();
    void clearRemoteCameraVideo(int userId);
    void clearRemoteScreenVideo();
    //添加系统消息
    void appendSystemMsg(QString msg);
    //添加聊天消息
    void appendChatMsg(int userId, QString userName, QString content);
#ifdef FEATURE_TEST_AUTOMATION
    void setAutomationSyntheticMode(bool enabled) { m_automationSyntheticMode = enabled; }
    bool automationSetAudio(bool enabled);
    bool automationSetCamera(bool enabled);
    bool automationSetScreen(bool enabled);
    bool automationStartRecording(const QString& filePath);
    bool automationStopRecording();
    int automationMemberCount() const { return static_cast<int>(m_mapUserIdToItem.size()); }
    bool automationIsRecording() const;
#endif

signals:
    //退出会议信号
    void sig_meetingExit();
    //结束会议信号（仅主持人）
    void sig_meetingEnd();
    //发送聊天消息信号
    void sig_meetingChat(QString content);
    //发送音频帧信号
    void sig_meetingAudio(QByteArray data, qint64 captureMs);
    //发送视频帧信号（videoSource: 0=摄像头, 1=屏幕共享）
    void sig_videoFrame(QByteArray data, int videoSource, int layer, qint64 captureMs);
    //踢人请求信号（主持人 → Kernel）
    void sig_kickMember(int meetingId, int targetUserId);
    //禁言请求信号（主持人 → Kernel）
    void sig_muteMember(int meetingId, int targetUserId, int isMuted);
    // 请求远端发送 IDR 关键帧（AVSync 连续丢帧 / Last-N 解冻 → Kernel → TCP）
    void sig_requestRemoteIdr(int targetUserId, int videoSource);
#ifdef FEATURE_TEST_AUTOMATION
    void sig_automationRecordingStarted(QString filePath);
    void sig_automationRecordingStopped(QString filePath);
#endif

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
#ifdef FEATURE_LAST_N
    void slot_lastNThrottle();   // 节流定时器触发 applyLastN
    void slot_pinMember();       // 右键菜单：固定/取消固定画面
#endif

    // 音频混合：本地 + 所有远端 PCM → MediaRecorder（信号直连）
    void mixAudioFrames(QByteArray localPcm);
    // 录制：快照拼图 → 送编码
    void recordFrame();

private:
    // ====== [音频管理] 原子函数 ======
    void startAudio();
    void stopAudio();

    // ====== [视频管理] 原子函数 ======
    void connectCameraSignals();  // 重建 CameraCapture 后重新绑定信号
    void startCamera();
    void stopCamera();
    void startScreen();
    void stopScreen();
    void startRecording(const QString& filePath);
    void stopRecording();
#ifdef FEATURE_TEST_AUTOMATION
    void initAutomationSyntheticSources();
    void produceSyntheticAudioFrame();
    void produceSyntheticCameraFrame();
    void produceSyntheticScreenFrame();
#endif

    // 音视频同步 & 布局
    void updateScreenLayout();  // 屏幕共享显隐切换
    void addCardToLayout(QWidget* card);
    void removeCardFromLayout(QWidget* card);
    void createLocalCard();   // 创建本地摄像头卡片（侧边栏）
    void destroyLocalCard();  // 销毁本地摄像头卡片
    // 初始化拆分
    void initAudioPipe();
    void initCameraPipe();
    void initMeetingLayout();

    Ui::MeetingDialog *ui;
    QTimer* m_pTimer;
    int m_elapsedSec;
    int m_meetingId;
    int m_myUserId = 0;
    bool m_isCreator;
    std::map<int, QListWidgetItem*> m_mapUserIdToItem;
    std::map<int, bool> m_mapMemberIsCreator;
    std::set<int> m_mutedUserIds;
    int m_selectedMemberId;
    std::unique_ptr<AudioCapture>  m_pAudioCapture;
    std::unique_ptr<AudioPlayback> m_pAudioPlayer;
    std::unique_ptr<AudioEncoder>   m_pAudioEncoder;
    std::unique_ptr<CameraCapture>  m_pCameraCapture;
    std::unique_ptr<VideoDecoder> m_pScreenDecoder;
    std::unique_ptr<OpenGLRenderer> m_pMainRenderer;  // 主渲染器（GPU 合成主画面+PIP）
    std::unique_ptr<ScreenCapture> m_pScreenCapture;
    // Simulcast 多层编码器（管理每个源的 N 个 VideoEncoder）
    std::unique_ptr<SimulcastEncoder> m_pCameraEncoder;
    std::unique_ptr<SimulcastEncoder> m_pScreenEncoder;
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
    void switchToGalleryMode();
    void switchToMainViewMode();
    static constexpr int GALLERY_CARD_MAX_W = 260;
    static constexpr int GALLERY_CARD_MAX_H = 195;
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
    QString m_remoteScreenSharerName;    // 当前共享屏幕的远端用户名（屏幕共享互斥）
    bool m_remoteScreenStopped = false;
    bool m_isSelfOff;
    bool m_isHostOff;
    // 音视频同步
    QElapsedTimer* m_pSessionClock = nullptr;
    RtcpManager* m_pRtcpManager = nullptr;
    std::map<int, unsigned int> m_userAudioSsrc;   // userId → audio SSRC
    std::map<int, unsigned int> m_userScreenSsrc;  // userId → screen SSRC
    std::atomic<qint64> m_cameraCaptureMs{0};
    std::atomic<qint64> m_screenCaptureMs{0};
    AVSyncer m_avSyncer;                          // 音视频同步决策器（per-stream 音频主时钟追帧）
    // 录制
    std::unique_ptr<MediaRecorder> m_pMediaRecorder;
    QTimer* m_pRecordTimer;       // 时长标签更新（1s）
    QTimer* m_pFrameTimer = nullptr;  // 录帧定时器（25fps）
#ifdef FEATURE_TEST_AUTOMATION
    bool m_automationSyntheticMode = false;
    QTimer* m_pSyntheticAudioTimer = nullptr;
    QTimer* m_pSyntheticCameraTimer = nullptr;
    QTimer* m_pSyntheticScreenTimer = nullptr;
    double m_syntheticAudioPhase = 0.0;
    int m_syntheticCameraFrame = 0;
    int m_syntheticScreenFrame = 0;
#endif
    int m_recordSec;
    QImage m_screenFrame;         // 屏幕快照（录制合成用 QImage）
    YuvFrame m_screenFrameHolder; // 音画同步：屏幕共享暂存帧（YUV 直出）
    int m_screenHolderW = 0;     // 暂存帧宽度
    int m_screenHolderH = 0;     // 暂存帧高度
    qint64 m_screenHolderMs = 0; // 暂存帧 captureMs
    QImage m_localFrame;          // 本地摄像头快照
    std::map<int, QImage> m_remoteFrames;  // 远端摄像头快照
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    std::map<int, qint64> m_lastRemoteSnapshotMs;
    qint64 m_lastScreenSnapshotMs = 0;
#endif
    // 远端音频缓冲
    struct RemoteAudioBuf {
        QByteArray pcm;
        qint64 lastUpdateMs = 0;
    };
    std::map<unsigned int, RemoteAudioBuf> m_remoteAudioBufs;
    static constexpr int REMOTE_AUDIO_TIMEOUT_MS = 500;
    // 音频 DSP
    std::unique_ptr<AudioDsp> m_pAudioDsp;
#ifdef FEATURE_LAST_N
    // ──── Last-N 视频解码策略 ────
    static constexpr int LAST_N_MAX               = 4;     // 最多解码 N 路视频
    static constexpr int LAST_N_THROTTLE_MS       = 500;   // 排序节流间隔
    static constexpr int LAST_N_SILENCE_FREEZE_MS = 10000; // 静默超时冻结解码器
    static constexpr int LAST_N_CLEANUP_MS        = 60000; // 超时清理语音记录
    std::map<int, qint64> m_lastSpeechMs;                  // userId → 最后说话时间
    std::set<int>  m_pinnedUsers;                          // 用户固定的 userId（不受淘汰）
    QTimer*        m_pLastNTimer = nullptr;                // 500ms 定时触发 applyLastN
#endif
protected:
    void closeEvent(QCloseEvent* event) override;
};

#endif // MEETINGDIALOG_H
