#pragma once

#include <QObject>
#include <QByteArray>
#include <QQueue>
#include <QMutex>
#include <map>
#include <atomic>
#include "audio_common.h"
#include "opus_dec.h"
using namespace std;

struct AudioFrame {
    QByteArray pcm;
    qint64 captureMs = 0;
    unsigned int ssrc = 0;
};

extern "C" {
#include <SDL.h>
}

class AudioDsp;

class AudioPlayback : public QObject
{
    Q_OBJECT
public:
    explicit AudioPlayback(QObject *parent = nullptr);
    ~AudioPlayback();

    void setAudioDsp(AudioDsp* dsp) { m_pAudioDsp = dsp; }
    void start();
    void stop();

    // 音视频同步
    qint64 currentPlaybackTimeMs() const { return m_currentPlaybackMs.load(memory_order_acquire); }
    qint64 bufferTimeMs() const {
        qint64 latest  = m_latestEnqueuedMs.load(memory_order_acquire);
        qint64 playing = m_currentPlaybackMs.load(memory_order_acquire);
        return latest > playing ? latest - playing : 0;
    }

    // 接收远端音频：FEC 丢包恢复 + Opus 解码 → 入队播放
    void recvRemoteAudio(QByteArray data, qint64 captureMs = 0, unsigned int ssrc = 0,
                         unsigned short seq = 0);

    static constexpr int MIN_QUEUE_SIZE     = 5;
    static constexpr int MAX_QUEUE_SIZE    = 15;
    static constexpr int SSRC_BUF_MAX_FRAMES = 8;   // 每SSRC独立缓冲上限(160ms)
    static constexpr int FRAME_BYTES       = 960 * sizeof(int16_t);
    static constexpr int FRAME_DURATION_MS = 20;
    static constexpr int SEQ_WRAP          = 32768;

signals:
    void sig_remotePcmForMix(QByteArray pcm, unsigned int ssrc, qint64 captureMs);

public slots:
    void slot_playAudioFrame(QByteArray pcm, qint64 captureMs, unsigned int ssrc = 0);

private:
    static void playbackCallback(void *userdata, Uint8 *stream, int len);

    SDL_AudioDeviceID m_deviceId = 0;
    AudioDsp* m_pAudioDsp = nullptr;
    bool m_running = false;
    atomic<bool> m_isBuffered{false};

    QQueue<AudioFrame> m_playbackQueue;
    map<unsigned int, QQueue<AudioFrame>> m_ssrcBufs;  // 每SSRC独立缓冲
    QMutex m_mutex;
    map<unsigned int, OpusDec*> m_decoders;  // 每SSRC独立解码器
    OpusDec* getOrCreateDecoder(unsigned int ssrc);

    // 音视频同步
    atomic<qint64> m_currentPlaybackMs{0};
    atomic<qint64> m_latestEnqueuedMs{0};

    int m_enqCount     = 0;
    int m_callbackCount = 0;

    // FEC 丢包恢复
    map<unsigned int, unsigned short> m_lastSeq;
    int m_fecRecovered    = 0;
    int m_silenceInserted = 0;

    int checkLoss(unsigned int ssrc, unsigned short seq);
    void insertSilence(int gap, qint64 captureMs, unsigned int ssrc);
    void feedAecSilence();
    void feedAecPlayback(const int16_t* pcm, int bytes);
};
