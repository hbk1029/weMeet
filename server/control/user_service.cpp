#include "control/user_service.h"
#include "control/online_users.h"
#include "control/password_hasher.h"
#include "mysql/mysql.h"
#include "net/tcp_server.h"
#include <cstdio>
#include <cstring>
#include <iostream>
#include <list>
#include <sys/socket.h>
#include <utility>

using namespace std;

namespace {

// 安全读取定长 char 数组，防止恶意包缺少 '\0' 导致越界读
template <size_t N>
string safeString(const char (&buf)[N])
{
    return string(buf, strnlen(buf, N));
}

bool isValidName(const string& name)
{
    for (char c : name) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return true;
    }
    return false;
}

bool isValidTel(const string& tel)
{
    if (tel.size() != 11) return false;
    for (char c : tel) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

// 注册密码策略：8~64 位可见字符（无空格），含大写、小写与数字
bool isValidPassword(const string& pass)
{
    if (pass.size() < 8 || pass.size() > 64) return false;
    bool hasUpper = false;
    bool hasLower = false;
    bool hasDigit = false;
    for (char c : pass) {
        if (c < '!' || c > '~') return false;
        if (c >= 'A' && c <= 'Z')      hasUpper = true;
        else if (c >= 'a' && c <= 'z') hasLower = true;
        else if (c >= '0' && c <= '9') hasDigit = true;
    }
    return hasUpper && hasLower && hasDigit;
}

} // namespace

UserService::UserService(TCPServer& tcpServer, MySQL& sql, OnlineUsers& onlineUsers,
                         KickCallback onKickUser)
    : m_tcpServer(tcpServer)
    , m_sql(sql)
    , m_onlineUsers(onlineUsers)
    , m_onKickUser(std::move(onKickUser))
{
}

void UserService::sendToUser(int userId, const char* data, int len)
{
    const int fd = m_onlineUsers.sockfd(userId);
    if (fd >= 0) {
        m_tcpServer.sendData(data, len, fd);
    }
}

string UserService::getUserName(int userId)
{
    char sql[256] = "";
    snprintf(sql, sizeof(sql), "select name from t_user where id = %d;", userId);
    list<string> lst;
    if (m_sql.query(sql, 1, lst) && !lst.empty()) {
        return lst.front();
    }
    return "";
}

// =========================================================================
// 1. 账号：注册 / 登录 / 下线
// =========================================================================

void UserService::handleRegister(const char* data, int len, int sockfd)
{
    if (len < static_cast<int>(sizeof(_STRU_REGISTER_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_REGISTER_RQ*>(data);
    const string name = safeString(rq->name);
    const string tel  = safeString(rq->tel);
    const string pass = safeString(rq->pass);

    _STRU_REGISTER_RS rs;
    if (!isValidName(name) || !isValidTel(tel) || !isValidPassword(pass)) {
        rs.result = _DEF_REGISTER_INVALID;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    char sql[1024] = "";
    list<string> lst;

    // 校验手机号是否已注册
    snprintf(sql, sizeof(sql), "select tel from t_user where tel = '%s';", m_sql.escape(tel).c_str());
    if (!m_sql.query(sql, 1, lst)) {
        rs.result = _DEF_REGISTER_FAILED;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }
    if (!lst.empty()) {
        rs.result = _DEF_TEL_EXIST;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    // 校验昵称是否已注册
    snprintf(sql, sizeof(sql), "select name from t_user where name = '%s';", m_sql.escape(name).c_str());
    if (!m_sql.query(sql, 1, lst)) {
        rs.result = _DEF_REGISTER_FAILED;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }
    if (!lst.empty()) {
        rs.result = _DEF_NAME_EXIST;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    string passwordHash;
    if (!PasswordHasher::hash(pass, passwordHash)) {
        cerr << "[UserService] Argon2id hash failed during register" << endl;
        rs.result = _DEF_REGISTER_FAILED;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }
    snprintf(sql, sizeof(sql),
             "insert into t_user (name, tel, password_hash, iconid, feeling) "
             "values ('%s', '%s', '%s', '8', '好好学习');",
             m_sql.escape(name).c_str(), m_sql.escape(tel).c_str(), passwordHash.c_str());
    if (!m_sql.execute(sql)) {
        rs.result = _DEF_REGISTER_FAILED;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    rs.result = _DEF_REGISTER_SUCCESS;
    m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
}

void UserService::handleLogin(const char* data, int len, int sockfd)
{
    if (len < static_cast<int>(sizeof(_STRU_LOGIN_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_LOGIN_RQ*>(data);
    const string tel  = safeString(rq->tel);
    const string pass = safeString(rq->pass);

    char sql[1024] = "";
    snprintf(sql, sizeof(sql),
             "select password_hash, id, name from t_user where tel = '%s';",
             m_sql.escape(tel).c_str());
    list<string> lst;
    if (!m_sql.query(sql, 3, lst)) return;

    _STRU_LOGIN_RS rs;
    if (lst.empty()) {
        rs.result = _DEF_TEL_NOT_EXISTS;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    const string passwordHash = lst.front(); lst.pop_front();
    const int    userId       = stoi(lst.front()); lst.pop_front();
    const string name         = lst.front(); lst.pop_front();

    if (!PasswordHasher::verify(pass, passwordHash)) {
        rs.result = _DEF_PASSWORD_ERROR;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    // 绑定在线表；若同账号已在别处登录则先清理其旧会议，再踢掉旧连接
    const int oldSockfd = m_onlineUsers.bind(userId, sockfd);
    if (oldSockfd >= 0) {
        cout << "[UserService] userId=" << userId << " already online (oldSockfd="
             << oldSockfd << "), kicking old connection" << endl;
        if (m_onKickUser) m_onKickUser(userId);
        const int forceLogoutPkt[2] = {static_cast<int>(sizeof(int)), _DEF_FORCE_LOGOUT_NOTIFY};
        send(oldSockfd, forceLogoutPkt, sizeof(forceLogoutPkt), MSG_NOSIGNAL);
        m_tcpServer.closeConnection(oldSockfd);
    }

    snprintf(sql, sizeof(sql), "update t_user set status = %d where id = %d;",
             _DEF_STATUS_ONLINE, userId);
    m_sql.execute(sql);

    rs.result = _DEF_LOGIN_SUCCESS;
    rs.userId = userId;
    snprintf(rs.userName, sizeof(rs.userName), "%s", name.c_str());
    m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);

    pushFriendList(userId);
    notifyFriendsStatus(userId, _DEF_STATUS_ONLINE);
}

void UserService::onUserOffline(int userId)
{
    char sql[256] = "";
    snprintf(sql, sizeof(sql), "update t_user set status = %d where id = %d;",
             _DEF_STATUS_OFFLINE, userId);
    m_sql.execute(sql);
    notifyFriendsStatus(userId, _DEF_STATUS_OFFLINE);
}

// =========================================================================
// 2. 好友与私聊（全部使用门禁传入的可信 userId）
// =========================================================================

void UserService::handleAddFriend(const char* data, int len, int sockfd, int userId)
{
    if (len < static_cast<int>(sizeof(_STRU_ADD_FRIEND_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_ADD_FRIEND_RQ*>(data);
    const string friendName = safeString(rq->friendName);

    _STRU_ADD_FRIEND_RS rs;
    if (friendName.empty()) {
        rs.result = _DEF_FRIEND_NOT_EXISTS;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    char sql[1024] = "";
    list<string> lst;
    const string escaped = m_sql.escape(friendName);
    snprintf(sql, sizeof(sql), "select id from t_user where name = '%s' or tel = '%s';",
             escaped.c_str(), escaped.c_str());
    if (!m_sql.query(sql, 1, lst)) return;
    if (lst.empty()) {
        rs.result = _DEF_FRIEND_NOT_EXISTS;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    const int targetId = stoi(lst.front());
    if (targetId == userId) {
        rs.result = _DEF_CANNOT_ADD_SELF;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    // 校验是否已是好友
    lst.clear();
    snprintf(sql, sizeof(sql),
             "select user_id from t_friend where (user_id = %d and friend_id = %d) "
             "or (user_id = %d and friend_id = %d);",
             userId, targetId, targetId, userId);
    if (!m_sql.query(sql, 1, lst)) return;
    if (!lst.empty()) {
        rs.result = _DEF_ALREADY_FRIEND;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    // 校验是否重复发送待处理申请
    lst.clear();
    snprintf(sql, sizeof(sql),
             "select id from t_friend_requests where from_user_id = %d and to_user_id = %d and status = 0;",
             userId, targetId);
    if (!m_sql.query(sql, 1, lst)) return;
    if (!lst.empty()) {
        rs.result = _DEF_REQUEST_ALREADY_SEND;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    // 若对方已向我发起待处理申请，直接建立双向好友并清理该申请
    lst.clear();
    snprintf(sql, sizeof(sql),
             "select id from t_friend_requests where from_user_id = %d and to_user_id = %d and status = 0;",
             targetId, userId);
    if (!m_sql.query(sql, 1, lst)) return;
    if (!lst.empty()) {
        const int requestId = stoi(lst.front());
        if (!addFriendPair(userId, targetId)) return;
        snprintf(sql, sizeof(sql), "delete from t_friend_requests where id = %d;", requestId);
        m_sql.execute(sql);
        return;
    }

    // 写入新的好友申请
    snprintf(sql, sizeof(sql),
             "insert into t_friend_requests (from_user_id, to_user_id) values (%d, %d);",
             userId, targetId);
    if (!m_sql.execute(sql)) return;

    rs.result = _DEF_REQUEST_SEND;
    m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);

    // 对方在线时推送申请通知（使用数据库真实昵称，不信任包内 userName）
    if (m_onlineUsers.sockfd(targetId) >= 0) {
        lst.clear();
        snprintf(sql, sizeof(sql),
                 "select id from t_friend_requests where from_user_id = %d and to_user_id = %d and status = 0;",
                 userId, targetId);
        if (m_sql.query(sql, 1, lst) && !lst.empty()) {
            _STRU_FRIEND_REQUEST_NOTIFY notify;
            notify.requestId = stoi(lst.front());
            notify.fromId    = userId;
            snprintf(notify.fromName, sizeof(notify.fromName), "%s", getUserName(userId).c_str());
            sendToUser(targetId, reinterpret_cast<const char*>(&notify), sizeof(notify));
        }
    }
}

void UserService::handleDeleteFriend(const char* data, int len, int sockfd, int userId)
{
    if (len < static_cast<int>(sizeof(_STRU_DELETE_FRIEND_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_DELETE_FRIEND_RQ*>(data);
    const int friendId = rq->friendId;

    _STRU_DELETE_FRIEND_RS rs;
    rs.friendId = friendId;

    char sql[512] = "";
    snprintf(sql, sizeof(sql),
             "delete from t_friend_requests where (from_user_id = %d and to_user_id = %d) "
             "or (from_user_id = %d and to_user_id = %d);",
             userId, friendId, friendId, userId);
    m_sql.execute(sql);

    list<string> lst;
    snprintf(sql, sizeof(sql),
             "select id from t_friend where (user_id = %d and friend_id = %d) "
             "or (user_id = %d and friend_id = %d);",
             userId, friendId, friendId, userId);
    if (!m_sql.query(sql, 1, lst) || lst.empty()) {
        rs.result = 1;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    snprintf(sql, sizeof(sql),
             "delete from t_friend where (user_id = %d and friend_id = %d) "
             "or (user_id = %d and friend_id = %d);",
             userId, friendId, friendId, userId);
    rs.result = m_sql.execute(sql) ? 0 : 1;
    m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);

    if (rs.result == 0) {
        _STRU_DELETE_FRIEND_RS peerRs;
        peerRs.result   = 0;
        peerRs.friendId = userId;
        sendToUser(friendId, reinterpret_cast<const char*>(&peerRs), sizeof(peerRs));
    }
}

void UserService::handleReplyRequest(const char* data, int len, int sockfd, int userId)
{
    if (len < static_cast<int>(sizeof(_STRU_FRIEND_REPLY_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_FRIEND_REPLY_RQ*>(data);

    _STRU_FRIEND_REPLY_RS rs;
    rs.requestId = rq->requestId;
    rs.action    = rq->action;

    char sql[512] = "";
    snprintf(sql, sizeof(sql),
             "select from_user_id, to_user_id from t_friend_requests where id = %d and status = 0;",
             rq->requestId);
    list<string> lst;
    if (!m_sql.query(sql, 2, lst) || lst.empty()) {
        rs.result = 1;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    const int fromId = stoi(lst.front()); lst.pop_front();
    const int toId   = stoi(lst.front()); lst.pop_front();

    // 归属校验：只有该好友申请的接收方本人才能同意或拒绝
    if (toId != userId) {
        cerr << "[AUTH] userId=" << userId << " tried to act on friend request "
             << rq->requestId << " owned by " << toId << endl;
        rs.result = 1;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    if (rq->action == _DEF_REPLY_REFUSE) {
        snprintf(sql, sizeof(sql), "update t_friend_requests set status = 2 where id = %d;", rq->requestId);
        m_sql.execute(sql);
        rs.result = 0;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
        return;
    }

    if (rq->action == _DEF_REPLY_ACCEPT) {
        snprintf(sql, sizeof(sql), "update t_friend_requests set status = 1 where id = %d;", rq->requestId);
        if (!m_sql.execute(sql) || !addFriendPair(fromId, toId)) {
            rs.result = 1;
            m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
            return;
        }
        // addFriendPair 已先推送 FRIEND_INFO，再回复 ACTION_RS 确保客户端先创建好友项
        rs.result = 0;
        m_tcpServer.sendData(reinterpret_cast<const char*>(&rs), sizeof(rs), sockfd);
    }
}

void UserService::handlePrivateChat(const char* data, int len, int sockfd, int userId)
{
    (void)sockfd;
    if (len < static_cast<int>(sizeof(_STRU_USER_CHAT_RQ))) return;
    const auto* rq = reinterpret_cast<const _STRU_USER_CHAT_RQ*>(data);

    _STRU_USER_CHAT_NOTIFY notify;
    notify.senderId = userId;
    snprintf(notify.senderName, sizeof(notify.senderName), "%s", getUserName(userId).c_str());
    snprintf(notify.content, sizeof(notify.content), "%s", safeString(rq->content).c_str());

    sendToUser(rq->receiverId, reinterpret_cast<const char*>(&notify), sizeof(notify));
}

// =========================================================================
// 3. 私有辅助
// =========================================================================

bool UserService::addFriendPair(int userA, int userB)
{
    char sql[512] = "";
    list<string> lst;
    snprintf(sql, sizeof(sql),
             "select id from t_friend where (user_id = %d and friend_id = %d) "
             "or (user_id = %d and friend_id = %d);",
             userA, userB, userB, userA);
    if (!m_sql.query(sql, 1, lst)) return false;

    if (lst.empty()) {
        snprintf(sql, sizeof(sql),
                 "insert into t_friend (user_id, friend_id) values (%d, %d), (%d, %d);",
                 userA, userB, userB, userA);
        if (!m_sql.execute(sql)) return false;
    }

    _STRU_FRIEND_INFO infoA, infoB;
    loadUserInfo(userA, infoA);
    loadUserInfo(userB, infoB);
    sendToUser(userA, reinterpret_cast<const char*>(&infoB), sizeof(infoB));
    sendToUser(userB, reinterpret_cast<const char*>(&infoA), sizeof(infoA));
    return true;
}

void UserService::pushFriendList(int userId)
{
    _STRU_FRIEND_INFO userInfo;
    loadUserInfo(userId, userInfo);
    const int userFd = m_onlineUsers.sockfd(userId);
    if (userFd < 0) return;
    m_tcpServer.sendData(reinterpret_cast<const char*>(&userInfo), sizeof(userInfo), userFd);

    char sql[1024] = "";
    list<string> lst;
    snprintf(sql, sizeof(sql), "select friend_id from t_friend where user_id = %d;", userId);
    if (!m_sql.query(sql, 1, lst)) return;

    while (!lst.empty()) {
        const int friendId = stoi(lst.front());
        lst.pop_front();
        _STRU_FRIEND_INFO friendInfo;
        loadUserInfo(friendId, friendInfo);
        if (friendInfo.status == _DEF_STATUS_ONLINE) {
            sendToUser(friendId, reinterpret_cast<const char*>(&userInfo), sizeof(userInfo));
        }
        m_tcpServer.sendData(reinterpret_cast<const char*>(&friendInfo), sizeof(friendInfo), userFd);
    }

    // 推送离线期间收到的待处理好友申请
    lst.clear();
    snprintf(sql, sizeof(sql),
             "select rq.id, rq.from_user_id, usr.name from t_friend_requests rq "
             "inner join t_user usr on rq.from_user_id = usr.id "
             "where rq.to_user_id = %d and rq.status = 0;",
             userId);
    if (!m_sql.query(sql, 3, lst)) return;

    while (!lst.empty()) {
        _STRU_FRIEND_REQUEST_NOTIFY notify;
        notify.requestId = stoi(lst.front()); lst.pop_front();
        notify.fromId    = stoi(lst.front()); lst.pop_front();
        snprintf(notify.fromName, sizeof(notify.fromName), "%s", lst.front().c_str());
        lst.pop_front();
        m_tcpServer.sendData(reinterpret_cast<const char*>(&notify), sizeof(notify), userFd);
    }
}

void UserService::loadUserInfo(int userId, _STRU_FRIEND_INFO& info)
{
    info.id = userId;
    char sql[256] = "";
    snprintf(sql, sizeof(sql), "select name, iconId, feeling, status from t_user where id = %d;", userId);
    list<string> lst;
    m_sql.query(sql, 4, lst);
    if (lst.size() != 4) return;

    snprintf(info.name, sizeof(info.name), "%s", lst.front().c_str()); lst.pop_front();
    info.iconId = stoi(lst.front()); lst.pop_front();
    snprintf(info.feeling, sizeof(info.feeling), "%s", lst.front().c_str()); lst.pop_front();
    const int dbStatus = stoi(lst.front()); lst.pop_front();

    const bool isOnline = (m_onlineUsers.sockfd(userId) >= 0);
    info.status = (dbStatus == _DEF_STATUS_ONLINE && isOnline)
        ? _DEF_STATUS_ONLINE : _DEF_STATUS_OFFLINE;
}

void UserService::notifyFriendsStatus(int userId, int status)
{
    char sql[256] = "";
    snprintf(sql, sizeof(sql), "select friend_id from t_friend where user_id = %d;", userId);
    list<string> lst;
    if (!m_sql.query(sql, 1, lst)) return;

    _STRU_FRIEND_STATUS_NOTIFY notify;
    notify.userId = userId;
    notify.status = status;
    while (!lst.empty()) {
        const int friendId = stoi(lst.front());
        lst.pop_front();
        sendToUser(friendId, reinterpret_cast<const char*>(&notify), sizeof(notify));
    }
}
