#pragma once
#include <memory>
#include <string>
#include "mysql/mysql.h"
#include "net/udp_server.h"
#include "control/online_users.h"
#include "control/user_service.h"
#include "control/meeting_service.h"

class TCPServer;

class Kernel {
public:
    Kernel();
    ~Kernel();

    bool start();
    void run();
    void stop();

private:
    bool loadServerConfig(std::string& ip, unsigned short& tcpPort, unsigned short& udpPort);
    void onPacket(const char* data, int len, int sockfd);
    void onDisconnect(int sockfd);
    void handleHeartbeat(int sockfd);

    std::unique_ptr<TCPServer>      m_tcpServer;
    std::unique_ptr<UDPServer>      m_udpServer;
    MySQL                           m_sql;
    OnlineUsers                     m_onlineUsers;
    std::unique_ptr<MeetingService> m_meetingService;
    std::unique_ptr<UserService>    m_userService;
};
