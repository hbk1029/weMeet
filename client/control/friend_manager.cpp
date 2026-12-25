#include "control/friend_manager.h"
#include "common/trace_log.h"
#include "network/tcp_client.h"
#include "ui/add_friend_dialog.h"
#include "ui/chat_dialog.h"
#include "ui/friend_item.h"
#include "ui/friend_list.h"
#include "ui/friend_request_list_dialog.h"
#include <QMessageBox>
#include <cstdio>
#include <cstring>

namespace {

template <size_t N>
QString safeQString(const char (&buf)[N])
{
    return QString::fromUtf8(buf, static_cast<int>(strnlen(buf, N)));
}

} // namespace

FriendManager::FriendManager(TcpClient& tcpClient, FriendList& friendList, QObject* parent)
    : QObject(parent)
    , m_tcpClient(tcpClient)
    , m_friendList(friendList)
{
    connect(&m_friendList, &FriendList::sig_addFriendItem,
            this, &FriendManager::slot_addFriend);
    connect(&m_friendList, &FriendList::sig_deleteFriend,
            this, &FriendManager::slot_deleteFriend);
    connect(&m_friendList, &FriendList::sig_showFriendRequests,
            this, &FriendManager::slot_showFriendRequests);
    connect(&m_friendList, &FriendList::sig_openChat,
            this, &FriendManager::slot_openChat);
}

FriendManager::~FriendManager()
{
    for (auto it = m_chatDialogs.begin(); it != m_chatDialogs.end(); ++it) {
        ChatDialog* dlg = it.value();
        if (!dlg) continue;
        dlg->disconnect(this);
        dlg->hide();
        delete dlg;
    }
    m_chatDialogs.clear();
}

void FriendManager::onLogin(int userId)
{
    m_myId = userId;
}

void FriendManager::onLogout()
{
    // 先断开 destroyed 信号，防止边遍历边从 m_chatDialogs 移除
    for (auto it = m_chatDialogs.begin(); it != m_chatDialogs.end(); ++it) {
        ChatDialog* dlg = it.value();
        if (!dlg) continue;
        dlg->disconnect(this);
        dlg->hide();
        dlg->deleteLater();
    }
    m_chatDialogs.clear();

    // QListWidget::clear 会自动回收已挂载的 FriendItem，这里仅清映射避免重复 delete
    m_friendList.clearAllFriends();
    m_friendItems.clear();
    m_friendRequests.clear();
    m_myId = 0;
}

// =========================================================================
// 处理服务端消息
// =========================================================================

void FriendManager::handleFriendInfo(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_FRIEND_INFO))) return;
    const auto* info = reinterpret_cast<const _STRU_FRIEND_INFO*>(data);
    const QString name    = safeQString(info->name);
    const QString feeling = safeQString(info->feeling);

    if (info->id == m_myId) {
        m_friendList.setUserInfo(name, feeling);
        return;
    }

    auto it = m_friendItems.find(info->id);
    if (it != m_friendItems.end()) {
        it->second->setFriendInfo(info->id, name, feeling, info->status);
    } else {
        auto* item = new FriendItem;
        item->setFriendInfo(info->id, name, feeling, info->status);
        m_friendItems[info->id] = item;
        m_friendList.addFriendItem(item);
    }
}

void FriendManager::handleFriendStatus(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_FRIEND_STATUS_NOTIFY))) return;
    const auto* notify = reinterpret_cast<const _STRU_FRIEND_STATUS_NOTIFY*>(data);
    auto it = m_friendItems.find(notify->userId);
    if (it != m_friendItems.end()) {
        it->second->setFriendStatus(notify->status);
    }
}

void FriendManager::handleAddResult(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_ADD_FRIEND_RS))) return;
    const auto* rs = reinterpret_cast<const _STRU_ADD_FRIEND_RS*>(data);
    switch (rs->result) {
    case _DEF_ADD_FRIEND_SUCCESS:
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"), QString::fromUtf8("添加好友成功"));
        break;
    case _DEF_FRIEND_NOT_EXISTS:
        QMessageBox::warning(&m_friendList, QString::fromUtf8("提示"), QString::fromUtf8("好友不存在"));
        break;
    case _DEF_ALREADY_FRIEND:
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"), QString::fromUtf8("已经是好友了"));
        break;
    case _DEF_REQUEST_SEND:
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"), QString::fromUtf8("请求已发送"));
        break;
    case _DEF_REQUEST_ALREADY_SEND:
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"), QString::fromUtf8("已经发送过请求，请勿重复"));
        break;
    case _DEF_REQUEST_REFUSE:
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"), QString::fromUtf8("对方拒绝添加你为好友"));
        break;
    case _DEF_CANNOT_ADD_SELF:
        QMessageBox::warning(&m_friendList, QString::fromUtf8("提示"), QString::fromUtf8("不能添加自己"));
        break;
    default:
        break;
    }
}

void FriendManager::handleDeleteResult(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_DELETE_FRIEND_RS))) return;
    const auto* rs = reinterpret_cast<const _STRU_DELETE_FRIEND_RS*>(data);
    if (rs->result != 0) return;

    auto it = m_friendItems.find(rs->friendId);
    if (it != m_friendItems.end()) {
        FriendItem* item = it->second;
        m_friendItems.erase(it);
        m_friendList.removeFriendItem(item);
        delete item;
    }

    auto chatIt = m_chatDialogs.find(rs->friendId);
    if (chatIt != m_chatDialogs.end()) {
        if (ChatDialog* dlg = chatIt.value()) {
            dlg->disconnect(this);
            dlg->hide();
            dlg->deleteLater();
        }
        m_chatDialogs.erase(chatIt);
    }
}

void FriendManager::handleFriendRequest(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_FRIEND_REQUEST_NOTIFY))) return;
    const auto* notify = reinterpret_cast<const _STRU_FRIEND_REQUEST_NOTIFY*>(data);
    const QString fromName = safeQString(notify->fromName);
    TRACE("FRIEND_REQUEST_NOTIFY recv requestId=%d fromId=%d fromName=%s",
          notify->requestId, notify->fromId, fromName.toUtf8().constData());

    for (const auto& req : m_friendRequests) {
        if (req.requestId == notify->requestId) return;
    }

    _STRU_FRIEND_REQUEST_ITEM item;
    item.requestId = notify->requestId;
    item.fromId    = notify->fromId;
    std::snprintf(item.fromName, sizeof(item.fromName), "%s", fromName.toUtf8().constData());
    m_friendRequests.append(item);
    m_friendList.setFriendRequestCount(m_friendRequests.size());
}

void FriendManager::handleReplyResult(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_FRIEND_REPLY_RS))) return;
    const auto* rs = reinterpret_cast<const _STRU_FRIEND_REPLY_RS*>(data);
    if (rs->result != 0) {
        QMessageBox::warning(&m_friendList, QString::fromUtf8("提示"),
                             QString::fromUtf8("操作失败，请重试"));
        return;
    }

    for (int i = 0; i < m_friendRequests.size(); ++i) {
        if (m_friendRequests[i].requestId == rs->requestId) {
            m_friendRequests.removeAt(i);
            break;
        }
    }
    m_friendList.setFriendRequestCount(m_friendRequests.size());
    if (rs->action == _DEF_REPLY_ACCEPT) {
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"),
                                 QString::fromUtf8("已同意好友请求"));
    }
}

void FriendManager::handleChatMessage(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_USER_CHAT_NOTIFY))) return;
    const auto* notify = reinterpret_cast<const _STRU_USER_CHAT_NOTIFY*>(data);
    const QString senderName = safeQString(notify->senderName);
    const QString content    = safeQString(notify->content);

    if (!m_chatDialogs.contains(notify->senderId)) {
        slot_openChat(notify->senderId, senderName);
    }
    if (ChatDialog* dlg = m_chatDialogs.value(notify->senderId)) {
        dlg->appendMessage(senderName, content);
    }
}

// =========================================================================
// 响应主界面操作
// =========================================================================

void FriendManager::slot_addFriend()
{
    AddFriendDialog dlg(&m_friendList);
    if (dlg.exec() != QDialog::Accepted) return;

    const QString targetName = dlg.getInputText();
    if (targetName.isEmpty()) return;

    TRACE("ADD_FRIEND userId=%d target=%s", m_myId, targetName.toUtf8().constData());
    _STRU_ADD_FRIEND_RQ rq;
    std::snprintf(rq.friendName, sizeof(rq.friendName), "%s", targetName.toUtf8().constData());
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void FriendManager::slot_deleteFriend(int friendId)
{
    _STRU_DELETE_FRIEND_RQ rq;
    rq.friendId = friendId;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void FriendManager::slot_showFriendRequests()
{
    if (m_friendRequests.isEmpty()) {
        QMessageBox::information(&m_friendList, QString::fromUtf8("好友请求"),
                                 QString::fromUtf8("暂无新的好友请求"));
        return;
    }
    auto* dlg = new FriendRequestListDialog(&m_friendList);
    dlg->setRequests(m_friendRequests);
    connect(dlg, &FriendRequestListDialog::sig_acceptRequest, this,
            [this](int requestId, int, const QString&) {
                replyFriendRequest(requestId, _DEF_REPLY_ACCEPT);
            });
    connect(dlg, &FriendRequestListDialog::sig_refuseRequest, this,
            [this](int requestId) {
                replyFriendRequest(requestId, _DEF_REPLY_REFUSE);
            });
    dlg->exec();
    dlg->deleteLater();
}

void FriendManager::slot_openChat(int friendId, const QString& friendName)
{
    for (auto it = m_chatDialogs.begin(); it != m_chatDialogs.end(); ) {
        if (!it.value()) it = m_chatDialogs.erase(it);
        else             ++it;
    }

    if (ChatDialog* dlg = m_chatDialogs.value(friendId, nullptr)) {
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
        return;
    }

    auto* dlg = new ChatDialog(friendId, friendName);
    dlg->setAttribute(Qt::WA_DeleteOnClose, false);
    connect(dlg, &QObject::destroyed, this, [this, friendId]() {
        m_chatDialogs.remove(friendId);
    });
    connect(dlg, &ChatDialog::sig_sendMessage, this,
            [this](int targetId, const QString& content) {
                sendChatMessage(targetId, content);
            });
    m_chatDialogs[friendId] = dlg;
    dlg->show();
}

// =========================================================================
// 私有辅助
// =========================================================================

void FriendManager::replyFriendRequest(int requestId, int action)
{
    _STRU_FRIEND_REPLY_RQ rq;
    rq.requestId = requestId;
    rq.action    = action;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void FriendManager::sendChatMessage(int friendId, const QString& content)
{
    _STRU_USER_CHAT_RQ rq;
    rq.receiverId = friendId;
    std::snprintf(rq.content, sizeof(rq.content), "%s", content.toUtf8().constData());
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}
