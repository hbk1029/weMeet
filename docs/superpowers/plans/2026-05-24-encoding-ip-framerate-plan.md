# 编码优化 + VM IP 固化 + 帧率精确化 实现计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 服务端 INADDR_ANY 绑定 + 客户端精确 15fps + FrameBuffer 队列丢帧策略

**Architecture:** 三个独立模块并行开发。VM IP 改服务端 1 行；帧率改客户端定时器参数 1 行；编码优化在 video_read 采集和 H264Encoder 之间插入 FrameBuffer 环形队列，采集入队、消费线程定时取最新帧、跳过过期旧帧

**Tech Stack:** C++11, Qt 5.15.2 MinGW 32bit (客户端), GCC Ubuntu 22.04 (服务端), FFmpeg 4.2.2, OpenCV 4.2.0

---

### Task 1: VM IP 固化 — 服务端 INADDR_ANY

**Files:**
- Modify: WeMeetServer `Net/TCPServer.cpp`（VM 路径 `~/Desktop/QtSave/WeMeetServer/Net/TCPServer.cpp`）

- [ ] **Step 1: 修改服务端 bind 地址为 INADDR_ANY**

在 VM 上执行：

```bash
ssh hbk@192.168.74.135
cd ~/Desktop/QtSave/WeMeetServer
```

编辑 `Net/TCPServer.cpp`，找到 `net_listen_create()` 函数中的 bind 部分，将：

```cpp
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(_DEF_SERVER_PORT);
    inet_pton(AF_INET, _DEF_SERVER_IP, &server_addr.sin_addr);
```

改为：

```cpp
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(_DEF_SERVER_PORT);
    server_addr.sin_addr.s_addr = INADDR_ANY;
```

- [ ] **Step 2: 编译服务端**

```bash
cd ~/Desktop/QtSave/WeMeetServer && make clean && make 2>&1 | tail -5
```

预期：编译成功，输出 `WeMeetServer` 可执行文件。

- [ ] **Step 3: 启动服务端验证**

```bash
pkill WeMeetServer 2>/dev/null
nohup ./WeMeetServer > server.log 2>&1 &
sleep 1 && pgrep -a WeMeetServer
```

预期：进程存在，`server.log` 中无 bind 错误。

- [ ] **Step 4: 客户端连接验证**

Windows 上启动客户端，登录 11111111111，创建会议。预期登录成功，会议创建成功。

- [ ] **Step 5: 提交服务端代码**

```bash
cd ~/Desktop/QtSave/WeMeetServer && git add Net/TCPServer.cpp && git commit -m "[fix] 服务端绑定INADDR_ANY，解决VM IP变动问题"
```

---

### Task 2: 视频帧率精确化 — 去掉 -10 补偿

**Files:**
- Modify: 客户端 `VideoApi/video_read.cpp:169`

- [ ] **Step 1: 修改定时器间隔**

编辑 `VideoApi/video_read.cpp`，找到 `slot_openVideo()` 函数中的定时器启动：

```cpp
// 改前（第 169 行）：
if (m_pTimer) m_pTimer->start(1000 / FRAME_RATE - 10);

// 改后：
if (m_pTimer) m_pTimer->start(1000 / FRAME_RATE);
```

- [ ] **Step 2: 编译客户端**

```bash
export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH"
cd "D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release 2>&1 | tail -10
```

预期：零错误，输出 `release/WeMeetClient.exe`。

- [ ] **Step 3: 启动客户端，检查控制台帧率日志**

启动客户端并开启摄像头，观察控制台日志 `VIDEO_CAP frame=` 的输出间隔。预期约每 66ms 一帧，而非之前的 56ms。

- [ ] **Step 4: 提交客户端代码**

```bash
cd "D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
git add VideoApi/video_read.cpp
git commit -m "[fix] 视频帧率精确化，去掉-10补偿，恢复15fps目标帧率"
```

---

### Task 3: 编码优化 — FrameBuffer 队列 + 丢帧策略

**Files:**
- Modify: `VideoApi/frame_buffer.h` — 新增 `popLatest()` 方法
- Modify: `VideoApi/video_read.h` — 新增 FrameBuffer 成员、消费定时器、消费槽声明
- Modify: `VideoApi/video_read.cpp` — 采集入队 + 消费编码 + 双定时器管理

#### 3.1 frame_buffer.h — 新增 popLatest()

- [ ] **Step 1: 添加 popLatest 方法**

在 `VideoApi/frame_buffer.h` 的 `FrameBuffer` 类中，`push()` 方法之后添加以下公有方法：

```cpp
    /* 取最新帧：跳过队列中所有过期旧帧，只返回最新帧
     * @param data [out] 最新帧数据
     * @param pts  [out] 最新帧时间戳
     * @return true 获取成功, false 队列为空
     *
     * 丢帧策略 - 队列中有多帧时丢弃前 N-1 帧，保证实时性
     */
    bool popLatest(QByteArray& data, int64_t& pts) {
        QMutexLocker locker(&m_mutex);
        if (m_queue.isEmpty()) return false;
        // 循环取帧，只保留最后一帧
        while (m_queue.size() > 1) {
            m_queue.dequeue();  // 丢弃过期旧帧
        }
        FrameNode node = m_queue.dequeue();
        data = node.data;
        pts = node.pts;
        return true;
    }
```

- [ ] **Step 2: 编译验证 frame_buffer.h 语法正确**

```bash
export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH"
cd "D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release 2>&1 | grep -E "error|warning|Error" | head -10
```

预期：无输出（无错误无警告）。

- [ ] **Step 3: 提交 frame_buffer.h**

```bash
git add VideoApi/frame_buffer.h
git commit -m "[feat] FrameBuffer新增popLatest()丢帧取最新帧方法"
```

#### 3.2 video_read.h — 新增成员和槽函数

- [ ] **Step 4: 添加头文件引用和成员声明**

编辑 `VideoApi/video_read.h`：

在现有 `#include` 区域末尾添加：

```cpp
#include "frame_buffer.h"
```

在 `Video_Read` 类的 `public slots:` 区域末尾，`slot_setFunnyPic` 之后添加：

```cpp
    void slot_consumeFrame();  // 从 FrameBuffer 取帧送入编码器
```

在 `private:` 区域末尾，`m_pH264Encoder` 之后添加：

```cpp
    FrameBuffer* m_pFrameBuffer;   // 采集→编码缓冲队列
    QTimer* m_pConsumeTimer;       // 编码消费定时器
```

完整的 `video_read.h` 改动后如下（仅展示变更部分）：

```cpp
// 文件头部 #include 区域新增：
#include "frame_buffer.h"

// public slots 区域新增：
    void slot_consumeFrame();  // 从 FrameBuffer 取帧送入编码器

// private 区域新增：
    FrameBuffer* m_pFrameBuffer;   // 采集→编码缓冲队列
    QTimer* m_pConsumeTimer;       // 编码消费定时器
```

#### 3.3 video_read.cpp — 采集入队 + 编码消费

- [ ] **Step 5: 构造函数中初始化 FrameBuffer 和消费定时器**

编辑 `VideoApi/video_read.cpp` 构造函数，在 `m_pWorkerThread->start()` 之前添加初始化代码。

当前构造函数末尾（`m_pWorkerThread->start()` 之前）：

```cpp
// 原有代码：
    m_pWorkerThread->start();
}
```

改为（在 `.start()` 之前插入 FrameBuffer 和定时器初始化）：

```cpp
    // 初始化编码缓冲队列（环形缓冲，最大3帧）
    m_pFrameBuffer = new FrameBuffer(3);
    m_pConsumeTimer = nullptr;  // 在 slot_startTimerInThread 中创建

    m_pWorkerThread->start();
}
```

- [ ] **Step 6: slot_startTimerInThread 中启动消费定时器**

编辑 `slot_startTimerInThread()` 函数。当前实现：

```cpp
void Video_Read::slot_startTimerInThread()
{
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &Video_Read::slot_getVideoFrame);
}
```

改为（新增消费定时器）：

```cpp
void Video_Read::slot_startTimerInThread()
{
    // 采集定时器
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &Video_Read::slot_getVideoFrame);

    // 编码消费定时器
    m_pConsumeTimer = new QTimer(this);
    connect(m_pConsumeTimer, &QTimer::timeout, this, &Video_Read::slot_consumeFrame);
}
```

- [ ] **Step 7: slot_openVideo 中同步启动两个定时器**

编辑 `slot_openVideo()` 函数。当前实现末尾：

```cpp
    if (m_pTimer) m_pTimer->start(1000 / FRAME_RATE - 10);
```

改为（启动两个定时器，帧率用 Task 2 已修正的值）：

```cpp
    if (m_pTimer) m_pTimer->start(1000 / FRAME_RATE);
    if (m_pConsumeTimer) m_pConsumeTimer->start(1000 / FRAME_RATE);
```

- [ ] **Step 8: slot_closeVideo 中同步停止两个定时器**

编辑 `slot_closeVideo()` 函数。当前实现：

```cpp
void Video_Read::slot_closeVideo()
{
    if (m_pTimer) m_pTimer->stop();
    if (m_cap.isOpened()) {
        m_cap.release();
    }
    m_vecLastFace.clear();
}
```

改为：

```cpp
void Video_Read::slot_closeVideo()
{
    if (m_pTimer) m_pTimer->stop();
    if (m_pConsumeTimer) m_pConsumeTimer->stop();
    if (m_cap.isOpened()) {
        m_cap.release();
    }
    m_vecLastFace.clear();
    m_pFrameBuffer->clear();
}
```

- [ ] **Step 9: 改造 slot_getVideoFrame — 采集后入队而非直接编码**

编辑 `slot_getVideoFrame()` 函数。当前 H.264 路径的核心逻辑（第 74-119 行之间）：

```cpp
#ifdef USE_H264
    // ... 缩放、RGB转换、萌拍叠加（保持不变）...

    // 移除以下直接编码代码：
    // m_pH264Encoder->setPts(m_frameCount);
    // m_frameCount++;
    // m_pH264Encoder->slot_encode(frameBGR);

    // 改为：入队到 FrameBuffer
    // 将 cv::Mat 转为 QByteArray 入队
    QByteArray frameData(reinterpret_cast<const char*>(frameBGR.data),
                          static_cast<int>(frameBGR.total() * frameBGR.elemSize()));
    m_pFrameBuffer->push(frameData, m_frameCount);
    m_frameCount++;
```

需要精确替换的位置。当前 `slot_getVideoFrame()` 的 H.264 编码段（约第 117-119 行）：

```cpp
    // PTS 使用帧序号，配合编码器 time_base={1,FRAME_RATE} 即每帧递增1
    m_pH264Encoder->setPts(m_frameCount);
    m_frameCount++;
    m_pH264Encoder->slot_encode(frameBGR);
```

替换为：

```cpp
    // 入队到 FrameBuffer，由 slot_consumeFrame() 消费编码
    QByteArray frameData(reinterpret_cast<const char*>(frameBGR.data),
                          static_cast<int>(frameBGR.total() * frameBGR.elemSize()));
    m_pFrameBuffer->push(frameData, m_frameCount);
    m_frameCount++;
```

注意：上面的 `frameBGR` 是当前作用域中已生成的 BGR cv::Mat。检查代码确认变量在该位置可用 —— `frameBGR` 在 H.264 路径的 `cv::Mat frameBGR = matRgb.clone()` 之后、`cv::cvtColor(frameBGR, frameBGR, cv::COLOR_RGB2BGR)` 之后已存在。确保 `QByteArray` 构造在 `frameBGR` 声明之后、`cv::cvtColor` 调用之后。

- [ ] **Step 10: 实现 slot_consumeFrame — 从队列取帧编码**

在 `video_read.cpp` 文件末尾（`slot_setFunnyPic` 实现之后）新增：

```cpp
void Video_Read::slot_consumeFrame()
{
    QByteArray frameData;
    int64_t pts;
    // 取最新帧（队列空则跳过，多帧则丢弃旧帧只取最新）
    if (!m_pFrameBuffer->popLatest(frameData, pts)) {
        return;  // 无新帧，跳过本次编码
    }

    // QByteArray → cv::Mat（BGR, 320x240）
    cv::Mat frameBGR(IMAGE_HEIGHT, IMAGE_WIDTH, CV_8UC3,
                      const_cast<char*>(frameData.constData()));
    if (frameBGR.empty()) return;

    // 编码（frameBGR 是浅拷贝，但 slot_encode 内部会 memcpy，安全）
    m_pH264Encoder->setPts(pts);
    m_pH264Encoder->slot_encode(frameBGR);
}
```

- [ ] **Step 11: 全量编译客户端**

```bash
export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH"
cd "D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
mingw32-make -f Makefile.Release clean 2>/dev/null
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release 2>&1 | tail -20
```

预期：零错误，输出 `release/WeMeetClient.exe`。如有编译错误根据具体报错修复。

- [ ] **Step 12: 端到端验证 — 启动服务端 + 两个客户端**

```bash
# 1. 确认服务端运行
ssh hbk@192.168.74.135 "pgrep WeMeetServer || (cd ~/Desktop/QtSave/WeMeetServer && nohup ./WeMeetServer > server.log 2>&1 &)"

# 2. 启动两个客户端
"/d/Projects/dev-projects/cpp/qt/demo/WeMeetClient/release/WeMeetClient.exe" &
"/d/Projects/dev-projects/cpp/qt/demo/WeMeetClient/release/WeMeetClient.exe" &
```

- [ ] **Step 13: 手动验证功能**

两个客户端登录后：
1. A 创建会议，B 加入
2. A 开摄像头 — B 应看到视频（经由 FrameBuffer 队列 → 编码）
3. 观察控制台日志 — 帧率 ~15fps（非 ~18fps）
4. A 开萌拍 — B 应看到叠加效果
5. A、B 开麦克风 — 双向通话正常
6. 快速移动摄像头前物体 — 画面应保持实时，无逐渐延迟（丢帧策略生效）

- [ ] **Step 14: 提交编码优化代码**

```bash
cd "D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
git add VideoApi/frame_buffer.h VideoApi/video_read.h VideoApi/video_read.cpp
git commit -m "[feat] 编码优化：FrameBuffer队列+丢帧策略，采集入队、消费取最新帧"
```

---

## 执行顺序

三个 Task 完全独立，可并行执行。建议：

```
Task 1 (VM IP) ──┐
                  ├── 并行 ──→ 端到端验证 (Task 3 Step 12-13)
Task 2 (帧率)  ──┤
                  │
Task 3 (编码)  ──┘
```
