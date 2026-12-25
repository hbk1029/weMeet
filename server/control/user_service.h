#pragma once
#include <functional>
#include <string>
#include "common/protocol.h"

class TCPServer;
class MySQL;
class OnlineUsers;

// 用户与好友服务：处理注册、登录、好友增删/申请、私聊及上下线推送
class UserService
{
public:
    using KickCallback = std::function<void(int userId)>;

    UserService(TCPServer& tcpServer, MySQL& sql, OnlineUsers& onlineUsers,
                KickCallback onKickUser);

    // ---- 1. 账号（免登录）----
    void handleRegister(const char* data, int len, int sockfd);
    void handleLogin(const char* data, int len, int sockfd);

    // ---- 2. 好友与私聊（已过门禁，userId 为服务端可信身份）----
    void handleAddFriend(const char* data, int len, int sockfd, int userId);
    void handleDeleteFriend(const char* data, int len, int sockfd, int userId);
    void handleReplyRequest(const char* data, int len, int sockfd, int userId);
    void handlePrivateChat(const char* data, int len, int sockfd, int userId);

    // ---- 3. 供 Kernel 调用 ----
    void onUserOffline(int userId);

private:
    void sendToUser(int userId, const char* data, int len);
    std::string getUserName(int userId);
    bool addFriendPair(int userA, int userB);       // 写双向好友并推送双方刷新
    void pushFriendList(int userId);                // 登录后下发本人、好友列表与待处理申请
    void loadUserInfo(int userId, _STRU_FRIEND_INFO& info);
    void notifyFriendsStatus(int userId, int status);

    TCPServer&   m_tcpServer;
    MySQL&       m_sql;
    OnlineUsers& m_onlineUsers;
    KickCallback m_onKickUser;
};
