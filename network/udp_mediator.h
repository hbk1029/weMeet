#ifndef UDP_MEDIATOR_H
#define UDP_MEDIATOR_H

#include "../Mediator/net_mediator.h"
#include "rtp_packeter.h"
#include <QtEndian>
#include <QUdpSocket>
#include <map>
#include <functional>
#include <QElapsedTimer>
#include <QQueue>
#include <QTimer>

typedef std::function<void(unsigned int ssrc, const QByteArray& payload, qint64 captureMs,
					unsigned short seq)> RtpCallback;

class RtcpManager;
class RtpRetrans;

class UdpMediator : public NetMediator
{
	Q_OBJECT
public:
	explicit UdpMediator(QObject* parent = nullptr);
	~UdpMediator() override;

	bool openNet() override;
	void closeNet() override;
	bool sendData(const char* data, int len) override;
	void transmitData(const char* data, int len) override;

	// UDP 独有：系统分配的本地端口
	unsigned short localPort() const;

	// SSRC 管理
	void registerSsrc(unsigned int ssrc, RtpCallback audioCallback, RtpCallback videoCallback);
	void removeSsrc(unsigned int ssrc);
	void clearSsrcs();

	void setRtcpManager(RtcpManager* mgr) { m_pRtcpManager = mgr; }
	void setRtpRetrans(RtpRetrans* p) { m_pRtpRetrans = p; }

private slots:
	void onReadyRead();
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
	void drainSendQueue();
#endif

private:
	Q_INVOKABLE void processPacket(QByteArray data, uint recvMs);
	void handleRtcp(const unsigned char* raw, int len, uint recvMs);
	void recordRecv(const RtpHeader& hdr, int len, uint recvMs);
	void checkLoss(const RtpHeader& hdr);
	void route(const RtpPacket& pkt, qint64 captureMs, uint recvMs);

	void popPending(unsigned int ssrc, const RtpCallback& audioCallback);
	void dropPending(unsigned int ssrc);
	void timeoutPending();
	void clearPending();
	bool sendNow(const char* data, int len);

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

	QUdpSocket* m_socket = nullptr;
	unsigned short m_localPort = 0;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
	QTimer m_sendTimer;
	QQueue<QByteArray> m_sendQueue;
	QElapsedTimer m_sendPaceClock;
	qint64 m_sendPaceLastNs = 0;
	qint64 m_sendPaceCreditNs = 0;
	quint64 m_sendQueueDropped = 0;
	quint64 m_sendRetryCount = 0;
	qint64 m_lastSendOverflowLogMs = 0;
	qint64 m_lastSendRetryLogMs = 0;
	// Four active simulcast layers average about 12 Mbps, but the camera and
	// screen keyframes can coincide once per GOP. Pace at two MTU-sized packets
	// per millisecond (about 22.4 Mbps) so those access units do not accumulate
	// 300 ms of FIFO latency. This remains below the old three-packet cadence
	// that produced Windows socket backpressure; failed writes are retried.
	static constexpr qint64 SEND_PACKET_INTERVAL_NS = 500000;
	// Never hand a large catch-up burst to the OS. One lost H.264 fragment drops
	// the complete access unit, so accumulated credit is consumed in small
	// batches with an event-loop yield between them.
	static constexpr int MAX_SEND_BATCH_PACKETS = 2;
	static constexpr qint64 MAX_SEND_CREDIT_NS = SEND_PACKET_INTERVAL_NS * 48;
	static constexpr int MAX_SEND_QUEUE_PACKETS = 4096;
#endif

	static constexpr size_t MAX_PENDING_PER_SSRC = 30;
	static constexpr size_t MAX_PENDING_TOTAL = 150;
	static constexpr unsigned int PENDING_TIMEOUT_MS = 3000;
};

#endif
