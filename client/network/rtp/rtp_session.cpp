#include "rtp_session.h"
#include "../udp_client.h"
#include "../rtcp/rtcp_manager.h"
#include "rtp_nack.h"
#include "common/trace_log.h"
static qint64 nowMs() {
	static QElapsedTimer t;
	if (!t.isValid()) t.start();
	return t.elapsed();
}

static qint64 toCaptureMs(unsigned char pt, unsigned int rtpTs)
{
	if (pt == PT_AUDIO)
		return rtpTs / 48;
	if (pt == PT_CAMERA || pt == PT_SCREEN)
		return rtpTs / 90;
	return 0;
}


RtpSession::RtpSession(UdpClient& udp, QObject* parent)
    : QObject(parent), m_udp(udp),
      m_pacer([this](const QByteArray& packet) { return m_udp.sendData(packet.constData(), packet.size()); })
{
    connect(&udp, &UdpClient::datagramReceived, this, [this](QByteArray data) {
        processPacket(data, static_cast<uint>(nowMs()));
    });
    connect(&udp, &UdpClient::closed, this, &RtpSession::clearSsrcs);
}

bool RtpSession::sendFrame(const QByteArray& data, RtpPT pt,
                           unsigned int ssrc, qint64 captureMs)
{
    if (!m_udp.isStarted() || data.isEmpty() || !ssrc) return false;
    auto& seq = m_sequences[ssrc];
    const auto packets = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(data.constData()), data.size(),
        pt, seq, static_cast<unsigned int>(captureMs * (pt == PT_AUDIO ? 48 : 90)), ssrc);
    bool accepted = !packets.isEmpty();
    for (const auto& packet : packets) {
        if (!sendPacket(packet.constData(), packet.size())) accepted = false;
        // Cache even a rejected fragment so a later NACK can repair the access unit.
        if (m_rtpNack) {
            const auto hdr = RtpPacketer::readHeader(
                reinterpret_cast<const unsigned char*>(packet.constData()), packet.size());
            m_rtpNack->savePacket(ssrc, hdr.seq, packet);
        }
    }
    return accepted;
}

static bool isVideoPacket(const char* data, int len)
{
    const auto* bytes = reinterpret_cast<const unsigned char*>(data);
    if (RtpPacketer::isRtcp(bytes, len)) return false;
    const RtpHeader hdr = RtpPacketer::readHeader(bytes, len);
    return hdr.pt == PT_CAMERA || hdr.pt == PT_SCREEN;
}

bool RtpSession::sendPacket(const char* data, int len)
{
    if (!data || len <= 0 || !m_udp.isStarted()) return false;
    if (isVideoPacket(data, len)) {
        return m_pacer.enqueue(QByteArray(data, len));
    }
    return m_udp.sendData(data, len);
}

void RtpSession::processPacket(QByteArray data, uint recvMs) {
	const unsigned char* raw = reinterpret_cast<const unsigned char*>(data.constData());
	int len = data.size();
    if (len < RtpPacketer::RTP_HEADER_SIZE || (raw[0] >> 6) != 2) return;

	if (RtpPacketer::isRtcp(raw, len)) {
		handleRtcp(raw, len);
		return;
	}

	RtpHeader hdr = RtpPacketer::readHeader(raw, len);
	const bool registered = (m_ssrcMap.find(hdr.ssrc) != m_ssrcMap.end());
	if (!registered && hdr.pt != PT_AUDIO) return;

	if (registered) {
		recordRecv(hdr, recvMs);
		checkLoss(hdr);
	}

	RtpPacket pkt = RtpPacketer::unpack(raw, len, m_fuABuffers);
	if (pkt.payload.isEmpty()) return;

	++m_recvCount;
	route(pkt, toCaptureMs(pkt.header.pt, pkt.header.timestamp), recvMs);
}

// ── 管线步骤 ─────────────────────────────────────────────────

void RtpSession::handleRtcp(const unsigned char* raw, int len) {
	if (m_rtcpManager)
		m_rtcpManager->onRtcpReceived(raw, len);
}

void RtpSession::recordRecv(const RtpHeader& hdr, uint recvMs) {
	if (m_rtcpManager && hdr.ssrc > 0)
		m_rtcpManager->onRtpReceived(hdr.ssrc, hdr.seq, hdr.timestamp, recvMs, hdr.pt);
}

void RtpSession::checkLoss(const RtpHeader& hdr) {
	if (m_rtpNack && hdr.ssrc > 0 && hdr.pt != PT_AUDIO)
		m_rtpNack->onPacketReceived(hdr.ssrc, hdr.seq);
}

void RtpSession::route(const RtpPacket& pkt, qint64 captureMs, uint recvMs) {
	auto it = m_ssrcMap.find(pkt.header.ssrc);
	if (it == m_ssrcMap.end()) {
		// find()+emplace 替代 operator[]，避免无条件创建空 deque（OOM 风险）
		if (m_cachedPacketCount >= MAX_CACHED_TOTAL) return;
		auto cacheIt = m_cachedPackets.find(pkt.header.ssrc);
		if (cacheIt == m_cachedPackets.end()) {
			cacheIt = m_cachedPackets.emplace(pkt.header.ssrc, QQueue<CachedPacket>{}).first;
		}
		if (cacheIt->second.size() < MAX_CACHED_PER_SSRC) {
			cacheIt->second.enqueue({pkt.payload, pkt.header.seq, captureMs, recvMs});
			++m_cachedPacketCount;
			if (m_recvCount <= 5)
				TRACE("UDP_RECV ssrc=%u buffered audio (q=%zu/total=%zu)",
					pkt.header.ssrc, cacheIt->second.size(), m_cachedPacketCount);
		}
		return;
	}

	if (it->second)
		it->second(pkt.header.ssrc, pkt.payload, captureMs, pkt.header.seq);
}

// ── SSRC 管理 ─────────────────────────────────────────────────

void RtpSession::registerSsrc(unsigned int ssrc, RtpCallback callback) {
	m_ssrcMap[ssrc] = std::move(callback);
	replayCachedPackets(ssrc, m_ssrcMap[ssrc]);
	expireCachedPackets();
}

void RtpSession::removeSsrc(unsigned int ssrc) {
	m_ssrcMap.erase(ssrc);
	m_fuABuffers.erase(ssrc);
	dropCachedPackets(ssrc);
}

void RtpSession::clearSsrcs() {
    m_pacer.clear();
    m_sequences.clear();
	m_ssrcMap.clear();
	m_fuABuffers.clear();
	clearCachedPackets();
}

// ── 早到包缓存管理 ────────────────────────────────────────────

void RtpSession::replayCachedPackets(unsigned int ssrc, const RtpCallback& audioCallback) {
	auto it = m_cachedPackets.find(ssrc);
	if (it == m_cachedPackets.end()) return;

	if (audioCallback) {
		for (auto& p : it->second) {
			audioCallback(ssrc, p.payload, p.captureMs, p.seq);
		}
		if (!it->second.isEmpty())
			TRACE("UDP_RECV ssrc=%u replayed %d audio packets", ssrc, it->second.size());
	}
	m_cachedPacketCount -= it->second.size();
	m_cachedPackets.erase(it);
}

void RtpSession::expireCachedPackets() {
	qint64 ts = nowMs();
	auto it = m_cachedPackets.begin();
	while (it != m_cachedPackets.end()) {
		while (!it->second.isEmpty() && ts - it->second.head().recvTimeMs > CACHE_TIMEOUT_MS) {
			it->second.dequeue();
			--m_cachedPacketCount;
		}
		if (it->second.isEmpty())
			it = m_cachedPackets.erase(it);
		else
			++it;
	}
}

void RtpSession::dropCachedPackets(unsigned int ssrc) {
	auto it = m_cachedPackets.find(ssrc);
	if (it != m_cachedPackets.end()) {
		m_cachedPacketCount -= it->second.size();
		m_cachedPackets.erase(it);
	}
}

void RtpSession::clearCachedPackets() {
	m_cachedPackets.clear();
	m_cachedPacketCount = 0;
}
