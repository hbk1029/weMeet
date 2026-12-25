#pragma once
#include <QObject>
#include <QQueue>
#include <map>
#include <functional>
#include "rtp_packeter.h"
#include "rtp_pacer.h"
class UdpClient;
class RtcpManager;
class RtpNack;
using RtpCallback = std::function<void(unsigned int, const QByteArray&, qint64, unsigned short)>;

// RTP 媒体传输会话：负责 RTP 封包/分片发送、视频配速、NACK/RTCP 挂载与按 SSRC 路由
// 由 MeetingManager 持有 UdpClient，且析构顺序保证 RtpSession 先于 UdpClient 销毁
class RtpSession : public QObject {
    Q_OBJECT
public:
    explicit RtpSession(UdpClient& udp, QObject* parent = nullptr);
    bool sendFrame(const QByteArray& data, RtpPT pt, unsigned int ssrc, qint64 captureMs);
    bool sendPacket(const char* data, int len);
    void registerSsrc(unsigned int ssrc, RtpCallback callback);
    void removeSsrc(unsigned int ssrc);
    void clearSsrcs();
    void setRtcpManager(RtcpManager* manager) { m_rtcpManager = manager; }
    void setRtpNack(RtpNack* nack) { m_rtpNack = nack; }
private:
    void processPacket(QByteArray data, uint recvMs);
    void handleRtcp(const unsigned char* raw, int len);
    void recordRecv(const RtpHeader& hdr, uint recvMs);
    void checkLoss(const RtpHeader& hdr);
    void route(const RtpPacket& pkt, qint64 captureMs, uint recvMs);
    void replayCachedPackets(unsigned int ssrc, const RtpCallback& audioCallback);
    void dropCachedPackets(unsigned int ssrc);
    void expireCachedPackets();
    void clearCachedPackets();
    UdpClient& m_udp;
    RtpPacer m_pacer;
    std::map<unsigned int, unsigned short> m_sequences;
	struct CachedPacket {
		QByteArray payload;
		unsigned short seq;
		qint64 captureMs;
		unsigned int recvTimeMs;
	};

	std::map<unsigned int, RtpCallback> m_ssrcMap;
	std::map<unsigned int, FuABuffer> m_fuABuffers;
	std::map<unsigned int, QQueue<CachedPacket>> m_cachedPackets;
	size_t m_cachedPacketCount = 0;
	RtcpManager* m_rtcpManager = nullptr;
	RtpNack* m_rtpNack = nullptr;
	int m_recvCount = 0;

    static constexpr size_t MAX_CACHED_PER_SSRC = 30;
    static constexpr size_t MAX_CACHED_TOTAL = 150;
    static constexpr unsigned int CACHE_TIMEOUT_MS = 3000;
};
