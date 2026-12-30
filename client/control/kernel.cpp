#include "control/kernel.h"
#include "common/protocol.h"
#include "common/trace_log.h"
#include "control/friend_manager.h"
#include "control/meeting_manager.h"
#include "network/tcp_client.h"
#include "ui/friend_list.h"
#include "ui/login_dialog.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QMessageBox>
#include <QSettings>
#include <QTextStream>
#include <QTimer>
#include <cstdio>
#include <cstring>

namespace {

// 断线重连退避间隔
constexpr int RECONNECT_MIN_MS = 1000;   // 起始 1 秒
constexpr int RECONNECT_MAX_MS = 30000;  // 封顶 30 秒

template <size_t N>
QString safeQString(const char (&buf)[N])
{
    return QString::fromUtf8(buf, static_cast<int>(strnlen(buf, N)));
}

} // namespace

// =========================================================================
// 1. 构造、启停与配置加载
// =========================================================================

Kernel::Kernel(QObject* parent)
    : QObject(parent)
{
}

Kernel::~Kernel()
{
    stop();
}

// 读取服务端配置 server.conf（优先 .app 同级目录，其次 Contents/Resources/server.conf）
bool Kernel::loadConfig()
{
    const QString appDir       = QCoreApplication::applicationDirPath();
    const QString externalConf = QDir::cleanPath(appDir + "/../../../server.conf");
    const QString resourceConf = QDir::cleanPath(appDir + "/../Resources/server.conf");
    const QString confPath     = QFile::exists(externalConf) ? externalConf : resourceConf;

    QFile file(confPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::critical(nullptr, QString::fromUtf8("配置错误"),
            QString::fromUtf8("server.conf 未找到，请在应用资源目录或 .app 同级目录放置 server.conf\n路径: %1")
                .arg(confPath));
        return false;
    }

    QTextStream in(&file);
    const QString ip     = in.readLine().trimmed();
    const QString tcpStr = in.readLine().trimmed();
    const QString udpStr = in.readLine().trimmed();
    file.close();

    if (ip.isEmpty() || tcpStr.isEmpty() || udpStr.isEmpty()) {
        QMessageBox::critical(nullptr, QString::fromUtf8("配置错误"),
            QString::fromUtf8("server.conf 格式错误，需要三行: IP\nTCP端口\nUDP端口\n路径: %1")
                .arg(confPath));
        return false;
    }

    bool tcpOk = false, udpOk = false;
    const unsigned short tcpPort = tcpStr.toUShort(&tcpOk);
    const unsigned short udpPort = udpStr.toUShort(&udpOk);
    if (!tcpOk || !udpOk || tcpPort == 0 || udpPort == 0) {
        QMessageBox::critical(nullptr, QString::fromUtf8("配置错误"),
            QString::fromUtf8("server.conf 端口格式错误，TCP/UDP 必须是 1-65535 的数字\n路径: %1")
                .arg(confPath));
        return false;
    }

    m_serverIp      = ip;
    m_serverTcpPort = tcpPort;
    m_serverUdpPort = udpPort;
    qDebug() << "[Kernel] loaded server config:" << m_serverIp << m_serverTcpPort << m_serverUdpPort;
    return true;
}

bool Kernel::start()
{
    if (!loadConfig()) {
        return false;
    }

    m_tcpClient = std::make_unique<TcpClient>();
    const QByteArray serverAddrUtf8 = m_serverIp.toUtf8();
    m_tcpClient->setServerAddr(serverAddrUtf8.constData(), m_serverTcpPort);

    m_loginDlg       = new LoginDialog;
    m_friendList     = new FriendList;
    m_friendManager  = std::make_unique<FriendManager>(*m_tcpClient, *m_friendList);
    m_meetingManager = std::make_unique<MeetingManager>(
        *m_tcpClient, *m_friendList, m_serverIp, m_serverUdpPort);

    m_loginDlg->show();
    m_loginDlg->raise();
    m_loginDlg->activateWindow();

    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setSingleShot(true);
    connect(m_reconnectTimer, &QTimer::timeout, this, &Kernel::slot_tryReconnect);

    connect(m_tcpClient.get(), &TcpClient::sig_dealData,
            this, &Kernel::slot_dealData, Qt::AutoConnection);
    connect(m_tcpClient.get(), &TcpClient::sig_disconnected,
            this, &Kernel::slot_tcpDisconnected);
    connect(m_meetingManager.get(), &MeetingManager::sig_heartbeatTimeout,
            this, &Kernel::slot_tcpDisconnected);

    connect(m_loginDlg, &LoginDialog::sig_closeProcess, this, &Kernel::slot_closeProcess);
    connect(m_loginDlg, &LoginDialog::sig_registerData, this, &Kernel::slot_registerData);
    connect(m_loginDlg, &LoginDialog::sig_loginData,    this, &Kernel::slot_loginData);

    connect(m_friendList, &FriendList::sig_logout,        this, &Kernel::slot_logout);
    connect(m_friendList, &FriendList::sig_switchAccount, this, &Kernel::slot_switchAccount);

    if (!m_tcpClient->start()) {
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("无法连接服务器，客户端打开失败"));
        stop();
        return false;
    }
    return true;
}

void Kernel::stop()
{
    if (m_stopped) return;
    m_stopped = true;

    if (m_reconnectTimer) {
        m_reconnectTimer->stop();
    }
    if (m_tcpClient) {
        m_tcpClient->disconnect(this);
    }

    // 先停业务管理器（发出退会包并销毁会议/私聊窗与媒体管线），再销毁主窗与 TCP 连接
    if (m_meetingManager) {
        m_meetingManager->stop();
        m_meetingManager.reset();
    }
    m_friendManager.reset();

    if (m_friendList) {
        m_friendList->disconnect();
        delete m_friendList;
        m_friendList = nullptr;
    }
    if (m_loginDlg) {
        m_loginDlg->disconnect();
        delete m_loginDlg;
        m_loginDlg = nullptr;
    }

    if (m_tcpClient) {
        m_tcpClient->stop();
        m_tcpClient.reset();
    }
}

void Kernel::activateMainWindow()
{
    // 若已有未最小化的可见窗口，交给 macOS 自然置前即可
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (w && w->isVisible() && !w->isMinimized()) {
            return;
        }
    }

    QWidget* target = nullptr;
    if (m_myId > 0) {
        QWidget* meetingWin = m_meetingManager ? m_meetingManager->meetingWindow() : nullptr;
        target = meetingWin ? meetingWin : static_cast<QWidget*>(m_friendList);
    } else {
        target = m_loginDlg;
    }
    if (target) {
        target->showNormal();
        target->raise();
        target->activateWindow();
    }
}

// =========================================================================
// 2. 本地账户凭据读写
// =========================================================================

void Kernel::saveAccount(const QString& tel, const QString& pass)
{
    QSettings settings("WeMeet", "WeMeetClient");
    const int size = settings.beginReadArray("recent_accounts");
    bool found = false;
    for (int i = 0; i < size; ++i) {
        settings.setArrayIndex(i);
        if (settings.value("tel").toString() == tel) {
            settings.setValue("pass", pass.toUtf8().toBase64());
            found = true;
            break;
        }
    }
    settings.endArray();
    if (!found) {
        settings.beginWriteArray("recent_accounts");
        settings.setArrayIndex(size);
        settings.setValue("tel", tel);
        settings.setValue("pass", pass.toUtf8().toBase64());
        settings.endArray();
    }
}

QString Kernel::loadAccount(const QString& tel)
{
    QSettings settings("WeMeet", "WeMeetClient");
    const int count = settings.beginReadArray("recent_accounts");
    QString pass;
    for (int i = 0; i < count; ++i) {
        settings.setArrayIndex(i);
        if (settings.value("tel").toString() == tel) {
            pass = QString::fromUtf8(QByteArray::fromBase64(
                settings.value("pass").toString().toUtf8()));
            break;
        }
    }
    settings.endArray();
    return pass;
}

QStringList Kernel::listAccounts()
{
    QSettings settings("WeMeet", "WeMeetClient");
    QStringList accounts;
    const int count = settings.beginReadArray("recent_accounts");
    for (int i = 0; i < count; ++i) {
        settings.setArrayIndex(i);
        const QString tel = settings.value("tel").toString();
        if (!tel.isEmpty()) accounts.append(tel);
    }
    settings.endArray();
    return accounts;
}

// =========================================================================
// 3. 协议分发与账号消息处理
// =========================================================================

void Kernel::slot_dealData(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(packType))) {
        qWarning() << "[Kernel] slot_dealData: 短包 len=" << len;
        return;
    }
    const packType type = *reinterpret_cast<const packType*>(data);

    switch (type) {
    // 账号与连接
    case _DEF_REGISTER_RS:               handleRegisterResult(data, len);              break;
    case _DEF_LOGIN_RS:                  handleLoginResult(data, len);                 break;
    case _DEF_FORCE_LOGOUT_NOTIFY:       handleForceLogout(data, len);                 break;

    // 好友与私聊
    case _DEF_FRIEND_INFO:               m_friendManager->handleFriendInfo(data, len);    break;
    case _DEF_FRIEND_STATUS_NOTIFY:      m_friendManager->handleFriendStatus(data, len);  break;
    case _DEF_ADD_FRIEND_RS:             m_friendManager->handleAddResult(data, len);     break;
    case _DEF_DELETE_FRIEND_RS:          m_friendManager->handleDeleteResult(data, len);  break;
    case _DEF_FRIEND_REQUEST_NOTIFY:     m_friendManager->handleFriendRequest(data, len); break;
    case _DEF_FRIEND_REPLY_RS:           m_friendManager->handleReplyResult(data, len);   break;
    case _DEF_USER_CHAT_NOTIFY:          m_friendManager->handleChatMessage(data, len);   break;

    // 会议与媒体信令
    case _DEF_MEETING_CREATE_RS:         m_meetingManager->handleCreateResult(data, len);  break;
    case _DEF_MEETING_JOIN_RS:           m_meetingManager->handleJoinResult(data, len);    break;
    case _DEF_MEETING_MEMBER_INFO:       m_meetingManager->handleMemberInfo(data, len);    break;
    case _DEF_MEETING_JOIN_NOTIFY:       m_meetingManager->handleMemberJoined(data, len);  break;
    case _DEF_MEETING_EXIT_NOTIFY:       m_meetingManager->handleMemberLeft(data, len);    break;
    case _DEF_MEETING_CHAT_NOTIFY:       m_meetingManager->handleChatMessage(data, len);   break;
    case _DEF_MEETING_KICK_NOTIFY:       m_meetingManager->handleKicked(data, len);        break;
    case _DEF_MEETING_MUTE_NOTIFY:       m_meetingManager->handleMuted(data, len);         break;
    case _DEF_MEETING_VIDEO_STOP_NOTIFY: m_meetingManager->handleStopVideo(data, len);     break;
    case _DEF_MEETING_IDR_REQUEST:       m_meetingManager->handleKeyFrame(data, len);      break;
    case _DEF_MEETING_NACK_RQ:           m_meetingManager->handleNack(data, len);          break;
    case _DEF_HEARTBEAT_PONG:            m_meetingManager->handleHeartbeatPong(data, len); break;

    default:
        qWarning() << "[Kernel] slot_dealData: unhandled type=" << type;
        break;
    }
}

void Kernel::handleRegisterResult(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_REGISTER_RS))) return;
    const auto* rs = reinterpret_cast<const _STRU_REGISTER_RS*>(data);
    switch (rs->result) {
    case _DEF_REGISTER_SUCCESS:
        QMessageBox::information(m_loginDlg, QString::fromUtf8("提示"),
                                 QString::fromUtf8("注册成功"));
        break;
    case _DEF_NAME_EXIST:
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("昵称已注册"));
        break;
    case _DEF_TEL_EXIST:
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("电话号已注册"));
        break;
    case _DEF_REGISTER_INVALID:
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("昵称、手机号或密码格式不合法"));
        break;
    case _DEF_REGISTER_FAILED:
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("注册失败，请稍后重试"));
        break;
    default:
        break;
    }
}

void Kernel::handleLoginResult(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_LOGIN_RS))) return;
    const auto* rs = reinterpret_cast<const _STRU_LOGIN_RS*>(data);
    switch (rs->result) {
    case _DEF_LOGIN_SUCCESS: {
        m_myId = rs->userId;
        const QString userName = safeQString(rs->userName);
        if (m_friendManager) {
            m_friendManager->onLogin(m_myId);
        }
        // 会议中断线重连：自动补发重新入会，不切回好友列表
        if (m_meetingManager && m_meetingManager->onLogin(m_myId, userName)) {
            break;
        }
        m_loginDlg->hide();
        m_friendList->setCurrentTel(m_myTel);
        m_friendList->show();
        Kernel::saveAccount(m_myTel, m_myPass);
        break;
    }
    case _DEF_TEL_NOT_EXISTS:
        if (m_myId != 0) slot_logout();
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("账号不存在"));
        break;
    case _DEF_PASSWORD_ERROR:
        if (m_myId != 0) slot_logout();
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("密码错误"));
        break;
    default:
        break;
    }
}

void Kernel::handleForceLogout(const char* data, int len)
{
    Q_UNUSED(data);
    Q_UNUSED(len);
    TRACE("FORCE_LOGOUT_NOTIFY received, returning to login");
    QTimer::singleShot(0, this, [this]() {
        slot_logout();
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("您的账号已在其他设备登录，您已被强制下线"));
    });
}

// =========================================================================
// 4. 登录、登出、切换账号与断线重连
// =========================================================================

bool Kernel::ensureTcpConnected()
{
    if (!m_tcpClient) return false;
    if (m_tcpClient->isConnected()) return true;

    if (!m_tcpClient->start()) {
        QMessageBox::warning(m_loginDlg, QString::fromUtf8("提示"),
                             QString::fromUtf8("无法连接服务器，请检查网络"));
        return false;
    }
    connect(m_tcpClient.get(), &TcpClient::sig_disconnected,
            this, &Kernel::slot_tcpDisconnected, Qt::UniqueConnection);
    return true;
}

void Kernel::slot_closeProcess()
{
    QCoreApplication::quit();
}

void Kernel::slot_registerData(const QString& name, const QString& tel, const QString& pass)
{
    if (!ensureTcpConnected()) return;

    _STRU_REGISTER_RQ rq;
    std::snprintf(rq.name, sizeof(rq.name), "%s", name.toUtf8().constData());
    std::snprintf(rq.tel,  sizeof(rq.tel),  "%s", tel.toUtf8().constData());
    std::snprintf(rq.pass, sizeof(rq.pass), "%s", pass.toUtf8().constData());
    m_tcpClient->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void Kernel::slot_loginData(const QString& tel, const QString& pass)
{
    m_myTel  = tel;
    m_myPass = pass;
    if (!ensureTcpConnected()) return;

    _STRU_LOGIN_RQ rq;
    std::snprintf(rq.tel,  sizeof(rq.tel),  "%s", tel.toUtf8().constData());
    std::snprintf(rq.pass, sizeof(rq.pass), "%s", pass.toUtf8().constData());
    m_tcpClient->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void Kernel::cleanLogout()
{
    if (m_meetingManager) {
        m_meetingManager->onLogout();
    }
    if (m_friendList) {
        m_friendList->hide();
    }
    if (m_friendManager) {
        m_friendManager->onLogout();
    }

    m_myId = 0;
    m_myTel.clear();
    m_myPass.clear();
    m_reconnectAttempt = 0;
    if (m_reconnectTimer) {
        m_reconnectTimer->stop();
    }

    if (m_tcpClient) {
        disconnect(m_tcpClient.get(), &TcpClient::sig_disconnected,
                   this, &Kernel::slot_tcpDisconnected);
        m_tcpClient->stop();
    }
}

void Kernel::slot_logout()
{
    if (m_loginDlg) {
        m_loginDlg->show();
    }
    cleanLogout();
}

void Kernel::slot_switchAccount(const QString& tel)
{
    const QString pass = Kernel::loadAccount(tel);
    if (m_loginDlg) {
        m_loginDlg->show();
    }
    cleanLogout();

    if (pass.isEmpty()) return;

    if (m_loginDlg) {
        m_loginDlg->setLoginInfo(tel, pass);
    }
    slot_loginData(tel, pass);
}

void Kernel::slot_tcpDisconnected()
{
    if (m_reconnecting) return;
    m_reconnecting = true;

    TRACE("TCP_DISCONNECTED: unexpected disconnect detected");
    if (m_meetingManager) {
        m_meetingManager->onTcpDisconnected();
    }
    if (m_tcpClient) {
        m_tcpClient->stop();
    }

    if (m_myId == 0) {
        m_reconnecting = false;
        return;
    }

    // 退出 QTcpSocket::disconnected 信号栈后再异步重连，避免同步复用 socket 破坏内部状态
    m_reconnectAttempt = 0;
    if (m_reconnectTimer) {
        m_reconnectTimer->stop();
    }
    m_reconnecting = false;
    QTimer::singleShot(0, this, &Kernel::slot_tryReconnect);
}

void Kernel::slot_tryReconnect()
{
    if (m_myId == 0 || !m_tcpClient) {
        if (m_reconnectTimer) m_reconnectTimer->stop();
        return;
    }
    if (m_tcpClient->isConnected()) {
        m_reconnectAttempt = 0;
        return;
    }

    if (m_tcpClient->start()) {
        TRACE("TCP_RECONNECT: attempt %d succeeded, re-authenticating", m_reconnectAttempt + 1);
        m_reconnectAttempt = 0;
        if (!m_myTel.isEmpty() && !m_myPass.isEmpty()) {
            // 断线重连后统一先发 LOGIN_RQ 完成服务端鉴权，成功后再按需自动重入会议
            QTimer::singleShot(0, this, [this]() {
                if (m_myId != 0 && m_tcpClient && m_tcpClient->isConnected()) {
                    _STRU_LOGIN_RQ rq;
                    std::snprintf(rq.tel,  sizeof(rq.tel),  "%s", m_myTel.toUtf8().constData());
                    std::snprintf(rq.pass, sizeof(rq.pass), "%s", m_myPass.toUtf8().constData());
                    m_tcpClient->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
                }
            });
        }
        return;
    }

    // 指数退避：1s → 2s → 4s → 8s → 16s → 30s（封顶）
    const int attempt = qMin(m_reconnectAttempt, 30);
    const int delayMs = qMin(RECONNECT_MIN_MS * (1 << attempt), RECONNECT_MAX_MS);
    TRACE("TCP_RECONNECT: attempt %d failed, next in %dms", m_reconnectAttempt + 1, delayMs);
    ++m_reconnectAttempt;
    if (m_reconnectTimer) {
        m_reconnectTimer->start(delayMs);
    }
}
