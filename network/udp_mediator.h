#ifndef UDP_MEDIATOR_H
#define UDP_MEDIATOR_H

#include "../Mediator/net_mediator.h"
#include "rtp_packeter.h"
#include <QtEndian>
#include <QUdpSocket>
#include <map>
#include <functional>
#include <QQueue>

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

	static constexpr size_t MAX_PENDING_PER_SSRC = 30;
	static constexpr size_t MAX_PENDING_TOTAL = 150;
	static constexpr unsigned int PENDING_TIMEOUT_MS = 3000;
};

#endif
