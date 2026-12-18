#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace RtcServerTelemetry {

struct Event {
    std::string name;
    std::string result = "observed";
    std::string errorCode;
    std::string streamType;
    std::string direction = "process";
    int roomId = 0;
    int userId = 0;
    int subscriberId = 0;
    uint32_t ssrc = 0;
    int64_t windowDurationMs = -1;
    int64_t packetsReceived = -1;
    int64_t bytesReceived = -1;
    int64_t packetsForwarded = -1;
    int64_t bytesForwarded = -1;
    int64_t sendErrors = -1;
    int64_t socketRcvbufBytes = -1;
    int64_t socketSndbufBytes = -1;
};

class EventWriter {
public:
    static EventWriter& instance();
    ~EventWriter();

    void emit(const Event& event, bool critical = false);
    void stop();

private:
    struct PendingRecord {
        std::string line;
        bool critical;
    };

    EventWriter();
    EventWriter(const EventWriter&) = delete;
    EventWriter& operator=(const EventWriter&) = delete;

    std::string serialize(const Event& event) const;
    std::string dropNotice(uint64_t dropped) const;
    void run();

    const size_t m_capacity = 4096;
    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::deque<PendingRecord> m_queue;
    std::thread m_thread;
    bool m_stopping = false;
    uint64_t m_droppedRecords = 0;
    uint64_t m_reportedDrops = 0;
    std::string m_sessionId;
    uint64_t m_startedSteadyUs = 0;
};

const char* streamTypeName(int streamType);

}  // namespace RtcServerTelemetry
