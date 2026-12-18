#pragma once
#include <QObject>
#include <QQueue>
#include <map>
#include <functional>
#include "rtp_packeter.h"
#include "rtp_pacer.h"
class UdpClient;
class RtcpManager;
class RtpRetrans;
using RtpCallback = std::function<void(unsigned int, const QByteArray&, qint64, unsigned short)>;

// Media endpoint: framing, SSRC routing, retransmission hooks and RTCP demux.
// Kernel owns UdpClient and must keep it alive for this endpoint's lifetime.
class RtpClient : public QObject {
    Q_OBJECT
public:
    explicit RtpClient(UdpClient& udp, QObject* parent = nullptr);
    bool sendFrame(const QByteArray& data, unsigned char pt, unsigned int ssrc, qint64 captureMs);
    bool sendPacket(const char* data, int len);
    void registerSsrc(unsigned int ssrc, RtpCallback audioCallback, RtpCallback videoCallback);
    void removeSsrc(unsigned int ssrc);
    void clearSsrcs();
    void setRtcpManager(RtcpManager* manager) { m_pRtcpManager = manager; }
    void setRtpRetrans(RtpRetrans* retrans) { m_pRtpRetrans = retrans; }
signals:
    void packetSent(unsigned int ssrc);
private:
    bool sendNow(const char* data, int len);
    void processPacket(QByteArray data, uint recvMs);
    void handleRtcp(const unsigned char* raw, int len, uint recvMs);
    void recordRecv(const RtpHeader& hdr, int len, uint recvMs);
    void checkLoss(const RtpHeader& hdr);
    void route(const RtpPacket& pkt, qint64 captureMs, uint recvMs);
    void popPending(unsigned int ssrc, const RtpCallback& audioCallback);
    void dropPending(unsigned int ssrc);
    void timeoutPending();
    void clearPending();
    UdpClient& m_udp;
    RtpPacer m_pacer;
    std::map<unsigned int, unsigned short> m_sequences;
	struct SsrcHandlers {
		RtpCallback onAudio;
		RtpCallback onVideo;
	};
	struct PendingPacket {
		QByteArray payload;
		unsigned char pt;
		unsigned short seq;
		qint64 captureMs;
		unsigned int recvTimeMs;
	};

	std::map<unsigned int, SsrcHandlers> m_ssrcMap;
	std::map<unsigned int, FuABuffer> m_fuABuffers;
	std::map<unsigned int, QQueue<PendingPacket>> m_pendingPackets;
	size_t m_pendingTotal = 0;
	RtcpManager* m_pRtcpManager = nullptr;
	RtpRetrans* m_pRtpRetrans = nullptr;
	int m_recvCount = 0;

    static constexpr size_t MAX_PENDING_PER_SSRC = 30;
    static constexpr size_t MAX_PENDING_TOTAL = 150;
    static constexpr unsigned int PENDING_TIMEOUT_MS = 3000;
};
