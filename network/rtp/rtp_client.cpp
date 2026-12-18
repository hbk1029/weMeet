#include "rtp_client.h"
#include "../udp_client.h"
#include "../rtcp/rtcp_manager.h"
#include "rtp_retrans.h"
#include "../../tracelog.h"
#ifdef FEATURE_RTC_QOS_TELEMETRY
#include "../../telemetry/rtc_qos_collector.h"
#endif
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


RtpClient::RtpClient(UdpClient& udp, QObject* parent)
    : QObject(parent), m_udp(udp),
      m_pacer([this](const QByteArray& packet) { return sendNow(packet.constData(), packet.size()); })
{
    connect(&udp, &UdpClient::datagramReceived, this, [this](QByteArray data) {
        processPacket(data, static_cast<uint>(nowMs()));
    });
    connect(&udp, &UdpClient::closed, this, &RtpClient::clearSsrcs);
}

bool RtpClient::sendFrame(const QByteArray& data, unsigned char pt,
                          unsigned int ssrc, qint64 captureMs)
{
    if (!m_udp.localPort() || data.isEmpty() || !ssrc) return false;
    auto& seq = m_sequences[ssrc];
    const auto packets = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(data.constData()), data.size(),
        pt, seq, static_cast<unsigned int>(captureMs * (pt == PT_OPUS ? 48 : 90)), ssrc);
    bool accepted = !packets.isEmpty();
    for (const auto& packet : packets) {
        if (!sendPacket(packet.constData(), packet.size())) accepted = false;
        // Cache even a rejected fragment so a later NACK can repair the access unit.
        if (m_pRtpRetrans) {
            const auto hdr = RtpPacketer::readHeader(
                reinterpret_cast<const unsigned char*>(packet.constData()), packet.size());
            m_pRtpRetrans->savePacket(ssrc, hdr.seq, packet);
        }
    }
    return accepted;
}

bool RtpClient::sendPacket(const char* data, int len)
{
    if (!data || len <= 0 || !m_udp.localPort()) return false;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    const auto* raw = reinterpret_cast<const unsigned char*>(data);
    if (len >= RtpPacketer::RTP_HEADER_SIZE && !RtpPacketer::isRtcp(raw, len)) {
        const auto hdr = RtpPacketer::readHeader(raw, len);
        if (hdr.pt == PT_H264 || hdr.pt == PT_SCREEN) {
            const bool accepted = m_pacer.enqueue(QByteArray(data, len));
#ifdef FEATURE_RTC_QOS_TELEMETRY
            if (!accepted) RtcQosCollector::instance()->recordQueueDrop(hdr.ssrc);
#endif
            return accepted;
        }
    }
#endif
    return sendNow(data, len);
}

bool RtpClient::sendNow(const char* data, int len) {
	const bool ok = m_udp.sendData(data, len);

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
    if (ok && len > RtpPacketer::RTP_HEADER_SIZE && !RtpPacketer::isRtcp(raw, len))
        Q_EMIT packetSent(RtpPacketer::readHeader(raw, len).ssrc);
	return ok;
}

void RtpClient::processPacket(QByteArray data, uint recvMs) {
	const unsigned char* raw = reinterpret_cast<const unsigned char*>(data.constData());
	int len = data.size();
    if (len < RtpPacketer::RTP_HEADER_SIZE || (raw[0] >> 6) != 2) return;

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

void RtpClient::handleRtcp(const unsigned char* raw, int len, uint recvMs) {
	if (m_pRtcpManager)
		m_pRtcpManager->processRtcpPacket(raw, len, recvMs);
}

void RtpClient::recordRecv(const RtpHeader& hdr, int len, uint recvMs) {
	if (m_pRtcpManager && hdr.ssrc > 0)
		m_pRtcpManager->recordReceived(hdr.ssrc, hdr.seq, len, hdr.timestamp, recvMs, hdr.pt);
#ifdef FEATURE_RTC_QOS_TELEMETRY
	RtcQosCollector::instance()->recordRtpReceived(hdr.ssrc, hdr.seq, len);
#endif
}

void RtpClient::checkLoss(const RtpHeader& hdr) {
	if (m_pRtpRetrans && hdr.ssrc > 0 && hdr.pt != PT_OPUS)
		m_pRtpRetrans->onPacketReceived(hdr.ssrc, hdr.seq);
}

void RtpClient::route(const RtpPacket& pkt, qint64 captureMs, uint recvMs) {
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

void RtpClient::registerSsrc(unsigned int ssrc, RtpCallback audioCallback, RtpCallback videoCallback) {
	m_ssrcMap[ssrc] = {audioCallback, videoCallback};
	popPending(ssrc, audioCallback);
	timeoutPending();
}

void RtpClient::removeSsrc(unsigned int ssrc) {
	m_ssrcMap.erase(ssrc);
	m_fuABuffers.erase(ssrc);
	dropPending(ssrc);
}

void RtpClient::clearSsrcs() {
    m_pacer.clear();
    m_sequences.clear();
	m_ssrcMap.clear();
	m_fuABuffers.clear();
	clearPending();
}

// ── 早到包管理 ────────────────────────────────────────────────

void RtpClient::popPending(unsigned int ssrc, const RtpCallback& audioCallback) {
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

void RtpClient::timeoutPending() {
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

void RtpClient::dropPending(unsigned int ssrc) {
	auto it = m_pendingPackets.find(ssrc);
	if (it != m_pendingPackets.end()) {
		m_pendingTotal -= it->second.size();
		m_pendingPackets.erase(it);
	}
}

void RtpClient::clearPending() {
	m_pendingPackets.clear();
	m_pendingTotal = 0;
}
