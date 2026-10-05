#include"kernel.h"
#include"Net/def.h"
#include"Net/tcp_server.h"
#include<list>
#include<algorithm>
#include<iostream>
#include<cstring>
#include<string>
#include<unistd.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<arpa/inet.h>
#include "bcrypt/BCrypt.hpp"
#include <chrono>
#include <cerrno>
#include <fstream>
#include <sys/stat.h>
#ifdef FEATURE_RTC_TEST_TELEMETRY
#include "../Telemetry/rtc_event_writer.h"
#endif
using namespace std;

namespace {
bool loadDeploymentEnv(map<string, string>& values, string& error)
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

string deploymentValue(const map<string, string>& values, const char* key,
                       const char* fallback = nullptr)
{
    const char* environmentValue = getenv(key);
    if (environmentValue && environmentValue[0] != '\0') return environmentValue;
    const auto it = values.find(key);
    if (it != values.end()) return it->second;
    return fallback ? fallback : "";
}
}

Kernel* Kernel::m_pKernel = nullptr;

Kernel::Kernel() {
    m_pKernel = this;
    setProtocol();
}
Kernel::~Kernel() {
    endServer();
}

Kernel *Kernel::getInstance()
{
    static Kernel kernel;
    return &kernel;
}

void Kernel::setProtocol() {
    //先初始化为0
    memset(m_protocol, 0, sizeof(m_protocol));
    //存储协议
    m_protocol[_DEF_REGISTER_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealRegisterRq;
    m_protocol[_DEF_LOGIN_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealLoginRq;
    m_protocol[_DEF_ADD_FRIEND_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealAddFriendRq;
    m_protocol[_DEF_ADD_FRIEND_RS - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealAddFriendRs;
    //会议相关协议
    m_protocol[_DEF_MEETING_CREATE_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingCreateRq;
    m_protocol[_DEF_MEETING_JOIN_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingJoinRq;
    m_protocol[_DEF_MEETING_EXIT_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingExitRq;
    m_protocol[_DEF_MEETING_CHAT_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingChatRq;
    m_protocol[_DEF_USER_CHAT_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealUserChatRq;
    m_protocol[_DEF_MEETING_AUDIO_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingAudioRq;
    m_protocol[_DEF_MEETING_VIDEO_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingVideoRq;
    m_protocol[_DEF_MEETING_END_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingEndRq;
    m_protocol[_DEF_MEETING_KICK_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingKickRq;
    m_protocol[_DEF_MEETING_MUTE_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingMuteRq;
    m_protocol[_DEF_GET_FRIEND_REQUESTS_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealGetFriendRequestsRq;
    m_protocol[_DEF_FRIEND_REQUEST_ACTION_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealFriendRequestActionRq;
    m_protocol[_DEF_DELETE_FRIEND_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealDeleteFriendRq;
    m_protocol[_DEF_MEETING_IDR_REQUEST - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingIdrRequest;
    m_protocol[_DEF_MEETING_NACK_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingNackRq;
    m_protocol[_DEF_MEETING_SUBSCRIBE_RQ - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealMeetingSubscribeRq;
    m_protocol[_DEF_HEARTBEAT_PING - _DEF_PROTOCOL_BASE - 1] = &Kernel::dealHeartbeatPing;
}

bool Kernel::startServer() {
    // 读取 server.conf（IP + TCP端口 + UDP端口）
    string serverIP;
    unsigned short tcpPort = 0, udpPort = 0;
    {
        ifstream conf("server.conf");
        if (!conf.is_open()) {
            cerr << "[Kernel] FATAL: server.conf not found" << endl;
            return false;
        }
        string tcpStr, udpStr;
        getline(conf, serverIP);
        getline(conf, tcpStr);
        getline(conf, udpStr);
        conf.close();
        for (auto* s : {&serverIP, &tcpStr, &udpStr}) {
            while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
        }
        if (serverIP.empty() || tcpStr.empty() || udpStr.empty()) {
            cerr << "[Kernel] FATAL: server.conf 格式错误，需要三行: IP TCP端口 UDP端口" << endl;
            return false;
        }
        try {
            unsigned long tcpVal = stoul(tcpStr);
            unsigned long udpVal = stoul(udpStr);
            if (tcpVal == 0 || tcpVal > 65535 || udpVal == 0 || udpVal > 65535) {
                cerr << "[Kernel] FATAL: server.conf 端口必须是 1-65535" << endl;
                return false;
            }
            tcpPort = static_cast<unsigned short>(tcpVal);
            udpPort = static_cast<unsigned short>(udpVal);
        } catch (const std::exception& e) {
            cerr << "[Kernel] FATAL: server.conf 端口格式错误: " << e.what() << endl;
            return false;
        }
        cout << "[Kernel] loaded config: " << serverIP << " TCP=" << tcpPort << " UDP=" << udpPort << endl;
    }

    // 数据库凭据来自进程环境或权限为 0600 的部署文件，不允许源码回退值。
    map<string, string> deploymentEnv;
    string envError;
    if (!loadDeploymentEnv(deploymentEnv, envError)) {
        cerr << "[Kernel] FATAL: " << envError << endl;
        return false;
    }
    const string user = deploymentValue(deploymentEnv, "WEMEET_DB_USER");
    const string pass = deploymentValue(deploymentEnv, "WEMEET_DB_PWD");
    const string host = deploymentValue(deploymentEnv, "WEMEET_DB_HOST", _DEF_DB_IP);
    const string db = deploymentValue(deploymentEnv, "WEMEET_DB_NAME", _DEF_DB_NAME);
    if (user.empty() || pass.empty()) {
        cerr << "[Kernel] FATAL: WEMEET_DB_USER and WEMEET_DB_PWD must be set in the environment or server.env" << endl;
        return false;
    }

    //创建 TCPServer，注入收包和断线回调
    m_pTcpServer.reset(new TCPServer(
        [this](const char* data, int len, int sockfd) { dealData(data, len, sockfd); },
        [this](int sockfd) { handleDisconnect(sockfd); }
    ));
    if (!m_pTcpServer->initNet(serverIP, tcpPort)) {
        cout << "打开TCP服务端失败" << endl;
        return false;
    }
    if (!m_sql.ConnectMysql(host.c_str(), user.c_str(), pass.c_str(), db.c_str())) {
        cout << "打开数据库失败" << endl;
        return false;
    }

    // 启动 UDP 转发器
    m_pUdpServer.reset(new UDPServer);
    if (!m_pUdpServer->initNet(udpPort)) {
        cerr << "Warning: UDPServer failed to start on port " << udpPort << endl;
    }

    return true;
}

void Kernel::runServer()
{
    if (m_pTcpServer) {
        m_pTcpServer->run();
    }
}
void Kernel::endServer() {
    if (m_pTcpServer) {
        m_pTcpServer->uninitNet();
        m_pTcpServer.reset();
    }
    if (m_pUdpServer) {
        m_pUdpServer->uninitNet();
        m_pUdpServer.reset();
    }
    m_sql.DisConnect();
}



void Kernel::dealData(const char* data, int len, int sockfd) {

    //取出协议头
    packType type = *(packType*)data;
    // 对非音频/视频高频协议打印日志
    if (type != _DEF_MEETING_AUDIO_RQ && type != _DEF_MEETING_VIDEO_RQ) {
        cerr << "[DISPATCH] type=" << type << " len=" << len << " sockfd=" << sockfd << endl;
    }
    //根据协议头判断是哪一个结构体
    int index = type - _DEF_PROTOCOL_BASE - 1;
    if (index >= 0 && index < _DEF_PROTOCOL_COUNT) {
        ProtocolHandler handler = m_protocol[index];
        //调用不同的处理函数
        if (handler) {
            (m_pKernel->*handler)(data, len, sockfd);
        }
        else {
            cerr << "[DISPATCH] no handler for type=" << type << endl;
        }
    }
    else {
        //错误原因
        //1.声明结构体时, packType没有放在第一位
        //2.接收数据时, offset没清零
        cout << "type1:" << type << endl;
    }
}
//处理注册请求
void Kernel::dealRegisterRq(const char* data, int len, int sockfd) {
    cout << __func__ << endl;
    //拆包
    _STRU_REGISTER_RQ* rq = (_STRU_REGISTER_RQ*)data;
    // Never emit plaintext credentials to stdout/systemd journal.
    cout << "name:" << rq->name << " tel:" << rq->tel << endl;
    //校验电话号是否被注册
    _STRU_REGISTER_RS rs;
    char sql[1024] = "";
    sprintf(sql, "select tel from t_user where tel = '%s';", m_sql.Escape(rq->tel).c_str());
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 1, lstStr)) {
        cout << "查询数据库失败" << sql << endl;
        return;
    }
    //判断查询结果是否为空
    if (!lstStr.empty()) {
        //电话号已存在, 返回注册的错误信息
        rs.result = _DEF_TEL_EXIST;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    //校验昵称是否被注册
    sprintf(sql, "select name from t_user where name = '%s';", m_sql.Escape(rq->name).c_str());
    if (!m_sql.SelectMysql(sql, 1, lstStr)) {
        cout << "查询数据库失败" << sql << endl;
        return;
    }
    if (!lstStr.empty()) {
        //电话号已存在, 返回注册的错误信息
        rs.result = _DEF_NAME_EXIST;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    //加密密码
    string password_hash = BCrypt::generateHash(rq->pass, 12);
    //把注册数据插入数据库
    sprintf(sql, "insert into t_user (name, tel, password_hash, iconid, feeling) values ('%s', '%s', '%s', '8', '好好学习');",
        m_sql.Escape(rq->name).c_str(), m_sql.Escape(rq->tel).c_str(), password_hash.c_str());
    if (!m_sql.UpdateMysql(sql)) {
        //原因: 没连接数据库, 或者sql语句错误
        cout << "插入数据库失败:" << sql << endl;
        return;
    }
    //注册成功
    rs.result = _DEF_REGISTER_SUCCESS;
    m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
}
//处理登录请求
void Kernel::dealLoginRq(const char* data, int len, int sockfd) {
    cout << __func__ << endl;
    //拆包
    _STRU_LOGIN_RQ* rq = (_STRU_LOGIN_RQ*)data;
    //校验
    //电话号是否存在
    char sql[1024] = "";
    sprintf(sql, "select password_hash, id, name from t_user where tel = '%s';", m_sql.Escape(rq->tel).c_str());
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 3, lstStr)) {
        //没连接数据库或有语法错误
        cout << "查询数据库失败:" << sql << endl;
        return;
    }
    //如果查不到, 说明手机号不存在
    _STRU_LOGIN_RS rs;
    if (lstStr.empty()) {
        rs.result = _DEF_TEL_NOT_EXISTS;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
    }
    //密码是否正确 (结果链表第一个)
    else {
        string password_hash = lstStr.front(); //取出密码（哈希值）
        lstStr.pop_front();
        int userId = stoi(lstStr.front());
        lstStr.pop_front();
        string name = lstStr.front();
        lstStr.pop_front();
        //验证密码
        if (!BCrypt::validatePassword(rq->pass, password_hash)) {
            rs.result = _DEF_PASSWORD_ERROR;
            m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
            return;
        }
        //密码相同, 登录成功
        rs.result = _DEF_LOGIN_SUCCESS;
        rs.userId = userId;
        strcpy(rs.userName, name.c_str());
        //把当前用户的id和sockfd进行绑定
        bool needKickOld = false;
        int oldSockfd = -1;
        {
            lock_guard<mutex> lock(m_mutex);
            if (m_mapIdToSockfd.count(userId) > 0) {
                oldSockfd = m_mapIdToSockfd[userId];
                if (oldSockfd != sockfd) {
                    needKickOld = true;
                    // 先更新映射到新 socket（防止 handleDisconnect 误清会议状态）
                    m_mapIdToSockfd[userId] = sockfd;
                }
            }
            if (!needKickOld) {
                m_mapIdToSockfd[userId] = sockfd;
            }
        }
        // 锁外: 踢掉旧连接（先更新映射再关旧socket，handleDisconnect找不到旧sockfd不会误清会议）
        if (needKickOld) {
            cout << "[LOGIN] userId=" << userId << " already online (oldSockfd="
                 << oldSockfd << "), kicking old connection" << endl;
            // 同步发送踢下线通知（不能用异步 sendData，epoll 来不及发就被 close）
            int notifyType = _DEF_FORCE_LOGOUT_NOTIFY;
            int netLen = sizeof(notifyType);
            send(oldSockfd, (const char*)&netLen, sizeof(int), MSG_NOSIGNAL);
            send(oldSockfd, (const char*)&notifyType, sizeof(notifyType), MSG_NOSIGNAL);
            shutdown(oldSockfd, SHUT_RDWR);
            close(oldSockfd);
        }
        //更新用户在线状态到数据库
        memset(sql, 0, sizeof(sql));
        sprintf(sql, "update t_user set status = %d where id = %d;", _DEF_STATUS_ONLINE, userId);
        m_sql.UpdateMysql(sql);
        //发登录回复
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        //获取当前登录用户的信息以及好友的信息, 并发送给客户端
        getUserInfoAndFriendInfo(userId);
        //锁外: 通知所有在线好友: 我上线了
        broadcastFriendStatus(userId, _DEF_STATUS_ONLINE);
    }
}

void Kernel::dealAddFriendRq(const char* data, int len, int sockfd) {
    lock_guard<mutex> lock(m_mutex);
    _STRU_ADD_FRIEND_RQ* rq = (_STRU_ADD_FRIEND_RQ*)data;
    cout << rq->userId << " " << rq->userName << " " << rq->friendName << endl;
    _STRU_ADD_FRIEND_RS rs;

    //校验请求者是否存在
    if(m_mapIdToSockfd.count(rq->userId) == 0) {
        cout << "userId not exist" << endl;
        return;
    }
    //根据昵称查找目标用户
    char sql[1024] = "";
    sprintf(sql, "select id from t_user where name = '%s' or tel = '%s';",
            m_sql.Escape(rq->friendName).c_str(), m_sql.Escape(rq->friendName).c_str());
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 1, lstStr)) {
        cout << "查询数据库失败:" << sql << endl;
        return;
    }
    if(lstStr.empty()) {
        //用户不存在
        rs.result = _DEF_FRIEND_NOT_EXISTS;
        //回复客户端
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    //校验是否已经是好友(避免重复添加)
    int target_id = stoi(lstStr.front()); lstStr.pop_front();
    //不能添加自己
    if (target_id == rq->userId) {
        rs.result = _DEF_CANNOT_ADD_SELF;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "select user_id from t_friend where (user_id = %d and friend_id = %d) or (user_id = %d and friend_id = %d);",
            rq->userId, target_id, target_id, rq->userId);
    lstStr.clear();  //清空 lstStr，防止残留数据
    if(!m_sql.SelectMysql(sql, 1, lstStr)) {
        cout << "查询数据库失败:" << sql << endl;
        return;
    }
    if(!lstStr.empty()) {
        //已经是好友了
        rs.result = _DEF_ALREADY_FRIEND;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    //检查是否有待处理的相同请求
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "select id from t_friend_requests where from_user_id = %d and to_user_id = %d and status = 0;",
            rq->userId, target_id);
    lstStr.clear();  //清空 lstStr，防止残留数据
    if(!m_sql.SelectMysql(sql, 1, lstStr)) {
        cout << "查询数据库失败:" << sql << endl;
        return;
    }
    if(!lstStr.empty()) {
        //有相同记录
        rs.result = _DEF_REQUEST_ALREADY_SEND;
        lstStr.pop_front();
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    //检查对方是否已经向我发过好友请求, 如果有, 直接建立好友关系
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "select id from t_friend_requests where from_user_id = %d and to_user_id = %d and status = 0;",
            target_id, rq->userId);
    lstStr.clear();  //清空 lstStr，防止上一次查询的残留数据
    if (!m_sql.SelectMysql(sql, 1, lstStr)) {
        cout << "查询数据库失败:" << sql << endl;
        return;
    }
    if(!lstStr.empty()) {
        //存在反向请求，视为双方同意，直接建立好友关系
        sprintf(sql, "update t_friend_requests set status = 1 where from_user_id = %d and to_user_id = %d and status = 0;",
                target_id, rq->userId);
        if(!m_sql.UpdateMysql(sql)) {
            cout << "更新数据库失败:" << sql << endl;
            return;
        }
        //插入好友关系
        sprintf(sql, "insert into t_friend (user_id, friend_id) values (%d, %d), (%d, %d);",
                rq->userId, target_id, target_id, rq->userId);
        if(!m_sql.UpdateMysql(sql)) {
            cout << "插入数据库失败:" << sql << endl;
            return;
        }
        //删除请求消息
        memset(sql, 0, sizeof(sql));
        int requestId = stoi(lstStr.front());
        sprintf(sql, "delete from t_friend_requests where id = %d;", requestId);
        if(!m_sql.UpdateMysql(sql)) {
            cout << "删除失败" << endl;
            return;
        }
        //通知双方添加成功
        _STRU_FRIEND_INFO infoA, infoB;
        getInfoById(rq->userId, &infoA);
        getInfoById(target_id, &infoB);
        if (m_mapIdToSockfd.count(rq->userId))
            m_pTcpServer->sendData((char*)&infoB, sizeof(infoB), m_mapIdToSockfd[rq->userId]);
        if (m_mapIdToSockfd.count(target_id))
            m_pTcpServer->sendData((char*)&infoA, sizeof(infoA), m_mapIdToSockfd[target_id]);
        return;
    }
    //校验通过，插入好友请求记录
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "insert into t_friend_requests (from_user_id, to_user_id) values (%d, %d);", rq->userId, target_id);
    if(!m_sql.UpdateMysql(sql)) {
        cout << "插入数据库失败:" << sql << endl;
        return;
    }
    //回复请求者: 请求已发送，等待对方确认
    rs.result = _DEF_REQUEST_SEND;
    m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);

    //判断对方当前是否在线（直接查内存映射，不依赖可能陈旧的 DB status）
    if (m_mapIdToSockfd.count(target_id) > 0) {
        //查询请求记录的ID
        memset(sql, 0, sizeof(sql));
        sprintf(sql, "select id from t_friend_requests where from_user_id = %d and to_user_id = %d and status = 0;", rq->userId, target_id);
        lstStr.clear();  //清空 lstStr，防止残留数据
        if(!m_sql.SelectMysql(sql, 1, lstStr)) {
            cout << "查询数据库失败:" << sql << endl;
            return;
        }
        if(!lstStr.empty()) {
            int requestId = stoi(lstStr.front());
            _STRU_FRIEND_REQUEST_NOTIFY notify;
            notify.requestId = requestId;
            notify.fromId = rq->userId;
            strcpy(notify.fromName, rq->userName);
            m_pTcpServer->sendData((char*)&notify, sizeof(notify), m_mapIdToSockfd[target_id]);
            cout << "FRIEND_REQUEST_NOTIFY sent to userId=" << target_id << endl;
        }
    } else {
        cout << "target user " << target_id << " not online, request saved to DB" << endl;
    }
}

void Kernel::dealAddFriendRs(const char* data, int len, int sockfd) {
    //说明对方拒绝添加好友，需要删除数据库的对应记录
    _STRU_ADD_FRIEND_RS* rs = (_STRU_ADD_FRIEND_RS*)data;
    cout << rs->requestId << endl;
    if(rs->result == _DEF_REQUEST_REFUSE) {
        char sql[1024] = "";
        sprintf(sql, "delete from t_friend_requests where id = %d;", rs->requestId);
        if(!m_sql.UpdateMysql(sql)) {
            cout << "删除失败" << endl;
            return;
        }
        //不需要通知对方
    }
}
//删除好友请求
void Kernel::dealDeleteFriendRq(const char* data, int len, int sockfd) {
    (void)len;
    _STRU_DELETE_FRIEND_RQ* rq = (_STRU_DELETE_FRIEND_RQ*)data;
    cout << "dealDeleteFriendRq userId=" << rq->userId << " friendId=" << rq->friendId << endl;
    _STRU_DELETE_FRIEND_RS rs;
    rs.friendId = rq->friendId;
    // 同时清理好友请求记录
    char sql[512] = "";
    sprintf(sql, "delete from t_friend_requests where (from_user_id = %d and to_user_id = %d) or (from_user_id = %d and to_user_id = %d);",
            rq->userId, rq->friendId, rq->friendId, rq->userId);
    m_sql.UpdateMysql(sql);
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "select id from t_friend where (user_id = %d and friend_id = %d) or (user_id = %d and friend_id = %d);",
            rq->userId, rq->friendId, rq->friendId, rq->userId);
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 1, lstStr) || lstStr.empty()) {
        rs.result = 1;
        if (m_mapIdToSockfd.count(rq->userId) > 0)
            m_pTcpServer->sendData((char*)&rs, sizeof(rs), m_mapIdToSockfd[rq->userId]);
        return;
    }
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "delete from t_friend where (user_id = %d and friend_id = %d) or (user_id = %d and friend_id = %d);",
            rq->userId, rq->friendId, rq->friendId, rq->userId);
    rs.result = m_sql.UpdateMysql(sql) ? 0 : 1;
    if (m_mapIdToSockfd.count(rq->userId) > 0)
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), m_mapIdToSockfd[rq->userId]);
    if (m_mapIdToSockfd.count(rq->friendId) > 0) {
        _STRU_DELETE_FRIEND_RS rs2;
        rs2.result = 0;
        rs2.friendId = rq->userId;
        m_pTcpServer->sendData((char*)&rs2, sizeof(rs2), m_mapIdToSockfd[rq->friendId]);
    }
}

//向在线好友推送状态变更
void Kernel::broadcastFriendStatus(int userId, int status) {
    char sql[512] = "";
    sprintf(sql, "select friend_id from t_friend where user_id = %d;", userId);
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 1, lstStr)) return;
    _STRU_FRIEND_STATUS_NOTIFY notify;
    notify.userId = userId;
    notify.status = status;
    lock_guard<mutex> lock(m_mutex);
    while (!lstStr.empty()) {
        int friendId = stoi(lstStr.front());
        lstStr.pop_front();
        if (m_mapIdToSockfd.count(friendId) > 0)
            m_pTcpServer->sendData((char*)&notify, sizeof(notify), m_mapIdToSockfd[friendId]);
    }
}

void Kernel::getUserInfoAndFriendInfo(int userId) {
    //根据自己id获取自己信息
    _STRU_FRIEND_INFO userInfo;
    getInfoById(userId, &userInfo);
    //把用户信息发给客户端
    if (m_mapIdToSockfd.count(userId) > 0) {
        m_pTcpServer->sendData((char*)&userInfo, sizeof(userInfo), m_mapIdToSockfd[userId]);
    }
    else {
        cout << "map里没有这个键值:" << userId << endl;
        return;
    }
    //根据用户id获取朋友id, 存到朋友列表里
    char sql[1024] = "";
    sprintf(sql, "select friend_id from t_friend where user_id = %d;", userId);
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 1, lstStr)) {
        cout << "查询数据库失败:" << sql << endl;
        return;
    }
    //遍历结果链表
    while (!lstStr.empty()) {
        //每次取出一个朋友id
        int friendId = stoi(lstStr.front());
        lstStr.pop_front();
        //根据朋友id获取朋友信息
        _STRU_FRIEND_INFO friendInfo;
        getInfoById(friendId, &friendInfo);
        //判断是否在线, 如果在线, 需要把自己的信息发给朋友
        if (_DEF_STATUS_ONLINE == friendInfo.status) {
            m_pTcpServer->sendData((char*)&userInfo, sizeof(userInfo), m_mapIdToSockfd[friendId]);
        }
        //把朋友信息发给客户端
        m_pTcpServer->sendData((char*)&friendInfo, sizeof(friendInfo), m_mapIdToSockfd[userId]);
    }
    //查询friend_request表，检查是否有未处理的请求
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "select rq.id, rq.from_user_id, usr.name from t_friend_requests rq inner join t_user usr on rq.from_user_id = usr.id where rq.to_user_id = %d and rq.status = 0;",
            userId);
    //查询失败
    lstStr.clear();  //清空 lstStr，防止残留数据
    if(!m_sql.SelectMysql(sql, 3, lstStr)) {
        cout << "查询数据库失败:" << sql << endl;
        return;
    }
    //遍历所有待处理请求
    while(!lstStr.empty()) {
        //查询成功，取出id，from_id, from_name
        int rq_id = stoi(lstStr.front());
        lstStr.pop_front();
        int from_id = stoi(lstStr.front());
        lstStr.pop_front();
        string from_name = lstStr.front();
        lstStr.pop_front();
        //构造通知包
        _STRU_FRIEND_REQUEST_NOTIFY notify;
        notify.requestId = rq_id;
        notify.fromId = from_id;
        strcpy(notify.fromName, from_name.c_str());
        //发送给客户端
        if(m_mapIdToSockfd.count(userId) > 0) {
            m_pTcpServer->sendData((char*)&notify, sizeof(notify), m_mapIdToSockfd[userId]);
        }
    }
}

void Kernel::getInfoById(int userId, _STRU_FRIEND_INFO* info) {
    //获取id
    info->id = userId;
    //跟据id查询name, iconId, feeling，status
    char sql[1024] = "";
    sprintf(sql, "select name, iconId, feeling, status from t_user where id = %d;", userId);
    list<string> lstStr;
    m_sql.SelectMysql(sql, 4, lstStr);
    if (lstStr.size() != 4) {
        cout << "查询昵称, 签名, 头像id, 在线状态错误:" << sql << endl;
        return;
    }
    else {
        //取出查询结果
        string name = lstStr.front();
        lstStr.pop_front();
        int iconId = stoi(lstStr.front());
        lstStr.pop_front();
        string feeling = lstStr.front();
        lstStr.pop_front();
        int status = stoi(lstStr.front());
        lstStr.pop_front();
        //赋值给结构体
        strcpy(info->name, name.c_str());
        info->iconId = iconId;
        strcpy(info->feeling, feeling.c_str());
        //在线状态判断
        bool is_connect = (m_mapIdToSockfd.count(userId) > 0);
        info->status = (status == _DEF_STATUS_ONLINE && is_connect)
            ? _DEF_STATUS_ONLINE : _DEF_STATUS_OFFLINE;
    }
}

// 生成9位不重复会议号
// 注册用户所有媒体流的 SSRC 到 UDPServer（创建/加入会议共用）
void Kernel::registerSsrc(unsigned int ssrcA, unsigned int ssrcCL, unsigned int ssrcCH,
                                   unsigned int ssrcSL, unsigned int ssrcSH,
                                   int userId, int meetingId)
{
    if (!m_pUdpServer) return;
    m_pUdpServer->addSsrc({ssrcA,  userId, meetingId, 0, {}});  // Audio
    if (ssrcCL) m_pUdpServer->addSsrc({ssrcCL, userId, meetingId, 1, {}});  // CameraLow
    if (ssrcCH) m_pUdpServer->addSsrc({ssrcCH, userId, meetingId, 3, {}});  // CameraHigh
    if (ssrcSL) m_pUdpServer->addSsrc({ssrcSL, userId, meetingId, 2, {}});  // ScreenLow
    if (ssrcSH) m_pUdpServer->addSsrc({ssrcSH, userId, meetingId, 4, {}});  // ScreenHigh
#ifdef FEATURE_RTC_TEST_TELEMETRY
    auto emitRegistered = [meetingId, userId](unsigned int ssrc, int streamType) {
        if (ssrc == 0) return;
        RtcServerTelemetry::Event event;
        event.name = "server_stream_registered";
        event.roomId = meetingId;
        event.userId = userId;
        event.ssrc = ssrc;
        event.streamType = RtcServerTelemetry::streamTypeName(streamType);
        event.direction = "receive";
        RtcServerTelemetry::EventWriter::instance().emit(event, true);
    };
    emitRegistered(ssrcA, 0);
    emitRegistered(ssrcCL, 1);
    emitRegistered(ssrcCH, 3);
    emitRegistered(ssrcSL, 2);
    emitRegistered(ssrcSH, 4);
#endif
}

// 校验用户是否是指定会议的创建者
void Kernel::removeMember(int meetingId, int userId)
{
    if (m_mapMeetingMembers.count(meetingId) > 0) {
        auto& vec = m_mapMeetingMembers[meetingId];
        vec.erase(remove(vec.begin(), vec.end(), userId), vec.end());
    }
    if (m_mapMutedUsers.count(meetingId) > 0) {
        m_mapMutedUsers[meetingId].erase(userId);
        if (m_mapMutedUsers[meetingId].empty())
            m_mapMutedUsers.erase(meetingId);
    }
    if (m_mapMemberUdp.count(meetingId) > 0) {
        m_mapMemberUdp[meetingId].erase(userId);
        if (m_mapMemberUdp[meetingId].empty())
            m_mapMemberUdp.erase(meetingId);
    }
    // 清理订阅（UDPServer::removeUserFromMeeting 中同步处理）
}

bool Kernel::isMeetingCreator(int meetingId, int userId)
{
    return getMeetingCreator(meetingId) == userId;
}

int Kernel::getMeetingCreator(int meetingId)
{
    char sql[256];
    sprintf(sql, "select creator_id from t_meeting where meeting_code = %d;", meetingId);
    list<string> lst;
    if (!m_sql.SelectMysql(sql, 1, lst) || lst.empty())
        return 0;
    return stoi(lst.front());
}

int Kernel::generateMeetingCode() {
    int code;
    char sql[256] = "";
    list<string> lstStr;
    do {
        code = 100000000 + rand() % 900000000;
        memset(sql, 0, sizeof(sql));
        sprintf(sql, "select id from t_meeting where meeting_code = %d;", code);
        lstStr.clear();
        if (!m_sql.SelectMysql(sql, 1, lstStr)) {
            continue;
        }
    } while (!lstStr.empty());
    return code;
}

// 广播给会议全体在线成员
void Kernel::broadcastToMeeting(int meetingCode, const char* data, int len, int excludeSockfd) {
    set<int> targetFds;
    {
        lock_guard<mutex> lock(m_mutex);
        if (m_mapMeetingMembers.count(meetingCode) == 0) return;
        for (int userId : m_mapMeetingMembers[meetingCode]) {
            if (m_mapIdToSockfd.count(userId) > 0) {
                int fd = m_mapIdToSockfd[userId];
                if (fd != excludeSockfd) {
                    targetFds.insert(fd);
                }
            }
        }
    }
    for (int fd : targetFds) {
        m_pTcpServer->sendData(data, len, fd);
    }
}
void Kernel::dealMeetingCreateRq(const char* data, int len, int sockfd) {
    cout << __func__ << endl;
    _STRU_MEETING_CREATE_RQ* rq = (_STRU_MEETING_CREATE_RQ*)data;
    _STRU_MEETING_CREATE_RS rs;

    int meetingCode = generateMeetingCode();
    char sql[512] = "";
    sprintf(sql, "insert into t_meeting (meeting_code, creator_id, creator_name) values (%d, %d, '%s');",
            meetingCode, rq->userId, m_sql.Escape(rq->userName).c_str());
    if (!m_sql.UpdateMysql(sql)) {
        rs.result = 1;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }

    memset(sql, 0, sizeof(sql));
    sprintf(sql, "insert into t_meeting_member (meeting_id, user_id, user_name) values (%d, %d, '%s');",
            meetingCode, rq->userId, m_sql.Escape(rq->userName).c_str());
    if (!m_sql.UpdateMysql(sql)) {
        rs.result = 1;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }

    rs.meetingId = meetingCode;
    rs.result = 0;
    m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);

    // 将创建者加入内存，并给自己发成员信息
    {
        lock_guard<mutex> lock(m_mutex);
        auto& v = m_mapMeetingMembers[meetingCode];
        if (find(v.begin(), v.end(), rq->userId) == v.end())
            v.push_back(rq->userId);
    }
    _STRU_MEETING_MEMBER_INFO memberInfo;
    memberInfo.meetingId = meetingCode;
    memberInfo.userId = rq->userId;
    memberInfo.isCreator = 1;  // 创建者即主持人
    memberInfo.ssrcAudio = rq->ssrcAudio;
    memberInfo.ssrcCameraLow  = rq->ssrcCameraLow;
    memberInfo.ssrcCameraHigh = rq->ssrcCameraHigh;
    memberInfo.ssrcScreenLow  = rq->ssrcScreenLow;
    memberInfo.ssrcScreenHigh = rq->ssrcScreenHigh;
    strcpy(memberInfo.userName, rq->userName);
    m_pTcpServer->sendData((char*)&memberInfo, sizeof(memberInfo), sockfd);

    registerSsrc(rq->ssrcAudio, rq->ssrcCameraLow, rq->ssrcCameraHigh,
                 rq->ssrcScreenLow, rq->ssrcScreenHigh, rq->userId, meetingCode);

    m_mapMemberUdp[meetingCode][rq->userId] = {rq->udpPort, rq->ssrcAudio,
        rq->ssrcCameraLow, rq->ssrcCameraHigh,
        rq->ssrcScreenLow, rq->ssrcScreenHigh};
    printf("[Kernel] CREATE addr: m_pUdpServer=%d udpPort=%u userId=%d meetingId=%d\n",
           (m_pUdpServer ? 1 : 0), rq->udpPort, rq->userId, meetingCode);
    if (m_pUdpServer && rq->udpPort > 0) {
        sockaddr_in clientAddr{};
        socklen_t addrLen = sizeof(clientAddr);
        if (getpeername(sockfd, (sockaddr*)&clientAddr, &addrLen) == 0) {
            clientAddr.sin_port = htons(rq->udpPort);
            printf("[Kernel] addMemberAddr userId=%d meetingId=%d ip=%s port=%d\n",
                   rq->userId, meetingCode,
                   inet_ntoa(clientAddr.sin_addr), ntohs(clientAddr.sin_port));
            m_pUdpServer->addMemberAddr(rq->userId, meetingCode, clientAddr);
        } else {
            printf("[Kernel] getpeername failed for userId=%d\n", rq->userId);
        }
    } else {
        printf("[Kernel] CREATE SKIP addMemberAddr: udpServer=%d udpPort=%u\n",
               (m_pUdpServer ? 1 : 0), rq->udpPort);
    }
#ifdef FEATURE_RTC_TEST_TELEMETRY
    RtcServerTelemetry::Event created;
    created.name = "server_join_success";
    created.result = "success";
    created.roomId = meetingCode;
    created.userId = rq->userId;
    RtcServerTelemetry::EventWriter::instance().emit(created, true);
#endif
}

// 处理加入会议请求
void Kernel::dealMeetingJoinRq(const char* data, int len, int sockfd) {
    cout << __func__ << endl;
    _STRU_MEETING_JOIN_RQ* rq = (_STRU_MEETING_JOIN_RQ*)data;
    _STRU_MEETING_JOIN_RS rs;
    rs.meetingId = rq->meetingId;

    char sql[512] = "";
    sprintf(sql, "select status from t_meeting where meeting_code = %d;", rq->meetingId);
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 1, lstStr) || lstStr.empty()) {
        rs.result = 1;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    int status = stoi(lstStr.front());
    if (status != 1) {
        rs.result = 2;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }

#ifdef FEATURE_TCP_REJOIN_TRACKING
    // Wait for cleanup of the old socket to finish before inspecting or
    // installing membership for the new socket.
    unique_lock<mutex> disconnectRejoinLock(m_disconnectRejoinMutex);
#endif
    bool isRejoin = false;
#ifdef FEATURE_TCP_REJOIN_TRACKING
    {
        lock_guard<mutex> lock(m_mutex);
        isRejoin = m_recentlyDisconnectedMembers.erase(
                    {rq->meetingId, rq->userId}) > 0;
    }
#endif
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "select id from t_meeting_member where meeting_id = %d and user_id = %d;",
            rq->meetingId, rq->userId);
    lstStr.clear();
    if (m_sql.SelectMysql(sql, 1, lstStr) && !lstStr.empty()) {
        isRejoin = true;
    }
    else {
        memset(sql, 0, sizeof(sql));
        sprintf(sql, "insert into t_meeting_member (meeting_id, user_id, user_name) values (%d, %d, '%s');",
                rq->meetingId, rq->userId, m_sql.Escape(rq->userName).c_str());
        if (!m_sql.UpdateMysql(sql)) {
            rs.result = 1;
            m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
            return;
        }
    }

#ifdef FEATURE_TCP_REJOIN_TRACKING
    if (isRejoin) {
        // A reconnect does not repeat LOGIN, so restore the identity binding that
        // handleDisconnect removed from the old TCP connection.
        {
            lock_guard<mutex> lock(m_mutex);
            m_mapIdToSockfd[rq->userId] = sockfd;
        }
        memset(sql, 0, sizeof(sql));
        sprintf(sql, "update t_user set status = %d where id = %d;",
                _DEF_STATUS_ONLINE, rq->userId);
        m_sql.UpdateMysql(sql);
        broadcastFriendStatus(rq->userId, _DEF_STATUS_ONLINE);
    }
#endif

    rs.result = 0;
    // 获取会议主持人 ID（用于 MEMBER_INFO 的 isCreator 判断）
    int creatorId = getMeetingCreator(rq->meetingId);
    {
        char csql[256] = "";
        rs.isCreator = (creatorId == rq->userId);
    }
    m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);

    memset(sql, 0, sizeof(sql));
    sprintf(sql, "select user_id, user_name from t_meeting_member where meeting_id = %d;",
            rq->meetingId);
    lstStr.clear();
    if (m_sql.SelectMysql(sql, 2, lstStr)) {
        while (!lstStr.empty()) {
            int memberId = stoi(lstStr.front());
            lstStr.pop_front();
            string memberName = lstStr.front();
            lstStr.pop_front();
            _STRU_MEETING_MEMBER_INFO memberInfo;
            memberInfo.meetingId = rq->meetingId;
            memberInfo.userId = memberId;
            memberInfo.isCreator = (memberId == creatorId);
            strcpy(memberInfo.userName, memberName.c_str());
            // 填充已有成员的 UDP/SSRC 信息，让新加入者能接收其媒体流
            auto itUdp = m_mapMemberUdp[rq->meetingId].find(memberId);
            if (itUdp != m_mapMemberUdp[rq->meetingId].end()) {
                memberInfo.udpPort = itUdp->second.udpPort;
                memberInfo.ssrcAudio = itUdp->second.ssrcAudio;
                memberInfo.ssrcCameraLow  = itUdp->second.ssrcCameraLow;
                memberInfo.ssrcCameraHigh = itUdp->second.ssrcCameraHigh;
                memberInfo.ssrcScreenLow  = itUdp->second.ssrcScreenLow;
                memberInfo.ssrcScreenHigh = itUdp->second.ssrcScreenHigh;
            }
            m_pTcpServer->sendData((char*)&memberInfo, sizeof(memberInfo), sockfd);
        }
    }

    {
        lock_guard<mutex> lock(m_mutex);
        auto& v = m_mapMeetingMembers[rq->meetingId];
        if (find(v.begin(), v.end(), rq->userId) == v.end())
            v.push_back(rq->userId);
    }
    // 通知其他成员 + 注册 SSRC + 绑定 UDP 地址（首次加入和 rejoin 都需执行）
    {
        _STRU_MEETING_JOIN_NOTIFY notify;
        notify.meetingId = rq->meetingId;
        notify.userId = rq->userId;
        notify.isCreator = (rq->userId == creatorId);
        strcpy(notify.userName, rq->userName);
        notify.udpPort = rq->udpPort;
        notify.ssrcAudio = rq->ssrcAudio;
        notify.ssrcCameraLow  = rq->ssrcCameraLow;
        notify.ssrcCameraHigh = rq->ssrcCameraHigh;
        notify.ssrcScreenLow  = rq->ssrcScreenLow;
        notify.ssrcScreenHigh = rq->ssrcScreenHigh;
        broadcastToMeeting(rq->meetingId, (char*)&notify, sizeof(notify), sockfd);

        registerSsrc(rq->ssrcAudio, rq->ssrcCameraLow, rq->ssrcCameraHigh,
                     rq->ssrcScreenLow, rq->ssrcScreenHigh, rq->userId, rq->meetingId);

        m_mapMemberUdp[rq->meetingId][rq->userId] = {rq->udpPort, rq->ssrcAudio,
            rq->ssrcCameraLow, rq->ssrcCameraHigh,
            rq->ssrcScreenLow, rq->ssrcScreenHigh};
        printf("[Kernel] JOIN addr: m_pUdpServer=%d udpPort=%u userId=%d meetingId=%d\n",
               (m_pUdpServer ? 1 : 0), rq->udpPort, rq->userId, rq->meetingId);
        if (m_pUdpServer && rq->udpPort > 0) {
            sockaddr_in clientAddr{};
            socklen_t addrLen = sizeof(clientAddr);
            if (getpeername(sockfd, (sockaddr*)&clientAddr, &addrLen) == 0) {
                clientAddr.sin_port = htons(rq->udpPort);
                printf("[Kernel] addMemberAddr userId=%d meetingId=%d ip=%s port=%d\n",
                       rq->userId, rq->meetingId,
                       inet_ntoa(clientAddr.sin_addr), ntohs(clientAddr.sin_port));
                m_pUdpServer->addMemberAddr(rq->userId, rq->meetingId, clientAddr);
            } else {
                printf("[Kernel] getpeername failed for userId=%d\n", rq->userId);
            }
        } else {
            printf("[Kernel] SKIP addMemberAddr: udpServer=%d udpPort=%u\n",
                   (m_pUdpServer ? 1 : 0), rq->udpPort);
        }
    }
#ifdef FEATURE_RTC_TEST_TELEMETRY
    RtcServerTelemetry::Event joined;
    joined.name = isRejoin ? "server_rejoin_success" : "server_join_success";
    joined.result = "success";
    joined.roomId = rq->meetingId;
    joined.userId = rq->userId;
    RtcServerTelemetry::EventWriter::instance().emit(joined, true);
#else
    (void)isRejoin;
#endif
}

// 处理退出会议请求
void Kernel::dealMeetingExitRq(const char* data, int len, int sockfd) {
    cout << __func__ << endl;
    _STRU_MEETING_EXIT_RQ* rq = (_STRU_MEETING_EXIT_RQ*)data;

    char sql[256] = "";
    sprintf(sql, "delete from t_meeting_member where meeting_id = %d and user_id = %d;",
            rq->meetingId, rq->userId);
    m_sql.UpdateMysql(sql);
    bool meetingEmpty = false;
    {
        lock_guard<mutex> lock(m_mutex);
        removeMember(rq->meetingId, rq->userId);
        meetingEmpty = (m_mapMeetingMembers.count(rq->meetingId) == 0 ||
                        m_mapMeetingMembers[rq->meetingId].empty());
    }

    // 清理退会用户的 SSRC 路由
    if (m_pUdpServer) {
        m_pUdpServer->removeUserFromMeeting(rq->userId, rq->meetingId);
    }

    // 最后一人离开 → 自动结束会议
    if (meetingEmpty) {
        sprintf(sql, "update t_meeting set status = 0 where meeting_code = %d;", rq->meetingId);
        m_sql.UpdateMysql(sql);
#ifdef FEATURE_TCP_REJOIN_TRACKING
        lock_guard<mutex> lock(m_mutex);
        for (auto it = m_recentlyDisconnectedMembers.begin();
             it != m_recentlyDisconnectedMembers.end(); ) {
            if (it->first == rq->meetingId) it = m_recentlyDisconnectedMembers.erase(it);
            else ++it;
        }
#endif
    }

    _STRU_MEETING_EXIT_NOTIFY notify;
    notify.meetingId = rq->meetingId;
    notify.userId = rq->userId;
    notify.isMeetingEnd = meetingEmpty ? 1 : 0;
    memset(sql, 0, sizeof(sql));
    sprintf(sql, "select name from t_user where id = %d;", rq->userId);
    list<string> lstStr;
    if (m_sql.SelectMysql(sql, 1, lstStr) && !lstStr.empty()) {
        strcpy(notify.userName, lstStr.front().c_str());
    } else {
        memset(notify.userName, 0, _DEF_MAX_LENGTH);
    }

    if (meetingEmpty) {
        // 会议室已空，直接发给退会者（broadcastToMeeting 找不到收件人）
        m_pTcpServer->sendData((char*)&notify, sizeof(notify), sockfd);
    } else {
        broadcastToMeeting(rq->meetingId, (char*)&notify, sizeof(notify), -1);
    }
#ifdef FEATURE_RTC_TEST_TELEMETRY
    RtcServerTelemetry::Event left;
    left.name = "server_leave_end";
    left.result = "success";
    left.roomId = rq->meetingId;
    left.userId = rq->userId;
    RtcServerTelemetry::EventWriter::instance().emit(left, true);
#endif
}

// 处理结束会议请求（仅主持人）
void Kernel::dealMeetingEndRq(const char* data, int len, int sockfd) {
    cout << __func__ << endl;
    _STRU_MEETING_EXIT_RQ* rq = (_STRU_MEETING_EXIT_RQ*)data;

    // 验证是否为主持人
    if (!isMeetingCreator(rq->meetingId, rq->userId)) return;

    // 清理该会议的 SSRC 路由表
    if (m_pUdpServer) {
        m_pUdpServer->clearMeeting(rq->meetingId);
    }

    // 清理该会议的禁言状态
    {
        lock_guard<mutex> lock(m_mutex);
        m_mapMutedUsers.erase(rq->meetingId);
        m_mapMemberUdp.erase(rq->meetingId);
#ifdef FEATURE_TCP_REJOIN_TRACKING
        for (auto it = m_recentlyDisconnectedMembers.begin();
             it != m_recentlyDisconnectedMembers.end(); ) {
            if (it->first == rq->meetingId) it = m_recentlyDisconnectedMembers.erase(it);
            else ++it;
        }
#endif
    }

    // 标记会议结束
    {
        char sql[256] = "";
        sprintf(sql, "update t_meeting set status = 0 where meeting_code = %d;", rq->meetingId);
        m_sql.UpdateMysql(sql);
    }

    // 获取用户名
    char userName[_DEF_MAX_LENGTH] = {0};
    {
        char sql[256] = "";
        sprintf(sql, "select name from t_user where id = %d;", rq->userId);
        list<string> lstStr;
        if (m_sql.SelectMysql(sql, 1, lstStr) && !lstStr.empty()) {
            strcpy(userName, lstStr.front().c_str());
        }
    }

    _STRU_MEETING_EXIT_NOTIFY notify;
    notify.meetingId = rq->meetingId;
    notify.userId = rq->userId;
    strcpy(notify.userName, userName);
    notify.isMeetingEnd = 1;
    broadcastToMeeting(rq->meetingId, (char*)&notify, sizeof(notify), -1);
#ifdef FEATURE_RTC_TEST_TELEMETRY
    RtcServerTelemetry::Event ended;
    ended.name = "server_meeting_ended";
    ended.result = "success";
    ended.roomId = rq->meetingId;
    ended.userId = rq->userId;
    RtcServerTelemetry::EventWriter::instance().emit(ended, true);
#endif
}

// 处理会议聊天请求
void Kernel::dealMeetingChatRq(const char* data, int len, int sockfd) {
    cout << __func__ << endl;
    _STRU_MEETING_CHAT_RQ* rq = (_STRU_MEETING_CHAT_RQ*)data;

    // 禁言检查：被禁言者不能发聊天消息
    {
        lock_guard<mutex> lock(m_mutex);
        if (m_mapMutedUsers.count(rq->meetingId) > 0) {
            auto& mutedSet = m_mapMutedUsers[rq->meetingId];
            if (mutedSet.count(rq->userId) > 0) {
                return;  // 被禁言，静默丢弃
            }
        }
    }

    _STRU_MEETING_CHAT_NOTIFY notify;
    memset(&notify, 0, sizeof(notify));
    notify.type = _DEF_MEETING_CHAT_NOTIFY;
    notify.meetingId = rq->meetingId;
    notify.userId = rq->userId;
    char sql[256] = "";
    sprintf(sql, "select name from t_user where id = %d;", rq->userId);
    list<string> lstStr;
    if (m_sql.SelectMysql(sql, 1, lstStr) && !lstStr.empty()) {
        strcpy(notify.userName, lstStr.front().c_str());
    }
    strcpy(notify.content, rq->content);

    broadcastToMeeting(rq->meetingId, (char*)&notify, sizeof(notify), -1);
}

// 一对一私聊：接收→查库获取发送者名→点对点转发给接收者
void Kernel::dealUserChatRq(const char* data, int len, int sockfd) {
    lock_guard<mutex> lock(m_mutex);
    (void)len; (void)sockfd;
    _STRU_USER_CHAT_RQ* rq = (_STRU_USER_CHAT_RQ*)data;

    // 1. 查库获取发送者姓名
    _STRU_USER_CHAT_NOTIFY notify;
    memset(&notify, 0, sizeof(notify));
    notify.type = _DEF_USER_CHAT_NOTIFY;
    notify.senderId = rq->senderId;
    char sql[256] = "";
    sprintf(sql, "select name from t_user where id = %d;", rq->senderId);
    list<string> lstStr;
    if (m_sql.SelectMysql(sql, 1, lstStr) && !lstStr.empty()) {
        strcpy(notify.senderName, lstStr.front().c_str());
    }
    strcpy(notify.content, rq->content);

    // 2. 检查接收者是否在线
    if (m_mapIdToSockfd.count(rq->receiverId) > 0) {
        m_pTcpServer->sendData((char*)&notify, sizeof(notify),
                              m_mapIdToSockfd[rq->receiverId]);
    }
    // 离线 → MVP 阶段静默丢弃，后续可加离线消息队列
}

void Kernel::dealMeetingAudioRq(const char* data, int len, int sockfd) {
    _STRU_MEETING_AUDIO_RQ* rq = (_STRU_MEETING_AUDIO_RQ*)data;
    // 禁言检查：被禁言者的音频包丢弃不转发
    {
        lock_guard<mutex> lock(m_mutex);
        if (m_mapMutedUsers.count(rq->meetingId) > 0) {
            auto& mutedSet = m_mapMutedUsers[rq->meetingId];
            if (mutedSet.count(rq->userId) > 0) {
                return;  // 被禁言，静默丢弃
            }
        }
    }
    broadcastToMeeting(rq->meetingId, data, len, sockfd);
}

void Kernel::dealMeetingVideoRq(const char* data, int len, int sockfd) {
    _STRU_MEETING_VIDEO_RQ* rq = (_STRU_MEETING_VIDEO_RQ*)data;
    broadcastToMeeting(rq->meetingId, data, len, sockfd);
}

void Kernel::handleDisconnect(int sockfd) {
#ifdef FEATURE_TCP_REJOIN_TRACKING
    // Keep the marker, DB/UDP removal and offline notification ordered before
    // any rejoin can install the replacement socket and media routes.
    unique_lock<mutex> disconnectRejoinLock(m_disconnectRejoinMutex);
#endif
    // 先在锁内找到 userId、收集受影响的会议并清理内存数据
    int userId = -1;
    vector<int> affectedMeetings;
    {
        lock_guard<mutex> lock(m_mutex);
        for (auto& pair : m_mapIdToSockfd) {
            if (pair.second == sockfd) {
                userId = pair.first;
                break;
            }
        }
        if (userId == -1) return;
        cout << "handleDisconnect userId=" << userId << " sockfd=" << sockfd << endl;

        // 遍历所有会议，移除该用户 + 清理禁言状态
        for (auto& meetingPair : m_mapMeetingMembers) {
            int meetingId = meetingPair.first;
            auto& members = meetingPair.second;
            if (find(members.begin(), members.end(), userId) != members.end()) {
                members.erase(remove(members.begin(), members.end(), userId), members.end());
                affectedMeetings.push_back(meetingId);
#ifdef FEATURE_TCP_REJOIN_TRACKING
                m_recentlyDisconnectedMembers.insert({meetingId, userId});
#endif
            }
        }
        // 清理禁言状态
        for (auto& mutePair : m_mapMutedUsers) {
            mutePair.second.erase(userId);
        }
        m_mapIdToSockfd.erase(userId);
    }

    // 清理该用户在所有会议中的 SSRC 路由 + 数据库成员记录
    for (int meetingId : affectedMeetings) {
        if (m_pUdpServer) {
            m_pUdpServer->removeUserFromMeeting(userId, meetingId);
        }
        char sql[256];
        sprintf(sql, "delete from t_meeting_member where meeting_id = %d and user_id = %d;",
                meetingId, userId);
        m_sql.UpdateMysql(sql);
    }

    // 锁外: 从数据库获取用户名
    char userName[_DEF_MAX_LENGTH] = {0};
    {
        char sql[256];
        sprintf(sql, "select name from t_user where id = %d;", userId);
        list<string> lstStr;
        if (m_sql.SelectMysql(sql, 1, lstStr) && !lstStr.empty()) {
            strcpy(userName, lstStr.front().c_str());
        }
    }

    // 锁外: 广播退出通知 (broadcastToMeeting 内部会自己加锁)
    for (int meetingId : affectedMeetings) {
        _STRU_MEETING_EXIT_NOTIFY notify;
        notify.meetingId = meetingId;
        notify.userId = userId;
        strcpy(notify.userName, userName);
        broadcastToMeeting(meetingId, (char*)&notify, sizeof(notify), sockfd);
    }

    // 更新用户状态为离线 + 通知所有在线好友
    {
        char sql[256];
        sprintf(sql, "update t_user set status = %d where id = %d;", _DEF_STATUS_OFFLINE, userId);
        m_sql.UpdateMysql(sql);
    }
    broadcastFriendStatus(userId, _DEF_STATUS_OFFLINE);
}

// 处理踢人请求（仅主持人可操作）
void Kernel::dealMeetingKickRq(const char* data, int len, int sockfd) {
    (void)len;
    _STRU_MEETING_KICK_RQ* rq = (_STRU_MEETING_KICK_RQ*)data;
    cout << __func__ << " userId=" << rq->userId << " target=" << rq->targetUserId << endl;

    // 验证操作者是否为主持人
    if (!isMeetingCreator(rq->meetingId, rq->userId)) return;

    // 不能踢自己
    if (rq->targetUserId == rq->userId) return;

    // 从数据库删除被踢成员的会议记录
    {
        char sql[256] = "";
        sprintf(sql, "delete from t_meeting_member where meeting_id = %d and user_id = %d;",
                rq->meetingId, rq->targetUserId);
        m_sql.UpdateMysql(sql);
    }

    // 从内存移除 + 清理禁言状态
    {
        lock_guard<mutex> lock(m_mutex);
        removeMember(rq->meetingId, rq->targetUserId);
#ifdef FEATURE_TCP_REJOIN_TRACKING
        m_recentlyDisconnectedMembers.erase({rq->meetingId, rq->targetUserId});
#endif
    }
    if (m_pUdpServer) {
        m_pUdpServer->removeUserFromMeeting(rq->targetUserId, rq->meetingId);
    }

    // 获取被踢者用户名
    char targetName[_DEF_MAX_LENGTH] = {0};
    {
        char sql[256] = "";
        sprintf(sql, "select name from t_user where id = %d;", rq->targetUserId);
        list<string> lstStr;
        if (m_sql.SelectMysql(sql, 1, lstStr) && !lstStr.empty()) {
            strcpy(targetName, lstStr.front().c_str());
        }
    }

    // 广播退出通知（告知全体成员有人被踢）
    _STRU_MEETING_EXIT_NOTIFY exitNotify;
    exitNotify.meetingId = rq->meetingId;
    exitNotify.userId = rq->targetUserId;
    exitNotify.isMeetingEnd = 0;
    strcpy(exitNotify.userName, targetName);
    broadcastToMeeting(rq->meetingId, (char*)&exitNotify, sizeof(exitNotify), -1);

    // 点对点发送踢人通知给被踢者
    if (m_mapIdToSockfd.count(rq->targetUserId) > 0) {
        _STRU_MEETING_KICK_NOTIFY kickNotify;
        kickNotify.meetingId = rq->meetingId;
        m_pTcpServer->sendData((char*)&kickNotify, sizeof(kickNotify),
                              m_mapIdToSockfd[rq->targetUserId]);
    }
}

// 处理禁言请求（仅主持人可操作）
void Kernel::dealMeetingMuteRq(const char* data, int len, int sockfd) {
    (void)len;
    _STRU_MEETING_MUTE_RQ* rq = (_STRU_MEETING_MUTE_RQ*)data;
    cout << __func__ << " userId=" << rq->userId << " target=" << rq->targetUserId
         << " muted=" << rq->isMuted << endl;

    // 验证操作者是否为主持人
    if (!isMeetingCreator(rq->meetingId, rq->userId)) return;

    // 不能禁言自己
    if (rq->targetUserId == rq->userId) return;

    // 更新内存中的禁言状态
    {
        lock_guard<mutex> lock(m_mutex);
        if (rq->isMuted) {
            m_mapMutedUsers[rq->meetingId].insert(rq->targetUserId);
        } else {
            if (m_mapMutedUsers.count(rq->meetingId) > 0) {
                m_mapMutedUsers[rq->meetingId].erase(rq->targetUserId);
                if (m_mapMutedUsers[rq->meetingId].empty()) {
                    m_mapMutedUsers.erase(rq->meetingId);
                }
            }
        }
    }

    // 广播禁言通知给全体成员（主持人和被禁言者都需要更新 UI）
    _STRU_MEETING_MUTE_NOTIFY muteNotify;
    muteNotify.meetingId = rq->meetingId;
    muteNotify.userId = rq->targetUserId;
    muteNotify.isMuted = rq->isMuted;
    broadcastToMeeting(rq->meetingId, (char*)&muteNotify, sizeof(muteNotify), -1);
}

//处理获取好友请求列表
void Kernel::dealGetFriendRequestsRq(const char* data, int len, int sockfd) {
    (void)len;
    _STRU_GET_FRIEND_REQUESTS_RQ* rq = (_STRU_GET_FRIEND_REQUESTS_RQ*)data;
    cout << __func__ << " userId=" << rq->userId << endl;

    _STRU_GET_FRIEND_REQUESTS_RS rs;
    char sql[1024] = "";
    sprintf(sql, "select rq.id, rq.from_user_id, usr.name from t_friend_requests rq inner join t_user usr on rq.from_user_id = usr.id where rq.to_user_id = %d and rq.status = 0 limit %d;",
            rq->userId, _DEF_MAX_FRIEND_REQUESTS);
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 3, lstStr)) {
        cout << "查询数据库失败:" << sql << endl;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    rs.count = 0;
    while (!lstStr.empty()) {
        if (rs.count >= _DEF_MAX_FRIEND_REQUESTS) break;
        rs.items[rs.count].requestId = stoi(lstStr.front());
        lstStr.pop_front();
        rs.items[rs.count].fromId = stoi(lstStr.front());
        lstStr.pop_front();
        strcpy(rs.items[rs.count].fromName, lstStr.front().c_str());
        lstStr.pop_front();
        rs.count++;
    }
    m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
}

//处理好友请求操作（同意/拒绝）
void Kernel::dealFriendRequestActionRq(const char* data, int len, int sockfd) {
    (void)len;
    _STRU_FRIEND_REQUEST_ACTION_RQ* rq = (_STRU_FRIEND_REQUEST_ACTION_RQ*)data;

    _STRU_FRIEND_REQUEST_ACTION_RS rs;
    rs.requestId = rq->requestId;
    rs.action = rq->action;

    char sql[1024] = "";
    //验证请求是否存在
    sprintf(sql, "select id, from_user_id, to_user_id from t_friend_requests where id = %d and status = 0;",
            rq->requestId);
    list<string> lstStr;
    if (!m_sql.SelectMysql(sql, 3, lstStr) || lstStr.empty()) {
        cerr << "[DEAL_FR_ACTION] 请求不存在或已处理" << endl;
        rs.result = 1;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
        return;
    }
    lstStr.pop_front();  // 跳过 id 列（已验证存在）
    int fromId = stoi(lstStr.front());  // from_user_id
    lstStr.pop_front();
    int toId = stoi(lstStr.front());    // to_user_id
    lstStr.pop_front();
    lstStr.clear();

    if (rq->action == _DEF_REQUEST_REFUSE_ACTION) {
        //拒绝：标记请求状态为2（已拒绝）
        memset(sql, 0, sizeof(sql));
        sprintf(sql, "update t_friend_requests set status = 2 where id = %d;", rq->requestId);
        m_sql.UpdateMysql(sql);
        rs.result = 0;
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
    } else if (rq->action == _DEF_REQUEST_ACCEPT) {
        //同意：建立好友关系
        //更新请求状态
        memset(sql, 0, sizeof(sql));
        sprintf(sql, "update t_friend_requests set status = 1 where id = %d;", rq->requestId);
        if (!m_sql.UpdateMysql(sql)) {
            rs.result = 1;
            m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
            return;
        }
        //检查是否已经是好友
        memset(sql, 0, sizeof(sql));
        sprintf(sql, "select id from t_friend where (user_id = %d and friend_id = %d) or (user_id = %d and friend_id = %d);",
                fromId, toId, toId, fromId);
        if (!m_sql.SelectMysql(sql, 1, lstStr)) {
            rs.result = 1;
            m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
            return;
        }
        if (lstStr.empty()) {
            //插入双向好友关系
            memset(sql, 0, sizeof(sql));
            sprintf(sql, "insert into t_friend (user_id, friend_id) values (%d, %d), (%d, %d);",
                    fromId, toId, toId, fromId);
            if (!m_sql.UpdateMysql(sql)) {
                rs.result = 1;
                m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
                return;
            }
        }
        rs.result = 0;
        // 先发 1010 再发 1033：确保客户端 onReadyRead 循环中先创建好友条目再弹对话框
        _STRU_FRIEND_INFO infoFrom, infoTo;
        getInfoById(fromId, &infoFrom);
        getInfoById(toId, &infoTo);
        if (m_mapIdToSockfd.count(fromId))
            m_pTcpServer->sendData((char*)&infoTo, sizeof(infoTo), m_mapIdToSockfd[fromId]);
        if (m_mapIdToSockfd.count(toId))
            m_pTcpServer->sendData((char*)&infoFrom, sizeof(infoFrom), m_mapIdToSockfd[toId]);
        m_pTcpServer->sendData((char*)&rs, sizeof(rs), sockfd);
    }
}

// IDR 关键帧请求转发：新加入者 → 已有成员
void Kernel::dealMeetingIdrRequest(const char* data, int len, int sockfd)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_IDR_REQUEST))) return;
    lock_guard<mutex> lock(m_mutex);
    auto* req = (_STRU_MEETING_IDR_REQUEST*)data;
    auto it = m_mapIdToSockfd.find(req->targetUserId);
    if (it != m_mapIdToSockfd.end()) {
        cout << "[Kernel] IDR request forwarded: meeting=" << req->meetingId
             << " targetUserId=" << req->targetUserId
             << " videoSource=" << req->videoSource << endl;
        m_pTcpServer->sendData(data, len, it->second);
    }
}

// NACK 丢包重传转发：接收端 → 发送端（通过 SSRC 查找目标 userId）
void Kernel::dealMeetingNackRq(const char* data, int len, int sockfd)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_NACK_RQ))) return;
    lock_guard<mutex> lock(m_mutex);
    auto* nack = (_STRU_MEETING_NACK_RQ*)data;

    // NACK 去重：同一 {meetingId, ssrc, firstLostSeq} 100ms 内只转发一次
    // 若新 NACK 的 count 更大（覆盖范围更广），则更新记录并继续转发
    {
        NackDedupKey key{nack->meetingId, nack->ssrc, nack->firstLostSeq};
        auto now = chrono::duration_cast<chrono::milliseconds>(
            chrono::steady_clock::now().time_since_epoch()).count();
        auto it = m_nackDedup.find(key);
        if (it != m_nackDedup.end()) {
            if ((now - it->second.timestamp) < 100) {
                if (nack->count <= it->second.maxCount)
                    return;  // 已覆盖，跳过
                // 新 count 更大 → 更新记录并放行
                it->second.maxCount = nack->count;
            }
            it->second.timestamp = now;
        } else {
            m_nackDedup[key] = {now, nack->count};
        }

        // 定期清理过期条目（超过 300ms 无命中），防止长期运行后 map 膨胀
        if (m_nackDedup.size() > 500) {
            auto dit = m_nackDedup.begin();
            while (dit != m_nackDedup.end()) {
                if (now - dit->second.timestamp > 300)
                    dit = m_nackDedup.erase(dit);
                else
                    ++dit;
            }
        }
    }

    // 在 m_mapMemberUdp 中查找 SSRC 对应的 userId
    int targetUserId = -1;
    auto meetingIt = m_mapMemberUdp.find(nack->meetingId);
    if (meetingIt != m_mapMemberUdp.end()) {
        for (auto& kv : meetingIt->second) {
            auto& info = kv.second;
            if (info.ssrcAudio == nack->ssrc ||
                info.ssrcCameraLow  == nack->ssrc ||
                info.ssrcCameraHigh == nack->ssrc ||
                info.ssrcScreenLow  == nack->ssrc ||
                info.ssrcScreenHigh == nack->ssrc) {
                targetUserId = kv.first;
                break;
            }
        }
    }

    if (targetUserId > 0) {
        auto it = m_mapIdToSockfd.find(targetUserId);
        if (it != m_mapIdToSockfd.end()) {
            m_pTcpServer->sendData(data, len, it->second);
        }
    }
}

// 处理订阅请求：客户端声明要收哪些发布者的流
void Kernel::dealMeetingSubscribeRq(const char* data, int len, int sockfd)
{
    if (len < static_cast<int>(sizeof(_STRU_MEETING_SUBSCRIBE_RQ))) return;
    auto* rq = (_STRU_MEETING_SUBSCRIBE_RQ*)data;

    // 从 TCP 连接反查 userId，防止伪造
    int subscriberId = -1;
    {
        lock_guard<mutex> lock(m_mutex);
        auto it = m_mapIdToSockfd.find(rq->userId);
        if (it != m_mapIdToSockfd.end() && it->second == sockfd) {
            subscriberId = rq->userId;
        }
    }
    if (subscriberId < 0) return;

    set<int> publisherIds;
    for (int i = 0; i < rq->count && i < _DEF_MAX_SUBSCRIBE_TARGETS; i++) {
        publisherIds.insert(rq->publisherIds[i]);
    }

    if (m_pUdpServer) {
        m_pUdpServer->updateSubscription(rq->meetingId, subscriberId, publisherIds);
        printf("[Kernel] SUBSCRIBE meetingId=%d subscriber=%d count=%zu\n",
               rq->meetingId, subscriberId, publisherIds.size());
#ifdef FEATURE_RTC_TEST_TELEMETRY
        RtcServerTelemetry::Event subscribed;
        subscribed.name = "server_subscription_updated";
        subscribed.result = "success";
        subscribed.roomId = rq->meetingId;
        subscribed.userId = subscriberId;
        RtcServerTelemetry::EventWriter::instance().emit(subscribed, true);
#endif
    }
}

// 处理心跳 PING：原样回 PONG
void Kernel::dealHeartbeatPing(const char* data, int len, int sockfd) {
    if (len < static_cast<int>(sizeof(_STRU_HEARTBEAT_PING))) return;
    auto* ping = (_STRU_HEARTBEAT_PING*)data;
    _STRU_HEARTBEAT_PONG pong;
    pong.userId = ping->userId;
    pong.meetingId = ping->meetingId;
    m_pTcpServer->sendData((char*)&pong, sizeof(pong), sockfd);
}
