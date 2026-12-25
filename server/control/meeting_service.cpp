#include "control/meeting_service.h"
#include "control/online_users.h"
#include "common/protocol.h"
#include "mysql/mysql.h"
#include "net/tcp_server.h"
#include "net/udp_server.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>

using namespace std;

namespace {

constexpr long long NACK_WINDOW_MS = 100;  // 同一批丢包 100ms 内只转发一次 NACK

// 安全读取定长 char 数组，防止缺少 '\0' 越界读
template <size_t N>
string safeString(const char (&buf)[N])
{
    return string(buf, strnlen(buf, N));
}

long long nowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

} // namespace

MeetingService::MeetingService(TCPServer& tcpServer, UDPServer* udpServer, MySQL& sql,
                               OnlineUsers& onlineUsers)
    : m_tcpServer(tcpServer)
    , m_udpServer(udpServer)
    , m_sql(sql)
    , m_onlineUsers(onlineUsers)
{
}

// =========================================================================
// 1. 会议进出：创建 / 加入 / 退出 / 结束
// =========================================================================

void MeetingService::handleCreate(const char* data, int len, int sockfd, int userId)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_CREATE_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_MEETING_CREATE_RQ*>(data);

    unique_lock<mutex> meetingLock(m_meetingMutex);
    _STRU_MEETING_CREATE_RS rs;

    const int meetingCode = generateMeetingCode();
    if (meetingCode <= 0) {
        rs.result = _DEF_MEETING_CREATE_FAILED;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    const string userName    = getUserName(userId);
    const string escapedName = m_sql.escape(userName);

    char sql[512] = "";
    snprintf(sql, sizeof(sql),
             "insert into t_meeting (meeting_code, creator_id, creator_name) values (%d, %d, '%s');",
             meetingCode, userId, escapedName.c_str());
    if (!m_sql.execute(sql)) {
        rs.result = _DEF_MEETING_CREATE_FAILED;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    snprintf(sql, sizeof(sql),
             "insert into t_meeting_member (meeting_id, user_id, user_name) values (%d, %d, '%s');",
             meetingCode, userId, escapedName.c_str());
    if (!m_sql.execute(sql)) {
        snprintf(sql, sizeof(sql), "update t_meeting set status = 0 where meeting_code = %d;", meetingCode);
        m_sql.execute(sql);
        rs.result = _DEF_MEETING_CREATE_FAILED;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    // 先登记内存成员与 SSRC / UDP，再回复成功，防止客户端先发 UDP 找不到 SSRC
    Member member;
    member.ssrcAudio      = rq->ssrcAudio;
    member.ssrcCameraLow  = rq->ssrcCameraLow;
    member.ssrcCameraHigh = rq->ssrcCameraHigh;
    member.ssrcScreenLow  = rq->ssrcScreenLow;
    member.ssrcScreenHigh = rq->ssrcScreenHigh;
    registerMedia(meetingCode, userId, member);

    rs.meetingId = meetingCode;
    rs.result    = _DEF_MEETING_CREATE_SUCCESS;
    m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);

    _STRU_MEETING_MEMBER_INFO memberInfo;
    memberInfo.meetingId      = meetingCode;
    memberInfo.userId         = userId;
    memberInfo.isCreator      = 1;
    memberInfo.ssrcAudio      = member.ssrcAudio;
    memberInfo.ssrcCameraLow  = member.ssrcCameraLow;
    memberInfo.ssrcCameraHigh = member.ssrcCameraHigh;
    memberInfo.ssrcScreenLow  = member.ssrcScreenLow;
    memberInfo.ssrcScreenHigh = member.ssrcScreenHigh;
    snprintf(memberInfo.userName, sizeof(memberInfo.userName), "%s", userName.c_str());
    m_tcpServer.sendData(reinterpret_cast<const char*>(&memberInfo), sizeof(memberInfo), sockfd);
}

void MeetingService::handleJoin(const char* data, int len, int sockfd, int userId)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_JOIN_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_MEETING_JOIN_RQ*>(data);
    const int meetingId = rq->meetingId;

    _STRU_MEETING_JOIN_RS rs;
    rs.meetingId = meetingId;

    unique_lock<mutex> meetingLock(m_meetingMutex);

    char sql[512] = "";
    list<string> lst;
    snprintf(sql, sizeof(sql), "select status from t_meeting where meeting_code = %d;", meetingId);
    if (!m_sql.query(sql, 1, lst) || lst.empty()) {
        rs.result = _DEF_MEETING_NOT_EXISTS;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }
    if (stoi(lst.front()) != 1) {
        rs.result = _DEF_MEETING_ENDED;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    const string userName = getUserName(userId);
    lst.clear();
    snprintf(sql, sizeof(sql),
             "select id from t_meeting_member where meeting_id = %d and user_id = %d;",
             meetingId, userId);
    if (!m_sql.query(sql, 1, lst)) {
        rs.result = _DEF_MEETING_NOT_EXISTS;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }
    if (lst.empty()) {
        snprintf(sql, sizeof(sql),
                 "insert into t_meeting_member (meeting_id, user_id, user_name) values (%d, %d, '%s');",
                 meetingId, userId, m_sql.escape(userName).c_str());
        if (!m_sql.execute(sql)) {
            rs.result = _DEF_MEETING_NOT_EXISTS;
            m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
            return;
        }
    }

    const int creatorId = getCreatorId(meetingId);

    Member member;
    member.ssrcAudio      = rq->ssrcAudio;
    member.ssrcCameraLow  = rq->ssrcCameraLow;
    member.ssrcCameraHigh = rq->ssrcCameraHigh;
    member.ssrcScreenLow  = rq->ssrcScreenLow;
    member.ssrcScreenHigh = rq->ssrcScreenHigh;
    registerMedia(meetingId, userId, member);

    rs.result    = _DEF_MEETING_JOIN_SUCCESS;
    rs.isCreator = (creatorId == userId) ? 1 : 0;
    m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);

    // 一次性快照当前会议的成员表，向新加入者下发全部成员资料
    map<int, Member> membersSnapshot;
    {
        lock_guard<mutex> lock(m_dataMutex);
        auto it = m_meetings.find(meetingId);
        if (it != m_meetings.end()) {
            membersSnapshot = it->second;
        }
    }

    lst.clear();
    snprintf(sql, sizeof(sql),
             "select user_id, user_name from t_meeting_member where meeting_id = %d;",
             meetingId);
    if (m_sql.query(sql, 2, lst)) {
        while (!lst.empty()) {
            const int    memberId   = stoi(lst.front()); lst.pop_front();
            const string memberName = lst.front();       lst.pop_front();

            _STRU_MEETING_MEMBER_INFO memberInfo;
            memberInfo.meetingId = meetingId;
            memberInfo.userId    = memberId;
            memberInfo.isCreator = (memberId == creatorId) ? 1 : 0;
            snprintf(memberInfo.userName, sizeof(memberInfo.userName), "%s", memberName.c_str());
            auto memIt = membersSnapshot.find(memberId);
            if (memIt != membersSnapshot.end()) {
                memberInfo.ssrcAudio      = memIt->second.ssrcAudio;
                memberInfo.ssrcCameraLow  = memIt->second.ssrcCameraLow;
                memberInfo.ssrcCameraHigh = memIt->second.ssrcCameraHigh;
                memberInfo.ssrcScreenLow  = memIt->second.ssrcScreenLow;
                memberInfo.ssrcScreenHigh = memIt->second.ssrcScreenHigh;
            }
            m_tcpServer.sendData(reinterpret_cast<const char*>(&memberInfo), sizeof(memberInfo), sockfd);
        }
    }

    // 广播新成员加入通知给房间内其他成员
    _STRU_MEETING_JOIN_NOTIFY notify;
    notify.meetingId      = meetingId;
    notify.userId         = userId;
    notify.isCreator      = (userId == creatorId) ? 1 : 0;
    notify.ssrcAudio      = member.ssrcAudio;
    notify.ssrcCameraLow  = member.ssrcCameraLow;
    notify.ssrcCameraHigh = member.ssrcCameraHigh;
    notify.ssrcScreenLow  = member.ssrcScreenLow;
    notify.ssrcScreenHigh = member.ssrcScreenHigh;
    snprintf(notify.userName, sizeof(notify.userName), "%s", userName.c_str());
    broadcast(meetingId, reinterpret_cast<const char*>(&notify), sizeof(notify), userId);
}

void MeetingService::handleExit(const char* data, int len, int sockfd, int userId)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_EXIT_RQ))) return;
    const int meetingId = reinterpret_cast<const _STRU_MEETING_EXIT_RQ*>(data)->meetingId;

    unique_lock<mutex> meetingLock(m_meetingMutex);
    if (!isMember(meetingId, userId)) return;

    const bool meetingEnded = leaveMeeting(meetingId, userId);

    _STRU_MEETING_EXIT_NOTIFY notify;
    notify.meetingId    = meetingId;
    notify.userId       = userId;
    notify.isMeetingEnd = meetingEnded ? 1 : 0;
    snprintf(notify.userName, sizeof(notify.userName), "%s", getUserName(userId).c_str());

    if (meetingEnded) {
        m_tcpServer.sendData(reinterpret_cast<const char*>(&notify), sizeof(notify), sockfd);
    } else {
        broadcast(meetingId, reinterpret_cast<const char*>(&notify), sizeof(notify));
    }
}

void MeetingService::handleEnd(const char* data, int len, int sockfd, int userId)
{
    (void)sockfd;
    if (len < static_cast<int>(sizeof(_STRU_MEETING_EXIT_RQ))) return;
    const int meetingId = reinterpret_cast<const _STRU_MEETING_EXIT_RQ*>(data)->meetingId;

    unique_lock<mutex> meetingLock(m_meetingMutex);
    if (getCreatorId(meetingId) != userId) return;

    // 先收集全体在线成员 fd，再销毁会议并通知所有人退出
    vector<int> targetFds;
    {
        lock_guard<mutex> lock(m_dataMutex);
        auto it = m_meetings.find(meetingId);
        if (it != m_meetings.end()) {
            for (const auto& kv : it->second) {
                const int fd = m_onlineUsers.sockfd(kv.first);
                if (fd >= 0) targetFds.push_back(fd);
            }
        }
    }
    destroyMeeting(meetingId);

    _STRU_MEETING_EXIT_NOTIFY notify;
    notify.meetingId    = meetingId;
    notify.userId       = userId;
    notify.isMeetingEnd = 1;
    snprintf(notify.userName, sizeof(notify.userName), "%s", getUserName(userId).c_str());
    for (int fd : targetFds) {
        m_tcpServer.sendData(reinterpret_cast<const char*>(&notify), sizeof(notify), fd);
    }
}

// =========================================================================
// 2. 会控与聊天：踢人 / 禁言 / 聊天
// =========================================================================

void MeetingService::handleKick(const char* data, int len, int sockfd, int userId)
{
    (void)sockfd;
    if (len < static_cast<int>(sizeof(_STRU_MEETING_KICK_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_MEETING_KICK_RQ*>(data);
    if (rq->targetUserId == userId) return;

    unique_lock<mutex> meetingLock(m_meetingMutex);
    if (getCreatorId(rq->meetingId) != userId) return;
    if (!isMember(rq->meetingId, rq->targetUserId)) return;

    leaveMeeting(rq->meetingId, rq->targetUserId);

    _STRU_MEETING_EXIT_NOTIFY exitNotify;
    exitNotify.meetingId    = rq->meetingId;
    exitNotify.userId       = rq->targetUserId;
    exitNotify.isMeetingEnd = 0;
    snprintf(exitNotify.userName, sizeof(exitNotify.userName), "%s",
             getUserName(rq->targetUserId).c_str());
    broadcast(rq->meetingId, reinterpret_cast<const char*>(&exitNotify), sizeof(exitNotify));

    _STRU_MEETING_KICK_NOTIFY kickNotify;
    kickNotify.meetingId = rq->meetingId;
    sendToUser(rq->targetUserId, reinterpret_cast<const char*>(&kickNotify), sizeof(kickNotify));
}

void MeetingService::handleMute(const char* data, int len, int sockfd, int userId)
{
    (void)sockfd;
    if (len < static_cast<int>(sizeof(_STRU_MEETING_MUTE_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_MEETING_MUTE_RQ*>(data);
    if (rq->targetUserId == userId) return;
    if (getCreatorId(rq->meetingId) != userId) return;

    const bool muted = (rq->isMuted != 0);
    {
        lock_guard<mutex> lock(m_dataMutex);
        auto meetingIt = m_meetings.find(rq->meetingId);
        if (meetingIt == m_meetings.end()) return;
        auto memIt = meetingIt->second.find(rq->targetUserId);
        if (memIt == meetingIt->second.end()) return;
        memIt->second.muted = muted;
    }

    _STRU_MEETING_MUTE_NOTIFY notify;
    notify.meetingId = rq->meetingId;
    notify.userId    = rq->targetUserId;
    notify.isMuted   = muted ? 1 : 0;
    broadcast(rq->meetingId, reinterpret_cast<const char*>(&notify), sizeof(notify));
}

void MeetingService::handleChat(const char* data, int len, int sockfd, int userId)
{
    (void)sockfd;
    if (len < static_cast<int>(sizeof(_STRU_MEETING_CHAT_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_MEETING_CHAT_RQ*>(data);

    {
        lock_guard<mutex> lock(m_dataMutex);
        auto meetingIt = m_meetings.find(rq->meetingId);
        if (meetingIt == m_meetings.end()) return;
        auto memIt = meetingIt->second.find(userId);
        if (memIt == meetingIt->second.end() || memIt->second.muted) {
            return;  // 非成员或被禁言者静默丢弃
        }
    }

    _STRU_MEETING_CHAT_NOTIFY notify;
    notify.meetingId = rq->meetingId;
    notify.userId    = userId;
    snprintf(notify.userName, sizeof(notify.userName), "%s", getUserName(userId).c_str());
    snprintf(notify.content, sizeof(notify.content), "%s", safeString(rq->content).c_str());
    broadcast(rq->meetingId, reinterpret_cast<const char*>(&notify), sizeof(notify));
}

// =========================================================================
// 3. 媒体控制转发：停视频通知 / 请求关键帧 / NACK 丢包补发
// =========================================================================

void MeetingService::handleStopVideo(const char* data, int len, int sockfd, int userId)
{
    (void)sockfd;
    if (len < static_cast<int>(sizeof(_STRU_MEETING_VIDEO_STOP_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_MEETING_VIDEO_STOP_RQ*>(data);
    if (!isMember(rq->meetingId, userId)) return;

    _STRU_MEETING_VIDEO_STOP_NOTIFY notify;
    notify.userId      = userId;  // 用门禁可信身份，不信任包内 userId
    notify.meetingId   = rq->meetingId;
    notify.videoSource = rq->videoSource;
    broadcast(notify.meetingId, reinterpret_cast<const char*>(&notify), sizeof(notify), userId);
}

void MeetingService::handleKeyFrame(const char* data, int len, int sockfd, int userId)
{
    (void)sockfd;
    if (len < static_cast<int>(sizeof(_STRU_MEETING_IDR_REQUEST))) return;
    const auto* rq = reinterpret_cast<const _STRU_MEETING_IDR_REQUEST*>(data);

    {
        lock_guard<mutex> lock(m_dataMutex);
        auto meetingIt = m_meetings.find(rq->meetingId);
        if (meetingIt == m_meetings.end()) return;
        if (meetingIt->second.count(userId) == 0 || meetingIt->second.count(rq->targetUserId) == 0) {
            return;
        }
    }
    sendToUser(rq->targetUserId, data, static_cast<int>(sizeof(_STRU_MEETING_IDR_REQUEST)));
}

void MeetingService::handleNack(const char* data, int len, int sockfd, int userId)
{
    (void)sockfd;
    if (len < static_cast<int>(sizeof(_STRU_MEETING_NACK_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_MEETING_NACK_RQ*>(data);

    int targetUserId = 0;
    {
        lock_guard<mutex> lock(m_dataMutex);
        auto meetingIt = m_meetings.find(rq->meetingId);
        if (meetingIt == m_meetings.end() || meetingIt->second.count(userId) == 0) {
            return;
        }
        if (isDuplicateNack(rq->meetingId, rq->ssrc, rq->firstLostSeq, rq->count)) {
            return;
        }
        for (const auto& kv : meetingIt->second) {
            if (kv.second.hasSsrc(rq->ssrc)) {
                targetUserId = kv.first;
                break;
            }
        }
    }

    if (targetUserId > 0) {
        sendToUser(targetUserId, data, static_cast<int>(sizeof(_STRU_MEETING_NACK_RQ)));
    }
}

// =========================================================================
// 4. 断线 / 顶号统一退会
// =========================================================================

void MeetingService::onUserOffline(int userId)
{
    unique_lock<mutex> meetingLock(m_meetingMutex);

    vector<int> joinedMeetings;
    {
        lock_guard<mutex> lock(m_dataMutex);
        for (const auto& kv : m_meetings) {
            if (kv.second.count(userId) > 0) {
                joinedMeetings.push_back(kv.first);
            }
        }
    }
    if (joinedMeetings.empty()) return;

    string userName;
    for (int meetingId : joinedMeetings) {
        const bool meetingEnded = leaveMeeting(meetingId, userId);
        if (!meetingEnded) {
            if (userName.empty()) userName = getUserName(userId);
            _STRU_MEETING_EXIT_NOTIFY notify;
            notify.meetingId    = meetingId;
            notify.userId       = userId;
            notify.isMeetingEnd = 0;
            snprintf(notify.userName, sizeof(notify.userName), "%s", userName.c_str());
            broadcast(meetingId, reinterpret_cast<const char*>(&notify), sizeof(notify));
        }
    }
}

// =========================================================================
// 5. 私有辅助
// =========================================================================

void MeetingService::sendToUser(int userId, const char* data, int len)
{
    const int fd = m_onlineUsers.sockfd(userId);
    if (fd >= 0) {
        m_tcpServer.sendData(data, len, fd);
    }
}

void MeetingService::broadcast(int meetingId, const char* data, int len, int excludeUserId)
{
    vector<int> targetFds;
    {
        lock_guard<mutex> lock(m_dataMutex);
        auto it = m_meetings.find(meetingId);
        if (it == m_meetings.end()) return;
        for (const auto& kv : it->second) {
            if (kv.first == excludeUserId) continue;
            const int fd = m_onlineUsers.sockfd(kv.first);
            if (fd >= 0) targetFds.push_back(fd);
        }
    }
    for (int fd : targetFds) {
        m_tcpServer.sendData(data, len, fd);
    }
}

bool MeetingService::isMember(int meetingId, int userId)
{
    lock_guard<mutex> lock(m_dataMutex);
    auto it = m_meetings.find(meetingId);
    return it != m_meetings.end() && it->second.count(userId) > 0;
}

string MeetingService::getUserName(int userId)
{
    char sql[256] = "";
    snprintf(sql, sizeof(sql), "select name from t_user where id = %d;", userId);
    list<string> lst;
    if (m_sql.query(sql, 1, lst) && !lst.empty()) {
        return lst.front();
    }
    return "";
}

int MeetingService::getCreatorId(int meetingId)
{
    char sql[256] = "";
    snprintf(sql, sizeof(sql), "select creator_id from t_meeting where meeting_code = %d;", meetingId);
    list<string> lst;
    if (!m_sql.query(sql, 1, lst) || lst.empty()) return 0;
    return stoi(lst.front());
}

int MeetingService::generateMeetingCode()
{
    char sql[256] = "";
    list<string> lst;
    for (int attempt = 0; attempt < 20; ++attempt) {
        const int code = 100000000 + rand() % 900000000;
        snprintf(sql, sizeof(sql), "select id from t_meeting where meeting_code = %d;", code);
        lst.clear();
        if (!m_sql.query(sql, 1, lst)) {
            return 0;  // 查库异常直接失败，避免死循环
        }
        if (lst.empty()) {
            return code;
        }
    }
    return 0;
}

void MeetingService::registerMedia(int meetingId, int userId, const Member& member)
{
    {
        lock_guard<mutex> lock(m_dataMutex);
        Member& slot = m_meetings[meetingId][userId];
        slot.ssrcAudio      = member.ssrcAudio;
        slot.ssrcCameraLow  = member.ssrcCameraLow;
        slot.ssrcCameraHigh = member.ssrcCameraHigh;
        slot.ssrcScreenLow  = member.ssrcScreenLow;
        slot.ssrcScreenHigh = member.ssrcScreenHigh;
    }
    if (!m_udpServer) return;

    m_udpServer->addMember(userId, meetingId);
    m_udpServer->addSsrc({member.ssrcAudio, userId, meetingId, STREAM_AUDIO, QUALITY_LOW});
    if (member.ssrcCameraLow)  m_udpServer->addSsrc({member.ssrcCameraLow,  userId, meetingId, STREAM_CAMERA, QUALITY_LOW});
    if (member.ssrcCameraHigh) m_udpServer->addSsrc({member.ssrcCameraHigh, userId, meetingId, STREAM_CAMERA, QUALITY_HIGH});
    if (member.ssrcScreenLow)  m_udpServer->addSsrc({member.ssrcScreenLow,  userId, meetingId, STREAM_SCREEN, QUALITY_LOW});
    if (member.ssrcScreenHigh) m_udpServer->addSsrc({member.ssrcScreenHigh, userId, meetingId, STREAM_SCREEN, QUALITY_HIGH});
}

bool MeetingService::isDuplicateNack(int meetingId, unsigned int ssrc,
                                     unsigned short firstLostSeq, unsigned short count)
{
    const long long now = nowMs();

    // 1. 顺手删掉超过 100ms 的过期记录
    for (auto it = m_recentNacks.begin(); it != m_recentNacks.end(); ) {
        if (now - it->timeMs >= NACK_WINDOW_MS) {
            it = m_recentNacks.erase(it);
        } else {
            ++it;
        }
    }

    // 2. 查 100ms 内有没有转发过同一批丢包
    for (auto& r : m_recentNacks) {
        if (r.meetingId == meetingId && r.ssrc == ssrc && r.firstLostSeq == firstLostSeq) {
            if (count <= r.count) return true;  // 已覆盖，拦截重复请求
            r.count  = count;                   // 新请求范围更大，更新并放行
            r.timeMs = now;
            return false;
        }
    }

    // 3. 首次收到，记录并放行
    m_recentNacks.push_back({meetingId, ssrc, firstLostSeq, count, now});
    return false;
}

bool MeetingService::leaveMeeting(int meetingId, int userId)
{
    bool meetingEmpty = false;
    {
        lock_guard<mutex> lock(m_dataMutex);
        auto it = m_meetings.find(meetingId);
        if (it != m_meetings.end()) {
            it->second.erase(userId);
            if (it->second.empty()) {
                m_meetings.erase(it);
                meetingEmpty = true;
            }
        } else {
            meetingEmpty = true;
        }
    }
    if (meetingEmpty) {
        destroyMeeting(meetingId);
        return true;
    }
    if (m_udpServer) {
        m_udpServer->removeUserFromMeeting(userId, meetingId);
    }
    char sql[256] = "";
    snprintf(sql, sizeof(sql),
             "delete from t_meeting_member where meeting_id = %d and user_id = %d;",
             meetingId, userId);
    m_sql.execute(sql);
    return false;
}

void MeetingService::destroyMeeting(int meetingId)
{
    {
        lock_guard<mutex> lock(m_dataMutex);
        m_meetings.erase(meetingId);
    }
    if (m_udpServer) {
        m_udpServer->clearMeeting(meetingId);
    }
    char sql[256] = "";
    snprintf(sql, sizeof(sql), "update t_meeting set status = 0 where meeting_code = %d;", meetingId);
    m_sql.execute(sql);
    snprintf(sql, sizeof(sql), "delete from t_meeting_member where meeting_id = %d;", meetingId);
    m_sql.execute(sql);
}
