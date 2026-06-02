#include "kernel.h"
#include "tracelog.h"
#include"./Net/def.h"
#include"./Mediator/TCPClientMediator.h"
#include"./Mediator/udp_client_mediator.h"
#include"./Net/rtp_packeter.h"
#include"friendrequestlistdialog.h"
#include"VideoApi/h264_encoder.h"
#include"VideoApi/video_decoder.h"
#include<QSettings>
#include<QTimer>
#include<QApplication>
#include<QFileInfo>
#include<QInputDialog>
#include<QFile>
#include<QTextStream>
#include<QDateTime>
#include<QTime>

Kernel::Kernel(QObject *parent) :
    QObject(parent), m_pMediator(nullptr), m_pLoginDlg(nullptr),
    m_pFriendList(nullptr), m_pMeetingDlg(nullptr), m_currentMeetingId(0),
    m_myId(0), m_name()
    , m_pUdpMediator(nullptr)
    , m_pRtcpManager(nullptr)
    , m_pRtcpTimer(nullptr)
    , m_ssrcAudio(0), m_ssrcCamera(0), m_ssrcScreen(0)
    , m_udpLocalPort(0)
{
    setProtocol();
    m_pMediator = new TCPClientMediator;
    m_pUdpMediator = new UdpClientMediator;
    m_ssrcAudio = generateSsrc();
    m_ssrcCamera = generateSsrc();
    m_ssrcScreen = generateSsrc();
    // 确保三个 SSRC 互不相同（generateSsrc 可能在同一毫秒返回重复值）
    if (m_ssrcCamera == m_ssrcAudio) m_ssrcCamera = m_ssrcAudio + 1;
    if (m_ssrcScreen == m_ssrcAudio || m_ssrcScreen == m_ssrcCamera)
        m_ssrcScreen = m_ssrcAudio + 2;
    m_pLoginDlg = new LoginDialog;
    m_pFriendList = new FriendList;
    m_pLoginDlg->show();

    connect(m_pLoginDlg, &LoginDialog::sig_closeProcess, this, &Kernel::slot_closeProcess);
    connect(m_pMediator, &TCPClientMediator::sig_dealData, this, &Kernel::slot_dealData, Qt::BlockingQueuedConnection);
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
    connect(this, &Kernel::sig_friendRequestCountChanged, m_pFriendList, &FriendList::updateFriendRequestBadge);
    connect(this, &Kernel::sig_showMeetingDialog, this, [this](int meetingId, bool isCreator) {
        if (!m_pMeetingDlg) {
            m_pMeetingDlg = new MeetingDialog(nullptr);
            connect(m_pMeetingDlg, &MeetingDialog::sig_meetingExit, this, &Kernel::slot_meetingExit);
            connect(m_pMeetingDlg, &MeetingDialog::sig_meetingChat, this, &Kernel::slot_meetingChat);
            connect(m_pMeetingDlg, &MeetingDialog::sig_meetingAudio, this, &Kernel::slot_meetingAudio);
            connect(m_pMeetingDlg, &MeetingDialog::sig_videoFrame, this, &Kernel::slot_meetingVideo);
            connect(m_pMeetingDlg, &MeetingDialog::sig_meetingEnd, this, &Kernel::slot_meetingEnd);
            connect(m_pMeetingDlg, &MeetingDialog::sig_kickMember, this, &Kernel::slot_kickMember);
            connect(m_pMeetingDlg, &MeetingDialog::sig_muteMember, this, &Kernel::slot_muteMember);

        }
        m_pMeetingDlg->setMeetingInfo(meetingId, isCreator);
        m_pMeetingDlg->setUserName(m_name);
        // 音视频同步：传递会话时钟
        startSessionClock();
        m_pMeetingDlg->setSessionClock(&m_sessionClock);
        m_pMeetingDlg->show();
    });

    if(!m_pMediator->openNet()) {
        QMessageBox::about(m_pLoginDlg, "提示", "客户端打开失败");
        exit(1);
    }
}

Kernel* Kernel::getSingleInstance()
{
    static Kernel kernel;
    return &kernel;
}

// 重置所有日志计数器（新会议开始时调用）
void Kernel::resetLogCounters() {
    m_dispCount      = 0;
    m_audioRecvCount = 0;
    m_videoRecvCount = 0;
    m_videoSkipCount = 0;
}

// ---- RTCP 自适应码率 ----

void Kernel::initRtcpManager()
{
    if (!m_pUdpMediator || m_udpLocalPort == 0) return;  // UDP 未启动，跳过

    // 清理旧实例
    cleanupRtcp();

    m_pRtcpManager = new RtcpManager();

    // 注册本地 SSRC（发送端统计 + 自适应参数）
    if (m_ssrcCamera > 0)
        m_pRtcpManager->registerLocalStream(m_ssrcCamera, RTCP_STREAM_CAMERA, CAMERA_BITRATE);
    if (m_ssrcScreen > 0)
        m_pRtcpManager->registerLocalStream(m_ssrcScreen, RTCP_STREAM_SCREEN, SCREEN_BITRATE);
    if (m_ssrcAudio > 0)
        m_pRtcpManager->registerLocalStream(m_ssrcAudio, RTCP_STREAM_CAMERA, 0);  // 音频不调码率

    // 注入到 UdpClientMediator（用于 sendData/transmitData 统计钩子 + RTCP 包路由）
    auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
    udp->setRtcpManager(m_pRtcpManager);

    // 启动 RTCP 定时器（3 秒间隔）
    m_pRtcpTimer = new QTimer(this);
    connect(m_pRtcpTimer, &QTimer::timeout, this, &Kernel::slot_rtcpTick);
    m_pRtcpTimer->start(RTCP_INTERVAL_MS);

    TRACE("RTCP manager started: cameraSsrc=%u screenSsrc=%u audioSsrc=%u",
          m_ssrcCamera, m_ssrcScreen, m_ssrcAudio);
}

void Kernel::cleanupRtcp()
{
    if (m_pRtcpTimer) {
        m_pRtcpTimer->stop();
        delete m_pRtcpTimer;
        m_pRtcpTimer = nullptr;
    }
    // 从 UdpClientMediator 移除 RTCP 管理器
    if (m_pUdpMediator) {
        auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
        udp->setRtcpManager(nullptr);
    }
    if (m_pRtcpManager) {
        delete m_pRtcpManager;
        m_pRtcpManager = nullptr;
    }
}

void Kernel::slot_rtcpTick()
{
    static int tickCount = 0;
    tickCount++;

    if (!m_pRtcpManager || !m_pUdpMediator || m_udpLocalPort == 0) {
        TRACE("RTCP_TICK #%d skipped: mgr=%p udp=%p port=%d",
              tickCount, m_pRtcpManager, m_pUdpMediator, m_udpLocalPort);
        return;
    }

    auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);

    // RTCP 发送回调：直接通过 UDP 发出
    RtcpSendFunc sendFunc = [udp](const unsigned char* data, int len) {
        udp->sendData(const_cast<char*>(reinterpret_cast<const char*>(data)), len, 0);
    };

    // 1. 发送 SR（每个本地 SSRC）
    m_pRtcpManager->sendAllSR(sendFunc);

    // 2. 发送 RR（每个远端 SSRC，用本地第一个 SSRC 作为 reporter）
    unsigned int reporterSsrc = m_ssrcAudio > 0 ? m_ssrcAudio
                              : (m_ssrcCamera > 0 ? m_ssrcCamera : m_ssrcScreen);
    m_pRtcpManager->sendAllRR(reporterSsrc, sendFunc);

    TRACE("RTCP_TICK #%d SR+RR sent (audioSsrc=%u camSsrc=%u screenSsrc=%u)",
          tickCount, m_ssrcAudio, m_ssrcCamera, m_ssrcScreen);

    // 3. AIMD 自适应：根据丢包率调整码率
    if (!m_pMeetingDlg) return;

    auto dec = m_pRtcpManager->checkAdaptation(0);
    if (dec.recommendedBitrate > 0 && dec.ssrc > 0) {
        TRACE("RTCP_ADAPT ssrc=%u newBitrate=%d kbps", dec.ssrc, dec.recommendedBitrate / 1000);
        if (dec.ssrc == m_ssrcCamera) {
            m_pMeetingDlg->setCameraBitrate(dec.recommendedBitrate);
            m_pRtcpManager->updateLocalBitrate(m_ssrcCamera, dec.recommendedBitrate);
        } else if (dec.ssrc == m_ssrcScreen) {
            m_pMeetingDlg->setScreenBitrate(dec.recommendedBitrate);
            m_pRtcpManager->updateLocalBitrate(m_ssrcScreen, dec.recommendedBitrate);
        }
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
    m_protocol[_DEF_CHAT_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealChatRq;
    m_protocol[_DEF_CHAT_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealChatRs;
    m_protocol[_DEF_OFFLINE_RQ - _DEF_PROTOCOL_BASE - 1] = & Kernel::dealOfflineRq;
    //会议相关协议
    m_protocol[_DEF_MEETING_CREATE_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingCreateRs;
    m_protocol[_DEF_MEETING_JOIN_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingJoinRs;
    m_protocol[_DEF_MEETING_JOIN_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingJoinNotify;
    m_protocol[_DEF_MEETING_EXIT_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingExitNotify;
    m_protocol[_DEF_MEETING_CHAT_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingChatNotify;
    m_protocol[_DEF_MEETING_MEMBER_INFO - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingMemberInfo;
    m_protocol[_DEF_MEETING_AUDIO_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingAudioNotify;
    m_protocol[_DEF_MEETING_VIDEO_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingVideoNotify;
    //会议管理协议
    m_protocol[_DEF_MEETING_KICK_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingKickNotify;
    m_protocol[_DEF_MEETING_MUTE_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingMuteNotify;
    m_protocol[_DEF_FORCE_LOGOUT_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealForceLogoutNotify;
    //好友相关协议
    m_protocol[_DEF_DELETE_FRIEND_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealDeleteFriendRs;
    m_protocol[_DEF_FRIEND_STATUS_NOTIFY - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealFriendStatusNotify;
    //好友请求列表
    m_protocol[_DEF_GET_FRIEND_REQUESTS_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealGetFriendRequestsRs;
    m_protocol[_DEF_FRIEND_REQUEST_ACTION_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealFriendRequestActionRs;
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
    qsrand(static_cast<uint>(QTime::currentTime().msecsSinceStartOfDay())
           + reinterpret_cast<uintptr_t>(this));
    return (static_cast<unsigned int>(qrand()) << 15) | (qrand() & 0x7FFF);
}

//处理注册回复
void Kernel::dealRegisterRs(char* data, int len, long from) {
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
void Kernel::dealLoginRs(char* data, int len, long from) {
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
        QSettings settings("WeMeet", "WeMeetClient");
        QString pass = m_pLoginDlg->getPass();
        // 检查是否已存在，更新或追加
        int size = settings.beginReadArray("recent_accounts");
        bool found = false;
        for (int i = 0; i < size; i++) {
            settings.setArrayIndex(i);
            if (settings.value("tel").toString() == m_myTel) {
                settings.setValue("pass", pass.toUtf8().toBase64());
                found = true;
                break;
            }
        }
        settings.endArray();
        if (!found) {
            settings.beginWriteArray("recent_accounts");
            settings.setArrayIndex(size);
            settings.setValue("tel", m_myTel);
            settings.setValue("pass", pass.toUtf8().toBase64());
            settings.endArray();
        }
        break;
    }
    case _DEF_TEL_NOT_EXISTS:
        QMessageBox::about(m_pLoginDlg, "提示", "账号不存在");
        break;
    case _DEF_PASSWORD_ERROR:
        QMessageBox::about(m_pLoginDlg, "提示", "密码错误");
        break;
    default:
        break;
    }
}
//处理用户信息
void Kernel::dealFriendInfo(char* data, int len, long from) {
    qDebug()<<__func__;
    //拆包
    _STRU_FRIEND_INFO* info = (_STRU_FRIEND_INFO*)data;
    qDebug() << "info->id:" << info->id << " m_myId:" << m_myId;  // 【添加调试
    //判断是自己的id还是朋友的id
    if(info->id == m_myId) {
        //设置自己信息
        m_pFriendList->setUserInfo(info->name, info->iconId, info->feeling);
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
            //TODO:创建一个好友, 就要创建聊天窗口

        }
    }
}
//处理添加好友回复
void Kernel::dealAddFriendRs(char *data, int len, long from) {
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

void Kernel::dealFriendRequestNotify(char *data, int len, long from) {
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
//处理聊天请求
void Kernel::dealChatRq(char* data, int len, long from) {

}
//处理聊天回复
void Kernel::dealChatRs(char* data, int len, long from) {

}
//处理下线请求
void Kernel::dealOfflineRq(char* data, int len, long from) {

}

void Kernel::slot_closeProcess() {
    qDebug()<<__func__;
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
        delete m_pMeetingDlg;
        m_pMeetingDlg = nullptr;
    }
    if(m_pUdpMediator) {
        m_pUdpMediator->closeNet();
        delete m_pUdpMediator;
        m_pUdpMediator = nullptr;
    }
    if(m_pMediator) {
        m_pMediator->closeNet();
        delete m_pMediator;
        m_pMediator = nullptr;
    }
    //关闭进程
    exit(0);
}

//登出公共清理：关闭会议/好友窗口 → 清好友数据 → 关闭网络 → 重建网络 → 显示登录窗
void Kernel::doLogoutCleanup()
{
    // 1. 清理会议窗口
    if (m_pMeetingDlg) {
        m_pMeetingDlg->hide();
        delete m_pMeetingDlg;
        m_pMeetingDlg = nullptr;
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
    resetLogCounters();
    // 5. 关闭 UDP 媒体传输
    if (m_pUdpMediator) {
        m_pUdpMediator->closeNet();
        m_udpLocalPort = 0;
        m_ssrcToUserId.clear();
    }
    // 6. 关闭并重建网络（服务端通过 TCP 断线自动感知退出）
    if (m_pMediator) {
        m_pMediator->closeNet();
        m_pMediator->openNet();
    }
}

void Kernel::slot_logout()
{
    doLogoutCleanup();
    if (m_pLoginDlg) {
        m_pLoginDlg->show();
    }
}

void Kernel::slot_switchAccount(QString tel)
{
    // 从本地存储读取对应密码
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

    if (pass.isEmpty()) {
        // 凭据丢失，退回普通登出
        doLogoutCleanup();
        if (m_pLoginDlg) m_pLoginDlg->show();
        return;
    }

    // 退出当前账号
    doLogoutCleanup();

    // 填入新账号信息并自动登录
    m_myTel = tel;
    if (m_pLoginDlg) {
        m_pLoginDlg->setLoginInfo(tel, pass);
    }
    slot_loginData(tel, pass);
}

void Kernel::slot_dealData(char *data, int len, long from)
{
    packType type = *(int*)data;
    // 仅对高频类型（音频/视频）抽样记录，避免日志爆炸
    m_dispCount++;
    bool isAV = (type == _DEF_MEETING_AUDIO_RQ || type == _DEF_MEETING_VIDEO_RQ);
    if (!isAV || m_dispCount <= 3 || m_dispCount % 100 == 0)
        TRACE("DISPATCH #%d type=%d len=%d isAV=%d", m_dispCount, type, len, isAV);

    int index = type - _DEF_PROTOCOL_BASE - 1;
    if(index >= 0 && index < _DEF_PROTOCOL_COUNT){
        PFUN pf = m_protocol[index];
        if(pf){
            (this->*pf)(data, len, from);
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
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

void Kernel::slot_loginData(QString tel, QString pass) {
    m_myTel = tel;  // 记住当前手机号（切换账号时保存用）
    _STRU_LOGIN_RQ rq;
    strcpy_s(rq.tel, sizeof(rq.tel), tel.toStdString().c_str());
    strcpy_s(rq.pass, sizeof(rq.pass), pass.toStdString().c_str());
    //发送给服务端
    bool ok = m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
    qDebug() << "sendData returned:" << ok;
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
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

//处理创建会议回复
void Kernel::dealMeetingCreateRs(char* data, int len, long from) {
    qDebug()<<__func__;
    _STRU_MEETING_CREATE_RS* rs = (_STRU_MEETING_CREATE_RS*)data;
    if (rs->result == 0) {
        m_currentMeetingId = rs->meetingId;
        resetLogCounters();  // 新会议开始，重置所有日志计数器
        initRtcpManager();   // 启动 RTCP 自适应码率
        m_pFriendList->addMeetingHistory(QString::number(rs->meetingId));
        Q_EMIT sig_showMeetingDialog(rs->meetingId, true);
    } else {
        QMessageBox::about(m_pFriendList, "提示", "创建会议失败");
    }
}

//处理加入会议回复
void Kernel::dealMeetingJoinRs(char* data, int len, long from) {
    qDebug()<<__func__;
    _STRU_MEETING_JOIN_RS* rs = (_STRU_MEETING_JOIN_RS*)data;
    if (rs->result == 0) {
        m_currentMeetingId = rs->meetingId;
        resetLogCounters();  // 加入新会议，重置所有日志计数器
        initRtcpManager();   // 启动 RTCP 自适应码率
        m_pFriendList->addMeetingHistory(QString::number(rs->meetingId));
        Q_EMIT sig_showMeetingDialog(rs->meetingId, rs->isCreator != 0);
    } else if (rs->result == 1) {
        m_pFriendList->updateMeetingStatus(QString::number(rs->meetingId), false);
        QMessageBox::about(m_pFriendList, "提示", "会议不存在");
    } else if (rs->result == 2) {
        m_pFriendList->updateMeetingStatus(QString::number(rs->meetingId), false);
        QMessageBox::about(m_pFriendList, "提示", "会议已结束");
    }
}

//处理新成员加入通知
void Kernel::dealMeetingJoinNotify(char* data, int len, long from) {
    Q_UNUSED(len); Q_UNUSED(from);
    _STRU_MEETING_JOIN_NOTIFY* notify = (_STRU_MEETING_JOIN_NOTIFY*)data;
    TRACE("JOIN_NOTIFY userId=%d userName=%s dlg=%d", notify->userId, notify->userName, (m_pMeetingDlg!=nullptr));
    if (m_pMeetingDlg) {
        m_pMeetingDlg->addMember(notify->userId, notify->userName, notify->isCreator != 0);
        m_pMeetingDlg->appendSystemMsg(QString("%1 加入了会议").arg(notify->userName));
        // 新成员加入 → 强制发送 IDR 关键帧（含 SPS/PPS），让新成员即刻解码出画面
        m_pMeetingDlg->requestCameraKeyFrame();
        m_pMeetingDlg->requestScreenKeyFrame();
    }

    // 注册远端 RTP 流回调
    if (m_pUdpMediator && m_pMeetingDlg && notify->ssrcAudio) {
        auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);

        // 映射 SSRC → userId
        m_ssrcToUserId[notify->ssrcAudio]  = notify->userId;
        m_ssrcToUserId[notify->ssrcCamera] = notify->userId;
        m_ssrcToUserId[notify->ssrcScreen] = notify->userId;

        // 音频回调：PCM→AudioWrite（带采集时间戳）
        auto audioCb = [this](unsigned int /*ssrc*/, const QByteArray& payload, qint64 captureMs) {
            if (m_pMeetingDlg && m_pMeetingDlg->getAudioWrite()) {
                m_pMeetingDlg->getAudioWrite()->slot_net_rx_ts(
                    payload.constData(), payload.size(), captureMs);
            }
        };
        udp->registerSsrc(notify->ssrcAudio, audioCb, nullptr);

        // 摄像头视频回调：H.264→VideoDecoder（带采集时间戳）
        if (notify->ssrcCamera) {
            auto camCb = [this](unsigned int /*ssrc*/, const QByteArray& payload, qint64 captureMs) {
                if (m_pMeetingDlg) {
                    VideoDecoder* dec = m_pMeetingDlg->getVideoDecoder();
                    if (dec) {
                        QByteArray pkt(payload);
                        QMetaObject::invokeMethod(dec, "slot_decodePacketTs",
                            Qt::QueuedConnection, Q_ARG(QByteArray, pkt), Q_ARG(qint64, captureMs));
                    }
                }
            };
            udp->registerSsrc(notify->ssrcCamera, nullptr, camCb);
        }

        // 屏幕共享视频回调
        if (notify->ssrcScreen) {
            auto screenCb = [this](unsigned int /*ssrc*/, const QByteArray& payload, qint64 captureMs) {
                if (m_pMeetingDlg) {
                    VideoDecoder* dec = m_pMeetingDlg->getVideoDecoderScreen();
                    if (dec) {
                        QByteArray pkt(payload);
                        QMetaObject::invokeMethod(dec, "slot_decodePacketTs",
                            Qt::QueuedConnection, Q_ARG(QByteArray, pkt), Q_ARG(qint64, captureMs));
                    }
                }
            };
            udp->registerSsrc(notify->ssrcScreen, nullptr, screenCb);
        }
    }
}

//处理成员退出通知
void Kernel::dealMeetingExitNotify(char* data, int len, long from) {
    qDebug()<<__func__;
    _STRU_MEETING_EXIT_NOTIFY* notify = (_STRU_MEETING_EXIT_NOTIFY*)data;
    if (!m_pMeetingDlg) return;
    if (notify->isMeetingEnd) {
        m_pMeetingDlg->appendSystemMsg(QString::fromUtf8("主持人已结束会议"));
        m_pMeetingDlg->hide();
        m_pMeetingDlg->deleteLater();
        m_pMeetingDlg = nullptr;
        m_pFriendList->updateMeetingStatus(QString::number(notify->meetingId), false);
        m_currentMeetingId = 0;
        cleanupRtcp();
        m_sessionClockStarted = false;  // 音视频同步：重置时钟
    } else {
        m_pMeetingDlg->removeMember(notify->userId);
        m_pMeetingDlg->appendSystemMsg(QString("%1 离开了会议").arg(notify->userName));
        // 清理远端 RTP 流
        if (m_pUdpMediator && notify->userId > 0) {
            auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
            for (auto it = m_ssrcToUserId.begin(); it != m_ssrcToUserId.end(); ) {
                if (it->second == notify->userId) {
                    // 同时清理 RTCP 远端统计
                    if (m_pRtcpManager) m_pRtcpManager->unregisterRemoteStream(it->first);
                    udp->unregisterSsrc(it->first);
                    it = m_ssrcToUserId.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
}

//处理会议聊天通知
void Kernel::dealMeetingChatNotify(char* data, int len, long from) {
    Q_UNUSED(len); Q_UNUSED(from);
    _STRU_MEETING_CHAT_NOTIFY* notify = (_STRU_MEETING_CHAT_NOTIFY*)data;
    TRACE("CHAT_NOTIFY userId=%d userName=%s content=%s dlg=%d", notify->userId, notify->userName, notify->content, (m_pMeetingDlg!=nullptr));
    QFile f(QString("C:\\temp\\chat_debug_%1.log").arg(QCoreApplication::applicationPid()));
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        QTextStream s(&f);
        s << QDateTime::currentDateTime().toString("hh:mm:ss.zzz")
          << " RECV_NOTIFY user=" << notify->userId
          << " content=" << notify->content << "\n";
        f.close();
    }
    if (m_pMeetingDlg) {
        m_pMeetingDlg->appendChatMsg(notify->userId, notify->userName, notify->content);
    }
}

//处理会议成员信息
void Kernel::dealMeetingMemberInfo(char* data, int len, long from) {
    Q_UNUSED(len); Q_UNUSED(from);
    _STRU_MEETING_MEMBER_INFO* info = (_STRU_MEETING_MEMBER_INFO*)data;
    TRACE("MEMBER_INFO userId=%d userName=%s isCreator=%d ssrcAudio=%u dlg=%d",
          info->userId, info->userName, info->isCreator, info->ssrcAudio, (m_pMeetingDlg!=nullptr));
    if (m_pMeetingDlg) {
        m_pMeetingDlg->addMember(info->userId, info->userName, info->isCreator != 0);
    }
    // 注册远端成员的 RTP SSRC 回调（新加入者通过 MEMBER_INFO 获知已有成员）
    if (m_pUdpMediator && info->ssrcAudio && info->userId != m_myId) {
        auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
        m_ssrcToUserId[info->ssrcAudio]  = info->userId;
        m_ssrcToUserId[info->ssrcCamera] = info->userId;
        m_ssrcToUserId[info->ssrcScreen] = info->userId;

        auto audioCb = [this](unsigned int, const QByteArray& payload, qint64 captureMs) {
            if (m_pMeetingDlg && m_pMeetingDlg->getAudioWrite()) {
                m_pMeetingDlg->getAudioWrite()->slot_net_rx_ts(
                    payload.constData(), payload.size(), captureMs);
            }
        };
        udp->registerSsrc(info->ssrcAudio, audioCb, nullptr);

        if (info->ssrcCamera) {
            auto camCb = [this](unsigned int, const QByteArray& payload, qint64 captureMs) {
                if (m_pMeetingDlg) {
                    VideoDecoder* dec = m_pMeetingDlg->getVideoDecoder();
                    if (dec) {
                        QByteArray pkt(payload);
                        QMetaObject::invokeMethod(dec, "slot_decodePacketTs",
                            Qt::QueuedConnection, Q_ARG(QByteArray, pkt), Q_ARG(qint64, captureMs));
                    }
                }
            };
            udp->registerSsrc(info->ssrcCamera, nullptr, camCb);
        }
        if (info->ssrcScreen) {
            auto screenCb = [this](unsigned int, const QByteArray& payload, qint64 captureMs) {
                if (m_pMeetingDlg) {
                    VideoDecoder* dec = m_pMeetingDlg->getVideoDecoderScreen();
                    if (dec) {
                        QByteArray pkt(payload);
                        QMetaObject::invokeMethod(dec, "slot_decodePacketTs",
                            Qt::QueuedConnection, Q_ARG(QByteArray, pkt), Q_ARG(qint64, captureMs));
                    }
                }
            };
            udp->registerSsrc(info->ssrcScreen, nullptr, screenCb);
        }
        TRACE("MEMBER_INFO SSRC registered: audio=%u cam=%u screen=%u userId=%d",
              info->ssrcAudio, info->ssrcCamera, info->ssrcScreen, info->userId);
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

    // 启动 UDP RTP 传输
    if (m_pUdpMediator && !m_udpLocalPort) {
        auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
        udp->setServerAddr(_DEF_SERVER_IP, 8081);
        if (udp->openNet()) {
            m_udpLocalPort = udp->localPort();
        } else {
            qDebug() << "[Kernel] UDP openNet failed, audio/video will use TCP fallback";
        }
    }

    _STRU_MEETING_CREATE_RQ rq;
    rq.userId = m_myId;
    strcpy(rq.userName, m_name.toStdString().c_str());
    rq.udpPort = m_udpLocalPort;
    rq.ssrcAudio = m_ssrcAudio;
    rq.ssrcCamera = m_ssrcCamera;
    rq.ssrcScreen = m_ssrcScreen;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

//加入会议
void Kernel::slot_meetingJoin() {
    qDebug()<<__func__;
    if (m_currentMeetingId != 0 && m_pMeetingDlg) {
        QMessageBox::about(m_pFriendList, "提示", "已在会议中，请先退出当前会议");
        return;
    }
    m_currentMeetingId = 0;

    // 启动 UDP RTP 传输
    if (m_pUdpMediator && !m_udpLocalPort) {
        auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
        udp->setServerAddr(_DEF_SERVER_IP, 8081);
        if (udp->openNet()) {
            m_udpLocalPort = udp->localPort();
        } else {
            qDebug() << "[Kernel] UDP openNet failed, audio/video will use TCP fallback";
        }
    }

    bool ok;
    int meetingCode = QInputDialog::getInt(m_pFriendList,
        "加入会议", "请输入9位会议号：", 0, 100000000, 999999999, 1, &ok);
    if (!ok) {
        return;
    }
    _STRU_MEETING_JOIN_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = meetingCode;
    strcpy(rq.userName, m_name.toStdString().c_str());
    // 携带 UDP 信息
    rq.udpPort = m_udpLocalPort;
    rq.ssrcAudio = m_ssrcAudio;
    rq.ssrcCamera = m_ssrcCamera;
    rq.ssrcScreen = m_ssrcScreen;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

//从历史记录加入会议（无需弹输入框）
void Kernel::slot_meetingJoinHistory(QString meetingId) {
    qDebug()<<__func__;
    if (m_currentMeetingId != 0 && !m_pMeetingDlg) {
        m_currentMeetingId = 0;
    }
    if (m_currentMeetingId != 0) {
        QMessageBox::about(m_pFriendList, "提示", "已在会议中，请先退出当前会议");
        return;
    }
    // 启动 UDP RTP 传输
    if (m_pUdpMediator && !m_udpLocalPort) {
        auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
        udp->setServerAddr(_DEF_SERVER_IP, 8081);
        if (udp->openNet()) {
            m_udpLocalPort = udp->localPort();
        } else {
            qDebug() << "[Kernel] UDP openNet failed, audio/video will use TCP fallback";
        }
    }

    bool ok;
    int meetingCode = meetingId.toInt(&ok);
    if (!ok) {
        return;
    }
    _STRU_MEETING_JOIN_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = meetingCode;
    strcpy(rq.userName, m_name.toStdString().c_str());
    // 携带 UDP 信息
    rq.udpPort = m_udpLocalPort;
    rq.ssrcAudio = m_ssrcAudio;
    rq.ssrcCamera = m_ssrcCamera;
    rq.ssrcScreen = m_ssrcScreen;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

//退出会议
void Kernel::slot_meetingExit() {
    qDebug()<<__func__;
    if (m_currentMeetingId == 0) return;
    _STRU_MEETING_EXIT_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = m_currentMeetingId;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
    if (m_pMeetingDlg) {
        m_pMeetingDlg->hide();
        m_pMeetingDlg->deleteLater();
        m_pMeetingDlg = nullptr;
    }
    m_currentMeetingId = 0;
    // 清理 RTP/RTCP 状态
    cleanupRtcp();
    m_ssrcToUserId.clear();
    m_sessionClockStarted = false;  // 音视频同步：重置时钟
}

//结束会议（仅主持人）
void Kernel::slot_meetingEnd() {
    qDebug()<<__func__;
    if (m_currentMeetingId == 0) return;
    _STRU_MEETING_EXIT_RQ rq;
    rq.type = _DEF_MEETING_END_RQ;
    rq.userId = m_myId;
    rq.meetingId = m_currentMeetingId;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
    cleanupRtcp();
    m_sessionClockStarted = false;  // 音视频同步：重置时钟
}

//发送会议聊天
void Kernel::slot_meetingChat(QString content) {
    qDebug()<<__func__;
    QFile f(QString("C:\\temp\\chat_debug_%1.log").arg(QCoreApplication::applicationPid()));
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        QTextStream s(&f);
        s << QDateTime::currentDateTime().toString("hh:mm:ss.zzz")
          << " SEND_CHAT content=" << content << "\n";
        f.close();
    }
    if (m_currentMeetingId == 0) return;
    _STRU_MEETING_CHAT_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = m_currentMeetingId;
    strcpy(rq.content, content.toStdString().c_str());
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

//发送会议音频
void Kernel::slot_meetingAudio(const char* data, int len) {
    if (m_currentMeetingId == 0 || !data || len <= 0) return;

    // 优先走 UDP RTP
    if (m_pUdpMediator && m_udpLocalPort > 0) {
        auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
        static unsigned short audioSeq = 0;
        // 音视频同步：从采集时间戳计算 RTP ts（48000Hz 时钟）
        qint64 captureMs = m_pMeetingDlg ? m_pMeetingDlg->audioCaptureMs() : 0;
        unsigned int audioTs = static_cast<unsigned int>(captureMs * 48);

        QList<QByteArray> pkts = RtpPacketer::pack(
            reinterpret_cast<const unsigned char*>(data), len,
            m_ssrcAudio, PT_OPUS,
            audioSeq, audioTs);

        for (const auto& pkt : pkts) {
            udp->sendData(const_cast<char*>(pkt.constData()), pkt.size(), 0);
        }
        return;
    }

    // 降级：走 TCP（保留旧逻辑）
    _STRU_MEETING_AUDIO_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = m_currentMeetingId;
    rq.dataLen = len;
    if (len > (int)sizeof(rq.data)) return;
    memcpy(rq.data, data, len);
    int sendLen = (int)(sizeof(rq) - sizeof(rq.data) + len);
    m_pMediator->sendData((char*)&rq, sendLen, 0);
}

//处理会议音频接收
void Kernel::dealMeetingAudioNotify(char* data, int len, long from) {
    Q_UNUSED(from);
    _STRU_MEETING_AUDIO_RQ* rq = (_STRU_MEETING_AUDIO_RQ*)data;
    m_audioRecvCount++;
    if (m_pMeetingDlg && m_pMeetingDlg->getAudioWrite() && rq->dataLen > 0) {
        m_pMeetingDlg->getAudioWrite()->slot_net_rx(rq->data, rq->dataLen);
    }
}

//发送会议视频
void Kernel::slot_meetingVideo(QByteArray data, int videoSource)
{
    if (m_currentMeetingId == 0) return;

    // 空帧：通知远端停止显示该视频流（通过 TCP 发送，接收端 dealMeetingVideoNotify 处理 dataLen==0）
    if (data.isEmpty()) {
        _STRU_MEETING_VIDEO_RQ rq;
        memset(&rq, 0, sizeof(rq));
        rq.type = _DEF_MEETING_VIDEO_RQ;
        rq.userId = m_myId;
        rq.meetingId = m_currentMeetingId;
        rq.dataLen = 0;
        rq.codec = 1;
        rq.videoSource = videoSource;
        m_pMediator->sendData((char*)&rq, sizeof(rq) - sizeof(rq.data), 0);
        return;
    }

    // 选择 SSRC 和 PT
    unsigned int ssrc = (videoSource == STREAM_SCREEN) ? m_ssrcScreen : m_ssrcCamera;
    unsigned char pt = (videoSource == STREAM_SCREEN) ? PT_SCREEN : PT_H264;

    // 优先走 UDP RTP
    if (m_pUdpMediator && m_udpLocalPort > 0) {
        auto* udp = static_cast<UdpClientMediator*>(m_pUdpMediator);
        static unsigned short camSeq = 0, screenSeq = 0;
        unsigned short& seq = (videoSource == STREAM_SCREEN) ? screenSeq : camSeq;
        // 音视频同步：从采集时间戳计算 RTP ts（90000Hz 时钟）
        qint64 captureMs = m_pMeetingDlg
            ? (videoSource == STREAM_SCREEN
                ? m_pMeetingDlg->screenCaptureMs()
                : m_pMeetingDlg->cameraCaptureMs())
            : 0;
        unsigned int ts = static_cast<unsigned int>(captureMs * 90);

        QList<QByteArray> pkts = RtpPacketer::pack(
            reinterpret_cast<const unsigned char*>(data.constData()), data.size(),
            ssrc, pt, seq, ts);

        for (const auto& pkt : pkts) {
            udp->sendData(const_cast<char*>(pkt.constData()), pkt.size(), 0);
        }
        return;
    }

    // 降级：走 TCP
    int len = data.size();
    int headerSize = sizeof(_STRU_MEETING_VIDEO_RQ) - sizeof(_STRU_MEETING_VIDEO_RQ().data);
    int sendLen = headerSize + len;
    std::vector<char> buf(sendLen);
    _STRU_MEETING_VIDEO_RQ* rq = reinterpret_cast<_STRU_MEETING_VIDEO_RQ*>(buf.data());
    rq->type = _DEF_MEETING_VIDEO_RQ;
    rq->userId = m_myId;
    rq->meetingId = m_currentMeetingId;
    rq->dataLen = len;
    rq->codec = 1;
    rq->videoSource = videoSource;
    memcpy(rq->data, data.constData(), len);
    m_pMediator->sendData(buf.data(), sendLen, 0);
}

//处理会议视频接收（根据 videoSource 分流到不同解码器）
void Kernel::dealMeetingVideoNotify(char* data, int len, long from)
{
    Q_UNUSED(from);
    _STRU_MEETING_VIDEO_RQ* rq = (_STRU_MEETING_VIDEO_RQ*)data;
    if (!m_pMeetingDlg) return;
    m_videoRecvCount++;
    // 空帧：根据 StreamType 清空对应画面
    if (rq->dataLen == 0) {
        if (rq->videoSource == STREAM_SCREEN) {
            m_pMeetingDlg->clearRemoteScreenVideo();
        } else {
            m_pMeetingDlg->clearRemoteVideo();
        }
        return;
    }
    // 仅处理 H.264 编码帧
    if (rq->codec != 1) {
        m_videoSkipCount++;
        return;
    }
    // 根据 VideoStreamType 分轨：STREAM_SCREEN→辅流解码器, STREAM_CAMERA→主流解码器
    VideoDecoder* decoder = (rq->videoSource == STREAM_SCREEN)
        ? m_pMeetingDlg->getVideoDecoderScreen()
        : m_pMeetingDlg->getVideoDecoder();
    if (decoder) {
        QByteArray packetData(rq->data, rq->dataLen);
        QMetaObject::invokeMethod(decoder, "slot_decodePacket", Qt::QueuedConnection,
                                  Q_ARG(QByteArray, packetData));
    }
}

//处理删除好友回复
void Kernel::dealDeleteFriendRs(char* data, int len, long from) {
    Q_UNUSED(len);
    Q_UNUSED(from);
    qDebug()<<__func__;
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
void Kernel::dealFriendStatusNotify(char* data, int len, long from) {
    Q_UNUSED(len);
    Q_UNUSED(from);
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
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

//拉取离线好友请求
void Kernel::slot_fetchPendingRequests() {
    qDebug() << __func__;
    _STRU_GET_FRIEND_REQUESTS_RQ rq;
    rq.userId = m_myId;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

//处理获取好友请求列表回复
void Kernel::dealGetFriendRequestsRs(char* data, int len, long from) {
    Q_UNUSED(len);
    Q_UNUSED(from);
    qDebug() << __func__;
    _STRU_GET_FRIEND_REQUESTS_RS* rs = (_STRU_GET_FRIEND_REQUESTS_RS*)data;
    m_pendingRequests.clear();
    for (int i = 0; i < rs->count; ++i) {
        m_pendingRequests.append(rs->items[i]);
    }
    Q_EMIT sig_friendRequestCountChanged(m_pendingRequests.size());
}

//处理好友请求操作回复
void Kernel::dealFriendRequestActionRs(char* data, int len, long from) {
    Q_UNUSED(len);
    Q_UNUSED(from);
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
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

//拒绝好友请求
void Kernel::slot_refuseFriendRequest(int requestId) {
    qDebug() << __func__ << requestId;
    _STRU_FRIEND_REQUEST_ACTION_RQ rq;
    rq.userId = m_myId;
    rq.requestId = requestId;
    rq.action = _DEF_REQUEST_REFUSE_ACTION;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

// ---- 会议管理：踢人 ----
void Kernel::slot_kickMember(int meetingId, int targetUserId) {
    qDebug() << __func__ << "meeting=" << meetingId << "target=" << targetUserId;
    _STRU_MEETING_KICK_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = meetingId;
    rq.targetUserId = targetUserId;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

// ---- 会议管理：禁言/解除禁言 ----
void Kernel::slot_muteMember(int meetingId, int targetUserId, int isMuted) {
    qDebug() << __func__ << "meeting=" << meetingId << "target=" << targetUserId << "muted=" << isMuted;
    _STRU_MEETING_MUTE_RQ rq;
    rq.userId = m_myId;
    rq.meetingId = meetingId;
    rq.targetUserId = targetUserId;
    rq.isMuted = isMuted;
    m_pMediator->sendData((char*)&rq, sizeof(rq), 0);
}

// ---- 处理被踢通知 ----
void Kernel::dealMeetingKickNotify(char* data, int len, long from) {
    Q_UNUSED(len); Q_UNUSED(from);
    _STRU_MEETING_KICK_NOTIFY* notify = (_STRU_MEETING_KICK_NOTIFY*)data;
    Q_UNUSED(notify);
    qDebug() << __func__ << "meetingId=" << notify->meetingId;
    if (m_pMeetingDlg) {
        m_pMeetingDlg->hide();
        m_pMeetingDlg->deleteLater();
        m_pMeetingDlg = nullptr;
        m_currentMeetingId = 0;
        // 注意：不调 updateMeetingStatus(false)，会议仍在进行中（主持人还在）
        QMessageBox::about(m_pFriendList, "提示", "你已被主持人移出会议");
    }
}

// ---- 处理禁言通知 ----
void Kernel::dealMeetingMuteNotify(char* data, int len, long from) {
    Q_UNUSED(len); Q_UNUSED(from);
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
void Kernel::dealForceLogoutNotify(char* data, int len, long from) {
    Q_UNUSED(data); Q_UNUSED(len); Q_UNUSED(from);
    TRACE("FORCE_LOGOUT_NOTIFY received, returning to login");
    // 用 singleShot 延迟执行：避免在协议分发回调中嵌套事件循环导致崩溃
    QTimer::singleShot(0, this, [this]() {
        QMessageBox::about(m_pFriendList, "提示", "您的账号已在其他设备登录，您已被强制下线");
        slot_logout();
    });
}
