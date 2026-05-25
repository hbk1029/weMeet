#include"TCPClientMediator.h"
#include"../Net/TCPClient.h"
#include"../Net/network_send_worker.h"
#include"../Net/def.h"
#include <QCoreApplication>
#include <QFile>
#include <QTextStream>
#include <QDateTime>
#include <QDir>
#include <QDebug>

//打开网络
bool TCPClientMediator::openNet() {
	QDir().mkpath("C:\\temp");
	bool ok = m_INet->initNet();
	if (ok && !m_pSendThread) {
		m_pSendThread = new SendThread(static_cast<TCPClient*>(m_INet), this);

		// 转发丢帧信号：SendThread → TCPClientMediator → Kernel → MeetingDialog → 编码器
		m_dropConn = connect(m_pSendThread, &SendThread::sig_cameraFrameDropped,
		                     this, &TCPClientMediator::sig_cameraFrameDropped,
		                     Qt::AutoConnection);

		m_pSendThread->start();
		qDebug() << "[TCPClientMediator] SendThread started (dual-priority)";
	}
	return ok;
}
//关闭网络：先停线程，再关 socket
void TCPClientMediator::closeNet() {
	if (m_pSendThread) {
		disconnect(m_dropConn);
		m_pSendThread->stopAndWait(3000);
		delete m_pSendThread;
		m_pSendThread = nullptr;
	}
	m_INet->uninitNet();
}
// 全局背压
int TCPClientMediator::sendQueueBackpressure() const {
	if (!m_pSendThread) return 0;
	return m_pSendThread->lowQueueDepth.load(std::memory_order_acquire);
}
std::atomic<int>* TCPClientMediator::lowQueueDepthPtr() const {
	if (!m_pSendThread) return nullptr;
	return &m_pSendThread->lowQueueDepth;
}

//发送数据（异步：根据协议类型自动分级）
bool TCPClientMediator::sendData(char* data, int len, long to) {
	Q_UNUSED(to);
	if (!m_pSendThread || !data || len <= 0) return false;

	// ---- 自动判定优先级 + 可丢弃标记 ----
	SendPriority pri = SendPriority::HIGH;
	bool droppable = false;  // 高优队列满时是否可丢弃（仅摄像头帧为 true）

	if (len >= static_cast<int>(sizeof(int))) {
		int type = *reinterpret_cast<int*>(data);

		if (type == _DEF_MEETING_VIDEO_RQ
		    && len >= static_cast<int>(sizeof(_STRU_MEETING_VIDEO_RQ) - sizeof(_STRU_MEETING_VIDEO_RQ().data))) {
			int* fields = reinterpret_cast<int*>(data);
			int videoSource = fields[5];
			if (videoSource == STREAM_SCREEN) {
				pri = SendPriority::LOW;
			} else {
				// STREAM_CAMERA → HIGH 但可丢弃（高优队满时最先牺牲）
				droppable = true;
			}
		}
		// 音频(type==_DEF_MEETING_AUDIO_RQ) 和控制：HIGH + droppable=false，永不丢弃
	}

	m_pSendThread->enqueue(QByteArray(data, len), pri, droppable);
	return true;
}
//转发数据
void TCPClientMediator::transmitData(char* data, int len, long from) {
    int type = *(int*)data;
    QFile f(QString("C:\\temp\\chat_debug_%1.log").arg(QCoreApplication::applicationPid()));
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        QTextStream s(&f);
        s << QDateTime::currentDateTime().toString("hh:mm:ss.zzz")
          << " TCP_RECV type=" << type << " len=" << len << "\n";
        f.close();
    }
    Q_EMIT sig_dealData(data, len, from);
}

TCPClientMediator::TCPClientMediator() : m_pSendThread(nullptr) {
	m_INet = new TCPClient(this);
}
TCPClientMediator::~TCPClientMediator() {
	if (m_pSendThread) {
		m_pSendThread->stopAndWait(3000);
		delete m_pSendThread;
	}
}
