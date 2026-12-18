#ifndef MEDIA_RECORDER_H
#define MEDIA_RECORDER_H

#include <QObject>
#include <QThread>
#include <QImage>
#include <QByteArray>
#include <QElapsedTimer>
#include <QPair>
#include <QRect>
#include <QVector>
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
#include <QMutex>
#endif
#include <atomic>
#include <memory>

// 抑制 GCC 8.x + FFmpeg 的 SSE 内联函数声明冲突
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
extern "C" {
#include "libavcodec/avcodec.h"
#include "libavformat/avformat.h"
#include "libavutil/opt.h"
#include "libswscale/swscale.h"
#include "libswresample/swresample.h"
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

// 音视频本地录制：PCM→AAC + QImage→H.264 → MP4 混流
// 独立 QThread 执行所有 FFmpeg 操作，不阻塞 GUI
class MediaRecorder : public QObject
{
    Q_OBJECT
public:
    explicit MediaRecorder(QObject *parent = nullptr);
    ~MediaRecorder();

    // 主线程调用，QueuedConnection 转发到 Worker 线程
    // width/height/fps: 根据当前视频源动态指定（屏幕共享用 1280×720，摄像头用 640×480）
    void start(const QString &filePath, int width, int height, int fps);
    void stop();
    bool isRecording() const { return m_isRecording.load(); }
    // 注入会话时钟：音视频 PTS 收归到同一时钟源，避免长期录制漂移
    void setClock(QElapsedTimer* pClock);

    // 主线程调用的数据写入接口（QueuedConnection，线程安全）
    // 音频：48000Hz, S16LE, mono, 每帧 1920 字节（960 samples × 2 bytes）
    void pushAudio(const QByteArray &pcmData);
    // 视频：QImage RGB32/RGB888，录制时统一缩放为 640×480
    void pushVideo(const QImage &image);
    // 将布局快照送到录制线程后再完成缩放和拼图，避免 25fps 的
    // 1280x720 QPainter 合成阻塞 GUI/UDP 事件循环。
    void pushCompositeVideo(const QVector<QPair<QImage, QRect>> &tiles);

signals:
    void sig_recordingStart(const QString &filePath);
    void sig_recordingStop(const QString &filePath);

private slots:
    void slot_start(const QString &filePath, int width, int height, int fps);
    void slot_stop();
    void slot_encodeAudio(QByteArray pcmData);
    void slot_encodeVideo(QImage image);

private:
    bool openMp4(const QString &filePath);
    bool openAudio();   // 首次创建，后续复用（避免重复 avcodec_open2）
    bool openVideo();
    void flush();
    void closeMp4();           // 停止录制时关文件+写trailer，保留编码器
    void closeAll();           // 析构时彻底释放所有 FFmpeg 资源
    void writeFile(AVPacket *pkt, AVStream *stream);
    bool encodeAudio(const int16_t* s16Buf);  // S16→FLTP→AAC编码→MP4混流，返回false需中断外层循环

    std::unique_ptr<QThread> m_pWorkerThread;
    std::atomic<bool> m_isRecording{false};

    // FFmpeg 资源
    AVFormatContext *m_pFormat = nullptr;
    AVStream        *m_pAudioStream = nullptr;
    AVStream        *m_pVideoStream = nullptr;
    AVCodecContext  *m_pAudioEncoder = nullptr;
    AVCodecContext  *m_pVideoEncoder = nullptr;
    SwsContext      *m_pScaler = nullptr;      // RGB→YUV420P
    SwrContext      *m_pResampler = nullptr;      // S16→FLTP（AAC 需要浮点采样）
    AVFrame         *m_pAudioFrame = nullptr;
    AVFrame         *m_pVideoFrame = nullptr;
    AVPacket*        m_pPacket = nullptr;           // av_packet_alloc() 分配, 避免栈 AVPacket 断言

    // PTS: 收归到会话时钟 m_pClock 派生（setClock 注入），消除音视频漂移
    QElapsedTimer* m_pClock = nullptr;
    qint64 m_clockOffsetMs = 0;
    qint64 m_nextAudioPts = 0;
    qint64 m_lastVideoPts = -1;
    bool m_hasHeader = false;  // avformat_write_header 成功后置 true，closeAll 据此决定是否写 trailer

    QString  m_filePath;
    QByteArray m_audioBuffer;  // PCM 累积缓冲：960→1024 samples
    int m_readPos = 0;   // 读游标，避免频繁 remove(0,n) 搬运数据

    int m_writeErrCount = 0;

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    // GUI 线程只保留最新布局快照；录制线程至多有一个合成任务待执行，
    // 避免编码瞬时变慢时 1280x720 QImage 队列无界增长。
    QMutex m_compositeMutex;
    QVector<QPair<QImage, QRect>> m_pendingCompositeTiles;
    bool m_compositeDispatchPending = false;
#endif

    static constexpr int AUDIO_SAMPLE_RATE = 48000;
    static constexpr int AUDIO_CHANNELS = 1;
    static constexpr int PCM_FRAME_SAMPLES = 960;   // 输入帧大小 20ms@48kHz（外部接口）
    static constexpr int AAC_FRAME_SAMPLES = 1024;     // AAC 编码器原生帧大小
    static constexpr int AUDIO_BITRATE = 192000;
    static constexpr int VIDEO_WIDTH = 960;
    static constexpr int VIDEO_HEIGHT = 540;
    static constexpr int VIDEO_FPS = 25;
    static constexpr int VIDEO_BITRATE = 5000000;
    // 动态分辨率（录制启动时根据视频源设定，覆盖上面默认值）
    int m_recWidth = VIDEO_WIDTH;
    int m_recHeight = VIDEO_HEIGHT;
    int m_recFps = VIDEO_FPS;
};

#endif // MEDIA_RECORDER_H
