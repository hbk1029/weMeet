#include "rtc_event_writer.h"

#include "../Net/def.h"
#include "../version_info.h"

#include <chrono>
#include <sstream>
#include <unistd.h>

namespace RtcServerTelemetry {
namespace {

uint64_t steadyUs()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint64_t wallMs()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

std::string escapeJson(const std::string& value)
{
    std::ostringstream out;
    for (char ch : value) {
        switch (ch) {
        case '\\': out << "\\\\"; break;
        case '"': out << "\\\""; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default: out << ch; break;
        }
    }
    return out.str();
}

void appendNullableNumber(std::ostringstream& out, uint64_t value)
{
    if (value == 0) out << "null";
    else out << value;
}

void appendNullableString(std::ostringstream& out, const std::string& value)
{
    if (value.empty()) out << "null";
    else out << '"' << escapeJson(value) << '"';
}

void appendOptionalNumber(std::ostringstream& out, int64_t value)
{
    if (value < 0) out << "null";
    else out << value;
}

}  // namespace

EventWriter& EventWriter::instance()
{
    static EventWriter writer;
    return writer;
}

EventWriter::EventWriter()
    : m_startedSteadyUs(steadyUs())
{
    std::ostringstream session;
    session << "server-" << getpid() << '-' << wallMs();
    m_sessionId = session.str();
    m_thread = std::thread(&EventWriter::run, this);
}

EventWriter::~EventWriter()
{
    stop();
}

void EventWriter::emit(const Event& event, bool critical)
{
    PendingRecord record{serialize(event), critical};
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stopping) return;
    if (m_queue.size() >= m_capacity) {
        auto removable = m_queue.end();
        if (critical) {
            for (auto it = m_queue.begin(); it != m_queue.end(); ++it) {
                if (!it->critical) {
                    removable = it;
                    break;
                }
            }
        }
        if (removable == m_queue.end()) {
            ++m_droppedRecords;
            m_ready.notify_one();
            return;
        }
        m_queue.erase(removable);
        ++m_droppedRecords;
    }
    m_queue.push_back(std::move(record));
    m_ready.notify_one();
}

void EventWriter::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) return;
        m_stopping = true;
    }
    m_ready.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

std::string EventWriter::serialize(const Event& event) const
{
    std::ostringstream out;
    out << '{'
        << "\"schema_version\":\"rtc-test/v1\","
        << "\"test_run_id\":null,"
        << "\"session_id\":\"" << escapeJson(m_sessionId) << "\","
        << "\"operation_id\":null,"
        << "\"room_id\":";
    appendNullableNumber(out, static_cast<uint64_t>(event.roomId > 0 ? event.roomId : 0));
    out << ",\"user_id\":";
    appendNullableNumber(out, static_cast<uint64_t>(event.userId > 0 ? event.userId : 0));
    out << ",\"subscriber_id\":";
    appendNullableNumber(out,
        static_cast<uint64_t>(event.subscriberId > 0 ? event.subscriberId : 0));
    out << ",\"ssrc\":";
    appendNullableNumber(out, event.ssrc);
    out << ",\"stream_type\":";
    appendNullableString(out, event.streamType);
    out << ",\"direction\":\"" << escapeJson(event.direction) << "\","
        << "\"event_name\":\"" << escapeJson(event.name) << "\","
        << "\"monotonic_timestamp_us\":" << (steadyUs() - m_startedSteadyUs) << ','
        << "\"wall_timestamp_ms\":" << wallMs() << ','
        << "\"result\":\"" << escapeJson(event.result) << "\","
        << "\"error_code\":";
    appendNullableString(out, event.errorCode);
    out << ",\"role\":\"server\","
        << "\"process_id\":" << getpid() << ','
        << "\"app_version\":\"" << escapeJson(WeMeetVersion::AppVersion) << "\","
        << "\"git_commit\":\"" << escapeJson(WeMeetVersion::GitCommit) << "\","
        << "\"protocol_version\":" << WeMeetVersion::ProtocolVersion
        << ",\"window_duration_ms\":";
    appendOptionalNumber(out, event.windowDurationMs);
    out << ",\"packets_received\":";
    appendOptionalNumber(out, event.packetsReceived);
    out << ",\"bytes_received\":";
    appendOptionalNumber(out, event.bytesReceived);
    out << ",\"packets_forwarded\":";
    appendOptionalNumber(out, event.packetsForwarded);
    out << ",\"bytes_forwarded\":";
    appendOptionalNumber(out, event.bytesForwarded);
    out << ",\"send_errors\":";
    appendOptionalNumber(out, event.sendErrors);
    out << ",\"socket_rcvbuf_bytes\":";
    appendOptionalNumber(out, event.socketRcvbufBytes);
    out << ",\"socket_sndbuf_bytes\":";
    appendOptionalNumber(out, event.socketSndbufBytes);
    out << '}';
    return out.str();
}

std::string EventWriter::dropNotice(uint64_t dropped) const
{
    Event event;
    event.name = "telemetry_queue_drop";
    event.errorCode = "queue_full";
    std::string line = serialize(event);
    line.pop_back();
    line += ",\"telemetry_dropped_records\":" + std::to_string(dropped) + '}';
    return line;
}

void EventWriter::run()
{
    for (;;) {
        std::string line;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_ready.wait(lock, [this] {
                return m_stopping || !m_queue.empty() || m_droppedRecords != m_reportedDrops;
            });
            if (m_droppedRecords != m_reportedDrops) {
                m_reportedDrops = m_droppedRecords;
                line = dropNotice(m_reportedDrops);
            } else if (!m_queue.empty()) {
                line = std::move(m_queue.front().line);
                m_queue.pop_front();
            } else if (m_stopping) {
                break;
            }
        }
        if (!line.empty()) {
            const std::string output = "[rtc-event] " + line + '\n';
            const ssize_t written = ::write(STDOUT_FILENO, output.data(), output.size());
            (void)written;
        }
    }
}

const char* streamTypeName(int streamType)
{
    switch (streamType) {
    case 0: return "audio";
    case 1: return "camera_low";
    case 2: return "screen_low";
    case 3: return "camera_high";
    case 4: return "screen_high";
    default: return "unknown";
    }
}

}  // namespace RtcServerTelemetry
