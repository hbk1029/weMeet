#ifndef MEDIA_RECORDER_H
#define MEDIA_RECORDER_H

#include <QObject>
#include <QThread>
#include <QImage>
#include <QByteArray>
#include <atomic>

// 抑制 GCC 8.x + FFmpeg 的 SSE 内联函数声明冲突
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
extern "C" {
#include "libavcodec/avcodec.h"
#include "libavformat/avformat.h"
#include "libavutil/opt.h"
#include "libavutil/imgutils.h"
#include "libswscale/swscale.h"
#include "libswresample/swresample.h"
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

using namespace std;

// 音视频本地录制：PCM→AAC + QImage→H.264 → MP4 混流
// 独立 QThread 执行所有 FFmpeg 操作，不阻塞 GUI
class MediaRecorder : public QObject
{
    Q_OBJECT
public:
    explicit MediaRecorder(QObject *parent = nullptr);
    ~MediaRecorder();

    // 主线程调用，QueuedConnection 转发到 Worker 线程
    void startRecording(const QString &filePath);
    void stopRecording();
    bool isRecording() const { return m_isRecording.load(); }

    // 主线程调用的数据写入接口（QueuedConnection，线程安全）
    // 音频：48000Hz, S16LE, mono, 每帧 1920 字节（960 samples × 2 bytes）
    void writeAudioFrame(const QByteArray &pcmData);
    // 视频：QImage RGB32/RGB888，录制时统一缩放为 640×480
    void writeVideoFrame(const QImage &image);

signals:
    void sig_recordingStarted(const QString &filePath);
    void sig_recordingStopped(const QString &filePath);
    void sig_recordingError(const QString &error);

private slots:
    void slot_startRecording(const QString &filePath);
    void slot_stopRecording();
    void slot_writeAudioFrame(QByteArray pcmData);
    void slot_writeVideoFrame(QImage image);

private:
    bool initMuxer(const QString &filePath);
    bool initAudioEncoder();
    bool initVideoEncoder();
    void drainEncoders();
    void closeAll();
    void writeEncodedPacket(AVPacket *pkt, AVStream *stream);

    QThread *m_pWorkerThread;
    atomic<bool> m_isRecording{false};

    // FFmpeg 资源
    AVFormatContext *m_pFmtCtx = nullptr;
    AVStream        *m_pAudioStream = nullptr;
    AVStream        *m_pVideoStream = nullptr;
    AVCodecContext  *m_pAudioEncCtx = nullptr;
    AVCodecContext  *m_pVideoEncCtx = nullptr;
    SwsContext      *m_pSwsCtx = nullptr;      // RGB→YUV420P
    SwrContext      *m_pSwrCtx = nullptr;      // S16→FLTP（AAC 需要浮点采样）
    AVFrame         *m_pAudioFrame = nullptr;
    AVFrame         *m_pVideoFrame = nullptr;
    uint8_t         *m_pVideoFrameBuf = nullptr;
    AVPacket         m_pkt;                    // 复用，每帧 pack/unref

    // PTS: 音频帧计数器（20ms 均匀, AAC 编码器不抱怨）+ 视频墙钟（A/V 同步）
    int64_t  m_audioPts = 0;
    qint64   m_startTimeMs = 0;  // 录制起始墙钟，视频 PTS 基准

    QString  m_filePath;
    QByteArray m_audioBuffer;  // PCM 累积缓冲：每次 960 samples 输入攒够 1024 再送 AAC 编码器
    static constexpr int AUDIO_SAMPLE_RATE = 48000;
    static constexpr int AUDIO_CHANNELS = 1;
    static constexpr int AUDIO_FRAME_SAMPLES = 960;   // 输入帧大小 20ms@48kHz（外部接口）
    static constexpr int AAC_FRAME_SAMPLES = 1024;     // AAC 编码器原生帧大小
    static constexpr int AUDIO_BITRATE = 192000;
    static constexpr int VIDEO_WIDTH = 640;
    static constexpr int VIDEO_HEIGHT = 480;
    static constexpr int VIDEO_FPS = 15;
    static constexpr int VIDEO_BITRATE = 3000000;
};

#endif // MEDIA_RECORDER_H
