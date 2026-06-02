#ifndef MEETINGDIALOG_H
#define MEETINGDIALOG_H

#include <QWidget>
#include <QListWidget>
#include <QTextBrowser>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QTimer>
#include <QMenu>
#include <QElapsedTimer>
#include <atomic>
#include <map>
#include <set>
#include"AudioApi/audio_common.h"
#include"AudioApi/audio_read.h"
#include"AudioApi/audio_write.h"
#include"VideoApi/video_read.h"
#include"VideoApi/video_write.h"
#include "AudioApi/sdl_audio_read.h"
#include "AudioApi/sdl_audio_write.h"
#include "AudioApi/opus_encoder.h"
#include "AudioApi/audio_dsp.h"
#include "VideoApi/opengl_render.h"
#include "VideoApi/video_decoder.h"
#include "VideoApi/screen_share.h"

using namespace std;

namespace Ui {
class MeetingDialog;
}

class AudioDSP;
class MediaRecorder;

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
#ifdef USE_SDL2
    SDLAudioWrite* getAudioWrite() { return m_pSDLAudioWrite; }
#else
    Audio_Write* getAudioWrite() { return m_pAudioWrite; }
#endif
    //获取视频显示对象
#ifdef USE_OPENGL
    OpenGLRender* getVideoWrite() { return m_pVideoWrite; }
#else
    Video_Write* getVideoWrite() { return m_pVideoWrite; }
#endif
    VideoDecoder* getVideoDecoder() { return m_pVideoDecoder; }
    VideoDecoder* getVideoDecoderScreen() { return m_pVideoDecoderScreen; }  // 第二路解码器（屏幕共享）
    bool isScreenSharing() const { return m_isScreenSharing; }
    // 网络层丢帧后：强制摄像头编码器下一帧输出 IDR（修复接收端参考链断裂）
    void requestCameraKeyFrame();
    // 强制屏幕共享编码器下一帧输出 IDR（新成员加入会议时触发）
    void requestScreenKeyFrame();
    // 动态调整码率（RTCP 自适应）
    void setCameraBitrate(int bitrate);
    void setScreenBitrate(int bitrate);
    // 绑定网络层背压指针 → 传递给 ScreenShare
    void bindNetBackpressure(std::atomic<int>* pDepth);
    // 音视频同步：设置会话时钟 + 采集时间戳访问
    void setSessionClock(QElapsedTimer* pClock);
    qint64 audioCaptureMs()   const { return m_audioCaptureMs.load(std::memory_order_acquire); }
    qint64 cameraCaptureMs()  const { return m_cameraCaptureMs.load(std::memory_order_acquire); }
    qint64 screenCaptureMs()  const { return m_screenCaptureMs.load(std::memory_order_acquire); }
    std::atomic<qint64>* audioCapturePtr()  { return &m_audioCaptureMs; }
    std::atomic<qint64>* cameraCapturePtr() { return &m_cameraCaptureMs; }
    std::atomic<qint64>* screenCapturePtr() { return &m_screenCaptureMs; }
    // 音视频同步：获取音频播放位置（供视频帧调度）
    qint64 audioPlaybackTimeMs() const;
    // 检查是否应跳过抓屏（网络层背压）：低优队列积压 ≥2 帧时返回 true
    bool isSendQueueBackpressured() const;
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
    void sig_meetingAudio(const char* data, int len);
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
    //录制/回放
    void on_pb_record_clicked();
    void on_pb_playRecording_clicked();
    //录制计时器
    void slot_recordTimerTick();
    //音频混合：本地 + 远端 PCM → MediaRecorder
    void mixAudioFrames();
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
    map<int, QListWidgetItem*> m_mapUserIdToItem;
    map<int, bool> m_mapMemberIsCreator;  // userId → 是否为主持人
    std::set<int> m_mutedUserIds;         // 被禁言的 userId 集合
    int m_selectedMemberId;               // 右键点击的成员 userId
#ifdef USE_SDL2
    SDLAudioRead*  m_pSDLAudioRead;
    SDLAudioWrite* m_pSDLAudioWrite;
    OpusEncoder*   m_pOpusEncoder;
#else
    Audio_Read*  m_pAudioRead;
    Audio_Write* m_pAudioWrite;
#endif
    Video_Read*  m_pVideoRead;
    VideoDecoder* m_pVideoDecoder;   // H.264 解码 Worker 线程（远端摄像头）
    VideoDecoder* m_pVideoDecoderScreen;  // H.264 解码 Worker 线程（远端屏幕共享）
#ifdef USE_OPENGL
    OpenGLRender* m_pVideoWrite;       // 对方画面/屏幕共享（主视频区）
    OpenGLRender* m_pVideoWriteLocal;  // 本地/远端摄像头画中画（右上角覆盖层）
#else
    Video_Write* m_pVideoWrite;       // 对方画面/屏幕共享（主视频区）
    Video_Write* m_pVideoWriteLocal;  // 本地/远端摄像头画中画（右上角覆盖层）
#endif
    ScreenShare* m_pScreenShare;       // 屏幕共享采集+编码
    bool m_isVideoOn;
    bool m_isScreenSharing;            // 当前是否在屏幕共享模式
    bool m_hasRemoteScreen;            // 是否正在接收远端屏幕共享画面
    bool m_isMicMuted;
    bool m_isMutedByHost;              // 被主持人禁言标志
    // 音视频同步
    QElapsedTimer* m_pSessionClock = nullptr;  // 指向 Kernel 的会话时钟（非所有者）
    std::atomic<qint64> m_audioCaptureMs{0};    // 最新音频采集时间戳 ms
    std::atomic<qint64> m_cameraCaptureMs{0};   // 最新摄像头采集时间戳 ms
    std::atomic<qint64> m_screenCaptureMs{0};   // 最新屏幕采集时间戳 ms
    // 视频帧暂存（同步等待：视频提前到达时暂存，等音频追上再渲染）
    QImage m_heldCameraImg;
    qint64 m_heldCameraMs = 0;
    // 录制
    MediaRecorder* m_pMediaRecorder;  // 音视频 MP4 录制器
    QTimer* m_pRecordTimer;           // 录制时长计时器
    int m_recordSec;                   // 录制已持续秒数
    // 音频混合缓冲
    QByteArray m_localAudioBuf;       // 最新本地 PCM（1920 bytes）
    QByteArray m_remoteAudioBuf;      // 最新远端 PCM（1920 bytes）
    bool m_hasLocalAudio;             // 本地音频是否就绪
    bool m_hasRemoteAudio;            // 远端音频是否就绪
    // 音频 DSP（AEC + 降噪 + AGC）
    AudioDSP* m_pAudioDSP;
    // 侧边栏展开/收起
    bool m_isSidebarVisible;
    // 画中画覆盖层定位（右上角）
    void updateVideoLayout();
protected:
    bool eventFilter(QObject* obj, QEvent* event) override;
};

#endif // MEETINGDIALOG_H
