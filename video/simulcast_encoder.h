#ifndef SIMULCAST_ENCODER_H
#define SIMULCAST_ENCODER_H

#include <QObject>
#include <QImage>
#include <QByteArray>
#include <QThread>
#include <vector>
#include <memory>
#include <atomic>
#include <QMutex>

struct SimulcastConfig {
    int layerCount = 2;          // 层数，预留3层扩展
    struct Layer {
        int width;
        int height;
        int fps;
        int bitrate;             // bps
    };
    Layer layers[3];             // 最多3层
};

class VideoEncoder;

// 同时编码多分辨率视频流的编码器管理器
// 对上游(CameraCapture/ScreenCapture)暴露单帧输入, 对内管理N个VideoEncoder, 对下游通过信号layer参数区分
class SimulcastEncoder : public QObject
{
    Q_OBJECT
public:
    explicit SimulcastEncoder(QObject* parent = nullptr);
    ~SimulcastEncoder();

    bool init(const SimulcastConfig& cfg);
    void destroy();
    void start();
    void stop();

    // 逐层调整码率(RTCP AIMD回调)
    void setLayerBitrate(int layer, int bitrate);

signals:
    // layer: 0=低层, 1=高层; captureMs: 采集时间戳(ms), 来自CameraCapture/ScreenCapture的会话时钟
    void sig_encodedData(QByteArray data, int layer, qint64 captureMs);

public slots:
    // 采集帧入口(任意线程调用), 投递到工作线程
    void slot_encodeFrameWithMs(QImage img, qint64 captureMs);
    // 强制所有层下一帧输出IDR(新成员加入/loss recovery触发)
    void slot_requestKeyFrame();
private:
    void encodeFrameNow(const QImage& img, qint64 captureMs);
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    void drainPendingFrames();
    QMutex m_pendingMutex;
    QImage m_pendingFrame;
    qint64 m_pendingCaptureMs = 0;
    bool m_encodeScheduled = false;
    quint64 m_coalescedFrames = 0;
#endif
    SimulcastConfig m_config;
    std::vector<std::unique_ptr<VideoEncoder>> m_encoders;    // [0]=低层, [1]=高层
    QThread*       m_pThread = nullptr;
    std::atomic<bool>   m_started{false};
};

#endif // SIMULCAST_ENCODER_H
