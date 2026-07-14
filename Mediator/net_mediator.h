#pragma once
#include <QObject>
#include <memory>

class Net;

class NetMediator : public QObject {
    Q_OBJECT
public:
    NetMediator() = default;
    ~NetMediator() override;
	//打开网络
	virtual bool openNet() = 0;
	//关闭网络
	virtual void closeNet() = 0;
	//发送数据
	virtual bool sendData(const char* data, int len) = 0;
	//设置服务端地址
	virtual void setServerAddr(const char* ip, unsigned short port) = 0;
	//转发数据
    virtual void transmitData(const char* data, int len) = 0;
    // TCP 连接意外断开回调（由 recvData 线程调用，子类 emit 信号通知上层）
    virtual void onDisconnected() = 0;

protected:
    std::unique_ptr<Net> m_pNet;

signals:
    //发送数据的信号
    void sig_dealData(const char* data, int len);
};
