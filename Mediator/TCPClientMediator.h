#pragma once
#include"INetMediator.h"

class SendThread;
class TCPClient;

class TCPClientMediator : public INetMediator {
    Q_OBJECT
public:
	TCPClientMediator();
	~TCPClientMediator();
	//打开网络
	bool openNet();
	//关闭网络
	void closeNet();
	//发送数据（异步：根据 data 类型自动分派优先级后入队，立即返回）
	bool sendData(char* data, int len, long to);
	//转发数据
    void transmitData(char* data, int len, long from);

	// 全局背压：网络层低优队列积压量 + 原始原子指针（ScreenShare 抓屏前检查）
	int sendQueueBackpressure() const;
	std::atomic<int>* lowQueueDepthPtr() const;  // 返回 SendThread::lowQueueDepth 指针

signals:
	// 摄像头视频帧被网络层丢弃 → 编码器须下一帧强制输出 IDR
	void sig_cameraFrameDropped();

private:
	SendThread* m_pSendThread;
	// 缓存丢帧信号转发连接
	QMetaObject::Connection m_dropConn;
};