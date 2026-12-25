#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QString>
#include <QTimer>
#include <map>
#include <memory>

#include "common/protocol.h"
#include "media/audio/audio_capture.h"
#include "media/audio/audio_dsp.h"
#include "media/audio/audio_encoder.h"
#include "media/audio/audio_playback.h"
#include "media/recording/media_recorder.h"
#include "media/sync/syncer.h"
#include "media/video/camera_capture.h"
#include "media/video/screen_capture.h"
#include "media/video/simulcast_encoder.h"
#include "media/video/video_decoder.h"
#include "media/video/video_frame.h"

// MediaSession：会议媒体会话总控（纯媒体管线，不依赖 UI）
// 统一管理音频/摄像头/屏幕采集、编解码、回声消除、音画同步与 MP4 混音录制
class MediaSession : public QObject
{
    Q_OBJECT
public:
    static constexpr int CAMERA_LOW_BITRATE  = 500000;   // 摄像头标清上限 500 kbps
    static constexpr int CAMERA_HIGH_BITRATE = 7000000;  // 摄像头高清上限 7 Mbps
    static constexpr int SCREEN_LOW_BITRATE  = 1000000;  // 屏幕标清上限 1 Mbps
    static constexpr int SCREEN_HIGH_BITRATE = 6000000;  // 屏幕高清上限 6 Mbps

    explicit MediaSession(QObject* parent = nullptr);
    ~MediaSession() override;

    // 1. 会话生命周期
    void start();
    void resetRemoteStreams();
    void shutdown();

    // 2. 本地采集开关
    void setMicMuted(bool muted);
    void setMutedByHost(bool muted);
    bool startCamera();
    void stopCamera();
    void startScreen();
    void stopScreen();
    bool isCameraOn() const { return m_cameraOn; }
    bool isScreenOn() const { return m_screenOn; }
    bool isSelfMuted() const { return m_selfMuted; }

    // 3. 本地录制控制
    void startRecording(const QString& filePath);
    void stopRecording();
    bool isRecording() const;

    // 4. 远端媒体入包与成员同步
    void setMemberName(int userId, const QString& name);
    void removeMember(int userId);
    void pushRemotePacket(int userId, StreamType type,
                          const QByteArray& payload, qint64 captureMs,
                          unsigned int ssrc = 0, uint16_t seq = 0);
    void clearRemoteVideo(int userId, StreamType type);

    // 5. 编码器控制（响应远端关键帧请求 / RTCP 自适应码率）
    void requestKeyFrame(int videoSource);
    void setEncoderLayerBitrate(int videoSource, int layer, int bitrate);

signals:
    // 发给 Kernel（走网络发送）
    void sig_audioEncoded(QByteArray data, qint64 captureMs);
    void sig_videoEncoded(QByteArray data, int videoSource, int layer, qint64 captureMs);
    void sig_requestKeyFrame(int targetUserId, int videoSource);

    // 发给 MeetingDialog（纯画面渲染与状态同步）
    void sig_localCameraFrame(QImage image);
    void sig_remoteCameraFrame(int userId, YuvFrame yuv, int width, int height);
    void sig_remoteCameraRemoved(int userId);
    void sig_screenFrame(YuvFrame yuv, int width, int height);
    void sig_remoteScreenStarted(QString sharerName);
    void sig_remoteScreenStopped();
    void sig_localScreenStopped();
    void sig_recordingStarted();
    void sig_recordingStopped();

private:
    void initAudioPipe();
    void initVideoPipe();
    void initSyncer();
    VideoDecoder* getOrCreateCameraDecoder(int userId);
    void clearCameraDecoder(int userId);
    void clearScreenDecoder();
    void destroyAllCameraDecoders();
    QString getMemberName(int userId) const;
    void mixAudioFrames(const QByteArray& localPcm);
    void pushRecordFrame();

    QElapsedTimer m_clock;
    bool m_shutDown = false;

    // 按依赖顺序声明（析构为逆序）：先释放采集/播放线程，再释放其引用的 DSP/编码器
    std::unique_ptr<AudioDsp> m_audioDsp;
    std::unique_ptr<AudioEncoder> m_audioEncoder;
    std::unique_ptr<AudioCapture> m_audioCapture;
    std::unique_ptr<AudioPlayback> m_audioPlayback;

    std::unique_ptr<SimulcastEncoder> m_cameraEncoder;
    std::unique_ptr<SimulcastEncoder> m_screenEncoder;
    std::unique_ptr<CameraCapture> m_cameraCapture;
    std::unique_ptr<ScreenCapture> m_screenCapture;

    std::unique_ptr<VideoDecoder> m_screenDecoder;
    std::map<int, std::unique_ptr<VideoDecoder>> m_cameraDecoders;

    Syncer m_syncer;
    std::map<int, QString> m_memberNames;

    bool m_selfMuted = true;
    bool m_mutedByHost = false;
    bool m_cameraOn = false;
    bool m_screenOn = false;
    bool m_hasRemoteScreen = false;
    int m_remoteScreenUserId = 0;

    // 录制管线（独立 RecorderThread，音频混音与 40ms 视频排版全部收口在此）
    std::unique_ptr<MediaRecorder> m_recorder;
    QTimer* m_recordFrameTimer = nullptr;
    RecordFrame m_localFrame;
    RecordFrame m_screenFrame;
    std::map<int, RecordFrame> m_remoteFrames;
    QByteArray m_remoteAudioPcm;
};
