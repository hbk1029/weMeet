#pragma once
#include <QObject>
#include <QString>
#include <QStringList>
#include <memory>

class QTimer;
class TcpClient;
class LoginDialog;
class FriendList;
class FriendManager;
class MeetingManager;

// 客户端总控：负责配置加载、TCP 连接与断线重连、账号登录/登出/切换与协议分发
class Kernel : public QObject
{
    Q_OBJECT
public:
    explicit Kernel(QObject* parent = nullptr);
    ~Kernel() override;

    bool start();
    void stop();
    // macOS 点击 Dock 图标或重新激活应用时唤起主窗口
    void activateMainWindow();

    // QSettings 账户凭据存储（Kernel 与 FriendList 共用）
    static void saveAccount(const QString& tel, const QString& pass);
    static QString loadAccount(const QString& tel);
    static QStringList listAccounts();

private slots:
    void slot_closeProcess();
    void slot_dealData(const char* data, int len);
    void slot_registerData(const QString& name, const QString& tel, const QString& pass);
    void slot_loginData(const QString& tel, const QString& pass);
    void slot_logout();
    void slot_switchAccount(const QString& tel);
    void slot_tcpDisconnected();
    void slot_tryReconnect();

private:
    bool loadConfig();
    bool ensureTcpConnected();
    void handleRegisterResult(const char* data, int len);
    void handleLoginResult(const char* data, int len);
    void handleForceLogout(const char* data, int len);
    void cleanLogout();

    std::unique_ptr<TcpClient>      m_tcpClient;
    LoginDialog*                    m_loginDlg   = nullptr;
    FriendList*                     m_friendList = nullptr;
    std::unique_ptr<FriendManager>  m_friendManager;
    std::unique_ptr<MeetingManager> m_meetingManager;
    QTimer*                         m_reconnectTimer = nullptr;

    QString        m_serverIp;
    unsigned short m_serverTcpPort = 0;
    unsigned short m_serverUdpPort = 0;

    int     m_myId = 0;
    QString m_myTel;   // 当前登录手机号（切换账号与断线自动重登用）
    QString m_myPass;  // 当前登录密码（断线自动重登用，登出时清空）

    int  m_reconnectAttempt = 0;
    bool m_reconnecting     = false;
    bool m_stopped          = false;
};
