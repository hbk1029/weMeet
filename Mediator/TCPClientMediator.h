#pragma once
#include"INetMediator.h"
#include <atomic>

class TCPClient;

class TCPClientMediator : public INetMediator {
    Q_OBJECT
public:
	TCPClientMediator();
	~TCPClientMediator();
	//打开网络
	bool openNet() override;
	//关闭网络
	void closeNet() override;
	//发送数据（信令直发，TCP 阻塞 send）
	bool sendData(char* data, int len, long to) override;
	//转发数据
    void transmitData(char* data, int len, long from) override;

	// 全局背压（兼容旧接口，新架构走 UdpClientMediator）
	int sendQueueBackpressure() const;
	std::atomic<int>* lowQueueDepthPtr() const;

signals:
	// 摄像头视频帧被网络层丢弃 → 编码器须下一帧强制输出 IDR（保留兼容，实际不再触发）
	void sig_cameraFrameDropped();

private:
	void* m_pSendThread = nullptr;  // 保留成员占位，兼容旧引用（不再使用）
};