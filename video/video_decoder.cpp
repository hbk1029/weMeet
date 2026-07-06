#include "video_decoder.h"
#include "sei_timestamp.h"
#include "tracelog.h"
#include <QDebug>
#include <QElapsedTimer>
#include <QDateTime>
#include <vector>
#include <cstring>

VideoDecoder::VideoDecoder(QObject *parent) : QObject(parent) {}

bool VideoDecoder::init(int width, int height)
{
    m_width  = width;
    m_height = height;

    AVCodec* type = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!type) { qWarning() << "找不到H264解码器"; return false; }
    m_pDecoder = avcodec_alloc_context3(type);
    if (!m_pDecoder) { qWarning() << "创建H264解码器失败"; return false; }
    // 低延迟解码：单线程消除帧级多线程的内部缓冲延迟（帧线程会缓冲 N-1 帧才输出）
    m_pDecoder->thread_count = 1;
    m_pDecoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
    if (avcodec_open2(m_pDecoder, type, nullptr) < 0) {
        qWarning() << "打开H264解码器失败"; return false;
    }
    m_pFrame = av_frame_alloc();
    m_pBuffer = (uint8_t*)av_malloc(width * height * 3);
    m_pScaler = sws_getContext(width, height, AV_PIX_FMT_YUV420P,
                               width, height, AV_PIX_FMT_RGB24,
                               SWS_BICUBIC, nullptr, nullptr, nullptr);
    return true;
}

void VideoDecoder::destroy()
{
    if (m_pScaler) { sws_freeContext(m_pScaler); m_pScaler = nullptr; }
    if (m_pFrame)  { av_frame_free(&m_pFrame); }
    if (m_pBuffer) { av_free(m_pBuffer); m_pBuffer = nullptr; }
    if (m_pDecoder) {
        avcodec_send_packet(m_pDecoder, nullptr);
        avcodec_free_context(&m_pDecoder);
    }
}

// 检查 H.264 Annex B 数据是否包含 IDR NAL (type=5)
static bool hasIdrNal(const QByteArray& data)
{
    for (int i = 0; i < data.size() - 4; ++i) {
        if ((unsigned char)data[i] == 0 && (unsigned char)data[i+1] == 0) {
            int start = 0;
            if ((unsigned char)data[i+2] == 1)
                start = i + 3;
            else if ((unsigned char)data[i+2] == 0 && (unsigned char)data[i+3] == 1)
                start = i + 4;
            if (start > 0 && start < data.size()) {
                int nalType = (unsigned char)data[start] & 0x1F;
                if (nalType == 5) return true;  // IDR
            }
        }
    }
    return false;
}

// ── SEI 时间戳解析 ──────────────────────────────────────────

// 剥离防竞争字节：00 00 03 0X → 00 00 0X
static std::vector<uint8_t> removeEmulationPrevention(const uint8_t* data, int len)
{
    std::vector<uint8_t> out;
    out.reserve(len);
    int zeroRun = 0;
    for (int i = 0; i < len; ++i) {
        if (zeroRun == 2 && data[i] == 0x03) {
            zeroRun = 0;
            continue;
        }
        out.push_back(data[i]);
        zeroRun = (data[i] == 0x00) ? zeroRun + 1 : 0;
    }
    return out;
}

// 匹配 UUID + 提取大端序 int64_t captureMs
static bool parseSeiPayload(const uint8_t* payload, int payloadLen, int64_t& outCaptureMs)
{
    std::vector<uint8_t> clean = removeEmulationPrevention(payload, payloadLen);
    if (clean.size() < 24) return false;
    if (memcmp(clean.data(), SEI_UUID, 16) != 0) return false;

    const uint8_t* ts = clean.data() + 16;
    outCaptureMs = 0;
    for (int i = 0; i < 8; ++i)
        outCaptureMs = (outCaptureMs << 8) | ts[i];
    return true;
}

// 遍历 H.264 码流，定位自定义 SEI 并提取 captureMs；无匹配返回 -1
static int64_t extractCaptureMsFromSei(const QByteArray& data)
{
    const uint8_t* buf = reinterpret_cast<const uint8_t*>(data.constData());
    int len = data.size();
    int pos = 0;

    while (pos + 4 <= len) {
        if (buf[pos] != 0x00 || buf[pos+1] != 0x00) { ++pos; continue; }

        int startPos;
        if (pos + 3 <= len && buf[pos+2] == 0x01) {
            startPos = pos + 3; pos += 3;
        } else if (pos + 4 <= len && buf[pos+2] == 0x00 && buf[pos+3] == 0x01) {
            startPos = pos + 4; pos += 4;
        } else { ++pos; continue; }

        if (startPos + 1 > len) break;
        int nalType = buf[startPos] & 0x1F;
        if (nalType != 6) continue;  // 只处理 SEI

        int seiPos = startPos + 1;

        // payloadType（变长）
        int payloadType = 0;
        while (seiPos < len) {
            payloadType += static_cast<uint8_t>(buf[seiPos]);
            if (buf[seiPos] != 0xFF) { ++seiPos; break; }
            ++seiPos;
        }
        if (seiPos >= len) break;

        // payloadSize（变长）
        int payloadSize = 0;
        while (seiPos < len) {
            payloadSize += static_cast<uint8_t>(buf[seiPos]);
            if (buf[seiPos] != 0xFF) { ++seiPos; break; }
            ++seiPos;
        }
        if (seiPos >= len) break;
        if (payloadType != 5) { pos = seiPos + payloadSize; continue; }
        if (seiPos + payloadSize > len) break;

        int64_t capMs = -1;
        if (parseSeiPayload(&buf[seiPos], payloadSize, capMs))
            return capMs;

        pos = seiPos + payloadSize;
    }
    return -1;
}

// 获取当前系统时间 ms（单调递增，不受 NTP 跳变影响）
static qint64 wallMs()
{
    static QElapsedTimer t;
    static qint64 base = 0;
    if (base == 0) {
        base = QDateTime::currentMSecsSinceEpoch();
        t.start();
    }
    return base + t.elapsed();
}

void VideoDecoder::slot_decode(const QByteArray& data, qint64 captureMs)
{
    if (!m_pDecoder || !m_pFrame || !m_pScaler) return;

    // SEI 内嵌时间戳优先级高于外层携带的（绕过 SFU 可能的重写）
    int64_t seiMs = extractCaptureMsFromSei(data);
    if (seiMs >= 0)
        captureMs = seiMs;

    // ── 第一步：等首个 IDR（缺参考帧时 P/B 帧无意义）──
    if (!m_hasIdr) {
        static int skipCount = 0;
        if (hasIdrNal(data)) {
            m_hasIdr = true;
            m_catchUp = false;
            m_catchUpDropCount = 0;
            m_lastCapMs = 0;
            m_lastWallMs = 0;
            skipCount = 0;
            TRACE("VIDEODEC got first IDR after %d skips, len=%d", skipCount, data.size());
        } else {
            if (++skipCount <= 5 || skipCount % 100 == 0)
                TRACE("VIDEODEC wait-IDR skip #%d len=%d", skipCount, data.size());
            return;
        }
    }

    // ── 第二步：追帧模式 — 检查是否在追赶历史帧 ──
    qint64 nowMs = wallMs();
    bool isIdr = hasIdrNal(data);

    if (m_catchUp) {
        // 已在追帧模式：丢弃所有非 IDR 帧，直到下一个 IDR
        if (isIdr) {
            m_catchUp = false;
            TRACE("VIDEODEC catch-up END: got IDR, dropped=%d frames", m_catchUpDropCount);
            m_catchUpDropCount = 0;
            m_lastCapMs = 0;
            m_lastWallMs = 0;
            // IDR 到达，继续往下走解码流程
        } else {
            m_catchUpDropCount++;
            if (m_catchUpDropCount <= 5 || m_catchUpDropCount % 30 == 0)
                TRACE("VIDEODEC catch-up drop #%d capMs=%lld", m_catchUpDropCount, captureMs);
            return;
        }
    } else if (m_lastCapMs > 0 && m_lastWallMs > 0 && !isIdr) {
        // 正常模式：检测历史帧突发
        //   capDelta  = 发送端会话时钟的前进量
        //   wallDelta = 接收端真实时间的前进量
        //   若 capDelta >> wallDelta → 收到了远旧于当前时间的帧 → 进入追帧
        qint64 capDelta  = captureMs - m_lastCapMs;
        qint64 wallDelta = nowMs - m_lastWallMs;
        if (capDelta - wallDelta > CATCHUP_LAG_MS) {
            m_catchUp = true;
            m_catchUpDropCount = 0;
            TRACE("VIDEODEC catch-up START: capDelta=%lld wallDelta=%lld lag=%lldms",
                  capDelta, wallDelta, capDelta - wallDelta);
            return; // 当前帧也不解码，等 IDR
        }
    }

    // ── 第三步：正常解码 ──
    m_pendingCaptureMs = captureMs;

    AVPacket pkt = {};
    pkt.data = (uint8_t*)data.constData();
    pkt.size = data.size();
    if (avcodec_send_packet(m_pDecoder, &pkt) < 0) return;

    bool gotFrame = false;
    while (true) {
        int ret = avcodec_receive_frame(m_pDecoder, m_pFrame);
        if (ret == 0) {
            if (m_pFrame->width != m_width || m_pFrame->height != m_height) {
                m_width  = m_pFrame->width;
                m_height = m_pFrame->height;
                sws_freeContext(m_pScaler);
                m_pScaler = sws_getContext(m_width, m_height, AV_PIX_FMT_YUV420P,
                                           m_width, m_height, AV_PIX_FMT_RGB24,
                                           SWS_BICUBIC, nullptr, nullptr, nullptr);
                if (!m_pScaler) return;
                av_free(m_pBuffer);
                m_pBuffer = (uint8_t*)av_malloc(m_width * m_height * 3);
                if (!m_pBuffer) return;
            }

            uint8_t* dst[1] = {m_pBuffer};
            int stride[1] = {m_width * 3};
            sws_scale(m_pScaler, m_pFrame->data, m_pFrame->linesize,
                      0, m_height, dst, stride);

            QImage img(m_pBuffer, m_width, m_height, m_width * 3, QImage::Format_RGB888);
            Q_EMIT sig_decodedData(img.copy(), m_pendingCaptureMs);
            av_frame_unref(m_pFrame);
            gotFrame = true;
        } else if (ret == AVERROR(EAGAIN)) {
            break;
        } else {
            return;
        }
    }

    // ── 第四步：更新追帧追踪状态 ──
    if (gotFrame) {
        m_lastCapMs  = captureMs;
        m_lastWallMs = nowMs;
    }
}

void VideoDecoder::slot_reset()
{
    // 冲刷解码器内部缓冲
    if (m_pDecoder) {
        avcodec_send_packet(m_pDecoder, nullptr);   // 进入 drain 模式
        while (true) {
            int ret = avcodec_receive_frame(m_pDecoder, m_pFrame);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF || ret < 0)
                break;
            av_frame_unref(m_pFrame);
        }
        avcodec_flush_buffers(m_pDecoder);  // 退出 EOF 状态，复位解码器准备接收新流
    }
    // 重置所有状态
    m_hasIdr   = false;
    m_catchUp  = false;
    m_catchUpDropCount = 0;
    m_lastCapMs  = 0;
    m_lastWallMs = 0;
    TRACE("VIDEODEC reset: decoder flushed, state cleared");
}
