#pragma once
#include "common/protocol.h"
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <map>

class TcpClient;
class FriendList;
class FriendItem;
class ChatDialog;

// 好友与私聊管理器：管理好友列表项、好友申请弹窗与私聊窗口
class FriendManager : public QObject
{
    Q_OBJECT
public:
    FriendManager(TcpClient& tcpClient, FriendList& friendList, QObject* parent = nullptr);
    ~FriendManager() override;

    // ---- 1. 跟随账号登录 / 登出（由 Kernel 调用）----
    void onLogin(int userId);
    void onLogout();

    // ---- 2. 处理服务端发来的消息（由 Kernel 分发）----
    void handleFriendInfo(const char* data, int len);     // 自己或好友完整名片
    void handleFriendStatus(const char* data, int len);   // 好友上线/离线状态
    void handleAddResult(const char* data, int len);      // 添加好友结果提示
    void handleDeleteResult(const char* data, int len);   // 删除好友结果
    void handleFriendRequest(const char* data, int len);  // 收到新的好友申请
    void handleReplyResult(const char* data, int len);    // 同意/拒绝申请的结果
    void handleChatMessage(const char* data, int len);    // 收到好友私聊消息

private slots:
    // ---- 3. 响应主界面 FriendList 的 4 个用户操作 ----
    void slot_addFriend();
    void slot_deleteFriend(int friendId);
    void slot_showFriendRequests();
    void slot_openChat(int friendId, const QString& friendName);

private:
    void replyFriendRequest(int requestId, int action);
    void sendChatMessage(int friendId, const QString& content);

    TcpClient&  m_tcpClient;
    FriendList& m_friendList;
    int         m_myId = 0;

    std::map<int, FriendItem*>       m_friendItems;    // friendId → 好友列表项
    QMap<int, ChatDialog*>           m_chatDialogs;    // friendId → 私聊窗口
    QList<_STRU_FRIEND_REQUEST_ITEM> m_friendRequests; // 待处理好友申请列表
};
