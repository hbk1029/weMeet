#include "media/media_session.h"
#include "common/trace_log.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <cmath>

MediaSession::MediaSession(QObject* parent)
    : QObject(parent)
{
    m_recorder = std::make_unique<MediaRecorder>(nullptr);
    connect(m_recorder.get(), &MediaRecorder::sig_recordingStart,
            this, &MediaSession::sig_recordingStarted);
    connect(m_recorder.get(), &MediaRecorder::sig_recordingStop,
            this, &MediaSession::sig_recordingStopped);

    m_recordFrameTimer = new QTimer(this);
    connect(m_recordFrameTimer, &QTimer::timeout, this, &MediaSession::pushRecordFrame);
}

MediaSession::~MediaSession()
{
    shutdown();
}

void MediaSession::start()
{
    m_shutDown = false;
    m_clock.start();
    initAudioPipe();
    initVideoPipe();
    initSyncer();
}

void MediaSession::resetRemoteStreams()
{
    m_syncer.clear();
    destroyAllCameraDecoders();
    if (m_screenDecoder) {
        m_screenDecoder->reset();
    }
    if (m_audioPlayback) {
        m_audioPlayback->clearStreams();
    }
    m_memberNames.clear();
    m_remoteAudioPcm.clear();
    m_hasRemoteScreen = false;
    m_remoteScreenUserId = 0;
    m_screenFrame = {};
    m_mutedByHost = false;
}

void MediaSession::shutdown()
{
    if (m_shutDown) return;
    m_shutDown = true;

    m_syncer.clear();
    if (m_recordFrameTimer) m_recordFrameTimer->stop();
    stopRecording();

    // 1. 先停本地采集线程（停机时不向远端发送空帧）
    m_cameraCapture.reset();
    m_cameraOn = false;
    if (m_screenCapture) {
        m_screenCapture->closeAll();
        m_screenCapture.reset();
    }
    m_screenOn = false;

    // 2. 停音频采集与播放线程，再释放编码器与 DSP
    if (m_audioCapture) {
        disconnect(m_audioCapture.get(), nullptr, this, nullptr);
        m_audioCapture->stop();
        m_audioCapture.reset();
    }
    if (m_audioPlayback) {
        disconnect(m_audioPlayback.get(), nullptr, this, nullptr);
        m_audioPlayback->stop();
        m_audioPlayback->setAudioDsp(nullptr);
        m_audioPlayback.reset();
    }
    m_audioEncoder.reset();
    m_audioDsp.reset();
    m_selfMuted = true;

    // 3. 停所有远端解码线程与编码器线程
    destroyAllCameraDecoders();
    m_screenDecoder.reset();
    m_cameraEncoder.reset();
    m_screenEncoder.reset();

    // 4. 销毁录制器（阻塞等待 RecorderThread 写完 MP4 收尾）
    m_recorder.reset();
    m_remoteAudioPcm.clear();
    m_localFrame = {};
    m_screenFrame = {};

    // 清除各工作线程停机前已投递到主线程队列的残留跨线程事件
    QCoreApplication::removePostedEvents(this, QEvent::MetaCall);
}

// =========================================================================
// 管线初始化
// =========================================================================

void MediaSession::initAudioPipe()
{
    m_audioPlayback.reset();
    if (m_audioCapture) {
        m_audioCapture->stop();
        m_audioCapture.reset();
    }
    m_audioEncoder.reset();
    m_audioDsp.reset();

    TRACE("AUDIO_PIPE init start");
    m_audioCapture = std::make_unique<AudioCapture>(this);
    m_audioCapture->setSessionClock(&m_clock);
    const bool capOk = m_audioCapture->init();
    TRACE("AUDIO_PIPE capture init=%d", capOk);

    m_audioPlayback = std::make_unique<AudioPlayback>(this);
    const bool playOk = m_audioPlayback->init();
    TRACE("AUDIO_PIPE playback init=%d", playOk);

    m_audioEncoder = std::make_unique<AudioEncoder>(this);
    m_audioEncoder->init(48000, 960);

    m_audioDsp = std::make_unique<AudioDsp>();
    if (m_audioDsp->init(48000, 960)) {
        m_audioPlayback->setAudioDsp(m_audioDsp.get());
        TRACE("AUDIO_PIPE AudioDsp 已启用: AEC + 降噪 + 残余回声抑制 + AGC");
    } else {
        TRACE("AUDIO_PIPE AudioDsp 初始化失败，回退到原始音频");
        m_audioDsp.reset();
    }

    connect(m_audioCapture.get(), &AudioCapture::sig_audioFrame, this,
            [this](QByteArray frame, qint64 captureMs) {
        if (frame.size() != AudioCapture::FRAME_BYTES) return;
        if (m_audioDsp) {
            m_audioDsp->processCapture(reinterpret_cast<spx_int16_t*>(frame.data()));
        }
        if (m_audioEncoder) {
            m_audioEncoder->encode(frame, captureMs);
        }
        mixAudioFrames(frame);
    });

    connect(m_audioEncoder.get(), &AudioEncoder::sig_encodedData, this,
            [this](QByteArray data, qint64 captureMs) {
        if (!m_selfMuted && !m_mutedByHost) {
            Q_EMIT sig_audioEncoded(data, captureMs);
        }
    });

    connect(m_audioPlayback.get(), &AudioPlayback::sig_remoteAudioMixed, this,
            [this](QByteArray pcm) {
        if (isRecording()) {
            m_remoteAudioPcm = std::move(pcm);
        }
    });
}

void MediaSession::initVideoPipe()
{
    m_cameraCapture.reset();
    if (m_screenCapture) {
        m_screenCapture->closeAll();
        m_screenCapture.reset();
    }
    destroyAllCameraDecoders();
    m_screenDecoder.reset();

    m_screenCapture = std::make_unique<ScreenCapture>(nullptr);
    m_screenDecoder = std::make_unique<VideoDecoder>(nullptr);
    m_screenDecoder->init();

    m_hasRemoteScreen = false;
    m_remoteScreenUserId = 0;

    connect(m_screenDecoder.get(), &VideoDecoder::sig_decodedData, this,
            [this](YuvFrame yuv, int w, int h, qint64, unsigned int) {
        if (!m_hasRemoteScreen) {
            m_hasRemoteScreen = true;
            if (m_screenOn) {
                stopScreen();
                Q_EMIT sig_localScreenStopped();
            }
            Q_EMIT sig_remoteScreenStarted(getMemberName(m_remoteScreenUserId));
        }

        // 屏幕共享优先低延迟，解码后直接上屏，不经过音画同步器
        Q_EMIT sig_screenFrame(yuv, w, h);
        m_screenFrame = RecordFrame::fromYuv(yuv, w, h);
    });

    // 摄像头双层编码器
    m_cameraEncoder = std::make_unique<SimulcastEncoder>(nullptr);
    {
        SimulcastConfig cfg;
        cfg.layerCount = 2;
        cfg.layers[0] = {320, 240, CameraCapture::FRAME_RATE, CAMERA_LOW_BITRATE};
        cfg.layers[1] = {CameraCapture::IMAGE_WIDTH, CameraCapture::IMAGE_HEIGHT,
                         CameraCapture::FRAME_RATE, CAMERA_HIGH_BITRATE};
        m_cameraEncoder->init(cfg);
    }

    // 屏幕共享双层编码器
    m_screenEncoder = std::make_unique<SimulcastEncoder>(nullptr);
    {
        SimulcastConfig cfg;
        cfg.layerCount = 2;
        const QSize screenHigh = ScreenCapture::preferredHighSize();
        const QSize screenLow  = ScreenCapture::preferredLowSize();
        cfg.layers[0] = {screenLow.width(), screenLow.height(),
                         ScreenCapture::SCREEN_FRAME_RATE, SCREEN_LOW_BITRATE};
        cfg.layers[1] = {screenHigh.width(), screenHigh.height(),
                         ScreenCapture::SCREEN_FRAME_RATE, SCREEN_HIGH_BITRATE};
        m_screenEncoder->init(cfg);
        m_screenCapture->setTargetSize(screenHigh);
    }
    m_screenCapture->setEncoder(m_screenEncoder.get());

    connect(m_cameraEncoder.get(), &SimulcastEncoder::sig_encodedData, this,
            [this](QByteArray data, int layer, qint64 captureMs) {
        Q_EMIT sig_videoEncoded(data, STREAM_CAMERA, layer, captureMs);
    });
    connect(m_screenEncoder.get(), &SimulcastEncoder::sig_encodedData, this,
            [this](QByteArray data, int layer, qint64 captureMs) {
        Q_EMIT sig_videoEncoded(data, STREAM_SCREEN, layer, captureMs);
    });

    connect(m_screenCapture.get(), &ScreenCapture::sig_localPreviewYuv, this,
            [this](YuvFrame yuv, int w, int h) {
        Q_EMIT sig_screenFrame(std::move(yuv), w, h);
    });
    connect(m_screenCapture.get(), &ScreenCapture::sig_recordingFrameReady, this,
            [this](const QImage& img) {
        m_screenFrame = RecordFrame::fromImage(img);
    }, Qt::QueuedConnection);
}

void MediaSession::initSyncer()
{
    m_syncer.setAudioClock([this](int userId) {
        return m_audioPlayback ? m_audioPlayback->getPlaybackMs(userId) : 0;
    });
    m_syncer.setKeyFrameCallback([this](int userId) {
        if (userId > 0) {
            Q_EMIT sig_requestKeyFrame(userId, STREAM_CAMERA);
        }
    });
}

// =========================================================================
// 本地采集开关
// =========================================================================

void MediaSession::setMicMuted(bool muted)
{
    if (m_mutedByHost) return;
    m_selfMuted = muted;
}

void MediaSession::setMutedByHost(bool muted)
{
    m_mutedByHost = muted;
    if (muted) {
        m_selfMuted = true;
    }
}

bool MediaSession::startCamera()
{
    if (m_cameraOn) return true;

    m_cameraCapture = std::make_unique<CameraCapture>(nullptr);
    m_cameraCapture->setEncoder(m_cameraEncoder.get());
    m_cameraCapture->setSessionClock(&m_clock);
    if (!m_cameraCapture->init()) {
        m_cameraCapture.reset();
        return false;
    }

    connect(m_cameraCapture.get(), &CameraCapture::sig_localPreviewFrame, this,
            [this](QImage img) {
        m_localFrame = RecordFrame::fromImage(img);
        Q_EMIT sig_localCameraFrame(img);
    });

    if (m_cameraEncoder) m_cameraEncoder->start();
    m_cameraOn = true;
    requestKeyFrame(STREAM_CAMERA);
    return true;
}

void MediaSession::stopCamera()
{
    if (!m_cameraOn && !m_cameraCapture) return;

    if (m_cameraEncoder) m_cameraEncoder->stop();
    m_cameraCapture.reset();
    m_cameraOn = false;
    m_localFrame = {};

    QMetaObject::invokeMethod(this, [this]() {
        Q_EMIT sig_videoEncoded(QByteArray(), STREAM_CAMERA, 0, 0);
    }, Qt::QueuedConnection);
}

void MediaSession::startScreen()
{
    if (!m_screenCapture || m_screenOn || m_hasRemoteScreen) return;

    m_screenOn = true;
    if (m_screenEncoder) m_screenEncoder->start();
    m_screenCapture->setSessionClock(&m_clock);
    m_screenCapture->slot_start();
    requestKeyFrame(STREAM_SCREEN);
}

void MediaSession::stopScreen()
{
    if (!m_screenOn) return;

    if (m_screenEncoder) m_screenEncoder->stop();
    if (m_screenCapture) {
        m_screenCapture->slot_stop();
    }
    m_screenOn = false;
    m_screenFrame = {};

    QMetaObject::invokeMethod(this, [this]() {
        Q_EMIT sig_videoEncoded(QByteArray(), STREAM_SCREEN, 0, 0);
    }, Qt::QueuedConnection);
}

// =========================================================================
// 本地录制控制
// =========================================================================

void MediaSession::startRecording(const QString& filePath)
{
    if (filePath.isEmpty() || isRecording() || !m_recorder) return;

    QDir().mkpath(QFileInfo(filePath).absolutePath());
    m_recorder->start(filePath, MediaRecorder::VIDEO_WIDTH,
                      MediaRecorder::VIDEO_HEIGHT, MediaRecorder::VIDEO_FPS);
    m_recordFrameTimer->start(1000 / MediaRecorder::VIDEO_FPS);
}

void MediaSession::stopRecording()
{
    if (m_recordFrameTimer) m_recordFrameTimer->stop();
    if (m_recorder && m_recorder->isRecording()) {
        m_recorder->stop();
    }
    m_remoteAudioPcm.clear();
}

bool MediaSession::isRecording() const
{
    return m_recorder && m_recorder->isRecording();
}

void MediaSession::mixAudioFrames(const QByteArray& localPcm)
{
    if (!isRecording()) return;

    constexpr int frameSize    = AudioCapture::FRAME_BYTES;
    constexpr int frameSamples = AudioCapture::SAMPLES;

    const bool isMicOn   = !m_selfMuted && !m_mutedByHost && localPcm.size() >= frameSize;
    const bool hasRemote = m_remoteAudioPcm.size() >= frameSize;

    if (!isMicOn && !hasRemote) {
        m_remoteAudioPcm.clear();
        m_recorder->pushAudio(QByteArray(frameSize, '\0'));
        return;
    }
    if (isMicOn && !hasRemote) {
        m_recorder->pushAudio(localPcm.left(frameSize));
        return;
    }
    if (!isMicOn && hasRemote) {
        m_recorder->pushAudio(m_remoteAudioPcm.left(frameSize));
        m_remoteAudioPcm.clear();
        return;
    }

    QByteArray mixed(frameSize, Qt::Uninitialized);
    const auto* localPtr  = reinterpret_cast<const int16_t*>(localPcm.constData());
    const auto* remotePtr = reinterpret_cast<const int16_t*>(m_remoteAudioPcm.constData());
    auto* mixedPtr        = reinterpret_cast<int16_t*>(mixed.data());
    for (int i = 0; i < frameSamples; ++i) {
        const double sum = static_cast<double>(localPtr[i]) + static_cast<double>(remotePtr[i]);
        mixedPtr[i] = static_cast<int16_t>(std::tanh(sum / 32768.0) * 32767.0);
    }

    m_remoteAudioPcm.clear();
    m_recorder->pushAudio(mixed);
}

void MediaSession::pushRecordFrame()
{
    if (!isRecording()) return;

    constexpr int cw = MediaRecorder::VIDEO_WIDTH;
    constexpr int ch = MediaRecorder::VIDEO_HEIGHT;

    const bool hasScreen = (m_screenOn || m_hasRemoteScreen) && m_screenFrame.isValid();

    struct CamSource {
        RecordFrame frame;
        QString label;
    };
    QVector<CamSource> cameras;
    if (m_cameraOn && m_localFrame.isValid()) {
        cameras.push_back({m_localFrame, QString::fromUtf8("我")});
    }
    for (const auto& kv : m_cameraDecoders) {
        auto fit = m_remoteFrames.find(kv.first);
        if (fit != m_remoteFrames.end() && fit->second.isValid()) {
            cameras.push_back({fit->second, getMemberName(kv.first)});
        }
    }

    VideoSnapshot snapshot;
    if (hasScreen) {
        if (cameras.isEmpty()) {
            snapshot.push_back({m_screenFrame, QRect(0, 0, cw, ch), QString(), false, 0});
        } else {
            const int gap = qMax(4, ch / 120);
            const int minStripW = cw * 16 / 100;
            const int maxStripW = cw * 22 / 100;
            const int idealScreenW = m_screenFrame.width() * ch / m_screenFrame.height();
            const int screenW = qBound(cw - maxStripW - gap, idealScreenW, cw - minStripW - gap);
            const int stripX = screenW + gap;
            const int blockW = cw - stripX - gap;
            snapshot.push_back({m_screenFrame, QRect(0, 0, screenW, ch), QString(), false, 0});

            const int maxSide = qMin(4, cameras.size());
            const int maxBlockH = (ch - gap * (maxSide + 1)) / maxSide;
            // 与会议界面右侧栏一致：从顶部开始依次向下等距排列
            int y = gap;
            for (int i = 0; i < maxSide; ++i) {
                const int idealH = blockW * cameras[i].frame.height() / cameras[i].frame.width();
                const int h = qMin(idealH, maxBlockH);
                snapshot.push_back({cameras[i].frame, QRect(stripX, y, blockW, h),
                                    cameras[i].label, true, 8});
                y += h + gap;
            }
        }
    } else if (!cameras.isEmpty()) {
        const int gap = qMax(4, ch / 180);
        const int n = cameras.size();
        const int cols = (n == 1) ? 1 : (n <= 4 ? 2 : 3);
        const int rows = (n + cols - 1) / cols;
        const int cellW = (cw - gap * (cols - 1)) / cols;
        const int cellH = (ch - gap * (rows - 1)) / rows;

        for (int i = 0; i < n; ++i) {
            const int r = i / cols;
            const int c = i % cols;
            const int x = c * (cellW + gap);
            const int y = r * (cellH + gap);
            snapshot.push_back({cameras[i].frame, QRect(x, y, cellW, cellH),
                                cameras[i].label, true, 0});
        }
    }

    m_recorder->pushVideo(snapshot);
}

// =========================================================================
// 远端媒体入包与成员同步
// =========================================================================

void MediaSession::setMemberName(int userId, const QString& name)
{
    m_memberNames[userId] = name;
}

void MediaSession::removeMember(int userId)
{
    if (m_audioPlayback) m_audioPlayback->removeStream(userId);
    m_memberNames.erase(userId);

    if (m_remoteScreenUserId == userId) {
        clearScreenDecoder();
    }
    if (m_cameraDecoders.count(userId) > 0) {
        clearCameraDecoder(userId);
    }
}

void MediaSession::pushRemotePacket(int userId, StreamType type,
                                    const QByteArray& payload, qint64 captureMs,
                                    unsigned int ssrc, uint16_t seq)
{
    switch (type) {
    case STREAM_AUDIO:
        if (m_audioPlayback) {
            m_audioPlayback->pushPacket(payload, captureMs, userId, seq);
        }
        break;
    case STREAM_CAMERA:
        if (VideoDecoder* decoder = getOrCreateCameraDecoder(userId)) {
            decoder->pushPacket(payload, captureMs, ssrc);
        }
        break;
    case STREAM_SCREEN:
        if (m_remoteScreenUserId != userId) {
            m_remoteScreenUserId = userId;
        }
        if (m_screenDecoder) {
            m_screenDecoder->pushPacket(payload, captureMs, ssrc);
        }
        break;
    }
}

void MediaSession::clearRemoteVideo(int userId, StreamType type)
{
    if (type == STREAM_SCREEN) {
        if (m_remoteScreenUserId == 0 || m_remoteScreenUserId == userId) {
            clearScreenDecoder();
        }
    } else if (type == STREAM_CAMERA) {
        clearCameraDecoder(userId);
    }
}

void MediaSession::requestKeyFrame(int videoSource)
{
    auto* enc = (videoSource == STREAM_SCREEN) ? m_screenEncoder.get() : m_cameraEncoder.get();
    if (enc) enc->slot_requestKeyFrame();
}

void MediaSession::setEncoderLayerBitrate(int videoSource, int layer, int bitrate)
{
    auto* enc = (videoSource == STREAM_SCREEN) ? m_screenEncoder.get() : m_cameraEncoder.get();
    if (enc) enc->setLayerBitrate(layer, bitrate);
}

// =========================================================================
// 内部辅助
// =========================================================================

VideoDecoder* MediaSession::getOrCreateCameraDecoder(int userId)
{
    auto it = m_cameraDecoders.find(userId);
    if (it != m_cameraDecoders.end()) {
        return it->second.get();
    }

    auto decoder = std::make_unique<VideoDecoder>(nullptr);
    decoder->init();
    VideoDecoder* rawDecoder = decoder.get();

    connect(rawDecoder, &VideoDecoder::sig_decodedData, this,
            [this, userId, source = QPointer<VideoDecoder>(rawDecoder)](
                YuvFrame yuv, int w, int h, qint64 captureMs, unsigned int ssrc) {
        auto dit = m_cameraDecoders.find(userId);
        if (!source || dit == m_cameraDecoders.end() || dit->second.get() != source) {
            return;
        }

        if (!m_syncer.shouldRender(userId, ssrc, captureMs)) {
            return;
        }

        Q_EMIT sig_remoteCameraFrame(userId, yuv, w, h);
        m_remoteFrames[userId] = RecordFrame::fromYuv(yuv, w, h);
    });

    m_cameraDecoders[userId] = std::move(decoder);
    TRACE("VIDEO created decoder for userId=%d", userId);
    return rawDecoder;
}

void MediaSession::clearCameraDecoder(int userId)
{
    m_syncer.removeStream(userId);
    m_cameraDecoders.erase(userId);
    m_remoteFrames.erase(userId);
    Q_EMIT sig_remoteCameraRemoved(userId);
}

void MediaSession::clearScreenDecoder()
{
    if (m_screenDecoder) {
        m_screenDecoder->reset();
    }
    m_hasRemoteScreen = false;
    m_remoteScreenUserId = 0;
    m_screenFrame = {};
    Q_EMIT sig_remoteScreenStopped();
}

void MediaSession::destroyAllCameraDecoders()
{
    for (const auto& kv : m_cameraDecoders) {
        m_syncer.removeStream(kv.first);
    }
    m_cameraDecoders.clear();
    m_remoteFrames.clear();
}

QString MediaSession::getMemberName(int userId) const
{
    auto it = m_memberNames.find(userId);
    if (it != m_memberNames.end() && !it->second.isEmpty()) {
        return it->second;
    }
    return QString::fromUtf8("User%1").arg(userId);
}
