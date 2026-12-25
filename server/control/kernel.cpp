#include "kernel.h"
#include "common/protocol.h"
#include "net/tcp_server.h"
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <sys/stat.h>

using namespace std;

namespace {

bool loadDatabaseEnv(map<string, string>& values, string& error)
{
    const char* configuredPath = getenv("WEMEET_ENV_FILE");
    const bool pathWasExplicit = configuredPath && configuredPath[0] != '\0';
    const string path = pathWasExplicit ? configuredPath : "server.env";

    struct stat info {};
    if (lstat(path.c_str(), &info) != 0) {
        if (!pathWasExplicit && errno == ENOENT) return true;
        error = "cannot stat deployment environment file";
        return false;
    }
    if (!S_ISREG(info.st_mode) || (info.st_mode & 07777) != (S_IRUSR | S_IWUSR)) {
        error = "deployment environment file must be a regular file with mode 0600";
        return false;
    }

    ifstream input(path);
    if (!input.is_open()) {
        error = "cannot open deployment environment file";
        return false;
    }

    const set<string> allowedKeys = {
        "WEMEET_DB_HOST", "WEMEET_DB_NAME", "WEMEET_DB_USER", "WEMEET_DB_PWD"
    };
    string line;
    int lineNumber = 0;
    while (getline(input, line)) {
        ++lineNumber;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t separator = line.find('=');
        if (separator == string::npos || separator == 0) {
            error = "invalid deployment environment line " + to_string(lineNumber);
            return false;
        }
        const string key = line.substr(0, separator);
        const string value = line.substr(separator + 1);
        if (allowedKeys.count(key) == 0 || value.empty()) {
            error = "invalid deployment environment key or empty value on line " + to_string(lineNumber);
            return false;
        }
        values[key] = value;
    }
    return true;
}

string getDatabaseConfig(const map<string, string>& values, const char* key,
                         const char* fallback = nullptr)
{
    const char* environmentValue = getenv(key);
    if (environmentValue && environmentValue[0] != '\0') return environmentValue;
    const auto it = values.find(key);
    if (it != values.end()) return it->second;
    return fallback ? fallback : "";
}

} // namespace

Kernel::Kernel() = default;
Kernel::~Kernel() {
    stop();
}

bool Kernel::loadServerConfig(string& ip, unsigned short& tcpPort, unsigned short& udpPort)
{
    ifstream conf("server.conf");
    if (!conf.is_open()) {
        cerr << "[Kernel] FATAL: server.conf not found" << endl;
        return false;
    }

    int tcp = 0;
    int udp = 0;
    if (!(conf >> ip >> tcp >> udp)) {
        cerr << "[Kernel] FATAL: server.conf 格式错误，需要三行: IP TCP端口 UDP端口" << endl;
        return false;
    }
    if (tcp <= 0 || tcp > 65535 || udp <= 0 || udp > 65535) {
        cerr << "[Kernel] FATAL: server.conf 端口必须是 1-65535" << endl;
        return false;
    }

    tcpPort = tcp;
    udpPort = udp;
    cout << "[Kernel] loaded config: " << ip << " TCP=" << tcpPort << " UDP=" << udpPort << endl;
    return true;
}

bool Kernel::start()
{
    string serverIP;
    unsigned short tcpPort = 0, udpPort = 0;
    if (!loadServerConfig(serverIP, tcpPort, udpPort)) {
        return false;
    }

    // 数据库凭据来自进程环境或权限为 0600 的 server.env，不允许源码写死。
    map<string, string> databaseEnv;
    string envError;
    if (!loadDatabaseEnv(databaseEnv, envError)) {
        cerr << "[Kernel] FATAL: " << envError << endl;
        return false;
    }
    const string user = getDatabaseConfig(databaseEnv, "WEMEET_DB_USER");
    const string pass = getDatabaseConfig(databaseEnv, "WEMEET_DB_PWD");
    const string host = getDatabaseConfig(databaseEnv, "WEMEET_DB_HOST", _DEF_DB_IP);
    const string db   = getDatabaseConfig(databaseEnv, "WEMEET_DB_NAME", _DEF_DB_NAME);
    if (user.empty() || pass.empty()) {
        cerr << "[Kernel] FATAL: WEMEET_DB_USER and WEMEET_DB_PWD must be set in the environment or server.env" << endl;
        return false;
    }

    // 启动 TCP 监听，注入收包与断线回调
    m_tcpServer.reset(new TCPServer(
        [this](const char* data, int len, int sockfd) { onPacket(data, len, sockfd); },
        [this](int sockfd) { onDisconnect(sockfd); }
    ));
    if (!m_tcpServer->start(serverIP, tcpPort)) {
        cout << "打开TCP服务端失败" << endl;
        return false;
    }
    if (!m_sql.connect(host.c_str(), user.c_str(), pass.c_str(), db.c_str())) {
        cout << "打开数据库失败" << endl;
        return false;
    }

    // 启动时清理上次进程异常退出残留的在线态与僵尸会议
    m_sql.execute("update t_user set status = 0 where status <> 0;");
    m_sql.execute("update t_meeting set status = 0 where status <> 0;");
    m_sql.execute("delete from t_meeting_member;");

    // 启动 UDP 转发器
    m_udpServer.reset(new UDPServer);
    if (!m_udpServer->start(udpPort)) {
        cerr << "Warning: UDPServer failed to start on port " << udpPort << endl;
    }

    // 组装会议服务与用户服务（顶号登录时通过回调清理旧设备在会议中的状态）
    m_meetingService.reset(new MeetingService(*m_tcpServer, m_udpServer.get(), m_sql, m_onlineUsers));
    m_userService.reset(new UserService(
        *m_tcpServer, m_sql, m_onlineUsers,
        [this](int uid) { if (m_meetingService) m_meetingService->onUserOffline(uid); }
    ));

    return true;
}

void Kernel::run()
{
    if (m_tcpServer) {
        m_tcpServer->run();
    }
}

void Kernel::stop()
{
    // 先停网络线程池确保不再回调业务服务，再逆序销毁服务与底层连接
    if (m_tcpServer) m_tcpServer->stop();
    if (m_udpServer) m_udpServer->stop();
    m_userService.reset();
    m_meetingService.reset();
    m_tcpServer.reset();
    m_udpServer.reset();
    m_sql.disconnect();
}

void Kernel::onPacket(const char* data, int len, int sockfd)
{
    if (!data || len < static_cast<int>(sizeof(packType))) return;

    const packType type = *reinterpret_cast<const packType*>(data);
    cerr << "[DISPATCH] type=" << type << " len=" << len << " sockfd=" << sockfd << endl;

    // 1. 免登录白名单（仅注册与登录）
    if (type == _DEF_REGISTER_RQ) { m_userService->handleRegister(data, len, sockfd); return; }
    if (type == _DEF_LOGIN_RQ)    { m_userService->handleLogin(data, len, sockfd);    return; }

    // 2. 统一门禁：查一次已登录用户，直接传给业务服务
    const int userId = m_onlineUsers.userId(sockfd);
    if (userId <= 0) {
        cerr << "[AUTH] rejected unauthenticated type=" << type << " sockfd=" << sockfd << endl;
        return;
    }

    // 3. 已鉴权业务分发
    switch (type) {
    // 用户与好友域
    case _DEF_ADD_FRIEND_RQ:            m_userService->handleAddFriend(data, len, sockfd, userId);      break;
    case _DEF_DELETE_FRIEND_RQ:         m_userService->handleDeleteFriend(data, len, sockfd, userId);   break;
    case _DEF_FRIEND_REPLY_RQ:          m_userService->handleReplyRequest(data, len, sockfd, userId);   break;
    case _DEF_USER_CHAT_RQ:             m_userService->handlePrivateChat(data, len, sockfd, userId);    break;
    // 会议域
    case _DEF_MEETING_CREATE_RQ:        m_meetingService->handleCreate(data, len, sockfd, userId);      break;
    case _DEF_MEETING_JOIN_RQ:          m_meetingService->handleJoin(data, len, sockfd, userId);        break;
    case _DEF_MEETING_EXIT_RQ:          m_meetingService->handleExit(data, len, sockfd, userId);        break;
    case _DEF_MEETING_END_RQ:           m_meetingService->handleEnd(data, len, sockfd, userId);         break;
    case _DEF_MEETING_KICK_RQ:          m_meetingService->handleKick(data, len, sockfd, userId);        break;
    case _DEF_MEETING_MUTE_RQ:          m_meetingService->handleMute(data, len, sockfd, userId);        break;
    case _DEF_MEETING_CHAT_RQ:          m_meetingService->handleChat(data, len, sockfd, userId);        break;
    case _DEF_MEETING_VIDEO_STOP_RQ:    m_meetingService->handleStopVideo(data, len, sockfd, userId);   break;
    case _DEF_MEETING_IDR_REQUEST:      m_meetingService->handleKeyFrame(data, len, sockfd, userId);    break;
    case _DEF_MEETING_NACK_RQ:          m_meetingService->handleNack(data, len, sockfd, userId);        break;
    // 心跳保活
    case _DEF_HEARTBEAT_PING:           handleHeartbeat(sockfd);                                        break;
    default:
        cerr << "[DISPATCH] unhandled type=" << type << endl;
        break;
    }
}

void Kernel::onDisconnect(int sockfd)
{
    const int userId = m_onlineUsers.unbind(sockfd);
    if (userId <= 0) return;
    cout << "[Kernel] disconnect userId=" << userId << " sockfd=" << sockfd << endl;
    if (m_meetingService) m_meetingService->onUserOffline(userId);
    if (m_userService)    m_userService->onUserOffline(userId);
}

void Kernel::handleHeartbeat(int sockfd)
{
    _STRU_HEARTBEAT_PONG pong;
    m_tcpServer->sendData(reinterpret_cast<const char*>(&pong), sizeof(pong), sockfd);
}
