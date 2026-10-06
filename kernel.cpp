#include "kernel.h"
#include "tracelog.h"
#include"./network/def.h"
#include"./network/tcp_mediator.h"
#include"./network/udp_mediator.h"
#include"./network/rtp_packeter.h"
#include"friend_request_list_dialog.h"
#include"add_friend_dialog.h"
#include "video/video_decoder.h"
#ifdef FEATURE_RTC_QOS_TELEMETRY
#include "telemetry/rtc_qos_collector.h"
#endif
#include<QSettings>
#include<QTimer>
#include<QInputDialog>
#include<QRandomGenerator>
#include<QMessageBox>
#include<QDebug>
#include<QFile>
#include<QTextStream>
#include<QCoreApplication>
#include<QtEndian>
using namespace std;

// 从 exe 同目录的 server.conf 读取服务端 IP 和端口，任一行缺失 → 弹窗报错退出
struct ServerConfig { QString ip; unsigned short tcpPort; unsigned short udpPort; };
static ServerConfig loadServerConfig()
{
    QString confPath = QCoreApplication::applicationDirPath() + "/server.conf";
    QFile file(confPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::critical(nullptr, "配置错误",
            QString("server.conf 未找到，请在程序目录下创建 server.conf\n路径: %1").arg(confPath));
        exit(1);
    }
    QTextStream in(&file);
    QString ip = in.readLine().trimmed();
    QString tcpStr = in.readLine().trimmed();
    QString udpStr = in.readLine().trimmed();
    file.close();

    if (ip.isEmpty() || tcpStr.isEmpty() || udpStr.isEmpty()) {
        QMessageBox::critical(nullptr, "配置错误",
            QString("server.conf 格式错误，需要三行: IP\\nTCP端口\\nUDP端口\n路径: %1").arg(confPath));
        exit(1);
    }
    bool tcpOk = false, udpOk = false;
    unsigned short tcpPort = tcpStr.toUShort(&tcpOk);
    unsigned short udpPort = udpStr.toUShort(&udpOk);
    if (!tcpOk || !udpOk || tcpPort == 0 || udpPort == 0) {
        QMessageBox::critical(nullptr, "配置错误",
            QString("server.conf 端口格式错误，TCP/UDP 必须是 1-65535 的数字\n路径: %1").arg(confPath));
        exit(1);
    }
    qDebug() << "[Kernel] loaded server config:" << ip << tcpPort << udpPort;
    return {ip, tcpPort, udpPort};
}

void Kernel::saveAccount(const QString& tel, const QString& pass)
{
    QSettings settings("WeMeet", "WeMeetClient");
    int size = settings.beginReadArray("recent_accounts");
    bool found = false;
    for (int i = 0; i < size; i++) {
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
    int count = settings.beginReadArray("recent_accounts");
    QString pass;
    for (int i = 0; i < count; i++) {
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
    int count = settings.beginReadArray("recent_accounts");
    for (int i = 0; i < count; i++) {
        settings.setArrayIndex(i);
        QString tel = settings.value("tel").toString();
        if (!tel.isEmpty()) accounts.append(tel);
    }
    settings.endArray();
    return accounts;
}

Kernel::Kernel(QObject *parent) :
    QObject(parent),
    m_pRtcpTimer(nullptr),
    m_ssrcAudio(0), m_ssrcCameraLow(0), m_ssrcCameraHigh(0),
    m_ssrcScreenLow(0), m_ssrcScreenHigh(0),
    m_udpLocalPort(0),
    m_pLoginDlg(nullptr),
    m_pFriendList(nullptr),
    m_myId(0), m_name(), m_pMeetingDlg(nullptr), m_currentMeetingId(0)
{
#ifdef FEATURE_TEST_AUTOMATION
    m_automationMode = QCoreApplication::arguments().contains(QStringLiteral("--test-automation"));
#endif
    setProtocol();
    m_pTcpMediator = std::make_unique<TcpMediator>();
    m_pUdpMediator = std::make_unique<UdpMediator>();
    auto config = loadServerConfig();
    m_serverIP = config.ip;
    m_serverTcpPort = config.tcpPort;
    m_serverUdpPort = config.udpPort;
    QByteArray serverAddrUtf8 = m_serverIP.toUtf8();
    m_pTcpMediator->setServerAddr(serverAddrUtf8.constData(), m_serverTcpPort);
    // Simulcast SSRC: Audio为基址, +1/+2=Camera Low/High, +3/+4=Screen Low/High
    unsigned int baseSsrc = generateSsrc();
    m_ssrcAudio       = baseSsrc;
    m_ssrcCameraLow   = baseSsrc + 1;
    m_ssrcCameraHigh  = baseSsrc + 2;
    m_ssrcScreenLow   = baseSsrc + 3;
    m_ssrcScreenHigh  = baseSsrc + 4;
    m_pLoginDlg = new LoginDialog;
    m_pFriendList = new FriendList;
    m_pLoginDlg->show();

    connect(m_pLoginDlg, &LoginDialog::sig_closeProcess, this, &Kernel::slot_closeProcess);
    connect(m_pTcpMediator.get(), &TcpMediator::sig_dealData, this, &Kernel::slot_dealData, Qt::AutoConnection);
    connect(m_pTcpMediator.get(), &TcpMediator::sig_disconnected, this, &Kernel::slot_tcpDisconnected);
    m_pReconnectTimer = new QTimer(this);
    m_pReconnectTimer->setSingleShot(true);
    connect(m_pReconnectTimer, &QTimer::timeout, this, &Kernel::tryReconnect);
    connect(m_pLoginDlg, &LoginDialog::sig_registerData, this, &Kernel::slot_registerData);
    connect(m_pLoginDlg, &LoginDialog::sig_loginData, this, &Kernel::slot_loginData);
    connect(m_pFriendList, &FriendList::sig_addFriendItem, this, &Kernel::slot_addFriendItem);
    connect(m_pFriendList, &FriendList::sig_meetingCreate, this, &Kernel::slot_meetingCreate);
    connect(m_pFriendList, &FriendList::sig_meetingJoin, this, &Kernel::slot_meetingJoin);
    connect(m_pFriendList, &FriendList::sig_meetingJoinHistory, this, &Kernel::slot_meetingJoinHistory);
    connect(m_pFriendList, &FriendList::sig_deleteFriend, this, &Kernel::slot_deleteFriend);
    connect(m_pFriendList, &FriendList::sig_showFriendRequests, this, &Kernel::slot_showFriendRequests);
    connect(m_pFriendList, &FriendList::sig_logout, this, &Kernel::slot_logout);
    connect(m_pFriendList, &FriendList::sig_switchAccount, this, &Kernel::slot_switchAccount);
    connect(m_pFriendList, &FriendList::sig_openChat, this, &Kernel::slot_openChat);
    connect(this, &Kernel::sig_friendRequestCountChanged, m_pFriendList, &FriendList::updateFriendRequestBadge);
    connect(this, &Kernel::sig_showMeetingDialog, this, [this](int meetingId, bool isCreator) {
        if (!m_pMeetingDlg) {
            m_pMeetingDlg = new MeetingDialog(nullptr);
#ifdef FEATURE_TEST_AUTOMATION
            m_pMeetingDlg->setAutomationSyntheticMode(m_automationSyntheticMode);
#endif
            connect(m_pMeetingDlg, &MeetingDialog::sig_meetingExit, this, &Kernel::slot_meetingExit);
            connect(m_pMeetingDlg, &MeetingDialog::sig_meetingChat, this, &Kernel::slot_meetingChat);
            connect(m_pMeetingDlg, &MeetingDialog::sig_meetingAudio, this, &Kernel::slot_meetingAudio);
            connect(m_pMeetingDlg, &MeetingDialog::sig_videoFrame, this, &Kernel::slot_meetingVideo);
            connect(m_pMeetingDlg, &MeetingDialog::sig_meetingEnd, this, &Kernel::slot_meetingEnd);
            connect(m_pMeetingDlg, &MeetingDialog::sig_kickMember, this, &Kernel::slot_kickMember);
            connect(m_pMeetingDlg, &MeetingDialog::sig_muteMember, this, &Kernel::slot_muteMember);
            // AVSync 连续丢帧 / Last-N 解冻 → 请求远端发送 IDR 关键帧
            connect(m_pMeetingDlg, &MeetingDialog::sig_requestRemoteIdr, this,
                    [this](int targetUserId, int videoSource) {
                if (!m_pTcpMediator || m_currentMeetingId == 0) return;
                _STRU_MEETING_IDR_REQUEST req{};
                req.type = _DEF_MEETING_IDR_REQUEST;
                req.meetingId = m_currentMeetingId;
                req.targetUserId = targetUserId;
                req.videoSource = videoSource;
                m_pTcpMediator->sendData(reinterpret_cast<const char*>(&req), sizeof(req));
                TRACE("IDR_REQ remote targetUserId=%d videoSource=%d", targetUserId, videoSource);
            });

            // 首次加入：完整初始化管线和时钟
            startSessionClock();
            m_pMeetingDlg->setSessionClock(&m_sessionClock);
            m_pMeetingDlg->setMeetingInfo(meetingId, isCreator);
        } else {
            // rejoin：轻量刷新，不动采集/编码/渲染管线
            m_pMeetingDlg->refreshForRejoin(meetingId, isCreator);
        }
        m_pMeetingDlg->setUserName(m_name);
        m_pMeetingDlg->setMyUserId(m_myId);
        // 注入 RTCP 管理器（用于时钟同步）
        if (m_pRtcpManager) m_pMeetingDlg->setRtcpManager(m_pRtcpManager.get());
        m_pMeetingDlg->show();
    });

    if(!m_pTcpMediator->openNet()) {
#ifdef FEATURE_TEST_AUTOMATION
        if (m_automationMode) {
            qWarning() << "[automation] initial TCP connection failed; login will retry";
            return;
        }
#endif
        QMessageBox::about(m_pLoginDlg, "提示", "客户端打开失败");
        exit(1);
    }
}

Kernel* Kernel::getSingleInstance()
{
    static Kernel kernel;
    return &kernel;
}

#ifdef FEATURE_TEST_AUTOMATION
void Kernel::automationDisconnectTcp()
{
    if (!m_automationMode || !m_pTcpMediator || !m_pTcpMediator->isConnected()) return;
    TRACE("AUTOMATION_TCP_DISCONNECT: injecting controlled disconnect");
    m_pTcpMediator->closeNet();
}
#endif

// 重置所有日志计数器（新会议开始时调用）
void Kernel::resetLogCounters() {
    m_dispCount      = 0;
    m_cameraRecvCount = 0;
    m_cameraSkipCount = 0;
    m_rtcpTickCount  = 0;
    m_audioSeq       = 0;
    m_cameraSeqLow   = 0;
    m_cameraSeqHigh  = 0;
    m_screenSeqLow   = 0;
    m_screenSeqHigh  = 0;
}

// ---- RTCP 自适应码率 ----

void Kernel::initRtcp()
{
    if (!m_pUdpMediator || m_udpLocalPort == 0) return;  // UDP 未启动，跳过

    // 清理旧实例
    uninitRtcp();

    m_pRtcpManager.reset(new RtcpManager());

    // 注册本地 SSRC（发送端统计 + 自适应参数）
    // 摄像头两层
    if (m_ssrcCameraLow > 0)
#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
        m_pRtcpManager->addLocalStream(m_ssrcCameraLow, RtcpManager::STREAM_CAMERA, 500000);
#else
        m_pRtcpManager->addLocalStream(m_ssrcCameraLow, RtcpManager::STREAM_CAMERA, 300000);
#endif
    if (m_ssrcCameraHigh > 0)
#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        m_pRtcpManager->addLocalStream(m_ssrcCameraHigh, RtcpManager::STREAM_CAMERA, 7000000);
#else
        m_pRtcpManager->addLocalStream(m_ssrcCameraHigh, RtcpManager::STREAM_CAMERA, 3000000);
#endif
#else
        m_pRtcpManager->addLocalStream(m_ssrcCameraHigh, RtcpManager::STREAM_CAMERA, 2000000);
#endif
    // 屏幕共享两层
    if (m_ssrcScreenLow > 0)
#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
        m_pRtcpManager->addLocalStream(m_ssrcScreenLow, RtcpManager::STREAM_SCREEN, 1000000);
#else
        m_pRtcpManager->addLocalStream(m_ssrcScreenLow, RtcpManager::STREAM_SCREEN, 400000);
#endif
    if (m_ssrcScreenHigh > 0)
#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        m_pRtcpManager->addLocalStream(m_ssrcScreenHigh, RtcpManager::STREAM_SCREEN, 6000000);
#else
        m_pRtcpManager->addLocalStream(m_ssrcScreenHigh, RtcpManager::STREAM_SCREEN, 4000000);
#endif
#else
        m_pRtcpManager->addLocalStream(m_ssrcScreenHigh, RtcpManager::STREAM_SCREEN, 2000000);
#endif
    if (m_ssrcAudio > 0)
        m_pRtcpManager->addLocalStream(m_ssrcAudio, RtcpManager::STREAM_CAMERA, 0);  // 音频不调码率

#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->setRtcpManager(m_pRtcpManager.get());
    RtcQosCollector::instance()->registerStream(m_ssrcAudio, QStringLiteral("audio"),
                                                QStringLiteral("send"));
    RtcQosCollector::instance()->registerStream(m_ssrcCameraLow, QStringLiteral("camera_low"),
                                                QStringLiteral("send"));
    RtcQosCollector::instance()->registerStream(m_ssrcCameraHigh, QStringLiteral("camera_high"),
                                                QStringLiteral("send"));
    RtcQosCollector::instance()->registerStream(m_ssrcScreenLow, QStringLiteral("screen_low"),
                                                QStringLiteral("send"));
    RtcQosCollector::instance()->registerStream(m_ssrcScreenHigh, QStringLiteral("screen_high"),
                                                QStringLiteral("send"));
#endif

    // 注入到 UDPClientMediator（用于 sendData/transmitData 统计钩子 + RTCP 包路由）
    auto* mediator = m_pUdpMediator.get();
    mediator->setRtcpManager(m_pRtcpManager.get());

    // 丢包恢复自闭环：RtpRetrans 内部决策 NACK→IDR，Kernel 只做传输
    m_pRtpRetrans.reset(new RtpRetrans());
    mediator->setRtpRetrans(m_pRtpRetrans.get());

    connect(m_pRtpRetrans.get(), &RtpRetrans::sig_sendNack,
            this, [this](unsigned int ssrc, unsigned short firstLost, unsigned short count) {
        if (!m_pTcpMediator || m_currentMeetingId == 0) return;
        _STRU_MEETING_NACK_RQ nack;
        nack.type = _DEF_MEETING_NACK_RQ;
        nack.meetingId = m_currentMeetingId;
        nack.ssrc = ssrc;
        nack.firstLostSeq = firstLost;
        nack.count = count;
        m_pTcpMediator->sendData(reinterpret_cast<const char*>(&nack), sizeof(nack));
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->recordNackSent(ssrc, count);
#endif
        TRACE("NACK_SEND ssrc=%u firstLost=%u count=%u", ssrc, firstLost, count);
    });

    connect(m_pRtpRetrans.get(), &RtpRetrans::sig_requestKeyFrame,
            this, [this](unsigned int ssrc) {
        auto it = m_ssrcToUserId.find(ssrc);
        if (it == m_ssrcToUserId.end() || !m_pTcpMediator) return;
        int videoSource = (ssrc == m_remoteScreenSsrc) ? 1 : 0;
        _STRU_MEETING_IDR_REQUEST req;
        req.type = _DEF_MEETING_IDR_REQUEST;
        req.meetingId = m_currentMeetingId;
        req.targetUserId = it->second;
        req.videoSource = videoSource;
        m_pTcpMediator->sendData(reinterpret_cast<const char*>(&req), sizeof(req));
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->recordIdrRequestSent(ssrc);
#endif
        TRACE("IDR_REQUEST ssrc=%u videoSource=%d targetUserId=%d",
              ssrc, videoSource, it->second);
    });

    // 启动 RTCP 定时器（3 秒间隔）
    m_pRtcpTimer = new QTimer(this);
    connect(m_pRtcpTimer, &QTimer::timeout, this, &Kernel::slot_rtcpTick);
    m_pRtcpTimer->start(RtcpManager::INTERVAL_MS);

    // RFC 3550 允许首次 RTCP 提前发送：入会后 200ms 急发首次 SR
    // 消除新成员 0-3 秒的 NTP 时钟映射盲区（等音频采集产出首批 RTP 包后生效）
    QTimer::singleShot(200, this, &Kernel::slot_rtcpTick);

#ifdef FEATURE_UDP_PROBE
    // Windows 防火墙/NAT 可能丢弃服务端主动发来的首批 UDP。先从本地端口发出
    // 无载荷 RTP 探测包，建立回程状态；接收端会在解包时安全丢弃空载荷。
    sendUdpProbe();
    QTimer::singleShot(250, this, &Kernel::sendUdpProbe);
#endif

    TRACE("RTCP manager started: cameraLow=%u cameraHigh=%u screenLow=%u screenHigh=%u audio=%u",
          m_ssrcCameraLow, m_ssrcCameraHigh, m_ssrcScreenLow, m_ssrcScreenHigh, m_ssrcAudio);
}

#ifdef FEATURE_UDP_PROBE
void Kernel::sendUdpProbe()
{
    if (!m_pUdpMediator || m_udpLocalPort == 0 || m_ssrcAudio == 0) return;
    QByteArray packet(RtpPacketer::RTP_HEADER_SIZE, 0);
    auto* bytes = reinterpret_cast<unsigned char*>(packet.data());
    bytes[0] = 0x80;
    bytes[1] = PT_OPUS;
    qToBigEndian<quint16>(0xFFFFu, bytes + 2);
    qToBigEndian<quint32>(0u, bytes + 4);
    qToBigEndian<quint32>(m_ssrcAudio, bytes + 8);
    const bool sent = m_pUdpMediator->sendData(packet.constData(), packet.size());
    TRACE("UDP_PROBE sent=%d localPort=%u ssrc=%u", sent ? 1 : 0,
          m_udpLocalPort, m_ssrcAudio);
}
#endif

void Kernel::uninitRtcp()
{
    if (m_pRtcpTimer) {
        m_pRtcpTimer->stop();
        delete m_pRtcpTimer;
        m_pRtcpTimer = nullptr;
    }
    //从UDPClientMediator移除RTCP管理器
    if (m_pUdpMediator) {
        auto* mediator = m_pUdpMediator.get();
        mediator->setRtcpManager(nullptr);
        mediator->setRtpRetrans(nullptr);
    }
    if (m_pRtcpManager) {
        if (m_pMeetingDlg) m_pMeetingDlg->setRtcpManager(nullptr);
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->setRtcpManager(nullptr);
#endif
        m_pRtcpManager.reset();
    }
    m_pRtpRetrans.reset();
}

void Kernel::ensureUdpReady()
{
    if (!m_pUdpMediator || m_udpLocalPort) return;
    auto* mediator = m_pUdpMediator.get();
    QByteArray serverAddrUtf8 = m_serverIP.toUtf8();
    mediator->setServerAddr(serverAddrUtf8.constData(), m_serverUdpPort);
    if (mediator->openNet()) {
        m_udpLocalPort = mediator->localPort();
    } else {
        qDebug() << "[Kernel] UDP openNet failed, media sending remains disabled";
    }
}

#ifdef FEATURE_RTC_TEST_TELEMETRY
void Kernel::automationResetFirstRtp(quint32 ssrc)
{
    if (ssrc > 0) m_rtcFirstSentSsrcs.remove(ssrc);
}

QString Kernel::rtcLocalStreamType(quint32 ssrc) const
{
    if (ssrc == m_ssrcAudio) return QStringLiteral("audio");
    if (ssrc == m_ssrcCameraLow) return QStringLiteral("camera_low");
    if (ssrc == m_ssrcCameraHigh) return QStringLiteral("camera_high");
    if (ssrc == m_ssrcScreenLow) return QStringLiteral("screen_low");
    if (ssrc == m_ssrcScreenHigh) return QStringLiteral("screen_high");
    return QStringLiteral("unknown");
}

void Kernel::rtcRegisterRemoteStream(quint32 ssrc, const QString& streamType,
                                     int remoteUserId)
{
    if (!m_automationMode || ssrc == 0) return;
    m_rtcRemoteStreamTypes.insert(ssrc, streamType);
    m_rtcRemoteUserIds.insert(ssrc, remoteUserId);
#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->registerStream(ssrc, streamType,
                                                QStringLiteral("receive"), remoteUserId);
#endif
    if (m_rtcRegisteredRemoteSsrcs.contains(ssrc)) return;
    m_rtcRegisteredRemoteSsrcs.insert(ssrc);
    Q_EMIT sig_rtcRemoteStreamRegistered(ssrc, streamType, remoteUserId);
}

void Kernel::rtcObserveFirstReceived(quint32 ssrc)
{
    if (!m_automationMode || ssrc == 0 || m_rtcFirstReceivedSsrcs.contains(ssrc)) return;
    m_rtcFirstReceivedSsrcs.insert(ssrc);
    Q_EMIT sig_rtcFirstRtpReceived(ssrc, m_rtcRemoteStreamTypes.value(ssrc),
                                   m_rtcRemoteUserIds.value(ssrc));
}
#endif

void Kernel::registerRemoteSsrc(unsigned int ssrcAudio,
                                 unsigned int ssrcCameraLow, unsigned int ssrcCameraHigh,
                                 unsigned int ssrcScreenLow, unsigned int ssrcScreenHigh,
                                 unsigned int userId, const QString& userName)
{
    if (!m_pUdpMediator || !m_pMeetingDlg || !ssrcAudio) return;
    auto* mediator = m_pUdpMediator.get();

    // 注册所有远端 SSRC → userId 映射
    m_ssrcToUserId[ssrcAudio]       = userId;
    if (ssrcCameraLow)  m_ssrcToUserId[ssrcCameraLow]  = userId;
    if (ssrcCameraHigh) m_ssrcToUserId[ssrcCameraHigh] = userId;
    if (ssrcScreenLow)  m_ssrcToUserId[ssrcScreenLow]  = userId;
    if (ssrcScreenHigh) m_ssrcToUserId[ssrcScreenHigh] = userId;
    m_remoteScreenSsrc = ssrcScreenLow;  // 用于 IDR 请求判断 videoSource

#ifdef FEATURE_RTC_TEST_TELEMETRY
    rtcRegisterRemoteStream(ssrcAudio, QStringLiteral("audio"), userId);
    rtcRegisterRemoteStream(ssrcCameraLow, QStringLiteral("camera_low"), userId);
    rtcRegisterRemoteStream(ssrcCameraHigh, QStringLiteral("camera_high"), userId);
    rtcRegisterRemoteStream(ssrcScreenLow, QStringLiteral("screen_low"), userId);
    rtcRegisterRemoteStream(ssrcScreenHigh, QStringLiteral("screen_high"), userId);
#endif

    m_pMeetingDlg->setRemoteAudioSsrc(userId, ssrcAudio);
    if (ssrcScreenLow || ssrcScreenHigh)
        m_pMeetingDlg->setRemoteScreenSsrc(userId, ssrcScreenLow);

    // 音频回调
    auto audioCallback = [this](unsigned int ssrc, const QByteArray& payload, qint64 captureMs,
                           unsigned short) {
#ifdef FEATURE_RTC_TEST_TELEMETRY
        rtcObserveFirstReceived(ssrc);
#endif
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->recordFrameAssembled(ssrc);
#endif
        if (m_pMeetingDlg && m_pMeetingDlg->getAudioPlayback()) {
            m_pMeetingDlg->getAudioPlayback()->recvRemoteAudio(payload, captureMs, ssrc);
        }
    };
    mediator->registerSsrc(ssrcAudio, audioCallback, nullptr);

    // 摄像头: 懒加载解码器——首帧到达时才创建卡片（避免B没开摄像头A却看到卡片）
    auto cameraCallback = [this, userId, userName](unsigned int ssrc, const QByteArray& payload, qint64 captureMs, unsigned short) {
#ifdef FEATURE_RTC_TEST_TELEMETRY
        rtcObserveFirstReceived(ssrc);
#endif
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->recordFrameAssembled(ssrc);
#endif
        if (!m_pMeetingDlg) return;
        VideoDecoder* dec = m_pMeetingDlg->getOrCreateDecoder(userId, userName);
        if (dec) dec->submitDecode(payload, captureMs, ssrc);
    };
    if (ssrcCameraLow) {
        mediator->registerSsrc(ssrcCameraLow, nullptr, cameraCallback);
        if (m_pTcpMediator) {
            _STRU_MEETING_IDR_REQUEST req{};
            req.type = _DEF_MEETING_IDR_REQUEST;
            req.meetingId = m_currentMeetingId;
            req.targetUserId = userId;
            req.videoSource = 0;
            m_pTcpMediator->sendData(reinterpret_cast<const char*>(&req), sizeof(req));
        }
    }
    if (ssrcCameraHigh) {
        mediator->registerSsrc(ssrcCameraHigh, nullptr, cameraCallback);
    }

    // 屏幕共享（捕获 userId，用于客户端屏幕共享互斥）
    auto screenCallback = [this, userId](unsigned int ssrc, const QByteArray& payload, qint64 captureMs, unsigned short) {
#ifdef FEATURE_RTC_TEST_TELEMETRY
        rtcObserveFirstReceived(ssrc);
#endif
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->recordFrameAssembled(ssrc);
#endif
        static int cnt = 0;
        if (++cnt % 50 == 0)
            TRACE("SCRN_RECV ssrc=%u len=%d", ssrc, payload.size());
        if (m_pMeetingDlg) {
            VideoDecoder* dec = m_pMeetingDlg->getScreenDecoder();
            if (dec) dec->submitDecode(payload, captureMs, ssrc);
            m_pMeetingDlg->onRemoteScreenData(userId);
        }
    };
    if (ssrcScreenLow) {
        mediator->registerSsrc(ssrcScreenLow, nullptr, screenCallback);
    }
    if (ssrcScreenHigh) {
        mediator->registerSsrc(ssrcScreenHigh, nullptr, screenCallback);
    }

    // 发送 IDR 请求给新成员的屏幕共享
    if (ssrcScreenLow && m_pTcpMediator) {
        _STRU_MEETING_IDR_REQUEST req{};
        req.type = _DEF_MEETING_IDR_REQUEST;
        req.meetingId = m_currentMeetingId;
        req.targetUserId = userId;
        req.videoSource = 1;
        m_pTcpMediator->sendData(reinterpret_cast<const char*>(&req), sizeof(req));
    }
}

void Kernel::sendSubscribeRequest(int meetingId, const QVector<int>& publisherIds)
{
    _STRU_MEETING_SUBSCRIBE_RQ rq;
    rq.meetingId = meetingId;
    rq.userId = m_myId;
    rq.count = qMin(publisherIds.size(), static_cast<int>(_DEF_MAX_SUBSCRIBE_TARGETS));
    for (int i = 0; i < rq.count; i++) {
        rq.publisherIds[i] = publisherIds[i];
    }
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
    TRACE("SUBSCRIBE_SEND meetingId=%d count=%d", meetingId, rq.count);
}

void Kernel::dealMeetingIdrRequest(const char* data, int len)
{

    if (len < static_cast<int>(sizeof(_STRU_MEETING_IDR_REQUEST))) return;
    auto* req = (_STRU_MEETING_IDR_REQUEST*)data;
    if (!m_pMeetingDlg) return;
    if (req->videoSource == 0) {
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->recordIdrRequestReceived(m_ssrcCameraLow);
        RtcQosCollector::instance()->recordIdrRequestReceived(m_ssrcCameraHigh);
#endif
        TRACE("IDR_REQ_RECV targetUserId=%d videoSource=camera", req->targetUserId);
        m_pMeetingDlg->requestKeyFrame(0);
    } else if (req->videoSource == 1) {
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->recordIdrRequestReceived(m_ssrcScreenLow);
        RtcQosCollector::instance()->recordIdrRequestReceived(m_ssrcScreenHigh);
#endif
        TRACE("IDR_REQ_RECV targetUserId=%d videoSource=screen", req->targetUserId);
        m_pMeetingDlg->requestKeyFrame(1);
    }
}

// NACK 丢包重传请求处理：收到对端 NACK，从环形缓冲查包并重发
void Kernel::dealMeetingNackRq(const char* data, int len)
{

    if (len < static_cast<int>(sizeof(_STRU_MEETING_NACK_RQ))) return;
    auto* nack = (_STRU_MEETING_NACK_RQ*)data;

#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->recordNackReceived(nack->ssrc, nack->count);
#endif

    if (!m_pRtpRetrans || !m_pUdpMediator) return;
    auto* mediator = m_pUdpMediator.get();

    for (unsigned short i = 0; i < nack->count; i++) {
        unsigned short lostSeq = nack->firstLostSeq + i;
        QByteArray pkt = m_pRtpRetrans->getPacket(nack->ssrc, lostSeq);
        if (!pkt.isEmpty()) {
            mediator->sendData(pkt.constData(), pkt.size());
#ifdef FEATURE_RTC_QOS_TELEMETRY
            RtcQosCollector::instance()->recordRetransmit(nack->ssrc, true);
#endif
            TRACE("NACK_RESEND ssrc=%u seq=%u len=%d", nack->ssrc, lostSeq, pkt.size());
#ifdef FEATURE_RTC_QOS_TELEMETRY
        } else {
            RtcQosCollector::instance()->recordRetransmit(nack->ssrc, false);
#endif
        }
    }
}

void Kernel::dealHeartbeatPong(const char* data, int len)
{
    Q_UNUSED(data); Q_UNUSED(len);
    m_heartbeatMissCount = 0;
}

void Kernel::slot_sendHeartbeat()
{
    if (m_currentMeetingId == 0 || !m_pTcpMediator) {
        if (m_pHeartbeatTimer) m_pHeartbeatTimer->stop();
        return;
    }
    m_heartbeatMissCount++;
    if (m_heartbeatMissCount >= 3) {
        TRACE("HEARTBEAT_TIMEOUT: 3 missed PONGs, triggering reconnect");
        if (m_pHeartbeatTimer) m_pHeartbeatTimer->stop();
        slot_tcpDisconnected();
        return;
    }
    _STRU_HEARTBEAT_PING ping;
    ping.userId = m_myId;
    ping.meetingId = m_currentMeetingId;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&ping), sizeof(ping));
}

void Kernel::slot_rtcpTick()
{
    m_rtcpTickCount++;

    if (!m_pRtcpManager || !m_pUdpMediator || m_udpLocalPort == 0) {
        TRACE("RTCP_TICK #%d skipped: mgr=%p udp=%p port=%d",
              m_rtcpTickCount, m_pRtcpManager.get(), m_pUdpMediator.get(), m_udpLocalPort);
        return;
    }

    auto* mediator = m_pUdpMediator.get();

    // RTCP 发送回调：直接通过 UDP 发出
    RtcpManager::SendFunc sendFunc = [mediator](const unsigned char* data, int len) {
        mediator->sendData(reinterpret_cast<const char*>(data), len);
    };

    // 1. 发送 SR（每个本地 SSRC）
    m_pRtcpManager->sendAllSenderReports(sendFunc);

    // 2. 发送 RR（每个远端 SSRC，用本地第一个 SSRC 作为 reporter）
    unsigned int reporterSsrc = m_ssrcAudio > 0 ? m_ssrcAudio
                              : (m_ssrcCameraLow > 0 ? m_ssrcCameraLow : m_ssrcScreenLow);
    m_pRtcpManager->sendAllReceiverReports(reporterSsrc, sendFunc);

    TRACE("RTCP_TICK #%d SR+RR sent (audioSsrc=%u camLow=%u camHigh=%u screenLow=%u screenHigh=%u)",
          m_rtcpTickCount, m_ssrcAudio, m_ssrcCameraLow, m_ssrcCameraHigh,
          m_ssrcScreenLow, m_ssrcScreenHigh);

    // 3. AIMD 自适应：根据丢包率调整码率（循环处理所有流的决策）
    if (!m_pMeetingDlg) return;

    for (int round = 0; round < 10; ++round) {
        auto dec = m_pRtcpManager->tuneBitrate();
        if (dec.bitrate <= 0 || dec.ssrc == 0) break;
        TRACE("RTCP_ADAPT ssrc=%u newBitrate=%d kbps", dec.ssrc, dec.bitrate / 1000);
        // SSRC 高位→videoSource 映射: Screen SSRC = Camera SSRC + 2
        int videoSource = (dec.ssrc == m_ssrcScreenLow || dec.ssrc == m_ssrcScreenHigh) ? 1 : 0;
#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
        int videoLayer = (dec.ssrc == m_ssrcCameraHigh || dec.ssrc == m_ssrcScreenHigh) ? 1 : 0;
        m_pMeetingDlg->setEncoderLayerBitrate(videoSource, videoLayer, dec.bitrate);
#else
        m_pMeetingDlg->setEncoderBitrate(videoSource, dec.bitrate);
#endif
        m_pRtcpManager->updateBitrate(dec.ssrc, dec.bitrate);
    }
}

void Kernel::setProtocol() {
    qDebug()<<__func__;
    //初始化为0
    memset(m_protocol, 0, sizeof(m_protocol));
    //绑定协议
    m_protocol[_DEF_REGISTER_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealRegisterRs;
    m_protocol[_DEF_LOGIN_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealLoginRs;
    m_protocol[_DEF_FRIEND_INFO - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealFriendInfo;
    m_protocol[_DEF_ADD_FRIEND_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealAddFriendRs;
    m_protocol[_DEF_FRIEND_REQUEST_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealFriendRequestNotify;
    //会议相关协议
    m_protocol[_DEF_MEETING_CREATE_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingCreateRs;
    m_protocol[_DEF_MEETING_JOIN_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingJoinRs;
    m_protocol[_DEF_MEETING_JOIN_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingJoinNotify;
    m_protocol[_DEF_MEETING_EXIT_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingExitNotify;
    m_protocol[_DEF_MEETING_CHAT_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingChatNotify;
    m_protocol[_DEF_USER_CHAT_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealUserChatNotify;
    m_protocol[_DEF_MEETING_MEMBER_INFO - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingMemberInfo;
    m_protocol[_DEF_MEETING_VIDEO_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingVideoNotify;
    //会议管理协议
    m_protocol[_DEF_MEETING_KICK_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingKickNotify;
    m_protocol[_DEF_MEETING_MUTE_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingMuteNotify;
    m_protocol[_DEF_FORCE_LOGOUT_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealForceLogoutNotify;
    m_protocol[_DEF_MEETING_IDR_REQUEST - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingIdrRequest;
    m_protocol[_DEF_MEETING_NACK_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingNackRq;
    //好友相关协议
    m_protocol[_DEF_DELETE_FRIEND_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealDeleteFriendRs;
    m_protocol[_DEF_FRIEND_STATUS_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealFriendStatusNotify;
    //好友请求列表
    m_protocol[_DEF_GET_FRIEND_REQUESTS_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealGetFriendRequestsRs;
    m_protocol[_DEF_FRIEND_REQUEST_ACTION_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealFriendRequestActionRs;
    m_protocol[_DEF_HEARTBEAT_PONG - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealHeartbeatPong;
}

void Kernel::startSessionClock()
{
    if (!m_sessionClockStarted) {
        m_sessionClock.start();
        m_sessionClockStarted = true;
        qDebug() << "[Kernel] 会话时钟已启动（音视频同步基准）";
    }
}

// 生成 30 位随机 SSRC
unsigned int Kernel::generateSsrc() {
    return QRandomGenerator::global()->generate() & 0x3FFFFFFF;
}

//处理注册回复
void Kernel::dealRegisterRs(const char* data, int len) {
    qDebug()<<__func__;
    //拆包
    _STRU_REGISTER_RS* rs = (_STRU_REGISTER_RS*)data;
    //根据信息提示用户
    switch (rs->result) {
    case _DEF_REGISTER_SUCCESS:
        QMessageBox::about(m_pLoginDlg, "提示", "注册成功");
        break;
    case _DEF_NAME_EXIST:
        QMessageBox::about(m_pLoginDlg, "提示", "昵称已注册");
        break;
    case _DEF_TEL_EXIST:
        QMessageBox::about(m_pLoginDlg, "提示", "电话号已注册");
        break;
    default:
        break;
    }
}
//处理登录回复
void Kernel::dealLoginRs(const char* data, int len) {
    qDebug()<<__func__;
    //拆包
    _STRU_LOGIN_RS* rs = (_STRU_LOGIN_RS*)data;
    switch (rs->result) {
    case _DEF_LOGIN_SUCCESS:
    {
        //登录成功, 先存一下id
        m_myId = rs->userId;
        m_name = rs->userName;
        qDebug() << "m_myId set to:" << m_myId;
        //隐藏登录界面
        m_pLoginDlg->hide();
        //显示好友列表界面
        m_pFriendList->setCurrentTel(m_myTel);
        m_pFriendList->show();
        //拉取离线好友请求
        slot_fetchPendingRequests();
        //保存登录凭据到本地（切换账号用）
#ifdef FEATURE_TEST_AUTOMATION
        if (!m_automationMode)
#endif
        Kernel::saveAccount(m_myTel, m_pLoginDlg->getPass());
#ifdef FEATURE_TEST_AUTOMATION
        Q_EMIT sig_automationLoginResult(true, m_myId, QString());
#endif
        break;
    }
    case _DEF_TEL_NOT_EXISTS:
#ifdef FEATURE_TEST_AUTOMATION
        if (m_automationMode) {
            Q_EMIT sig_automationLoginResult(false, 0, QStringLiteral("account_not_found"));
            break;
        }
#endif
        QMessageBox::about(m_pLoginDlg, "提示", "账号不存在");
        break;
    case _DEF_PASSWORD_ERROR:
#ifdef FEATURE_TEST_AUTOMATION
        if (m_automationMode) {
            Q_EMIT sig_automationLoginResult(false, 0, QStringLiteral("password_error"));
            break;
        }
#endif
        QMessageBox::about(m_pLoginDlg, "提示", "密码错误");
        break;
    default:
        break;
    }
}
//处理用户信息
void Kernel::dealFriendInfo(const char* data, int len) {
    Q_UNUSED(len);
    _STRU_FRIEND_INFO* info = (_STRU_FRIEND_INFO*)data;

    //判断是自己的id还是朋友的id
    if(info->id == m_myId) {
        //设置自己信息
        m_pFriendList->setUserInfo(info->name, info->feeling);
    }
    else {
        //设置朋友信息
        if(m_mapIdToFriendItem.count(info->id) > 0) {
            //更新朋友信息
            FriendItem* item = m_mapIdToFriendItem[info->id];
            item->setFriendInfo(info->id, info->name, info->iconId, info->feeling, info->status);
        }
        else {
            //创建FriendItem, 并设置信息
            FriendItem* item = new FriendItem;
            item->setFriendInfo(info->id, info->name, info->iconId, info->feeling, info->status);
            //存到map里
            m_mapIdToFriendItem[info->id] = item;
            //添加到好友列表
            m_pFriendList->addFriendItem(item);


        }
    }
}
//处理添加好友回复
void Kernel::dealAddFriendRs(const char* data, int len) {
    qDebug()<<__func__;
    _STRU_ADD_FRIEND_RS* rs = (_STRU_ADD_FRIEND_RS*)data;
    switch (rs->result) {
    case _DEF_ADD_FRIEND_SUCCESS:
        QMessageBox::about(m_pLoginDlg, "提示", "添加好友成功");
        break;
    case _DEF_FRIEND_NOT_EXISTS:
        QMessageBox::about(m_pLoginDlg, "提示", "好友不存在");
        break;
    case _DEF_ALREADY_FRIEND:
        QMessageBox::about(m_pLoginDlg, "提示", "已经是好友了");
        break;
    case _DEF_REQUEST_SEND:
        QMessageBox::about(m_pLoginDlg, "提示", "请求已发送");
        break;
    case _DEF_REQUEST_ALREADY_SEND:
        QMessageBox::about(m_pLoginDlg, "提示", "已经发送过请求, 请勿重复");
        break;
    case _DEF_REQUEST_REFUSE:
        QMessageBox::about(m_pLoginDlg, "提示", "对方拒绝添加你为好友");
        break;
    case _DEF_CANNOT_ADD_SELF:
        QMessageBox::about(m_pLoginDlg, "提示", "不能添加自己");
        break;
    default:
        break;
    }
}

void Kernel::dealFriendRequestNotify(const char* data, int len) {
    _STRU_FRIEND_REQUEST_NOTIFY* notify = (_STRU_FRIEND_REQUEST_NOTIFY*)data;
    TRACE("FRIEND_REQUEST_NOTIFY recv requestId=%d fromId=%d fromName=%s",
          notify->requestId, notify->fromId, notify->fromName);
    // 检查是否已存在相同请求
    for (const auto& req : m_pendingRequests) {
        if (req.requestId == notify->requestId) return;
    }
    // 存入待处理列表
    _STRU_FRIEND_REQUEST_ITEM item;
    item.requestId = notify->requestId;
    item.fromId = notify->fromId;
    strcpy(item.fromName, notify->fromName);
    m_pendingRequests.append(item);
    // 通知UI更新角标
    Q_EMIT sig_friendRequestCountChanged(m_pendingRequests.size());
}
void Kernel::slot_closeProcess() {
    qDebug()<<__func__;
    // 先正常退出会议（发送 EXIT_RQ 通知服务端，避免残留导致 "已在会议中"）
    slot_meetingExit();
    //回收资源
    if(m_pLoginDlg){
        m_pLoginDlg->hide();
        delete m_pLoginDlg;
        m_pLoginDlg = nullptr;
    }
    if(m_pFriendList) {
        m_pFriendList->hide();
        delete m_pFriendList;
        m_pFriendList = nullptr;
    }
    if(m_pMeetingDlg) {
        m_pMeetingDlg->hide();
        m_pMeetingDlg->shutdownMedia();
        delete m_pMeetingDlg;
        m_pMeetingDlg = nullptr;
    }
    if(m_pUdpMediator) {
        m_pUdpMediator->closeNet();
        m_pUdpMediator.reset();
    }
    if(m_pTcpMediator) {
        m_pTcpMediator->closeNet();
        m_pTcpMediator.reset();
    }
    //关闭进程
    exit(0);
}

//登出公共清理：关闭会议/好友窗口 → 清好友数据 → 关闭网络 → 重建网络
void Kernel::cleanLogout()
{
    // 1. 清理会议窗口（必须先停采集线程再销毁，防止排队信号访问已删除对象导致崩溃）
    if (m_pMeetingDlg) {
        cleanupLocalMeeting();
    }
    // 2. 隐藏好友列表并清空 UI
    if (m_pFriendList) {
        m_pFriendList->hide();
        m_pFriendList->clearAllFriends();
    }
    // 3. 清理好友数据
    for (auto it = m_mapIdToFriendItem.begin(); it != m_mapIdToFriendItem.end(); ) {
        delete it->second;
        it = m_mapIdToFriendItem.erase(it);
    }
    // 4. 重置状态
    m_myId = 0;
    m_name.clear();
    m_currentMeetingId = 0;
    m_tcpDisconnected = false;
    m_reconnectAttempt = 0;
    if (m_pReconnectTimer) m_pReconnectTimer->stop();
    resetLogCounters();
    // 5. 关闭 UDP 媒体传输
    if (m_pUdpMediator) {
        m_pUdpMediator->closeNet();
        m_udpLocalPort = 0;
        m_ssrcToUserId.clear();
    }
    // 6. 关闭网络连接（先断信号防重入，close 后不 reopen——延迟到下次 login 按需连接）
    if (m_pTcpMediator) {
        disconnect(m_pTcpMediator.get(), &TcpMediator::sig_disconnected, this, &Kernel::slot_tcpDisconnected);
        m_pTcpMediator->closeNet();
    }
}

void Kernel::slot_logout()
{
    // 先显示登录窗再清理，确保始终有可见窗口（防 Qt quitOnLastWindowClosed 自动退出）
    if (m_pLoginDlg) {
        m_pLoginDlg->show();
    }
    cleanLogout();
}

void Kernel::slot_switchAccount(QString tel)
{
    // 从本地存储读取对应密码
    QString pass = Kernel::loadAccount(tel);

    if (pass.isEmpty()) {
        // 凭据丢失，退回普通登出
        if (m_pLoginDlg) m_pLoginDlg->show();
        cleanLogout();
        return;
    }

    // 退出当前账号（先显示登录窗避免 quitOnLastWindowClosed）
    if (m_pLoginDlg) m_pLoginDlg->show();
    cleanLogout();

    // 填入新账号信息并自动登录
    m_myTel = tel;
    if (m_pLoginDlg) {
        m_pLoginDlg->setLoginInfo(tel, pass);
    }
    slot_loginData(tel, pass);
}

void Kernel::slot_dealData(const char* data, int len)
{
    if (len < 4) {
        qWarning() << "[Kernel] slot_dealData: 短包 len=" << len;
        return;
    }
    packType type = *(int*)data;
    // 仅对高频类型（音频/视频）抽样记录，避免日志爆炸
    m_dispCount++;
    bool isAV = (type == _DEF_MEETING_VIDEO_RQ);  // 仅视频空帧信令走 TCP
    if (!isAV || m_dispCount <= 3 || m_dispCount % 100 == 0)
        TRACE("DISPATCH #%d type=%d len=%d isAV=%d", m_dispCount, type, len, isAV);

    int index = type - _DEF_PROTOCOL_BASE - 1;
    if(index >= 0 && index < _DEF_PROTOCOL_COUNT){
        ProtocolHandler handler = m_protocol[index];
        if(handler){
            (this->*handler)(data, len);
        }
    }
}

void Kernel::slot_registerData(QString name, QString tel, QString pass) {
    qDebug()<<__func__;
    _STRU_REGISTER_RQ rq;
    strcpy_s(rq.name, sizeof(rq.name), name.toStdString().c_str());
    strcpy_s(rq.tel, sizeof(rq.tel), tel.toStdString().c_str());
    strcpy_s(rq.pass, sizeof(rq.pass), pass.toStdString().c_str());
    //发送给服务端
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void Kernel::slot_loginData(QString tel, QString pass) {
    m_myTel = tel;
    // 若 TCP 未连接（cleanLogout 后不再预连），按需建立连接
    if (m_pTcpMediator && !m_pTcpMediator->isConnected()) {
        bool ok = m_pTcpMediator->openNet();
        if (!ok) {
#ifdef FEATURE_TEST_AUTOMATION
            if (m_automationMode) {
                Q_EMIT sig_automationLoginResult(false, 0, QStringLiteral("server_connect_failed"));
                return;
            }
#endif
            QMessageBox::about(m_pLoginDlg, QString::fromUtf8("提示"),
                QString::fromUtf8("无法连接服务器，请检查网络"));
            return;
        }
        // 重连成功 → 重新挂载断开信号
        connect(m_pTcpMediator.get(), &TcpMediator::sig_disconnected,
                this, &Kernel::slot_tcpDisconnected);
    }
    _STRU_LOGIN_RQ rq;
    strcpy_s(rq.tel, sizeof(rq.tel), tel.toStdString().c_str());
    strcpy_s(rq.pass, sizeof(rq.pass), pass.toStdString().c_str());
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void Kernel::slot_addFriendItem()
{
    TRACE("ADD_FRIEND send by userId=%d name=%s", m_myId, m_name.toStdString().c_str());
    //弹出添加好友对话框
    AddFriendDialog dlg(m_pFriendList);
    if (dlg.exec() != QDialog::Accepted) {
        return;
    }
    //获取用户输入的好友名
    QString name = dlg.getInputText();
    if (name.isEmpty()) {
        return;
    }
    TRACE("ADD_FRIEND target=%s", name.toStdString().c_str());
    //把添加好友的包发给服务器
    _STRU_ADD_FRIEND_RQ rq;
    rq.userId = m_myId;
    strcpy(rq.userName, m_name.toStdString().c_str());
    strcpy(rq.friendName, name.toStdString().c_str());
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

//处理创建会议回复
void Kernel::dealMeetingCreateRs(const char* data, int len) {
    qDebug()<<__func__;
    _STRU_MEETING_CREATE_RS* rs = (_STRU_MEETING_CREATE_RS*)data;
    if (rs->result == 0) {
        m_currentMeetingId = rs->meetingId;
        resetLogCounters();  // 新会议开始，重置所有日志计数器
        initRtcp();   // 启动 RTCP 自适应码率
        // 启动心跳
        if (!m_pHeartbeatTimer) {
            m_pHeartbeatTimer = new QTimer(this);
            connect(m_pHeartbeatTimer, &QTimer::timeout, this, &Kernel::slot_sendHeartbeat);
        }
        m_heartbeatMissCount = 0;
        m_pHeartbeatTimer->start(5000);
        m_pFriendList->addMeetingHistory(QString::number(rs->meetingId));
        Q_EMIT sig_showMeetingDialog(rs->meetingId, true);
    } else {
#ifdef FEATURE_TEST_AUTOMATION
        if (m_automationMode) {
            Q_EMIT sig_automationFailure(QStringLiteral("meeting_create"), QStringLiteral("server_rejected"));
            return;
        }
#endif
        QMessageBox::about(m_pFriendList, "提示", "创建会议失败");
    }
}

//处理加入会议回复
void Kernel::dealMeetingJoinRs(const char* data, int len) {
    qDebug()<<__func__;
    _STRU_MEETING_JOIN_RS* rs = (_STRU_MEETING_JOIN_RS*)data;
    if (rs->result == 0) {
        m_currentMeetingId = rs->meetingId;
        resetLogCounters();  // 加入新会议，重置所有日志计数器
        initRtcp();   // 启动 RTCP 自适应码率
        // 启动心跳
        if (!m_pHeartbeatTimer) {
            m_pHeartbeatTimer = new QTimer(this);
            connect(m_pHeartbeatTimer, &QTimer::timeout, this, &Kernel::slot_sendHeartbeat);
        }
        m_heartbeatMissCount = 0;
        m_pHeartbeatTimer->start(5000);
        m_pFriendList->addMeetingHistory(QString::number(rs->meetingId));
        Q_EMIT sig_showMeetingDialog(rs->meetingId, rs->isCreator != 0);
#ifdef FEATURE_RTC_TEST_TELEMETRY
        if (m_automationMode && m_rtcReconnectJoinPending) {
            Q_EMIT sig_rtcReconnectEvent(QStringLiteral("success"),
                                         m_rtcReconnectJoinAttempt, QString());
            m_rtcReconnectJoinPending = false;
            m_rtcReconnectJoinAttempt = 0;
        }
#endif
    } else if (rs->result == 1) {
#ifdef FEATURE_RTC_TEST_TELEMETRY
        if (m_automationMode && m_rtcReconnectJoinPending) {
            Q_EMIT sig_rtcReconnectEvent(QStringLiteral("failed"),
                                         m_rtcReconnectJoinAttempt,
                                         QStringLiteral("meeting_not_found"));
            m_rtcReconnectJoinPending = false;
            m_rtcReconnectJoinAttempt = 0;
        }
#endif
        m_pFriendList->updateMeetingStatus(QString::number(rs->meetingId), false);
#ifdef FEATURE_TEST_AUTOMATION
        if (m_automationMode) {
            Q_EMIT sig_automationFailure(QStringLiteral("meeting_join"), QStringLiteral("meeting_not_found"));
            return;
        }
#endif
        QMessageBox::about(m_pFriendList, "提示", "会议不存在");
    } else if (rs->result == 2) {
#ifdef FEATURE_RTC_TEST_TELEMETRY
        if (m_automationMode && m_rtcReconnectJoinPending) {
            Q_EMIT sig_rtcReconnectEvent(QStringLiteral("failed"),
                                         m_rtcReconnectJoinAttempt,
                                         QStringLiteral("meeting_ended"));
            m_rtcReconnectJoinPending = false;
            m_rtcReconnectJoinAttempt = 0;
        }
#endif
        m_pFriendList->updateMeetingStatus(QString::number(rs->meetingId), false);
#ifdef FEATURE_TEST_AUTOMATION
        if (m_automationMode) {
            Q_EMIT sig_automationFailure(QStringLiteral("meeting_join"), QStringLiteral("meeting_ended"));
            return;
        }
#endif
        QMessageBox::about(m_pFriendList, "提示", "会议已结束");
    }
}

//处理新成员加入通知
void Kernel::dealMeetingJoinNotify(const char* data, int len) {
    Q_UNUSED(len);
    _STRU_MEETING_JOIN_NOTIFY* notify = (_STRU_MEETING_JOIN_NOTIFY*)data;
    TRACE("JOIN_NOTIFY userId=%d userName=%s dlg=%d", notify->userId, notify->userName, (m_pMeetingDlg!=nullptr));
    if (m_pMeetingDlg) {
        m_pMeetingDlg->addMember(notify->userId, notify->userName, notify->isCreator != 0);
        m_pMeetingDlg->appendSystemMsg(QString("%1 加入了会议").arg(notify->userName));
        // 新成员加入 → 强制发送 IDR 关键帧（含 SPS/PPS），让新成员即刻解码出画面
        m_pMeetingDlg->requestKeyFrame(0);
        m_pMeetingDlg->requestKeyFrame(1);
    }

    registerRemoteSsrc(notify->ssrcAudio, notify->ssrcCameraLow, notify->ssrcCameraHigh,
                       notify->ssrcScreenLow, notify->ssrcScreenHigh, notify->userId, notify->userName);
}

//处理成员退出通知
void Kernel::dealMeetingExitNotify(const char* data, int len) {
    qDebug()<<__func__;
    _STRU_MEETING_EXIT_NOTIFY* notify = (_STRU_MEETING_EXIT_NOTIFY*)data;
    if (notify->isMeetingEnd) {
        // 会议结束：无论本地 dialog 是否还在，都更新历史状态
        if (m_pFriendList)
            m_pFriendList->updateMeetingStatus(QString::number(notify->meetingId), false);
        if (m_pMeetingDlg) {
            m_pMeetingDlg->appendSystemMsg(QString::fromUtf8("主持人已结束会议"));
            cleanupLocalMeeting();
        }
        // 确保好友列表可见
        if (m_pFriendList && !m_pFriendList->isVisible()) {
            m_pFriendList->show();
            m_pFriendList->raise();
        }
#ifdef FEATURE_TEST_AUTOMATION
        if (m_automationMode) Q_EMIT sig_automationMeetingEnded();
#endif
    } else {
        if (!m_pMeetingDlg) return;
        // 先清理屏幕共享（需在 removeMember 之前，removeMember 会 erase m_userScreenSsrc）
        m_pMeetingDlg->onRemoteMemberLeft(notify->userId);
        m_pMeetingDlg->removeMember(notify->userId);
        m_pMeetingDlg->appendSystemMsg(QString("%1 离开了会议").arg(notify->userName));
        cleanupRemoteMember(notify->userId);
    }
}

//处理会议聊天通知
void Kernel::dealMeetingChatNotify(const char* data, int len) {
    Q_UNUSED(len);
    _STRU_MEETING_CHAT_NOTIFY* notify = (_STRU_MEETING_CHAT_NOTIFY*)data;
    TRACE("CHAT_NOTIFY userId=%d userName=%s content=%s dlg=%d", notify->userId, notify->userName, notify->content, (m_pMeetingDlg!=nullptr));
    if (m_pMeetingDlg) {
        m_pMeetingDlg->appendChatMsg(notify->userId, notify->userName, notify->content);
    }
}

//处理会议成员信息
void Kernel::dealMeetingMemberInfo(const char* data, int len) {
    Q_UNUSED(len);
    _STRU_MEETING_MEMBER_INFO* info = (_STRU_MEETING_MEMBER_INFO*)data;
    TRACE("MEMBER_INFO userId=%d userName=%s isCreator=%d ssrcAudio=%u dlg=%d",
          info->userId, info->userName, info->isCreator, info->ssrcAudio, (m_pMeetingDlg!=nullptr));
    if (m_pMeetingDlg) {
        m_pMeetingDlg->addMember(info->userId, info->userName, info->isCreator != 0);
    }
    // 注册远端成员的 RTP SSRC 回调（新加入者通过 MEMBER_INFO 获知已有成员，排除自己）
    if (info->userId != m_myId) {
        registerRemoteSsrc(info->ssrcAudio, info->ssrcCameraLow, info->ssrcCameraHigh,
                           info->ssrcScreenLow, info->ssrcScreenHigh, info->userId, info->userName);
        TRACE("MEMBER_INFO SSRC registered: audio=%u camLow=%u camHigh=%u screenLow=%u screenHigh=%u userId=%d",
              info->ssrcAudio, info->ssrcCameraLow, info->ssrcCameraHigh,
              info->ssrcScreenLow, info->ssrcScreenHigh, info->userId);
    }
}

//创建会议
void Kernel::slot_meetingCreate() {
    qDebug()<<__func__;
    if (m_currentMeetingId != 0 && m_pMeetingDlg) {
        QMessageBox::about(m_pFriendList, "提示", "已在会议中，请先退出当前会议");
        return;
    }
    m_currentMeetingId = 0;

    ensureUdpReady();

    _STRU_MEETING_CREATE_RQ rq;
    rq.userId = m_myId;
    strcpy(rq.userName, m_name.toStdString().c_str());
    rq.udpPort = m_udpLocalPort;
    rq.ssrcAudio = m_ssrcAudio;
    rq.ssrcCameraLow  = m_ssrcCameraLow;
    rq.ssrcCameraHigh = m_ssrcCameraHigh;
    rq.ssrcScreenLow  = m_ssrcScreenLow;
    rq.ssrcScreenHigh = m_ssrcScreenHigh;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

//加入会议
void Kernel::slot_meetingJoin() {
    qDebug()<<__func__;
    if (m_currentMeetingId != 0 && m_pMeetingDlg) {
        QMessageBox::about(m_pFriendList, "提示", "已在会议中，请先退出当前会议");
        return;
    }
    m_currentMeetingId = 0;
    ensureUdpReady();

    bool ok;
    int meetingCode = QInputDialog::getInt(m_pFriendList,
        "加入会议", "请输入9位会议号：", 0, 100000000, 999999999, 1, &ok);
    if (!ok) return;
    sendJoinMeetingRequest(meetingCode);
}

void Kernel::slot_meetingJoinHistory(QString meetingId) {
    qDebug()<<__func__;
    if (m_currentMeetingId != 0 && m_pMeetingDlg) {
        QMessageBox::about(m_pFriendList, "提示", "已在会议中，请先退出当前会议");
        return;
    }
    m_currentMeetingId = 0;
    ensureUdpReady();

    bool ok;
    int meetingCode = meetingId.toInt(&ok);
    if (!ok) return;
    sendJoinMeetingRequest(meetingCode);
}

void Kernel::sendJoinMeetingRequest(int meetingCode) {
    _STRU_MEETING_JOIN_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = meetingCode;
    strcpy(rq.userName, m_name.toStdString().c_str());
    rq.udpPort = m_udpLocalPort;
    rq.ssrcAudio = m_ssrcAudio;
    rq.ssrcCameraLow  = m_ssrcCameraLow;
    rq.ssrcCameraHigh = m_ssrcCameraHigh;
    rq.ssrcScreenLow  = m_ssrcScreenLow;
    rq.ssrcScreenHigh = m_ssrcScreenHigh;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

// 统一清理本地会议状态（自己退出/结束/被踢时调用）
void Kernel::cleanupLocalMeeting()
{
    if (!m_pMeetingDlg || m_clearingMeeting) return;
    m_clearingMeeting = true;

    m_pMeetingDlg->disconnect();        // 先断开所有信号（shutdownMedia 前）
    m_pMeetingDlg->shutdownMedia();    // 释放硬件和解码器（disconnect 已阻止排队帧投递）
    if (m_pFriendList) {
        m_pFriendList->show();
        m_pFriendList->raise();
    }
    m_pMeetingDlg->hide();
    m_pMeetingDlg->deleteLater();
    m_pMeetingDlg = nullptr;

    m_currentMeetingId = 0;
    if (m_pHeartbeatTimer) {
        m_pHeartbeatTimer->stop();
    }
    uninitRtcp();
    m_sessionClockStarted = false;
    if (m_pUdpMediator) {
        auto* mediator = m_pUdpMediator.get();
        if (mediator) mediator->clearSsrcs();
    }
    m_ssrcToUserId.clear();
#ifdef FEATURE_RTC_TEST_TELEMETRY
    m_rtcFirstSentSsrcs.clear();
    m_rtcFirstReceivedSsrcs.clear();
    m_rtcRegisteredRemoteSsrcs.clear();
    m_rtcRemoteStreamTypes.clear();
    m_rtcRemoteUserIds.clear();
#endif
    m_clearingMeeting = false;
}

// 清理远端成员的 SSRC 流（别人离开时调用）
void Kernel::cleanupRemoteMember(int userId)
{
    if (!m_pUdpMediator || userId <= 0) return;
    auto* mediator = m_pUdpMediator.get();
    for (auto it = m_ssrcToUserId.begin(); it != m_ssrcToUserId.end(); ) {
        if (it->second == userId) {
#ifdef FEATURE_RTC_TEST_TELEMETRY
            const quint32 ssrc = it->first;
            m_rtcFirstReceivedSsrcs.remove(ssrc);
            m_rtcRegisteredRemoteSsrcs.remove(ssrc);
            m_rtcRemoteStreamTypes.remove(ssrc);
            m_rtcRemoteUserIds.remove(ssrc);
#endif
            if (m_pRtcpManager) m_pRtcpManager->removeRemoteStream(it->first);
            mediator->removeSsrc(it->first);
            it = m_ssrcToUserId.erase(it);
        } else {
            ++it;
        }
    }
}

//退出会议
void Kernel::slot_meetingExit() {
    qDebug()<<__func__;
    if (m_currentMeetingId == 0) return;
    _STRU_MEETING_EXIT_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = m_currentMeetingId;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
    cleanupLocalMeeting();
    if (m_pFriendList) {
        m_pFriendList->show();
        m_pFriendList->raise();
    }
}

//结束会议（仅主持人）
void Kernel::slot_meetingEnd() {
    qDebug()<<__func__;
    if (m_currentMeetingId == 0) return;
    _STRU_MEETING_EXIT_RQ rq;
    rq.type = _DEF_MEETING_END_RQ;
    rq.userId = m_myId;
    rq.meetingId = m_currentMeetingId;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
    cleanupLocalMeeting();
    if (m_pFriendList) {
        m_pFriendList->show();
        m_pFriendList->raise();
    }
}

//发送会议聊天
void Kernel::slot_meetingChat(QString content) {
    qDebug()<<__func__;
    if (m_currentMeetingId == 0) return;
    _STRU_MEETING_CHAT_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = m_currentMeetingId;
    strcpy(rq.content, content.toStdString().c_str());
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

//打开私聊窗口（双击通讯录好友）
void Kernel::slot_openChat(int friendId, const QString& friendName)
{
    // 清理已销毁的 dialog（防止意外 double-emit 或 Qt 内部销毁导致残留）
    for (auto it = m_userChatDlgs.begin(); it != m_userChatDlgs.end(); ) {
        if (!it.value()) { it = m_userChatDlgs.erase(it); }
        else { ++it; }
    }
    ChatDialog* dlg = m_userChatDlgs.value(friendId, nullptr);
    if (dlg) {
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
        return;
    }
    dlg = new ChatDialog(friendId, friendName);
    dlg->setAttribute(Qt::WA_DeleteOnClose, false);
    connect(dlg, &QObject::destroyed, this, [this, friendId]() {
        m_userChatDlgs.remove(friendId);
    });
    connect(dlg, &ChatDialog::sig_sendMessage, this, &Kernel::slot_sendUserChat);
    m_userChatDlgs[friendId] = dlg;
    dlg->show();
}

//发送私聊消息
void Kernel::slot_sendUserChat(int friendId, const QString& content)
{
    _STRU_USER_CHAT_RQ rq;
    rq.senderId = m_myId;
    rq.receiverId = friendId;
    strcpy(rq.content, content.toStdString().c_str());
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

//处理私聊通知（服务端转发来的消息）
void Kernel::dealUserChatNotify(const char* data, int len)
{
    Q_UNUSED(len);
    _STRU_USER_CHAT_NOTIFY* notify = (_STRU_USER_CHAT_NOTIFY*)data;
    if (!m_userChatDlgs.contains(notify->senderId)) {
        // 对方主动发消息过来，自动打开聊天窗口
        slot_openChat(notify->senderId, QString::fromUtf8(notify->senderName));
    }
    if (ChatDialog* dlg = m_userChatDlgs.value(notify->senderId))
        dlg->appendMessage(QString::fromUtf8(notify->senderName),
                           QString::fromUtf8(notify->content));
}

bool Kernel::sendRtpPacket(const QByteArray& data, unsigned char pt,
                            unsigned short& seq, unsigned int ts, unsigned int ssrc)
{
    if (!m_pUdpMediator || m_udpLocalPort == 0) return false;
    auto* mediator = m_pUdpMediator.get();
    unsigned short startSeq = seq;
    QList<QByteArray> pkts = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(data.constData()), data.size(),
        pt, seq, ts, ssrc);
    for (int i = 0; i < pkts.size(); i++) {
        const auto& pkt = pkts[i];
        const bool sent = mediator->sendData(pkt.constData(), pkt.size());
#ifdef FEATURE_RTC_TEST_TELEMETRY
        if (sent && m_automationMode && !m_rtcFirstSentSsrcs.contains(ssrc)) {
            m_rtcFirstSentSsrcs.insert(ssrc);
            Q_EMIT sig_rtcFirstRtpSent(ssrc, rtcLocalStreamType(ssrc));
        }
#else
        Q_UNUSED(sent);
#endif
        if (m_pRtpRetrans) {
            m_pRtpRetrans->savePacket(ssrc, startSeq + i, pkt);
        }
    }
    return true;
}

void Kernel::slot_meetingAudio(QByteArray data, qint64 captureMs) {
    int len = data.size();
    if (m_currentMeetingId == 0 || len <= 0) return;
    if (m_tcpDisconnected) return;  // TCP 断线中，暂停媒体发送

    unsigned int audioTs = static_cast<unsigned int>(captureMs * 48);
#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->recordFrameEncoded(m_ssrcAudio);
#endif
    if (sendRtpPacket(data, PT_OPUS, m_audioSeq, audioTs, m_ssrcAudio)) return;
    // UDP 不通时丢弃，禁止回退 TCP（CLAUDE.md 硬性规定）
    static int skipCnt = 0;
    if (++skipCnt % 200 == 1)
        TRACE("AUDIO_UDP_FAIL: frame dropped (skipCnt=%d)", skipCnt);
}

//发送会议视频
void Kernel::slot_meetingVideo(QByteArray data, int videoSource, int layer, qint64 captureMs)
{
    if (m_currentMeetingId == 0) return;
    if (m_tcpDisconnected) return;  // TCP 断线中，暂停媒体发送

    // 空帧：通知远端停止显示该视频流（通过 TCP 发送，接收端 dealMeetingVideoNotify 处理 dataLen==0）
    if (data.isEmpty()) {
        TRACE("KERNEL sending empty video frame videoSource=%d meetingId=%d",
              videoSource, m_currentMeetingId);
        // 只发送协议头（24B），不分配 512KB 的 data 数组到栈上，避免栈溢出
        struct { packType type; int userId; int meetingId; int dataLen; int codec; int videoSource; } rq;
        memset(&rq, 0, sizeof(rq));
        rq.type = _DEF_MEETING_VIDEO_RQ;
        rq.userId = m_myId;
        rq.meetingId = m_currentMeetingId;
        rq.dataLen = 0;
        rq.codec = 1;
        rq.videoSource = videoSource;
        m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
        return;
    }

    // 根据 videoSource + layer 选择 SSRC 和序列号
    unsigned int ssrc = 0;
    unsigned short* pSeq = nullptr;
    if (videoSource == STREAM_SCREEN) {
        ssrc = (layer == 0) ? m_ssrcScreenLow : m_ssrcScreenHigh;
        pSeq = (layer == 0) ? &m_screenSeqLow : &m_screenSeqHigh;
    } else {
        ssrc = (layer == 0) ? m_ssrcCameraLow : m_ssrcCameraHigh;
        pSeq = (layer == 0) ? &m_cameraSeqLow : &m_cameraSeqHigh;
    }

    unsigned char pt = (videoSource == STREAM_SCREEN) ? PT_SCREEN : PT_H264;
    unsigned int ts = static_cast<unsigned int>(captureMs * 90);  // 90000Hz 时钟
#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->recordFrameEncoded(ssrc);
#endif

    // 周期诊断：每 50 帧打印一次
    {
        static int camLowCnt = 0, camHighCnt = 0, scrLowCnt = 0, scrHighCnt = 0;
        int& cnt = (videoSource == STREAM_SCREEN)
            ? (layer == 0 ? scrLowCnt : scrHighCnt)
            : (layer == 0 ? camLowCnt : camHighCnt);
        cnt++;
        if (cnt % 50 == 0)
            TRACE("VIDEO_SEND stream=%d layer=%d #%d seq=%u len=%d ssrc=%u",
                  videoSource, layer, cnt, *pSeq, data.size(), ssrc);
    }

    if (sendRtpPacket(data, pt, *pSeq, ts, ssrc)) return;
    // UDP 不通时丢弃，禁止回退 TCP
    TRACE("VIDEO_UDP_FAIL: videoSource=%d layer=%d len=%d",
          videoSource, layer, data.size());
}

//处理会议视频空帧信令（TCP 信令通道，仅处理停止显示远端视频流的空帧）
void Kernel::dealMeetingVideoNotify(const char* data, int len)
{
    Q_UNUSED(len);
    _STRU_MEETING_VIDEO_RQ* rq = (_STRU_MEETING_VIDEO_RQ*)data;
    if (!m_pMeetingDlg) return;
    m_cameraRecvCount++;
    // 空帧：根据 StreamType 清空对应画面
    if (rq->dataLen == 0) {
        if (rq->videoSource == STREAM_SCREEN) {
            m_pMeetingDlg->clearRemoteScreenVideo();
        } else {
            m_pMeetingDlg->clearRemoteCameraVideo(rq->userId);
        }
        return;
    }
    // 非空帧：媒体数据已禁止 TCP 降级，丢弃并计数
    m_cameraSkipCount++;
}

//处理删除好友回复
void Kernel::dealDeleteFriendRs(const char* data, int len) {
    Q_UNUSED(len);

    _STRU_DELETE_FRIEND_RS* rs = (_STRU_DELETE_FRIEND_RS*)data;
    if (rs->result == 0) {
        //删除成功, 从列表移除
        if (m_mapIdToFriendItem.count(rs->friendId) > 0) {
            FriendItem* item = m_mapIdToFriendItem[rs->friendId];
            m_pFriendList->removeFriendItem(item);
            m_mapIdToFriendItem.erase(rs->friendId);
            delete item;
        }
    }
}

//处理好友状态推送
void Kernel::dealFriendStatusNotify(const char* data, int len) {
    Q_UNUSED(len);

    _STRU_FRIEND_STATUS_NOTIFY* notify = (_STRU_FRIEND_STATUS_NOTIFY*)data;
    if (m_mapIdToFriendItem.count(notify->userId) > 0) {
        FriendItem* item = m_mapIdToFriendItem[notify->userId];
        //更新好友在线状态 (触发头像颜色变化)
        item->setFriendStatus(notify->status);
    }
}

//删除好友
void Kernel::slot_deleteFriend(int friendId) {
    qDebug() << __func__ << friendId;
    _STRU_DELETE_FRIEND_RQ rq;
    rq.userId = m_myId;
    rq.friendId = friendId;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

//拉取离线好友请求
void Kernel::slot_fetchPendingRequests() {
    qDebug() << __func__;
    _STRU_GET_FRIEND_REQUESTS_RQ rq;
    rq.userId = m_myId;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

//处理获取好友请求列表回复
void Kernel::dealGetFriendRequestsRs(const char* data, int len) {
    Q_UNUSED(len);

    qDebug() << __func__;
    _STRU_GET_FRIEND_REQUESTS_RS* rs = (_STRU_GET_FRIEND_REQUESTS_RS*)data;
    m_pendingRequests.clear();
    for (int i = 0; i < rs->count; ++i) {
        m_pendingRequests.append(rs->items[i]);
    }
    Q_EMIT sig_friendRequestCountChanged(m_pendingRequests.size());
}

//处理好友请求操作回复
void Kernel::dealFriendRequestActionRs(const char* data, int len) {
    Q_UNUSED(len);

    qDebug() << __func__;
    _STRU_FRIEND_REQUEST_ACTION_RS* rs = (_STRU_FRIEND_REQUEST_ACTION_RS*)data;
    if (rs->result == 0) {
        // 从待处理列表移除该请求
        for (int i = 0; i < m_pendingRequests.size(); ++i) {
            if (m_pendingRequests[i].requestId == rs->requestId) {
                m_pendingRequests.removeAt(i);
                break;
            }
        }
        Q_EMIT sig_friendRequestCountChanged(m_pendingRequests.size());
        if (rs->action == _DEF_REQUEST_ACCEPT) {
            QMessageBox::about(m_pFriendList, QString::fromUtf8("提示"),
                QString::fromUtf8("已同意好友请求"));
        }
    } else {
        QMessageBox::about(m_pFriendList, QString::fromUtf8("提示"),
            QString::fromUtf8("操作失败，请重试"));
    }
}

//显示好友请求列表对话框
void Kernel::slot_showFriendRequests() {
    qDebug() << __func__;
    if (m_pendingRequests.isEmpty()) {
        QMessageBox::about(m_pFriendList, QString::fromUtf8("好友请求"),
            QString::fromUtf8("暂无新的好友请求"));
        return;
    }
    FriendRequestListDialog* dlg = new FriendRequestListDialog(m_pFriendList);
    dlg->setRequests(m_pendingRequests);
    connect(dlg, &FriendRequestListDialog::sig_acceptRequest,
            this, &Kernel::slot_acceptFriendRequest);
    connect(dlg, &FriendRequestListDialog::sig_refuseRequest,
            this, &Kernel::slot_refuseFriendRequest);
    dlg->exec();
    dlg->deleteLater();
}

//同意好友请求
void Kernel::slot_acceptFriendRequest(int requestId, int fromId, const QString& fromName) {
    qDebug() << __func__ << requestId << fromId << fromName;
    _STRU_FRIEND_REQUEST_ACTION_RQ rq;
    rq.userId = m_myId;
    rq.requestId = requestId;
    rq.action = _DEF_REQUEST_ACCEPT;
    strcpy(rq.friendName, fromName.toStdString().c_str());
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

//拒绝好友请求
void Kernel::slot_refuseFriendRequest(int requestId) {
    qDebug() << __func__ << requestId;
    _STRU_FRIEND_REQUEST_ACTION_RQ rq;
    rq.userId = m_myId;
    rq.requestId = requestId;
    rq.action = _DEF_REQUEST_REFUSE_ACTION;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

// ---- 会议管理：踢人 ----
void Kernel::slot_kickMember(int meetingId, int targetUserId) {
    qDebug() << __func__ << "meeting=" << meetingId << "target=" << targetUserId;
    _STRU_MEETING_KICK_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = meetingId;
    rq.targetUserId = targetUserId;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

// ---- 会议管理：禁言/解除禁言 ----
void Kernel::slot_muteMember(int meetingId, int targetUserId, int isMuted) {
    qDebug() << __func__ << "meeting=" << meetingId << "target=" << targetUserId << "muted=" << isMuted;
    _STRU_MEETING_MUTE_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = meetingId;
    rq.targetUserId = targetUserId;
    rq.isMuted = isMuted;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

// ---- 处理被踢通知 ----
void Kernel::dealMeetingKickNotify(const char* data, int len) {
    Q_UNUSED(len);
    _STRU_MEETING_KICK_NOTIFY* notify = (_STRU_MEETING_KICK_NOTIFY*)data;
    qDebug() << __func__ << "meetingId=" << notify->meetingId;
    if (m_pMeetingDlg) {
        cleanupLocalMeeting();
        QTimer::singleShot(0, this, [this]() {
            QMessageBox::about(m_pFriendList, "提示", "你已被主持人移出会议");
        });
    }
}

// ---- 处理禁言通知 ----
void Kernel::dealMeetingMuteNotify(const char* data, int len) {
    Q_UNUSED(len);
    _STRU_MEETING_MUTE_NOTIFY* notify = (_STRU_MEETING_MUTE_NOTIFY*)data;
    TRACE("MUTE_NOTIFY meetingId=%d userId=%d isMuted=%d myId=%d dlg=%d",
          notify->meetingId, notify->userId, notify->isMuted, m_myId, m_pMeetingDlg != nullptr);
    if (m_pMeetingDlg) {
        m_pMeetingDlg->setMemberMuted(notify->userId, notify->isMuted != 0);
        // 如果是自己被禁言，禁用/启用音频采集
        if (notify->userId == m_myId) {
            TRACE("MUTE_NOTIFY setMutedByHost(true) on self");
            m_pMeetingDlg->setMutedByHost(notify->isMuted != 0);
        }
    }
}

// ---- 处理被其他登录踢下线通知 ----
void Kernel::dealForceLogoutNotify(const char* data, int len) {
    Q_UNUSED(data); Q_UNUSED(len);
    TRACE("FORCE_LOGOUT_NOTIFY received, returning to login");
    // 用 singleShot 延迟执行：避免在协议分发回调中嵌套事件循环导致崩溃
    QTimer::singleShot(0, this, [this]() {
        QMessageBox::about(m_pFriendList, "提示", "您的账号已在其他设备登录，您已被强制下线");
        slot_logout();
    });
}

// ---- TCP 意外断线自动重连 ----
void Kernel::slot_tcpDisconnected()
{
    // 重入守卫：防止 openNet() 同步触发 sig_disconnected 导致递归
    if (m_reconnecting) return;
    m_reconnecting = true;

    qDebug() << "[Kernel] TCP 意外断线，尝试重连...";
    TRACE("TCP_DISCONNECTED: unexpected disconnect detected");
#ifdef FEATURE_RTC_TEST_TELEMETRY
    if (m_automationMode)
        Q_EMIT sig_rtcReconnectEvent(QStringLiteral("begin"), 0, QString());
#endif

    // 停止心跳（断线期间不发 PING）
    if (m_pHeartbeatTimer) {
        m_pHeartbeatTimer->stop();
    }

    // 在会议中 → 保留状态，只暂停媒体发送
    if (m_currentMeetingId != 0) {
        TRACE("TCP_DISCONNECTED: preserving meeting state (id=%d)", m_currentMeetingId);
        m_tcpDisconnected = true;
    }

    // 关闭旧连接
    if (m_pTcpMediator) {
        m_pTcpMediator->closeNet();
    }

    // 启动异步重连（重置计数，退出 QTcpSocket::disconnected 信号栈后首次尝试）。
    // Windows 上在 disconnected 回调内同步复用同一个 QTcpSocket 会破坏其内部状态，
    // 即使把重入会请求延迟，随后访问新连接仍可能触发 0xC0000005。
    m_reconnectAttempt = 0;
    if (m_pReconnectTimer) m_pReconnectTimer->stop();
    m_reconnecting = false;
    QTimer::singleShot(0, this, &Kernel::tryReconnect);
}

void Kernel::tryReconnect()
{
    if (!m_pTcpMediator) {
        if (m_pLoginDlg) m_pLoginDlg->show();
        cleanLogout();
        return;
    }

    // 幂等检查：已连接则跳过（防止排队超时事件在 stop() 后仍投递）
    if (m_pTcpMediator->isConnected()) {
        TRACE("TCP_RECONNECT: already connected, skipping retry");
        const int successfulAttempt = m_reconnectAttempt;
        m_reconnectAttempt = 0;
        if (m_tcpDisconnected && m_currentMeetingId != 0) {
            const int meetingId = m_currentMeetingId;
            m_tcpDisconnected = false;
#ifdef FEATURE_RTC_TEST_TELEMETRY
            m_rtcReconnectJoinPending = m_automationMode;
            m_rtcReconnectJoinAttempt = successfulAttempt;
#endif
            QTimer::singleShot(0, this, [this, meetingId]() {
                if (m_currentMeetingId == meetingId && m_pTcpMediator->isConnected())
                    sendJoinMeetingRequest(meetingId);
            });
        } else {
#ifdef FEATURE_RTC_TEST_TELEMETRY
            if (m_automationMode)
                Q_EMIT sig_rtcReconnectEvent(QStringLiteral("success"),
                                             successfulAttempt, QString());
#endif
        }
        return;
    }

    bool ok = m_pTcpMediator->openNet();

    if (ok) {
        const int successfulAttempt = m_reconnectAttempt + 1;
        TRACE("TCP_RECONNECT: attempt %d succeeded, re-joining meeting", successfulAttempt);
        m_reconnectAttempt = 0;
        if (m_tcpDisconnected && m_currentMeetingId != 0) {
            const int meetingId = m_currentMeetingId;
            m_tcpDisconnected = false;
            TRACE("TCP_RECONNECT: re-joining meeting %d", meetingId);
            ensureUdpReady();
#ifdef FEATURE_RTC_TEST_TELEMETRY
            m_rtcReconnectJoinPending = m_automationMode;
            m_rtcReconnectJoinAttempt = successfulAttempt;
#endif
            // Leave the QTcpSocket::disconnected signal frame before writing to
            // the newly connected socket; otherwise Qt can leave the rejoin
            // request queued indefinitely on Windows.
            QTimer::singleShot(0, this, [this, meetingId]() {
                if (m_currentMeetingId == meetingId && m_pTcpMediator->isConnected())
                    sendJoinMeetingRequest(meetingId);
            });
        } else if (m_tcpDisconnected) {
            m_tcpDisconnected = false;
            TRACE("TCP_RECONNECT: meeting already left, resetting flag");
#ifdef FEATURE_RTC_TEST_TELEMETRY
            if (m_automationMode)
                Q_EMIT sig_rtcReconnectEvent(QStringLiteral("success"),
                                             successfulAttempt, QString());
#endif
        } else {
#ifdef FEATURE_RTC_TEST_TELEMETRY
            if (m_automationMode)
                Q_EMIT sig_rtcReconnectEvent(QStringLiteral("success"),
                                             successfulAttempt, QString());
#endif
        }
        return;
    }

    // 指数退避：1s → 2s → 4s → 8s → 16s → 30s（封顶）
    // 钳制 attempt 上限为 30，防止 1<<31 有符号整数溢出 UB
    int attempt = qMin(m_reconnectAttempt, 30);
    int delayMs = qMin(1000 * (1 << attempt), 30000);
    TRACE("TCP_RECONNECT: attempt %d failed, next in %dms", m_reconnectAttempt + 1, delayMs);
#ifdef FEATURE_RTC_TEST_TELEMETRY
    if (m_automationMode)
        Q_EMIT sig_rtcReconnectEvent(QStringLiteral("attempt_failed"),
                                     m_reconnectAttempt + 1,
                                     QStringLiteral("server_connect_failed"));
#endif
    m_reconnectAttempt++;
    if (m_pReconnectTimer) m_pReconnectTimer->start(delayMs);
}
