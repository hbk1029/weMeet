#ifndef MEETINGDIALOG_H
#define MEETINGDIALOG_H

#include <QWidget>
#include <QListWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <deque>
#include <map>
#include <set>
#include <memory>
#include"VideoApi/video_capture.h"
#include "AudioApi/audio_capture.h"
#include "AudioApi/audio_playback.h"
#include "AudioApi/opus_enc.h"
#include "AudioApi/audio_dsp.h"
#include "VideoApi/opengl_render.h"
#include "VideoApi/video_dec.h"
#include "VideoApi/screen_share.h"

namespace Ui {
class MeetingDialog;
}

class AudioDSP;
class MediaRecorder;
class RtcpManager;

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
    AudioPlayback* getAudioPlayback() { return m_pAudioPlay.get(); }
    //获取视频显示对象
    OpenGLRender* getVideoWrite() { return m_pVideoWrite.get(); }
    VideoDec* getVideoDecoder() { return m_pVideoDec.get(); }
    VideoDec* getVideoDecoderScreen() { return m_pVideoDecScreen.get(); }  // 第二路解码器（屏幕共享）
    bool isScreenSharing() const { return m_isScreenSharing; }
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
    void setRemoteAudioSsrc(unsigned int ssrc)  { m_remoteAudioSsrc = ssrc; }
    void setRemoteCameraSsrc(unsigned int ssrc) { m_remoteCameraSsrc = ssrc; }
    void setRemoteScreenSsrc(unsigned int ssrc) { m_remoteScreenSsrc = ssrc; }
    qint64 audioCaptureMs()   const { return m_audioCaptureMs.load(std::memory_order_acquire); }
    qint64 cameraCaptureMs()  const { return m_cameraCaptureMs.load(std::memory_order_acquire); }
    qint64 screenCaptureMs()  const { return m_screenCaptureMs.load(std::memory_order_acquire); }
    std::atomic<qint64>* audioCapturePtr()  { return &m_audioCaptureMs; }
    std::atomic<qint64>* cameraCapturePtr() { return &m_cameraCaptureMs; }
    std::atomic<qint64>* screenCapturePtr() { return &m_screenCaptureMs; }
    // 音视频同步：获取音频播放位置（供视频帧调度）
    qint64 audioPlaybackTimeMs() const;
    // 检查是否应跳过抓屏（网络层背压）：低优队列积压 ≥2 帧时返回 true
    //移除成员
    void removeMember(int userId);
    //设置成员禁言标识（UI 更新）
    void setMemberMuted(int userId, bool muted);
    //被主持人禁言/解除（控制麦克风）
    void setMutedByHost(bool muted);
    //清空远端视频
    void clearRemoteVideo();
    void clearRemoteScreenVideo();  // 清空远端屏幕共享画面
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
    void on_pb_send_clicked();
    void on_pb_exit_clicked();
    void on_pb_copy_clicked();
    void on_pb_microphone_clicked();
    void on_pb_camera_clicked();
    void on_pb_screenShare_clicked();
    //计时器
    void slot_timerTick();
    //渲染节拍器：按帧率均匀释放暂存帧，消除 UDP 抖动导致的卡顿
    void slot_renderTick();
    //录制/回放
    void on_pb_record_clicked();
    void on_pb_playRecording_clicked();
    //录制计时器
    void slot_recordTimerTick();
    //音频混合：本地 + 所有远端 PCM → MediaRecorder（信号直连）
    void mixAudioFrames(QByteArray localPcm);
    //视频录制入口：仅当录制中且仅一路源通过互斥条件（消除多源帧交错）
    void recordVideoFrame(QImage img, bool isScreenSource = false);
    //成员列表右键菜单
    void slot_memberListContextMenu(const QPoint& pos);
    void slot_kickAction();
    void slot_muteAction();

private:
    Ui::MeetingDialog *ui;
    QTimer* m_pTimer;
    int m_elapsedSec;
    int m_meetingId;
    bool m_isCreator;
    std::map<int, QListWidgetItem*> m_mapUserIdToItem;
    std::map<int, bool> m_mapMemberIsCreator;  // userId → 是否为主持人
    std::set<int> m_mutedUserIds;         // 被禁言的 userId 集合
    int m_selectedMemberId;               // 右键点击的成员 userId
    std::unique_ptr<AudioCapture>  m_pAudioCap;
    std::unique_ptr<AudioPlayback> m_pAudioPlay;
    std::unique_ptr<OpusEnc>   m_pOpusEnc;
    std::unique_ptr<VideoCapture>  m_pVideoCap;
    std::unique_ptr<VideoDec> m_pVideoDec;   // H.264 解码 Worker 线程（远端摄像头）
    std::unique_ptr<VideoDec> m_pVideoDecScreen;  // H.264 解码 Worker 线程（远端屏幕共享）
    std::unique_ptr<OpenGLRender> m_pVideoWrite;       // 对方画面/屏幕共享（主视频区）
    std::unique_ptr<OpenGLRender> m_pVideoWriteLocal;  // 本地/远端摄像头画中画（右上角覆盖层）
    std::unique_ptr<ScreenShare> m_pScreenShare;       // 屏幕共享采集+编码
    bool m_isVideoOn;
    bool m_isScreenSharing;            // 当前是否在屏幕共享模式
    bool m_hasRemoteScreen;            // 是否正在接收远端屏幕共享画面
    bool m_remoteScreenStopped = false; // A 关闭屏幕共享后置位，拒绝飞行中残留 UDP 帧
    bool m_isMicMuted;
    bool m_isMutedByHost;              // 被主持人禁言标志
    // 音视频同步
    QElapsedTimer* m_pSessionClock = nullptr;  // 指向 Kernel 的会话时钟（非所有者）
    RtcpManager* m_pRtcpManager = nullptr;     // RTCP 管理器（时钟映射用）
    unsigned int m_remoteAudioSsrc = 0;        // 远端音频 SSRC（RTCP 时钟映射键）
    unsigned int m_remoteCameraSsrc = 0;       // 远端摄像头 SSRC
    unsigned int m_remoteScreenSsrc = 0;       // 远端屏幕共享 SSRC
    std::atomic<qint64> m_audioCaptureMs{0};    // 最新音频采集时间戳 ms
    std::atomic<qint64> m_cameraCaptureMs{0};   // 最新摄像头采集时间戳 ms
    std::atomic<qint64> m_screenCaptureMs{0};   // 最新屏幕采集时间戳 ms
    // 视频帧暂存队列（超前帧暂存，FIFO 顺序出队，音频时钟驱动）
    struct HeldFrame {
        QImage img;
        qint64 captureMs = 0;
        qint64 heldSinceMs = 0;
    };
    std::deque<HeldFrame> m_heldFrames;
    static constexpr size_t kMaxHeldFrames = 12;
    static constexpr int kHeldTimeoutMs = 1000;
    // 音频停滞检测
    qint64 m_lastAudioPos = 0;
    int m_audioStallFrames = 0;
    static constexpr int kAudioStallMax = 15;
    // 渲染节拍器：按固定帧间隔释放画面，消除网络抖动导致的显示节奏不匀
    QTimer* m_renderTimer = nullptr;
    QElapsedTimer m_renderClock;
    qint64 m_lastCameraRenderMs = 0;
    qint64 m_lastScreenRenderMs = 0;
    qint64 m_lastLocalRecMs = 0;     // 本地预览录制限速（替代 static 局部变量）
    QImage m_pendingCameraImg;     // 暂存：到达太早的帧，等定时器释放
    QImage m_pendingScreenImg;
    static constexpr int kCameraFrameIntervalMs = 40;    // 25fps
    static constexpr int kScreenFrameIntervalMs = 40;    // 25fps
    // 录制
    std::unique_ptr<MediaRecorder> m_pMediaRecorder;  // 音视频 MP4 录制器
    QTimer* m_pRecordTimer;           // 录制时长计时器
    int m_recordSec;                   // 录制已持续秒数
    // 远端音频缓冲（按 SSRC 独立存储，录制时遍历混合）
    struct RemoteAudioBuf {
        QByteArray pcm;
        qint64 lastUpdateMs = 0;
    };
    std::map<unsigned int, RemoteAudioBuf> m_remoteAudioBufs;
    static constexpr int kRemoteAudioTimeoutMs = 500;
    // 音频 DSP（AEC + 降噪 + AGC）
    std::unique_ptr<AudioDSP> m_pAudioDSP;
    // 侧边栏展开/收起
    bool m_isSidebarVisible;
    // 画中画覆盖层定位（右上角）
    void updateVideoLayout();
    // setMeetingInfo 拆分：音频管线 / 视频管线 / UI 布局
    void initAudioPipe();
    void initVideoPipe();
    void initMeetingLayout();
    // 音视频同步：以音频播放位置为主时钟，视频帧对齐渲染
    bool isAudioStalled(qint64 audioPos);   // 音频播放位置连续不变→判定音频停滞
    bool syncCameraFrame(QImage& img, qint64& captureMs);
    bool syncScreenFrame(QImage img, qint64 captureMs);
    static constexpr int kSyncWindowMs = 200;         // 摄像头 ±200ms
    static constexpr int kSyncWindowScreenMs = 250;   // 屏幕共享 ±250ms
protected:
    bool eventFilter(QObject* obj, QEvent* event) override;
};

#endif // MEETINGDIALOG_H
