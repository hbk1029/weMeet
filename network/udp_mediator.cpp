#include "udp_mediator.h"
#include "rtcp_manager.h"
#include "rtp_retrans.h"
#include "../tracelog.h"
#include <QDebug>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QNetworkProxy>
#ifdef FEATURE_RTC_QOS_TELEMETRY
#include "../telemetry/rtc_qos_collector.h"
#endif

// ── 工具函数 ──────────────────────────────────────────────────

static qint64 nowMs() {
	static QElapsedTimer t;
	if (!t.isValid()) t.start();
	return t.elapsed();
}

static qint64 toCaptureMs(unsigned char pt, unsigned int rtpTs)
{
	if (pt == PT_OPUS)
		return rtpTs / 48;
	if (pt == PT_H264 || pt == PT_SCREEN)
		return rtpTs / 90;
	return 0;
}

// ── 构造/析构 ────────────────────────────────────────────────

UdpMediator::UdpMediator(QObject* parent)
	: NetMediator()
{
	m_socket = new QUdpSocket(this);
	m_socket->setProxy(QNetworkProxy::NoProxy);  // 绕过系统代理
	connect(m_socket, &QUdpSocket::readyRead, this, &UdpMediator::onReadyRead);
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
	m_sendTimer.setTimerType(Qt::PreciseTimer);
	m_sendTimer.setInterval(1);
	connect(&m_sendTimer, &QTimer::timeout,
			this, &UdpMediator::drainSendQueue);
#endif
}

UdpMediator::~UdpMediator() { closeNet(); }

// ── 地址 ──────────────────────────────────────────────────────

unsigned short UdpMediator::localPort() const {
	return m_localPort;
}

// ── 生命周期 ─────────────────────────────────────────────────

bool UdpMediator::openNet() {
#ifndef FEATURE_RTC_CAPTURE_PIPELINE_V2
	m_socket->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption,
					  4 * 1024 * 1024);
	m_socket->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption,
					  4 * 1024 * 1024);
#endif
	if (!m_socket->bind(QHostAddress::Any, 0, QUdpSocket::ShareAddress)) {
		qWarning() << "[UdpMediator] bind failed:" << m_socket->errorString();
		return false;
	}
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
	// QUdpSocket does not have a native descriptor until bind() succeeds on
	// Windows. Apply the larger media buffers afterwards so the option reaches
	// the real socket instead of being silently lost during construction.
	constexpr int requestedBufferBytes = 8 * 1024 * 1024;
	m_socket->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption,
					  requestedBufferBytes);
	m_socket->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption,
					  requestedBufferBytes);
	TRACE("UDP_SOCKET_BUFFERS requested=%d recv=%d send=%d",
		requestedBufferBytes,
		m_socket->socketOption(QAbstractSocket::ReceiveBufferSizeSocketOption).toInt(),
		m_socket->socketOption(QAbstractSocket::SendBufferSizeSocketOption).toInt());
#endif
	m_localPort = m_socket->localPort();
	qDebug() << "[UdpMediator] bound to port" << m_localPort;
	return true;
}

void UdpMediator::closeNet() {
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
	m_sendTimer.stop();
	m_sendQueue.clear();
	m_sendPaceClock.invalidate();
	m_sendPaceLastNs = 0;
	m_sendPaceCreditNs = 0;
	m_sendQueueDropped = 0;
	m_sendRetryCount = 0;
	m_lastSendOverflowLogMs = 0;
	m_lastSendRetryLogMs = 0;
#endif
	m_socket->close();
	clearPending();
}

// ── 发送 ─────────────────────────────────────────────────────

bool UdpMediator::sendNow(const char* data, int len) {
	qint64 n = m_socket->writeDatagram(data, len, QHostAddress(m_serverIP), m_serverPort);
	bool ok = (n == len);

	const auto* raw = reinterpret_cast<const unsigned char*>(data);
	if (ok && m_pRtcpManager && len >= 12 && !RtpPacketer::isRtcp(raw, len)) {
		RtpHeader hdr = RtpPacketer::readHeader(raw, len);
		if (hdr.ssrc > 0)
			m_pRtcpManager->recordSent(hdr.ssrc, len, hdr.timestamp);
	}
#ifdef FEATURE_RTC_QOS_TELEMETRY
	if (ok && len >= 12 && !RtpPacketer::isRtcp(raw, len)) {
		const RtpHeader hdr = RtpPacketer::readHeader(raw, len);
		RtcQosCollector::instance()->recordRtpSent(hdr.ssrc, len);
	}
#endif
	return ok;
}

bool UdpMediator::sendData(const char* data, int len) {
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
	if (data && len >= RtpPacketer::RTP_HEADER_SIZE) {
		const auto* raw = reinterpret_cast<const unsigned char*>(data);
		if (!RtpPacketer::isRtcp(raw, len)) {
			const RtpHeader header = RtpPacketer::readHeader(raw, len);
			if (header.pt == PT_H264 || header.pt == PT_SCREEN) {
				if (m_sendQueue.size() >= MAX_SEND_QUEUE_PACKETS) {
					++m_sendQueueDropped;
#ifdef FEATURE_RTC_QOS_TELEMETRY
					RtcQosCollector::instance()->recordQueueDrop(header.ssrc);
#endif
					const qint64 ts = nowMs();
					if (m_lastSendOverflowLogMs == 0 ||
						ts - m_lastSendOverflowLogMs >= 1000) {
						TRACE("UDP_SEND_QUEUE overflow packets=%d dropped=%llu",
							m_sendQueue.size(),
							static_cast<unsigned long long>(m_sendQueueDropped));
						m_lastSendOverflowLogMs = ts;
					}
					return false;
				}
				m_sendQueue.enqueue(QByteArray(data, len));
				if (!m_sendTimer.isActive()) {
					m_sendPaceClock.restart();
					m_sendPaceLastNs = 0;
					m_sendPaceCreditNs = 0;
					m_sendTimer.setInterval(1);
					m_sendTimer.start();
				}
				return true;
			}
		}
	}
#endif
	return sendNow(data, len);
}

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
void UdpMediator::drainSendQueue()
{
	if (!m_sendPaceClock.isValid()) {
		m_sendPaceClock.start();
		m_sendPaceLastNs = 0;
	}

	const qint64 nowNs = m_sendPaceClock.nsecsElapsed();
	const qint64 elapsedNs = qMax<qint64>(0, nowNs - m_sendPaceLastNs);
	m_sendPaceLastNs = nowNs;
	m_sendPaceCreditNs = qMin(MAX_SEND_CREDIT_NS,
		m_sendPaceCreditNs + elapsedNs);

	const int allowance = qMin(MAX_SEND_BATCH_PACKETS,
		static_cast<int>(m_sendPaceCreditNs / SEND_PACKET_INTERVAL_NS));
	if (allowance <= 0) return;

	int sentPackets = 0;
	bool sendBlocked = false;
	while (!m_sendQueue.isEmpty() && sentPackets < allowance) {
		const QByteArray& packet = m_sendQueue.head();
		if (!sendNow(packet.constData(), packet.size())) {
			sendBlocked = true;
			++m_sendRetryCount;
			const qint64 ts = nowMs();
			if (m_lastSendRetryLogMs == 0
					|| ts - m_lastSendRetryLogMs >= 1000) {
				const QByteArray error = m_socket->errorString().toLocal8Bit();
				TRACE("UDP_SEND_RETRY queue=%d retries=%llu socketError=%d detail=%s",
					m_sendQueue.size(),
					static_cast<unsigned long long>(m_sendRetryCount),
					static_cast<int>(m_socket->error()), error.constData());
				m_lastSendRetryLogMs = ts;
			}
			break;
		}
		m_sendQueue.dequeue();
		++sentPackets;
	}
	m_sendPaceCreditNs -= static_cast<qint64>(sentPackets) * SEND_PACKET_INTERVAL_NS;

	if (m_sendQueue.isEmpty()) {
		m_sendTimer.stop();
		m_sendTimer.setInterval(1);
		m_sendPaceClock.invalidate();
		m_sendPaceLastNs = 0;
		m_sendPaceCreditNs = 0;
	}
	else {
		// Spend accumulated credit promptly, but only two packets per callback.
		// A zero-interval continuation yields to other posted events and avoids the
		// 24-packet bursts that showed up as regular NACKs on the hardware run.
		m_sendTimer.setInterval(sendBlocked ? 1
			: (m_sendPaceCreditNs >= SEND_PACKET_INTERVAL_NS ? 0 : 1));
	}
}
#endif

// ── 接收：收包线程 → 主线程 ──────────────────────────────────

void UdpMediator::transmitData(const char* data, int len) {
	if (len < 12) return;
	qint64 ts = nowMs();
	QMetaObject::invokeMethod(this, "processPacket", Qt::QueuedConnection,
				  Q_ARG(QByteArray, QByteArray(data, len)),
				  Q_ARG(uint, ts));
}

// ── QUdpSocket 就绪槽 ─────────────────────────────────────────

void UdpMediator::onReadyRead() {
	while (m_socket->hasPendingDatagrams()) {
		QByteArray buf(m_socket->pendingDatagramSize(), Qt::Uninitialized);
		qint64 n = m_socket->readDatagram(buf.data(), buf.size());
		if (n > 0) {
			buf.resize(static_cast<int>(n));
			// readyRead and UdpMediator already share the socket thread. Queuing
			// every RTP fragment back to the same event loop created hundreds of
			// redundant events per video frame and delayed completed frames.
			processPacket(buf, static_cast<uint>(nowMs()));
		}
	}
}

// ── 接收管线（主线程）─────────────────────────────────────────
//
//  RTCP? → handleRtcp
//  RTP:    readHeader → recordRecv → checkLoss → unpack → route

void UdpMediator::processPacket(QByteArray data, uint recvMs) {
	const unsigned char* raw = reinterpret_cast<const unsigned char*>(data.constData());
	int len = data.size();

	if (RtpPacketer::isRtcp(raw, len)) {
		handleRtcp(raw, len, recvMs);
		return;
	}

	RtpHeader hdr = RtpPacketer::readHeader(raw, len);
	recordRecv(hdr, len, recvMs);
	checkLoss(hdr);

	RtpPacket pkt = RtpPacketer::unpack(raw, len, m_fuABuffers);
	if (pkt.payload.isEmpty()) return;

	++m_recvCount;
	route(pkt, toCaptureMs(pkt.header.pt, pkt.header.timestamp), recvMs);
}

// ── 管线步骤 ─────────────────────────────────────────────────

void UdpMediator::handleRtcp(const unsigned char* raw, int len, uint recvMs) {
	if (m_pRtcpManager)
		m_pRtcpManager->processRtcpPacket(raw, len, recvMs);
}

void UdpMediator::recordRecv(const RtpHeader& hdr, int len, uint recvMs) {
	if (m_pRtcpManager && hdr.ssrc > 0)
		m_pRtcpManager->recordReceived(hdr.ssrc, hdr.seq, len, hdr.timestamp, recvMs, hdr.pt);
#ifdef FEATURE_RTC_QOS_TELEMETRY
	RtcQosCollector::instance()->recordRtpReceived(hdr.ssrc, hdr.seq, len);
#endif
}

void UdpMediator::checkLoss(const RtpHeader& hdr) {
	if (m_pRtpRetrans && hdr.ssrc > 0 && hdr.pt != PT_OPUS)
		m_pRtpRetrans->onPacketReceived(hdr.ssrc, hdr.seq);
}

void UdpMediator::route(const RtpPacket& pkt, qint64 captureMs, uint recvMs) {
	auto it = m_ssrcMap.find(pkt.header.ssrc);
	if (it == m_ssrcMap.end()) {
		// find()+emplace 替代 operator[]，避免无条件创建空 deque（OOM 风险）
		if (m_pendingTotal >= MAX_PENDING_TOTAL) return;
		auto pendIt = m_pendingPackets.find(pkt.header.ssrc);
		if (pendIt == m_pendingPackets.end()) {
			pendIt = m_pendingPackets.emplace(pkt.header.ssrc, QQueue<PendingPacket>{}).first;
		}
		if (pendIt->second.size() < MAX_PENDING_PER_SSRC) {
			pendIt->second.enqueue({pkt.payload, pkt.header.pt, pkt.header.seq, captureMs, recvMs});
			++m_pendingTotal;
			if (m_recvCount <= 5)
				TRACE("UDP_RECV ssrc=%u pt=%d buffered (q=%zu/total=%zu)",
					pkt.header.ssrc, pkt.header.pt, pendIt->second.size(), m_pendingTotal);
		}
		return;
	}

	if (pkt.header.pt == PT_OPUS && it->second.onAudio)
		it->second.onAudio(pkt.header.ssrc, pkt.payload, captureMs, pkt.header.seq);
	else if ((pkt.header.pt == PT_H264 || pkt.header.pt == PT_SCREEN) && it->second.onVideo)
		it->second.onVideo(pkt.header.ssrc, pkt.payload, captureMs, pkt.header.seq);
}

// ── SSRC 管理 ─────────────────────────────────────────────────

void UdpMediator::registerSsrc(unsigned int ssrc, RtpCallback audioCallback, RtpCallback videoCallback) {
	m_ssrcMap[ssrc] = {audioCallback, videoCallback};
	popPending(ssrc, audioCallback);
	timeoutPending();
}

void UdpMediator::removeSsrc(unsigned int ssrc) {
	m_ssrcMap.erase(ssrc);
	m_fuABuffers.erase(ssrc);
	dropPending(ssrc);
}

void UdpMediator::clearSsrcs() {
	m_ssrcMap.clear();
	m_fuABuffers.clear();
	clearPending();
}

// ── 早到包管理 ────────────────────────────────────────────────

void UdpMediator::popPending(unsigned int ssrc, const RtpCallback& audioCallback) {
	auto it = m_pendingPackets.find(ssrc);
	if (it == m_pendingPackets.end()) return;

	int n = 0;
	for (auto& p : it->second) {
		if (p.pt == PT_OPUS && audioCallback) {
			audioCallback(ssrc, p.payload, p.captureMs, p.seq);
			++n;
		}
	}
	if (n > 0)
		TRACE("UDP_RECV ssrc=%u replayed %d audio packets (video skipped)", ssrc, n);
	m_pendingTotal -= it->second.size();
	m_pendingPackets.erase(it);
}

void UdpMediator::timeoutPending() {
	qint64 ts = nowMs();
	auto it = m_pendingPackets.begin();
	while (it != m_pendingPackets.end()) {
		while (!it->second.isEmpty() && ts - it->second.head().recvTimeMs > PENDING_TIMEOUT_MS) {
			it->second.dequeue();
			--m_pendingTotal;
		}
		if (it->second.isEmpty())
			it = m_pendingPackets.erase(it);
		else
			++it;
	}
}

void UdpMediator::dropPending(unsigned int ssrc) {
	auto it = m_pendingPackets.find(ssrc);
	if (it != m_pendingPackets.end()) {
		m_pendingTotal -= it->second.size();
		m_pendingPackets.erase(it);
	}
}

void UdpMediator::clearPending() {
	m_pendingPackets.clear();
	m_pendingTotal = 0;
}
