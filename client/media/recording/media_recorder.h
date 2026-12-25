#ifndef MEDIA_RECORDER_H
#define MEDIA_RECORDER_H

#include <QObject>
#include <QThread>
#include <QImage>
#include <QByteArray>
#include <QElapsedTimer>
#include <QRect>
#include <QString>
#include <QVector>
#include <QMutex>
#include <atomic>
#include <memory>
#include "media/video/video_frame.h"

extern "C" {
#include "libavcodec/avcodec.h"
#include "libavformat/avformat.h"
#include "libswscale/swscale.h"
#include "libswresample/swresample.h"
}

// 录制单路画面：本地采集直接带 QImage，远端解码零拷贝带 YuvFrame（由 RecorderThread 按需转 RGB）
struct RecordFrame {
    QImage   image;
    YuvFrame yuv;
    int      yuvWidth = 0;
    int      yuvHeight = 0;

    static RecordFrame fromImage(const QImage& img) { return {img, {}, 0, 0}; }
    static RecordFrame fromYuv(const YuvFrame& frame, int w, int h) { return {{}, frame, w, h}; }

    bool isValid() const {
        return !image.isNull() || (yuvWidth > 0 && yuvHeight > 0 && !yuv.y.isEmpty());
    }
    int width() const  { return !image.isNull() ? image.width() : yuvWidth; }
    int height() const { return !image.isNull() ? image.height() : yuvHeight; }
};

struct VideoBlock {
    RecordFrame frame;
    QRect       rect;
    QString     label;
    bool        cover = true;
    int         radius = 0;
};

using VideoSnapshot = QVector<VideoBlock>;

// 音视频本地录制：PCM→AAC + 排版快照→H.264 → MP4 混流
// 独立 RecorderThread 执行所有 FFmpeg 操作，不阻塞 GUI
class MediaRecorder : public QObject
{
    Q_OBJECT
public:
    static constexpr int VIDEO_WIDTH = 1280;
    static constexpr int VIDEO_HEIGHT = 720;
    static constexpr int VIDEO_FPS = 25;

    explicit MediaRecorder(QObject *parent = nullptr);
    ~MediaRecorder();

    // 主线程调用，转发到 RecorderThread
    void start(const QString &filePath, int width, int height, int fps);
    void stop();
    bool isRecording() const { return m_isRecording.load(); }

    // 音频：48000Hz, S16LE, mono, 每帧 1920 字节（960 samples × 2 bytes）
    void pushAudio(const QByteArray &pcmData);
    // 视频：主线程每 40ms 投递排版快照（单格覆盖，避免积压），由录制线程拼图并编码
    void pushVideo(const VideoSnapshot &snapshot);

signals:
    void sig_recordingStart();
    void sig_recordingStop();

private slots:
    void slot_start(const QString &filePath, int width, int height, int fps);
    void slot_stop();
    void slot_encodeAudio(QByteArray pcmData);
    void slot_encodeVideo();

private:
    bool openMp4(const QString &filePath);
    bool openAudio();
    bool openVideo();
    void flush();
    void closeMp4();
    QImage renderSnapshot(const VideoSnapshot &snapshot) const;
    bool encodeAudioFrame(const int16_t *pcm);
    void encodeVideoFrame(const QImage &image);
    void writeEncodedPackets(AVCodecContext *enc, AVStream *stream);

    std::unique_ptr<QThread> m_pRecorderThread;
    std::atomic<bool> m_isRecording{false};

    // FFmpeg 资源
    AVFormatContext *m_pFormat = nullptr;
    AVStream        *m_pAudioStream = nullptr;
    AVStream        *m_pVideoStream = nullptr;
    AVCodecContext  *m_pAudioEncoder = nullptr;
    AVCodecContext  *m_pVideoEncoder = nullptr;
    SwsContext      *m_pScaler = nullptr;      // BGRA→YUV420P
    SwrContext      *m_pResampler = nullptr;   // S16→FLTP（AAC 需要浮点采样）
    AVFrame         *m_pAudioFrame = nullptr;
    AVFrame         *m_pVideoFrame = nullptr;
    AVPacket*        m_pPacket = nullptr;

    // 录制时钟与 PTS
    QElapsedTimer m_recordClock;
    qint64 m_nextAudioPts = 0;
    qint64 m_lastVideoPts = -1;
    bool m_hasHeader = false;

    QString  m_filePath;
    QByteArray m_audioBuffer;

    int m_writeErrCount = 0;
    int m_videoFrameCount = 0;

    QMutex m_cacheMutex;
    VideoSnapshot m_cachedSnapshot;
    bool m_hasCachedSnapshot = false;

    static constexpr int AUDIO_SAMPLE_RATE  = 48000;
    static constexpr int AUDIO_CHANNELS     = 1;
    static constexpr int INPUT_FRAME_BYTES  = 960 * 2;
    static constexpr int ENCODE_SAMPLES     = 1024;
    static constexpr int ENCODE_FRAME_BYTES = ENCODE_SAMPLES * 2;
    static constexpr int AUDIO_BITRATE      = 192000;
    static constexpr int VIDEO_BITRATE      = 5000000;

    int m_recWidth = VIDEO_WIDTH;
    int m_recHeight = VIDEO_HEIGHT;
    int m_recFps = VIDEO_FPS;
};

#endif // MEDIA_RECORDER_H
