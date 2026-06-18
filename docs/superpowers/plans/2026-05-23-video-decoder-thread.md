# H.264 解码线程化 + 视频帧背压控制 实现计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 将 H.264 远端视频解码从主线程移到独立 Worker 线程，加入环形缓冲背压控制，解决 UI 卡顿

**Architecture:** 新增 `VideoDecoder` 类（Worker 线程 + 环形缓冲队列），解码后通过 `sig_decodedImage(QImage)` 信号传回主线程渲染。`Video_Write`/`OpenGLRender` 剥离 H.264 解码逻辑，只保留 `slot_updateImage` + 渲染

**Tech Stack:** Qt 5.15.2 MinGW 32bit, FFmpeg 4.2.2, QThread + QMutex

---

## 文件结构

| 文件 | 操作 | 职责 |
|------|------|------|
| `VideoApi/video_decoder.h` | 新增 | VideoDecoder 类声明 |
| `VideoApi/video_decoder.cpp` | 新增 | Worker 线程 + 环形缓冲 + H.264 解码 |
| `VideoApi/video_write.h` | 修改 | 移除 H.264 成员，新增 `slot_updateImage` |
| `VideoApi/video_write.cpp` | 修改 | 剥离 H.264 解码，保留纯渲染 |
| `VideoApi/opengl_render.h` | 修改 | 移除 H.264 成员，保留 `slot_updateImage` |
| `VideoApi/opengl_render.cpp` | 修改 | 剥离 H.264 解码，保留 OpenGL 渲染 |
| `WeMeetClient.pro` | 修改 | 添加 video_decoder 编译 |
| `meetingdialog.h` | 修改 | 添加 VideoDecoder 成员和 getter |
| `meetingdialog.cpp` | 修改 | 创建 VideoDecoder，连接信号 |
| `kernel.cpp` | 修改 | `dealMeetingVideoNotify` 路由到 VideoDecoder |

---

### Task 1: 创建 VideoDecoder 头文件

**Files:**
- Create: `VideoApi/video_decoder.h`

- [ ] **Step 1: 编写头文件**

```cpp
#ifndef VIDEO_DECODER_H
#define VIDEO_DECODER_H

#include <QObject>
#include <QThread>
#include <QImage>
#include <QList>
#include <QMutex>
#include <QByteArray>

#define USE_H264
#ifdef USE_H264
extern "C" {
#include "libavcodec/avcodec.h"
#include "libswscale/swscale.h"
#include "libavutil/imgutils.h"
}
#endif

// H.264 解码器 — 独立 Worker 线程
// 主线程投递编码数据 → 环形缓冲队列 → Worker 线程解码 → sig_decodedImage 传回主线程
class VideoDecoder : public QObject
{
    Q_OBJECT
public:
    explicit VideoDecoder(QObject *parent = nullptr);
    ~VideoDecoder();

public slots:
    // 主线程投递编码数据（通过 QMetaObject::invokeMethod 跨线程调用）
    void slot_decodePacket(QByteArray data);

signals:
    // Worker 线程解码完成后发射，QImage 跨线程安全深拷贝
    void sig_decodedImage(QImage img);

private:
    void processQueue();        // Worker 线程：从队列取包解码
    bool initH264Decoder();     // 初始化 H.264 解码器（首次调用时懒初始化）
    void releaseH264Decoder();  // 释放解码器资源
    void ensureSwsContext(int width, int height, AVPixelFormat fmt); // 确保 SwsContext 匹配尺寸

    // Worker 线程
    QThread* m_pWorkerThread;

    // H.264 解码
    AVCodecContext* m_pDecCtx;
    AVFrame* m_pDecFrame;
    SwsContext* m_pSwsCtx;
    bool m_isDecoderReady;
    int m_lastWidth;   // 上一次 SwsContext 对应的宽度（避免访问 SwsContext 内部字段）
    int m_lastHeight;  // 上一次 SwsContext 对应的高度

    // 环形缓冲队列（背压控制）
    static const int MAX_QUEUE_SIZE = 4;
    QList<QByteArray> m_packetQueue;
    QMutex m_queueMutex;
};

#endif // VIDEO_DECODER_H
```

- [ ] **Step 2: 验证头文件语法**

```bash
g++ -std=c++11 -I/d/SDKs/Qt/5.15.2/mingw81_32/include -I/d/SDKs/Qt/5.15.2/mingw81_32/include/QtCore -I/d/SDKs/Qt/5.15.2/mingw81_32/include/QtGui -I/d/Projects/dev-projects/cpp/qt/demo/WeMeetClient/ffmpeg-4.2.2/include -I/d/Projects/dev-projects/cpp/qt/demo/WeMeetClient/VideoApi -fsyntax-only /d/Projects/dev-projects/cpp/qt/demo/WeMeetClient/VideoApi/video_decoder.h
```

Expected: 无错误输出（可能有 Qt 无关的 warning，忽略）

---

### Task 2: 创建 VideoDecoder 实现文件

**Files:**
- Create: `VideoApi/video_decoder.cpp`

- [ ] **Step 1: 编写实现文件**

```cpp
#include "video_decoder.h"
#include "tracelog.h"
#include <QDebug>
#include <QDateTime>

VideoDecoder::VideoDecoder(QObject *parent)
    : QObject(parent)
    , m_pWorkerThread(nullptr)
    , m_pDecCtx(nullptr)
    , m_pDecFrame(nullptr)
    , m_pSwsCtx(nullptr)
    , m_isDecoderReady(false)
    , m_lastWidth(0)
    , m_lastHeight(0)
{
    // 参考 threadworker 模式：创建线程 → moveToThread → 启动
    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("VideoDecoderThread");
    this->moveToThread(m_pWorkerThread);
    m_pWorkerThread->start();

    qDebug() << "[VideoDecoder] Worker 线程已启动";
}

VideoDecoder::~VideoDecoder()
{
    releaseH264Decoder();

    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }
    qDebug() << "[VideoDecoder] 已销毁";
}

// 主线程通过 QMetaObject::invokeMethod 跨线程调用此槽
void VideoDecoder::slot_decodePacket(QByteArray data)
{
    // --- 环形缓冲入队（背压控制）---
    m_queueMutex.lock();
    if (m_packetQueue.size() >= MAX_QUEUE_SIZE) {
        // 队列满：丢弃最旧帧
        m_packetQueue.removeFirst();
    }
    m_packetQueue.append(data);
    bool hasData = !m_packetQueue.isEmpty();
    m_queueMutex.unlock();

    // 有数据则触发解码
    if (hasData) {
        processQueue();
    }
}

void VideoDecoder::processQueue()
{
    // 首次调用时懒初始化解码器
    if (!m_isDecoderReady) {
        if (!initH264Decoder()) {
            return;
        }
        m_isDecoderReady = true;
    }

    // 从队列取一帧
    m_queueMutex.lock();
    if (m_packetQueue.isEmpty()) {
        m_queueMutex.unlock();
        return;
    }
    QByteArray data = m_packetQueue.takeFirst();
    m_queueMutex.unlock();

    if (data.size() <= 2) return;

    // --- H.264 解码 ---
    AVPacket packet;
    av_init_packet(&packet);
    packet.data = (uint8_t*)data.constData();
    packet.size = data.size();

    int ret = avcodec_send_packet(m_pDecCtx, &packet);
    if (ret < 0) {
        static int errCount = 0;
        if (++errCount <= 3)
            qDebug() << "[VideoDecoder] avcodec_send_packet 失败:" << ret;
        return;
    }

    // 一次 send 可能产生多个 frame
    while (true) {
        ret = avcodec_receive_frame(m_pDecCtx, m_pDecFrame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        }
        if (ret < 0) {
            static int errCount2 = 0;
            if (++errCount2 <= 3)
                qDebug() << "[VideoDecoder] avcodec_receive_frame 失败:" << ret;
            break;
        }

        // 非阻塞帧率控制：距上一帧不足 20ms 则跳过
        static qint64 lastFrameTime = 0;
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (lastFrameTime != 0 && now - lastFrameTime < 20) continue;
        lastFrameTime = now;

        static int decodedCount = 0; decodedCount++;
        if (decodedCount <= 3 || decodedCount % 30 == 0)
            qDebug() << "[VideoDecoder] 解码帧 #" << decodedCount
                     << m_pDecFrame->width << "x" << m_pDecFrame->height;

        int width = m_pDecFrame->width;
        int height = m_pDecFrame->height;

        // 确保 SwsContext 与当前帧尺寸匹配
        ensureSwsContext(width, height, (AVPixelFormat)m_pDecFrame->format);

        if (!m_pSwsCtx) continue;

        // YUV → RGB32
        QImage rgbImage(width, height, QImage::Format_RGB32);
        uint8_t* dstData[1] = { rgbImage.bits() };
        int dstLinesize[1] = { (int)rgbImage.bytesPerLine() };

        sws_scale(m_pSwsCtx,
                  m_pDecFrame->data, m_pDecFrame->linesize,
                  0, height,
                  dstData, dstLinesize);

        // 发射解码图像到主线程（QImage 隐式共享，跨线程安全）
        Q_EMIT sig_decodedImage(rgbImage);
    }
}

bool VideoDecoder::initH264Decoder()
{
    avcodec_register_all();

    AVCodec* pCodec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!pCodec) {
        qDebug() << "[VideoDecoder] H.264 解码器未找到";
        return false;
    }

    m_pDecCtx = avcodec_alloc_context3(pCodec);
    if (!m_pDecCtx) {
        qDebug() << "[VideoDecoder] avcodec_alloc_context3 失败";
        return false;
    }

    if (avcodec_open2(m_pDecCtx, pCodec, nullptr) < 0) {
        qDebug() << "[VideoDecoder] avcodec_open2 失败";
        releaseH264Decoder();
        return false;
    }

    m_pDecFrame = av_frame_alloc();
    if (!m_pDecFrame) {
        qDebug() << "[VideoDecoder] av_frame_alloc 失败";
        releaseH264Decoder();
        return false;
    }

    qDebug() << "[VideoDecoder] H.264 解码器初始化完成";
    return true;
}

void VideoDecoder::releaseH264Decoder()
{
    if (m_pSwsCtx) {
        sws_freeContext(m_pSwsCtx);
        m_pSwsCtx = nullptr;
    }
    if (m_pDecFrame) {
        av_frame_free(&m_pDecFrame);
        m_pDecFrame = nullptr;
    }
    if (m_pDecCtx) {
        avcodec_close(m_pDecCtx);
        avcodec_free_context(&m_pDecCtx);
        m_pDecCtx = nullptr;
    }
    m_isDecoderReady = false;
}

void VideoDecoder::ensureSwsContext(int width, int height, AVPixelFormat fmt)
{
    // 尺寸未变则跳过重建（避免访问 SwsContext 不透明结构体内部字段）
    if (m_pSwsCtx && m_lastWidth == width && m_lastHeight == height) {
        return;
    }

    if (m_pSwsCtx) {
        sws_freeContext(m_pSwsCtx);
    }
    m_pSwsCtx = sws_getContext(width, height, fmt,
                               width, height, AV_PIX_FMT_RGB32,
                               SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!m_pSwsCtx) {
        qDebug() << "[VideoDecoder] sws_getContext 失败";
    } else {
        m_lastWidth = width;
        m_lastHeight = height;
    }
}
```

- [ ] **Step 2: 编译检查**

```bash
cd /d/Projects/dev-projects/cpp/qt/demo/WeMeetClient && export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH" && qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release" 2>&1 | head -20
```

Expected: qmake 成功（无致命错误，Note: 需先添加 .pro 中的文件引用——在 Task 3 之后做）

---

### Task 3: 修改 .pro 文件添加新文件

**Files:**
- Modify: `WeMeetClient.pro`

- [ ] **Step 1: 在 HEADERS 中添加 video_decoder.h**

找到 `HEADERS` 块中的 `VideoApi/video_write.h \` 行，在其后添加：

```
    VideoApi/video_decoder.h \
```

- [ ] **Step 2: 在 SOURCES 中添加 video_decoder.cpp**

找到 `SOURCES` 块中的 `VideoApi/video_write.cpp \` 行，在其后添加：

```
    VideoApi/video_decoder.cpp \
```

---

### Task 4: 精简 OpenGLRender — 移除 H.264 解码

**Files:**
- Modify: `VideoApi/opengl_render.h`
- Modify: `VideoApi/opengl_render.cpp`

- [ ] **Step 1: 修改 opengl_render.h**

删除以下内容（约第 13-21 行的 USE_H264 块，约第 45-52 行的 private H.264 成员）：

```cpp
// 删除第 13-21 行：
#define USE_H264

#ifdef USE_H264
extern "C" {
#include "libavcodec/avcodec.h"
#include "libswscale/swscale.h"
#include "libavutil/imgutils.h"
}
#endif

// 删除 public slots 中的第 33 行（保留 slot_updateImage 和 slot_clearFrame）：
void slot_recvVideoFrame(const char* data, int len, int codec = -1);

// 删除 private 中的第 45-52 行：
#ifdef USE_H264
    bool initH264Decoder();
    void releaseH264Decoder();

    AVCodecContext* m_pDecCtx = nullptr;
    AVFrame* m_pDecFrame = nullptr;
    SwsContext* m_pSwsCtx = nullptr;
#endif
```

**编辑 opengl_render.h，替换为以下内容：**

```cpp
#ifndef OPENGL_RENDER_H
#define OPENGL_RENDER_H

#define USE_OPENGL

#ifdef USE_OPENGL

#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QImage>
#include <QMutex>

class OpenGLRender : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT
public:
    explicit OpenGLRender(QWidget *parent = nullptr);
    ~OpenGLRender();

public slots:
    void slot_updateImage(QImage img);  // 接收解码后的图像（来自 VideoDecoder）
    void slot_clearFrame();             // 清空画面

protected:
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int w, int h) override;

private:
    QImage m_image;
    QMutex m_mutex;
    bool m_hasFrame;
};

#endif // USE_OPENGL
#endif // OPENGL_RENDER_H
```

- [ ] **Step 2: 修改 opengl_render.cpp**

将整个文件替换为只保留 OpenGL 渲染逻辑的版本：

```cpp
#include "opengl_render.h"

#ifdef USE_OPENGL

#include "tracelog.h"
#include <QPainter>
#include <QDebug>

OpenGLRender::OpenGLRender(QWidget *parent)
    : QOpenGLWidget(parent)
{
    setMinimumSize(160, 120);
    setStyleSheet("background: #1A1A2E;");
    m_hasFrame = false;
}

OpenGLRender::~OpenGLRender()
{
}

void OpenGLRender::initializeGL()
{
    initializeOpenGLFunctions();
    glClearColor(0.102f, 0.102f, 0.180f, 1.0f);
}

void OpenGLRender::paintGL()
{
    static int paintCount = 0; paintCount++;
    if (paintCount <= 3 || paintCount % 30 == 0)
        TRACE("VDEC_PAINT #%d", paintCount);
    glClear(GL_COLOR_BUFFER_BIT);

    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);

    m_mutex.lock();
    bool hasFrame = m_hasFrame && !m_image.isNull();
    if (hasFrame) {
        QImage scaled = m_image.scaled(size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
        int x = (width() - scaled.width()) / 2;
        int y = (height() - scaled.height()) / 2;
        m_mutex.unlock();
        painter.drawImage(x, y, scaled);
    } else {
        m_mutex.unlock();
        painter.fillRect(rect(), QColor(0x1A, 0x1A, 0x2E));
        painter.setPen(QColor(0x66, 0x66, 0x66));
        painter.drawText(rect(), Qt::AlignCenter, QString::fromUtf8("等待视频..."));
    }
}

void OpenGLRender::resizeGL(int w, int h)
{
    glViewport(0, 0, w, h);
}

void OpenGLRender::slot_updateImage(QImage img)
{
    m_mutex.lock();
    m_image = img;
    m_hasFrame = true;
    m_mutex.unlock();
    update();
}

void OpenGLRender::slot_clearFrame()
{
    m_mutex.lock();
    m_image = QImage();
    m_hasFrame = false;
    m_mutex.unlock();
    update();
}

#endif // USE_OPENGL
```

---

### Task 5: 精简 Video_Write — 移除 H.264 解码，添加 slot_updateImage

**Files:**
- Modify: `VideoApi/video_write.h`
- Modify: `VideoApi/video_write.cpp`

- [ ] **Step 1: 修改 video_write.h**

```cpp
#ifndef VIDEO_WRITE_H
#define VIDEO_WRITE_H

#include <QWidget>
#include <QImage>
#include <QPainter>

// 纯渲染组件：通过 slot_updateImage 接收解码后的 QImage 并绘制
class Video_Write : public QWidget
{
    Q_OBJECT
public:
    explicit Video_Write(QWidget *parent = nullptr);
    ~Video_Write();

public slots:
    void slot_updateImage(QImage img);  // 接收解码后的图像
    void slot_clearFrame();             // 清空画面

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QImage m_image;
};

#endif // VIDEO_WRITE_H
```

- [ ] **Step 2: 修改 video_write.cpp**

```cpp
#include "video_write.h"
#include <QDebug>

Video_Write::Video_Write(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(160, 120);
    setStyleSheet("background: #1A1A2E;");
}

Video_Write::~Video_Write()
{
}

void Video_Write::slot_updateImage(QImage img)
{
    if (img.isNull()) return;
    m_image = img;
    update();
}

void Video_Write::slot_clearFrame()
{
    m_image = QImage();
    update();
}

void Video_Write::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);

    if (m_image.isNull()) {
        painter.fillRect(rect(), QColor(0x1A, 0x1A, 0x2E));
        painter.setPen(QColor(0x66, 0x66, 0x66));
        painter.drawText(rect(), Qt::AlignCenter, QString::fromUtf8("等待视频..."));
        return;
    }

    QImage scaled = m_image.scaled(size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    int x = (width() - scaled.width()) / 2;
    int y = (height() - scaled.height()) / 2;
    painter.drawImage(x, y, scaled);
}
```

---

### Task 6: 修改 meetingdialog.h — 添加 VideoDecoder 成员

**Files:**
- Modify: `meetingdialog.h`

- [ ] **Step 1: 在 meetingdialog.h 头部添加 include 和成员声明**

在文件顶部 include 区域，`#include "VideoApi/opengl_render.h"` 之后添加：
```cpp
#include "VideoApi/video_decoder.h"
```

在 `private:` 区域，`Video_Read* m_pVideoRead;` 之后添加：
```cpp
    VideoDecoder* m_pVideoDecoder;   // H.264 解码 Worker 线程
```

在 public 区域，`getVideoWrite()` 相关方法附近添加：
```cpp
    VideoDecoder* getVideoDecoder() { return m_pVideoDecoder; }
```

在构造函数初始化列表中需要添加（在 .cpp 中处理）。

---

### Task 7: 修改 meetingdialog.cpp — 创建 VideoDecoder 并连接信号

**Files:**
- Modify: `meetingdialog.cpp`

- [ ] **Step 1: 在构造函数初始化列表添加 m_pVideoDecoder**

找到 `meetingdialog.cpp` 第 29 行初始化列表，在 `m_pVideoWrite(nullptr), m_pVideoWriteLocal(nullptr),` 之后添加：
```cpp
      m_pVideoDecoder(nullptr),
```

- [ ] **Step 2: 在 setMeetingInfo 中创建 VideoDecoder**

找到 `setMeetingInfo` 方法中释放旧的 `m_pVideoRead` 代码块（约第 195-200 行），在其附近添加 VideoDecoder 的创建。找到创建 `m_pVideoRead` 之后、创建 `m_pVideoWrite` 之前的代码段：

在 `m_pVideoRead = new Video_Read(nullptr);` 之后添加：

```cpp
    // 创建远端视频解码器（Worker 线程）
    if (m_pVideoDecoder) {
        delete m_pVideoDecoder;
        m_pVideoDecoder = nullptr;
    }
    m_pVideoDecoder = new VideoDecoder(nullptr);  // 不传 parent，自有 Worker 线程
```

在 `m_pVideoWrite` / `m_pVideoWriteLocal` 创建代码之后、`m_isVideoOn = false;` 之前添加信号连接：

```cpp
    // VideoDecoder 解码完成 → 渲染组件显示
    connect(m_pVideoDecoder, &VideoDecoder::sig_decodedImage,
            m_pVideoWrite, &Video_Write::slot_updateImage);
```

注意：当前使用 OpenGL 路径时 `m_pVideoWrite` 类型是 `OpenGLRender*`，它已有 `slot_updateImage(QImage)` 槽。对于非 OpenGL 路径（`Video_Write*`），我们也已添加该槽（Task 5）。

由于 `m_pVideoWrite` 声明为两种类型（`#ifdef USE_OPENGL`），connect 需要适配。最简单的方式是用 lambda：

```cpp
    // VideoDecoder 解码完成 → 渲染组件显示（兼容 OpenGL / 普通路径）
    connect(m_pVideoDecoder, &VideoDecoder::sig_decodedImage, this,
            [this](QImage img) {
        if (m_pVideoWrite) {
#ifdef USE_OPENGL
            m_pVideoWrite->slot_updateImage(img);
#else
            m_pVideoWrite->slot_updateImage(img);
#endif
        }
    });
```

实际上，因为无论哪种路径都有 `slot_updateImage` 槽，且 Qt 的 connect 是在运行时解析，直接用函数指针也可以。但为安全使用 lambda。

- [ ] **Step 3: 修改 setMeetingInfo 中的本地预览连接**

本地预览当前通过 `sig_localPreviewFrame` 连接，保持不变。但原本对远端视频的旧连接（如果有）需确认已移除。当前代码中远端视频没有独立的信号连接（由 kernel 直接调用），所以无需修改本地预览部分。

---

### Task 8: 修改 kernel.cpp — 视频数据路由到 VideoDecoder

**Files:**
- Modify: `kernel.cpp`

- [ ] **Step 1: 修改 dealMeetingVideoNotify**

将 `kernel.cpp` 第 619-633 行的 `dealMeetingVideoNotify` 方法替换为：

```cpp
//处理会议视频接收
void Kernel::dealMeetingVideoNotify(char* data, int len, long from)
{
    Q_UNUSED(from);
    _STRU_MEETING_VIDEO_RQ* rq = (_STRU_MEETING_VIDEO_RQ*)data;
    if (!m_pMeetingDlg) return;
    static int recvCount = 0; recvCount++;
    if (recvCount <= 3 || recvCount % 30 == 0)
        TRACE("VIDEO_NOTIFY #%d dataLen=%d codec=%d", recvCount, rq->dataLen, rq->codec);
    if (rq->dataLen == 0) {
        TRACE("VIDEO_NOTIFY clear frame");
        m_pMeetingDlg->clearRemoteVideo();
        return;
    }
    // 通过 VideoDecoder Worker 线程解码（跨线程调用）
    VideoDecoder* decoder = m_pMeetingDlg->getVideoDecoder();
    if (decoder) {
        QByteArray packetData(rq->data, rq->dataLen);
        QMetaObject::invokeMethod(decoder, "slot_decodePacket", Qt::QueuedConnection,
                                  Q_ARG(QByteArray, packetData));
    }
}
```

---

### Task 9: 编译并验证

**Files:**
- None（编译验证）

- [ ] **Step 1: 清理旧的 Makefile 并重新 qmake**

```bash
cd /d/Projects/dev-projects/cpp/qt/demo/WeMeetClient && export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH" && rm -f Makefile Makefile.Release Makefile.Debug && qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
```

Expected: qmake 成功，无错误

- [ ] **Step 2: 编译**

```bash
cd /d/Projects/dev-projects/cpp/qt/demo/WeMeetClient && export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH" && mingw32-make -f Makefile.Release 2>&1 | tail -30
```

Expected: 编译成功，无 error

- [ ] **Step 3: 启动两个客户端测试**

按照项目 memory 的测试流程启动：
```bash
# 终端 1 — 启动服端
ssh hbk@192.168.74.136 "cd ~/Desktop/QtSave/WeMeetServer && pkill WeMeetServer; make clean && make && nohup ./WeMeetServer > server.log 2>&1 &"

# 终端 2 — 启动客户端 1（账号 11111111111）
"/d/Projects/dev-projects/cpp/qt/demo/WeMeetClient/release/WeMeetClient.exe" &

# 终端 3 — 启动客户端 2（账号 22222222222）
"/d/Projects/dev-projects/cpp/qt/demo/WeMeetClient/release/WeMeetClient.exe" &
```

- [ ] **Step 4: 验证清单**

  - [ ] 两个客户端能正常登录、进入同一会议
  - [ ] 远端视频正常显示（无绿屏/黑屏/花屏）
  - [ ] 本地画中画正常显示
  - [ ] UI 响应流畅，不卡顿（H.264 解码已移出主线程）
  - [ ] 音频双向通信正常
  - [ ] 退出会议无崩溃
  - [ ] 关闭客户端无崩溃（VideoDecoder 线程正确退出）

---

## 架构提醒

**跨线程调用模式（与 Video_Read 一致）：**
```
主线程                          Worker 线程
  │                                │
  ├─ QMetaObject::invokeMethod ──→ slot_decodePacket (入队 + 解码)
  │                                │
  │  sig_decodedImage(QImage) ←── Q_EMIT (解码完成)
  │  ↓                             │
  └─ slot_updateImage (渲染)
```

**与参考代码对照：**
- `ThreadWorker` 模式 → `VideoDecoder` 继承 `QObject`，构造函数中 `moveToThread` + `start`
- `VideoPlayer` 模式 → `slot_decodePacket` 投递 + `processQueue` 消费
- `BufferDataNode` 模式 → `QList<QByteArray>` + `QMutex` + `MAX_QUEUE_SIZE=4` 淘汰
