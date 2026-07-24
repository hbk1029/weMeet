#include "udp_mediator.h"
#include "rtcp_manager.h"
#include "rtp_retrans.h"
#include "../tracelog.h"
#include <QDebug>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QNetworkProxy>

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
	connect(m_socket, &QUdpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError e) {
		Q_UNUSED(e);
		qWarning() << "[UdpMediator] socket error:" << m_socket->errorString();
	});
}

UdpMediator::~UdpMediator() { closeNet(); }

// ── 地址 ──────────────────────────────────────────────────────

unsigned short UdpMediator::localPort() const {
	return m_localPort;
}

void UdpMediator::setServerAddr(const char* ip, unsigned short port) {
	m_serverIP = QString::fromUtf8(ip);
	m_serverPort = port;
}

// ── 生命周期 ─────────────────────────────────────────────────

bool UdpMediator::openNet() {
	if (!m_socket->bind(QHostAddress::Any, 0, QUdpSocket::ShareAddress)) {
		qWarning() << "[UdpMediator] bind failed:" << m_socket->errorString();
		return false;
	}
	m_localPort = m_socket->localPort();
	qDebug() << "[UdpMediator] bound to port" << m_localPort;
	return true;
}

void UdpMediator::closeNet() {
	m_socket->close();
	clearPending();
}

// ── 发送 ─────────────────────────────────────────────────────

bool UdpMediator::sendData(const char* data, int len) {
	qint64 n = m_socket->writeDatagram(data, len, QHostAddress(m_serverIP), m_serverPort);
	bool ok = (n == len);

	const auto* raw = reinterpret_cast<const unsigned char*>(data);
	if (ok && m_pRtcpManager && len >= 12 && !RtpPacketer::isRtcp(raw, len)) {
		RtpHeader hdr = RtpPacketer::readHeader(raw, len);
		if (hdr.ssrc > 0)
			m_pRtcpManager->recordSent(hdr.ssrc, len, hdr.timestamp);
	}
	return ok;
}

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
		if (n > 0)
			transmitData(buf.constData(), static_cast<int>(n));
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
