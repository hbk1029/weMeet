#pragma once

#include <QObject>
#include <QTimer>
#include <QThread>
#include <QImage>
#include <QElapsedTimer>
#include <atomic>
#include <memory>
#include "video_enc.h"

using namespace std;

class ScreenCapture : public QObject
{
    Q_OBJECT
public:
    explicit ScreenCapture(QObject *parent = nullptr);
    ~ScreenCapture();

signals:
    void sig_videoFrame(QByteArray data);
    void sig_localPreviewFrame(QImage img);
    void sig_encodeFrame(QImage img);

public slots:
    void slot_start();
    void slot_stop();
    void closeAll(int timeoutMs = 3000);
    void slot_requestKeyFrame();
    void slot_frameDone();
    void setBitrate(int bitrate);
    VideoEnc* encoder() const { return m_pVideoEncoder.get(); }
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

private slots:
    void slot_capture();

private:
    QTimer* m_pTimer;
    QThread* m_pWorkerThread;
    unique_ptr<VideoEnc> m_pVideoEncoder;

    atomic<bool> m_isRunning{false};
    atomic<int> m_pendingCount{0};
    int m_frameCount = 0;
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
    int m_skipCount = 0;
};
