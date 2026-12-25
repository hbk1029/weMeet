#include "control/meeting_manager.h"
#include "common/trace_log.h"
#include "media/media_session.h"
#include "network/rtcp/rtcp_manager.h"
#include "network/rtp/rtp_session.h"
#include "network/rtp/rtp_packeter.h"
#include "network/rtp/rtp_nack.h"
#include "network/tcp_client.h"
#include "network/udp_client.h"
#include "ui/friend_list.h"
#include "ui/meeting_dialog.h"
#include <QDebug>
#include <QMessageBox>
#include <QRandomGenerator>
#include <QTimer>
#include <QtEndian>
#include <cstdio>
#include <cstring>

namespace {

constexpr int HEARTBEAT_MS    = 5000;  // 会议心跳间隔（ms）
constexpr int HEARTBEAT_LIMIT = 3;     // 连续未收到 PONG 达 3 次触发重连

template <size_t N>
QString safeQString(const char (&buf)[N])
{
    return QString::fromUtf8(buf, static_cast<int>(strnlen(buf, N)));
}

} // namespace

MeetingManager::MeetingManager(TcpClient& tcpClient, FriendList& friendList,
                               const QString& serverIp, unsigned short serverUdpPort,
                               QObject* parent)
    : QObject(parent)
    , m_tcpClient(tcpClient)
    , m_friendList(friendList)
    , m_serverIp(serverIp)
    , m_serverUdpPort(serverUdpPort)
    , m_udpClient(std::make_unique<UdpClient>())
    , m_rtpSession(std::make_unique<RtpSession>(*m_udpClient))
{
    // 本端 5 路固定 SSRC：音频为基址，+1/+2 摄像头低/高，+3/+4 屏幕低/高
    const unsigned int baseSsrc = QRandomGenerator::global()->bounded(1u, 0x3FFFFFFBu);
    m_localSsrcs.audio      = baseSsrc;
    m_localSsrcs.cameraLow  = baseSsrc + 1;
    m_localSsrcs.cameraHigh = baseSsrc + 2;
    m_localSsrcs.screenLow  = baseSsrc + 3;
    m_localSsrcs.screenHigh = baseSsrc + 4;

    connect(&m_friendList, &FriendList::sig_meetingCreate,
            this, &MeetingManager::slot_createMeeting);
    connect(&m_friendList, &FriendList::sig_meetingJoinHistory,
            this, &MeetingManager::slot_joinMeeting);
}

MeetingManager::~MeetingManager()
{
    stop();
}

// =========================================================================
// 1. 生命周期与窗口查询
// =========================================================================

bool MeetingManager::onLogin(int userId, const QString& userName)
{
    m_myId   = userId;
    m_myName = userName;

    // 会议中断线重连：重新登录成功后自动补发重新入会，不切回好友列表
    if (m_isRejoining && m_meetingId != 0) {
        openUdp();
        sendJoinRequest(m_meetingId);
        return true;
    }
    m_isRejoining = false;
    return false;
}

void MeetingManager::onLogout()
{
    sendExitRequest();
    clearMeeting();
    if (m_udpClient) {
        m_udpClient->stop();
    }
    m_myId = 0;
    m_myName.clear();
}

void MeetingManager::onTcpDisconnected()
{
    if (m_heartbeatTimer) {
        m_heartbeatTimer->stop();
    }
    if (m_meetingId != 0) {
        TRACE("TCP_DISCONNECTED: preserving meeting state (id=%d)", m_meetingId);
        m_isRejoining = true;
    }
}

void MeetingManager::stop()
{
    sendExitRequest();
    stopMeetingMedia();
    if (m_meetingDlg) {
        m_meetingDlg->disconnect();
        m_meetingDlg->hide();
        delete m_meetingDlg;
        m_meetingDlg = nullptr;
    }

    // 严格按依赖逆序释放：先 RtpSession 再 UdpClient
    m_rtpNack.reset();
    m_rtcpManager.reset();
    m_rtpSession.reset();
    if (m_udpClient) {
        m_udpClient->stop();
        m_udpClient.reset();
    }
}

QWidget* MeetingManager::meetingWindow() const
{
    return m_meetingDlg;
}

// =========================================================================
// 2. 处理服务端消息
// =========================================================================

// ---- 房间进出 ----

void MeetingManager::handleCreateResult(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_CREATE_RS))) return;
    const auto* rs = reinterpret_cast<const _STRU_MEETING_CREATE_RS*>(data);
    if (rs->result == _DEF_MEETING_CREATE_SUCCESS) {
        enterMeeting(rs->meetingId, true);
    } else {
        QMessageBox::warning(&m_friendList, QString::fromUtf8("提示"),
                             QString::fromUtf8("创建会议失败"));
    }
}

void MeetingManager::handleJoinResult(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_JOIN_RS))) return;
    const auto* rs = reinterpret_cast<const _STRU_MEETING_JOIN_RS*>(data);
    switch (rs->result) {
    case _DEF_MEETING_JOIN_SUCCESS:
        enterMeeting(rs->meetingId, rs->isCreator != 0);
        break;
    case _DEF_MEETING_NOT_EXISTS:
        m_friendList.updateMeetingStatus(QString::number(rs->meetingId), false);
        clearMeeting();
        m_friendList.show();
        m_friendList.raise();
        QMessageBox::warning(&m_friendList, QString::fromUtf8("提示"),
                             QString::fromUtf8("会议不存在"));
        break;
    case _DEF_MEETING_ENDED:
        m_friendList.updateMeetingStatus(QString::number(rs->meetingId), false);
        clearMeeting();
        m_friendList.show();
        m_friendList.raise();
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"),
                                 QString::fromUtf8("会议已结束"));
        break;
    default:
        break;
    }
}

// ---- 成员变更 ----

void MeetingManager::handleMemberInfo(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_MEMBER_INFO))) return;
    const auto* info = reinterpret_cast<const _STRU_MEETING_MEMBER_INFO*>(data);
    const QString userName = safeQString(info->userName);

    TRACE("MEMBER_INFO userId=%d userName=%s isCreator=%d ssrcAudio=%u dlg=%d",
          info->userId, userName.toUtf8().constData(), info->isCreator,
          info->ssrcAudio, m_meetingDlg != nullptr);

    if (m_meetingDlg) {
        m_meetingDlg->addMember(info->userId, userName, info->isCreator != 0);
    }
    if (info->userId != m_myId) {
        addRemoteMember(info->userId, userName, info->ssrcAudio,
                        info->ssrcCameraLow, info->ssrcCameraHigh,
                        info->ssrcScreenLow, info->ssrcScreenHigh);
    }
}

void MeetingManager::handleMemberJoined(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_JOIN_NOTIFY))) return;
    const auto* notify = reinterpret_cast<const _STRU_MEETING_JOIN_NOTIFY*>(data);
    const QString userName = safeQString(notify->userName);

    TRACE("JOIN_NOTIFY userId=%d userName=%s dlg=%d",
          notify->userId, userName.toUtf8().constData(), m_meetingDlg != nullptr);

    if (m_meetingDlg) {
        m_meetingDlg->addMember(notify->userId, userName, notify->isCreator != 0);
        m_meetingDlg->appendSystemMsg(QString::fromUtf8("%1 加入了会议").arg(userName));
    }
    if (m_mediaSession) {
        // 新成员加入时主动补发关键帧，让对方即刻解码出画面
        m_mediaSession->requestKeyFrame(STREAM_CAMERA);
        m_mediaSession->requestKeyFrame(STREAM_SCREEN);
    }

    addRemoteMember(notify->userId, userName, notify->ssrcAudio,
                    notify->ssrcCameraLow, notify->ssrcCameraHigh,
                    notify->ssrcScreenLow, notify->ssrcScreenHigh);
}

void MeetingManager::handleMemberLeft(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_EXIT_NOTIFY))) return;
    const auto* notify = reinterpret_cast<const _STRU_MEETING_EXIT_NOTIFY*>(data);

    if (notify->isMeetingEnd) {
        m_friendList.updateMeetingStatus(QString::number(notify->meetingId), false);
        if (m_meetingDlg) {
            clearMeeting();
            m_friendList.show();
            m_friendList.raise();
            QTimer::singleShot(0, this, [this]() {
                QMessageBox::information(&m_friendList, QString::fromUtf8("提示"),
                                         QString::fromUtf8("主持人已结束会议"));
            });
        }
        return;
    }

    if (!m_meetingDlg) return;
    if (m_mediaSession) {
        m_mediaSession->removeMember(notify->userId);
    }
    m_meetingDlg->removeMember(notify->userId);
    m_meetingDlg->appendSystemMsg(
        QString::fromUtf8("%1 离开了会议").arg(safeQString(notify->userName)));
    removeRemoteMember(notify->userId);
}

// ---- 会内聊天与管控 ----

void MeetingManager::handleChatMessage(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_CHAT_NOTIFY))) return;
    const auto* notify = reinterpret_cast<const _STRU_MEETING_CHAT_NOTIFY*>(data);
    if (m_meetingDlg) {
        m_meetingDlg->appendChatMsg(safeQString(notify->userName), safeQString(notify->content));
    }
}

void MeetingManager::handleKicked(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_KICK_NOTIFY))) return;
    if (!m_meetingDlg) return;

    clearMeeting();
    m_friendList.show();
    m_friendList.raise();
    QTimer::singleShot(0, this, [this]() {
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"),
                                 QString::fromUtf8("你已被主持人移出会议"));
    });
}

void MeetingManager::handleMuted(const char* data, int len)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_MUTE_NOTIFY))) return;
    const auto* notify = reinterpret_cast<const _STRU_MEETING_MUTE_NOTIFY*>(data);

    TRACE("MUTE_NOTIFY meetingId=%d userId=%d isMuted=%d myId=%d dlg=%d",
          notify->meetingId, notify->userId, notify->isMuted, m_myId, m_meetingDlg != nullptr);

    if (!m_meetingDlg) return;
    const bool muted = (notify->isMuted != 0);
    m_meetingDlg->setMemberMuted(notify->userId, muted);
    if (notify->userId == m_myId) {
        if (m_mediaSession) m_mediaSession->setMutedByHost(muted);
        m_meetingDlg->setMutedByHost(muted);
    }
}

// ---- 媒体控制信令 ----

void MeetingManager::handleStopVideo(const char* data, int len)
{
    if (!m_mediaSession || len < static_cast<int>(sizeof(_STRU_MEETING_VIDEO_STOP_NOTIFY))) return;
    const auto* notify = reinterpret_cast<const _STRU_MEETING_VIDEO_STOP_NOTIFY*>(data);
    const StreamType type = (notify->videoSource == STREAM_SCREEN) ? STREAM_SCREEN : STREAM_CAMERA;
    m_mediaSession->clearRemoteVideo(notify->userId, type);
}

void MeetingManager::handleKeyFrame(const char* data, int len)
{
    if (!m_mediaSession || len < static_cast<int>(sizeof(_STRU_MEETING_IDR_REQUEST))) return;
    const auto* req = reinterpret_cast<const _STRU_MEETING_IDR_REQUEST*>(data);
    if (req->videoSource == STREAM_CAMERA) {
        TRACE("IDR_REQ_RECV targetUserId=%d videoSource=camera", req->targetUserId);
        m_mediaSession->requestKeyFrame(STREAM_CAMERA);
    } else if (req->videoSource == STREAM_SCREEN) {
        TRACE("IDR_REQ_RECV targetUserId=%d videoSource=screen", req->targetUserId);
        m_mediaSession->requestKeyFrame(STREAM_SCREEN);
    }
}

void MeetingManager::handleNack(const char* data, int len)
{
    if (!m_rtpNack || !m_rtpSession || len < static_cast<int>(sizeof(_STRU_MEETING_NACK_RQ))) return;
    const auto* nack = reinterpret_cast<const _STRU_MEETING_NACK_RQ*>(data);

    for (unsigned short i = 0; i < nack->count; ++i) {
        const unsigned short lostSeq = static_cast<unsigned short>(nack->firstLostSeq + i);
        const QByteArray pkt = m_rtpNack->getPacket(nack->ssrc, lostSeq);
        if (!pkt.isEmpty()) {
            m_rtpSession->sendPacket(pkt.constData(), pkt.size());
            TRACE("NACK_RESEND ssrc=%u seq=%u len=%d", nack->ssrc, lostSeq, pkt.size());
        }
    }
}

// ---- 心跳 ----

void MeetingManager::handleHeartbeatPong(const char* data, int len)
{
    Q_UNUSED(data);
    Q_UNUSED(len);
    m_heartbeatMisses = 0;
}

// =========================================================================
// 3. UI 业务操作槽
// =========================================================================

void MeetingManager::slot_createMeeting()
{
    if (m_meetingId != 0) {
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"),
                                 QString::fromUtf8("已在会议中，请先退出当前会议"));
        return;
    }
    openUdp();

    _STRU_MEETING_CREATE_RQ rq;
    rq.ssrcAudio      = m_localSsrcs.audio;
    rq.ssrcCameraLow  = m_localSsrcs.cameraLow;
    rq.ssrcCameraHigh = m_localSsrcs.cameraHigh;
    rq.ssrcScreenLow  = m_localSsrcs.screenLow;
    rq.ssrcScreenHigh = m_localSsrcs.screenHigh;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void MeetingManager::slot_joinMeeting(const QString& meetingId)
{
    if (m_meetingId != 0) {
        QMessageBox::information(&m_friendList, QString::fromUtf8("提示"),
                                 QString::fromUtf8("已在会议中，请先退出当前会议"));
        return;
    }
    bool ok = false;
    const int meetingCode = meetingId.toInt(&ok);
    if (!ok) return;

    openUdp();
    sendJoinRequest(meetingCode);
}

void MeetingManager::slot_exitMeeting()
{
    sendExitRequest();
    clearMeeting();
    m_friendList.show();
    m_friendList.raise();
}

void MeetingManager::slot_endMeeting()
{
    if (m_meetingId == 0) return;
    const int endedMeetingId = m_meetingId;

    _STRU_MEETING_EXIT_RQ rq;
    rq.type      = _DEF_MEETING_END_RQ;
    rq.meetingId = endedMeetingId;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));

    m_friendList.updateMeetingStatus(QString::number(endedMeetingId), false);
    clearMeeting();
    m_friendList.show();
    m_friendList.raise();
}

void MeetingManager::slot_sendChat(const QString& content)
{
    if (m_meetingId == 0) return;
    _STRU_MEETING_CHAT_RQ rq;
    rq.meetingId = m_meetingId;
    std::snprintf(rq.content, sizeof(rq.content), "%s", content.toUtf8().constData());
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void MeetingManager::slot_kickMember(int meetingId, int targetUserId)
{
    _STRU_MEETING_KICK_RQ rq;
    rq.meetingId    = meetingId;
    rq.targetUserId = targetUserId;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void MeetingManager::slot_muteMember(int meetingId, int targetUserId, int isMuted)
{
    _STRU_MEETING_MUTE_RQ rq;
    rq.meetingId    = meetingId;
    rq.targetUserId = targetUserId;
    rq.isMuted      = isMuted;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

// =========================================================================
// 4. 媒体输出与定时任务
// =========================================================================

void MeetingManager::slot_sendAudio(const QByteArray& data, qint64 captureMs)
{
    if (m_meetingId == 0 || m_isRejoining || data.isEmpty() || !m_rtpSession) return;
    if (!m_rtpSession->sendFrame(data, PT_AUDIO, m_localSsrcs.audio, captureMs)) {
        // 媒体仅走 UDP，发送失败直接丢弃，禁止回退 TCP
        TRACE("AUDIO_UDP_FAIL: len=%d", data.size());
    }
}

void MeetingManager::slot_sendVideo(const QByteArray& data, int videoSource, int layer,
                                    qint64 captureMs)
{
    if (m_meetingId == 0 || m_isRejoining || !m_rtpSession) return;

    // 空帧表示本地停止了对应视频流，通过 TCP 通知房间内成员清屏
    if (data.isEmpty()) {
        _STRU_MEETING_VIDEO_STOP_RQ rq;
        rq.meetingId   = m_meetingId;
        rq.videoSource = videoSource;
        m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
        return;
    }

    const unsigned int ssrc = (videoSource == STREAM_SCREEN)
        ? (layer == 0 ? m_localSsrcs.screenLow : m_localSsrcs.screenHigh)
        : (layer == 0 ? m_localSsrcs.cameraLow : m_localSsrcs.cameraHigh);
    const RtpPT pt = (videoSource == STREAM_SCREEN) ? PT_SCREEN : PT_CAMERA;

    if (!m_rtpSession->sendFrame(data, pt, ssrc, captureMs)) {
        TRACE("VIDEO_UDP_FAIL: videoSource=%d layer=%d len=%d", videoSource, layer, data.size());
    }
}

void MeetingManager::slot_rtcpTick()
{
    if (!m_rtcpManager || !m_rtpSession || !m_udpClient || !m_udpClient->isStarted()) return;
    m_rtcpManager->sendReceiverReports();
    m_rtcpManager->adjustBitrates();
}

void MeetingManager::slot_sendHeartbeat()
{
    if (m_meetingId == 0) {
        if (m_heartbeatTimer) m_heartbeatTimer->stop();
        return;
    }
    ++m_heartbeatMisses;
    if (m_heartbeatMisses >= HEARTBEAT_LIMIT) {
        TRACE("HEARTBEAT_TIMEOUT: %d missed PONGs, triggering reconnect", m_heartbeatMisses);
        if (m_heartbeatTimer) m_heartbeatTimer->stop();
        Q_EMIT sig_heartbeatTimeout();
        return;
    }
    _STRU_HEARTBEAT_PING ping;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&ping), sizeof(ping));
}

// =========================================================================
// 5. 内部辅助方法
// =========================================================================

void MeetingManager::enterMeeting(int meetingId, bool isCreator)
{
    m_meetingId   = meetingId;
    m_isRejoining = false;
    openMediaChannel();

    if (!m_heartbeatTimer) {
        m_heartbeatTimer = new QTimer(this);
        connect(m_heartbeatTimer, &QTimer::timeout,
                this, &MeetingManager::slot_sendHeartbeat);
    }
    m_heartbeatMisses = 0;
    m_heartbeatTimer->start(HEARTBEAT_MS);

    m_friendList.addMeetingHistory(QString::number(meetingId));

    if (!m_meetingDlg) {
        m_mediaSession = std::make_unique<MediaSession>();
        m_meetingDlg   = new MeetingDialog(nullptr);
        connectMeetingSignals();
        m_mediaSession->start();
        m_meetingDlg->setLocalUser(m_myId, m_myName);
        m_meetingDlg->setMeetingInfo(meetingId, isCreator);
    } else {
        // 断线重连重新入会：清空远端流和成员列表，保留本地采集与录制
        if (m_mediaSession) m_mediaSession->resetRemoteStreams();
        m_meetingDlg->setLocalUser(m_myId, m_myName);
        m_meetingDlg->refreshForRejoin(meetingId, isCreator);
    }
    m_meetingDlg->show();
}

void MeetingManager::connectMeetingSignals()
{
    if (!m_meetingDlg || !m_mediaSession) return;

    // 1. 会议窗口业务操作 → MeetingManager
    connect(m_meetingDlg, &MeetingDialog::sig_meetingExit, this, &MeetingManager::slot_exitMeeting);
    connect(m_meetingDlg, &MeetingDialog::sig_meetingEnd,  this, &MeetingManager::slot_endMeeting);
    connect(m_meetingDlg, &MeetingDialog::sig_meetingChat, this, &MeetingManager::slot_sendChat);
    connect(m_meetingDlg, &MeetingDialog::sig_kickMember,  this, &MeetingManager::slot_kickMember);
    connect(m_meetingDlg, &MeetingDialog::sig_muteMember,  this, &MeetingManager::slot_muteMember);

    // 2. 会议窗口媒体开关 → MediaSession
    connect(m_meetingDlg, &MeetingDialog::sig_micMutedChanged,
            m_mediaSession.get(), &MediaSession::setMicMuted);
    connect(m_meetingDlg, &MeetingDialog::sig_cameraToggleRequested, this, [this](bool enable) {
        if (!m_mediaSession) return;
        if (enable) {
            if (!m_mediaSession->startCamera() && m_meetingDlg) {
                m_meetingDlg->onCameraStartFailed();
            }
        } else {
            m_mediaSession->stopCamera();
        }
    });
    connect(m_meetingDlg, &MeetingDialog::sig_screenToggleRequested, this, [this](bool enable) {
        if (!m_mediaSession) return;
        if (enable) m_mediaSession->startScreen();
        else        m_mediaSession->stopScreen();
    });
    connect(m_meetingDlg, &MeetingDialog::sig_recordToggleRequested, this,
            [this](bool start, const QString& filePath) {
        if (!m_mediaSession) return;
        if (start) m_mediaSession->startRecording(filePath);
        else       m_mediaSession->stopRecording();
    });

    // 3. MediaSession 编码包与关键帧请求 → MeetingManager（网络发送）
    connect(m_mediaSession.get(), &MediaSession::sig_audioEncoded,
            this, &MeetingManager::slot_sendAudio);
    connect(m_mediaSession.get(), &MediaSession::sig_videoEncoded,
            this, &MeetingManager::slot_sendVideo);
    connect(m_mediaSession.get(), &MediaSession::sig_requestKeyFrame, this,
            [this](int targetUserId, int videoSource) {
        sendKeyFrameRequest(targetUserId, videoSource);
    });

    // 4. MediaSession 解码画面与状态 → MeetingDialog（纯渲染）
    connect(m_mediaSession.get(), &MediaSession::sig_localCameraFrame,
            m_meetingDlg, &MeetingDialog::onLocalCameraFrame);
    connect(m_mediaSession.get(), &MediaSession::sig_remoteCameraFrame,
            m_meetingDlg, &MeetingDialog::onRemoteCameraFrame);
    connect(m_mediaSession.get(), &MediaSession::sig_remoteCameraRemoved,
            m_meetingDlg, &MeetingDialog::onRemoteCameraRemoved);
    connect(m_mediaSession.get(), &MediaSession::sig_screenFrame,
            m_meetingDlg, &MeetingDialog::onScreenFrame);
    connect(m_mediaSession.get(), &MediaSession::sig_remoteScreenStarted,
            m_meetingDlg, &MeetingDialog::onRemoteScreenStarted);
    connect(m_mediaSession.get(), &MediaSession::sig_remoteScreenStopped,
            m_meetingDlg, &MeetingDialog::onRemoteScreenStopped);
    connect(m_mediaSession.get(), &MediaSession::sig_localScreenStopped,
            m_meetingDlg, &MeetingDialog::onLocalScreenStopped);
    connect(m_mediaSession.get(), &MediaSession::sig_recordingStarted,
            m_meetingDlg, &MeetingDialog::onRecordingStarted);
    connect(m_mediaSession.get(), &MediaSession::sig_recordingStopped,
            m_meetingDlg, &MeetingDialog::onRecordingStopped);
}

void MeetingManager::stopMeetingMedia()
{
    m_meetingId   = 0;
    m_isRejoining = false;
    if (m_heartbeatTimer) {
        m_heartbeatTimer->stop();
    }
    closeMediaChannel();
    if (m_rtpSession) {
        m_rtpSession->clearSsrcs();
    }
    m_remoteStreams.clear();

    if (m_mediaSession) {
        m_mediaSession->disconnect();
        m_mediaSession->shutdown();
        m_mediaSession.reset();
    }
}

void MeetingManager::clearMeeting()
{
    if (m_closing) return;
    m_closing = true;

    stopMeetingMedia();

    if (MeetingDialog* dlg = m_meetingDlg) {
        m_meetingDlg = nullptr;
        dlg->disconnect();
        dlg->hide();
        dlg->deleteLater();
    }
    m_closing = false;
}

void MeetingManager::openUdp()
{
    if (!m_udpClient || m_udpClient->isStarted()) return;
    const QByteArray serverAddr = m_serverIp.toUtf8();
    m_udpClient->setServerAddr(serverAddr.constData(), m_serverUdpPort);
    if (!m_udpClient->start()) {
        qWarning() << "[MeetingManager] UDP start failed, media sending disabled";
    }
}

void MeetingManager::openMediaChannel()
{
    if (!m_rtpSession || !m_udpClient || !m_udpClient->isStarted()) return;
    closeMediaChannel();

    // 1. 启动 RTCP 接收报告与码率自适应
    m_rtcpManager = std::make_unique<RtcpManager>();
    m_rtcpManager->setReporterSsrc(m_localSsrcs.audio);
    m_rtcpManager->addLocalStream(m_localSsrcs.cameraLow,  STREAM_CAMERA, MediaSession::CAMERA_LOW_BITRATE);
    m_rtcpManager->addLocalStream(m_localSsrcs.cameraHigh, STREAM_CAMERA, MediaSession::CAMERA_HIGH_BITRATE);
    m_rtcpManager->addLocalStream(m_localSsrcs.screenLow,  STREAM_SCREEN, MediaSession::SCREEN_LOW_BITRATE);
    m_rtcpManager->addLocalStream(m_localSsrcs.screenHigh, STREAM_SCREEN, MediaSession::SCREEN_HIGH_BITRATE);

    connect(m_rtcpManager.get(), &RtcpManager::sig_sendPacket,
            this, [this](const QByteArray& pkt) {
        if (m_rtpSession) m_rtpSession->sendPacket(pkt.constData(), pkt.size());
    });
    connect(m_rtcpManager.get(), &RtcpManager::sig_bitrateChanged,
            this, [this](uint32_t ssrc, int bitrate) {
        if (!m_mediaSession) return;
        const int videoSource = (ssrc == m_localSsrcs.screenLow || ssrc == m_localSsrcs.screenHigh)
                                ? STREAM_SCREEN : STREAM_CAMERA;
        const int videoLayer  = (ssrc == m_localSsrcs.cameraHigh || ssrc == m_localSsrcs.screenHigh)
                                ? 1 : 0;
        m_mediaSession->setEncoderLayerBitrate(videoSource, videoLayer, bitrate);
    });
    m_rtpSession->setRtcpManager(m_rtcpManager.get());

    // 2. 启动 NACK 丢包重传与大丢包关键帧兜底
    m_rtpNack = std::make_unique<RtpNack>();
    m_rtpSession->setRtpNack(m_rtpNack.get());

    connect(m_rtpNack.get(), &RtpNack::sig_sendNack,
            this, [this](unsigned int ssrc, unsigned short firstLost, unsigned short count) {
        if (m_meetingId == 0) return;
        _STRU_MEETING_NACK_RQ nack;
        nack.meetingId    = m_meetingId;
        nack.ssrc         = ssrc;
        nack.firstLostSeq = firstLost;
        nack.count        = count;
        m_tcpClient.sendData(reinterpret_cast<const char*>(&nack), sizeof(nack));
        TRACE("NACK_SEND ssrc=%u firstLost=%u count=%u", ssrc, firstLost, count);
    });
    connect(m_rtpNack.get(), &RtpNack::sig_requestKeyFrame,
            this, [this](unsigned int ssrc) {
        auto it = m_remoteStreams.find(ssrc);
        if (it == m_remoteStreams.end()) return;
        sendKeyFrameRequest(it->second.userId, it->second.type);
    });

    // 3. 启动 RTCP 3 秒周期定时器
    m_rtcpTimer = new QTimer(this);
    connect(m_rtcpTimer, &QTimer::timeout, this, &MeetingManager::slot_rtcpTick);
    m_rtcpTimer->start(RtcpManager::INTERVAL_MS);

    // 4. 发空载荷 RTP 包打通 NAT/端口转发，让服务端记住本机 UDP 回程地址
    auto sendUdpHello = [this]() {
        if (m_meetingId == 0 || !m_rtpSession || !m_udpClient
            || !m_udpClient->isStarted() || m_localSsrcs.audio == 0) {
            return;
        }
        QByteArray packet(RtpPacketer::RTP_HEADER_SIZE, 0);
        auto* bytes = reinterpret_cast<unsigned char*>(packet.data());
        bytes[0] = 0x80;
        bytes[1] = PT_AUDIO;
        qToBigEndian<quint16>(0xFFFFu, bytes + 2);
        qToBigEndian<quint32>(0u, bytes + 4);
        qToBigEndian<quint32>(m_localSsrcs.audio, bytes + 8);
        const bool sent = m_rtpSession->sendPacket(packet.constData(), packet.size());
        TRACE("UDP_HELLO sent=%d ssrc=%u", sent ? 1 : 0, m_localSsrcs.audio);
    };
    sendUdpHello();
    QTimer::singleShot(250, this, sendUdpHello);

    TRACE("Media channel opened: camLow=%u camHigh=%u screenLow=%u screenHigh=%u audio=%u",
          m_localSsrcs.cameraLow, m_localSsrcs.cameraHigh,
          m_localSsrcs.screenLow, m_localSsrcs.screenHigh, m_localSsrcs.audio);
}

void MeetingManager::closeMediaChannel()
{
    if (m_rtcpTimer) {
        m_rtcpTimer->stop();
        delete m_rtcpTimer;
        m_rtcpTimer = nullptr;
    }
    if (m_rtpSession) {
        m_rtpSession->setRtcpManager(nullptr);
        m_rtpSession->setRtpNack(nullptr);
    }
    m_rtcpManager.reset();
    m_rtpNack.reset();
}

void MeetingManager::sendJoinRequest(int meetingCode)
{
    _STRU_MEETING_JOIN_RQ rq;
    rq.meetingId      = meetingCode;
    rq.ssrcAudio      = m_localSsrcs.audio;
    rq.ssrcCameraLow  = m_localSsrcs.cameraLow;
    rq.ssrcCameraHigh = m_localSsrcs.cameraHigh;
    rq.ssrcScreenLow  = m_localSsrcs.screenLow;
    rq.ssrcScreenHigh = m_localSsrcs.screenHigh;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void MeetingManager::sendExitRequest()
{
    if (m_meetingId == 0 || m_isRejoining || !m_tcpClient.isConnected()) return;
    _STRU_MEETING_EXIT_RQ rq;
    rq.meetingId = m_meetingId;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&rq), sizeof(rq));
}

void MeetingManager::sendKeyFrameRequest(int targetUserId, int videoSource)
{
    if (m_meetingId == 0) return;
    _STRU_MEETING_IDR_REQUEST req;
    req.meetingId    = m_meetingId;
    req.targetUserId = targetUserId;
    req.videoSource  = videoSource;
    m_tcpClient.sendData(reinterpret_cast<const char*>(&req), sizeof(req));
    TRACE("IDR_REQUEST targetUserId=%d videoSource=%d", targetUserId, videoSource);
}

void MeetingManager::addRemoteMember(int userId, const QString& userName,
                                     unsigned int ssrcAudio,
                                     unsigned int ssrcCameraLow, unsigned int ssrcCameraHigh,
                                     unsigned int ssrcScreenLow, unsigned int ssrcScreenHigh)
{
    if (!m_rtpSession || !m_mediaSession || ssrcAudio == 0) return;
    m_mediaSession->setMemberName(userId, userName);

    auto bindStream = [this, userId](unsigned int streamSsrc, StreamType type) {
        if (streamSsrc == 0) return;
        m_remoteStreams[streamSsrc] = {userId, type};
        m_rtpSession->registerSsrc(streamSsrc, [this, userId, type](unsigned int ssrc,
                                                                   const QByteArray& payload,
                                                                   qint64 captureMs,
                                                                   unsigned short seq) {
            if (m_mediaSession) {
                m_mediaSession->pushRemotePacket(userId, type, payload, captureMs, ssrc, seq);
            }
        });
    };

    bindStream(ssrcAudio,      STREAM_AUDIO);
    bindStream(ssrcCameraLow,  STREAM_CAMERA);
    bindStream(ssrcCameraHigh, STREAM_CAMERA);
    bindStream(ssrcScreenLow,  STREAM_SCREEN);
    bindStream(ssrcScreenHigh, STREAM_SCREEN);

    if (ssrcCameraLow != 0) sendKeyFrameRequest(userId, STREAM_CAMERA);
    if (ssrcScreenLow != 0) sendKeyFrameRequest(userId, STREAM_SCREEN);
}

void MeetingManager::removeRemoteMember(int userId)
{
    if (!m_rtpSession || userId <= 0) return;
    for (auto it = m_remoteStreams.begin(); it != m_remoteStreams.end(); ) {
        if (it->second.userId == userId) {
            if (m_rtcpManager) m_rtcpManager->removeRemoteStream(it->first);
            if (m_rtpNack)  m_rtpNack->cleanSsrc(it->first);
            m_rtpSession->removeSsrc(it->first);
            it = m_remoteStreams.erase(it);
        } else {
            ++it;
        }
    }
}
