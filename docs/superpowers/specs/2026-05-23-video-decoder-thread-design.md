# H.264 解码线程化 + 视频帧背压控制 设计文档

> 日期：2026-05-23 | 状态：待实现

## 一、背景

当前远端视频 H.264 解码在 `Video_Write::slot_recvVideoFrame` 中同步执行，运行在主线程，阻塞 UI。需要将解码移到独立 Worker 线程，并加入帧缓冲背压控制，防止帧积压。

## 二、参考代码

- `D:\Projects\VideoProject\Video-Better\threadworker\` — 通用 ThreadWorker 模式
- `D:\Projects\VideoProject\Video-Better\13-发送编码&接收编码\` — VideoPlayer 解码+队列模式
- `D:\Projects\VideoProject\Video-Better\12-编码优化\` — BufferDataNode 背压淘汰机制
- 项目已有 `Video_Read` Worker 线程模式 — 同类架构参考

## 三、架构设计

### 3.1 数据流

```
网络线程
  ↓ BlockingQueuedConnection (不变)
Kernel::dealMeetingVideoNotify (主线程)
  ↓ 投递 QByteArray 到解码器
VideoDecoder (Worker 线程)
  ├── 环形缓冲队列 (容量 4, QMutex 保护)
  │   └── 满时丢弃最旧帧 (背压)
  ├── H.264 解码 (avcodec_send_packet / avcodec_receive_frame)
  ├── YUV→RGB (sws_scale)
  └── sig_decodedImage(QImage)
Video_Write (主线程, 纯渲染)
  └── slot_showImage(QImage) → paintEvent 绘制
```

### 3.2 类设计

#### VideoDecoder (新增)

```
class VideoDecoder : public QObject
{
    Q_OBJECT
public:
    explicit VideoDecoder(QObject *parent = nullptr);
    ~VideoDecoder();

public slots:
    void slot_initDecoder(int width, int height);
    void slot_decodePacket(QByteArray data);  // 从主线程投递编码数据
    void slot_releaseDecoder();

signals:
    void sig_decodedImage(QImage img);  // 解码后的 RGB 图像

private:
    void initH264Decoder(int width, int height);
    void releaseH264Decoder();

    // Worker 线程
    QThread* m_pWorkerThread;

    // H.264 解码
    AVCodecContext* m_pDecCtx;
    AVFrame* m_pDecFrame;
    SwsContext* m_pSwsCtx;

    // 环形缓冲队列（背压控制）
    static const int MAX_QUEUE_SIZE = 4;
    QList<QByteArray> m_packetQueue;
    QMutex m_queueMutex;
    bool m_isDecoding;
};
```

#### Video_Write (修改)

- 删除：H.264 解码器初始化/释放/解码逻辑（~100 行）
- 新增：`slot_showImage(QImage img)` — 接收解码后的 QImage 直接渲染
- 保留：`paintEvent`、`slot_clearFrame`、JPEG 路径（兼容）

### 3.3 文件变更

| 文件 | 操作 | 说明 |
|------|------|------|
| `VideoApi/video_decoder.h` | 新增 | VideoDecoder 类声明 |
| `VideoApi/video_decoder.cpp` | 新增 | VideoDecoder 实现 |
| `VideoApi/video_write.h` | 修改 | 移除 H.264 解码器成员，新增 slot_showImage |
| `VideoApi/video_write.cpp` | 修改 | 删除 `slot_recvVideoFrame` 中 H.264 分支，保留纯渲染 |
| `VideoApi/videoapi.pri` | 修改 | 添加 video_decoder.h/cpp |
| `meetingdialog.h` | 修改 | m_pVideoWrite 类型改为 VideoDecoder* |
| `meetingdialog.cpp` | 修改 | 创建 VideoDecoder + 信号连接 + 初始化解码器 |
| `kernel.cpp` | 修改 | `dealMeetingVideoNotify` 投递到 VideoDecoder |

### 3.4 编码风格

延续项目现有风格：匈牙利命名（`m_p*` 指针、`m_*` 值、`m_is*` bool）、中文注释、`QMetaObject::invokeMethod` 跨线程调用。

## 四、背压策略

- 环形缓冲容量 4 帧（约 100ms @ 15fps）
- `slot_decodePacket` 入队前检查队列长度，满时 dequeue 最旧帧后再入队
- 队列由 `QMutex` 保护，Worker 线程解码循环从队列取帧
- 解码循环：取帧 → avcodec_send_packet → avcodec_receive_frame → sws_scale → emit QImage

## 五、风险点

1. **接口兼容**：`dealMeetingVideoNotify` 当前直接调 `Video_Write::slot_recvVideoFrame`，需改为调 `VideoDecoder::slot_decodePacket`，确保 `codec` 字段语义不变
2. **OpenGL 路径**：`USE_OPENGL` 宏当前使用 `OpenGLRender` 替代 `Video_Write`，解码线程化后 `OpenGLRender` 也需要对应的 `slot_showImage`
3. **首帧初始化**：解码器需要知道 width/height，当前代码从第一帧解码后获取。方案：`slot_decodePacket` 首次收到数据时懒初始化，或从 `STRU_MEETING_VIDEO_RQ` 协议中增加宽高字段（本次不改协议，使用懒初始化）
4. **线程安全**：QImage 通过信号传回主线程，Qt 自动处理跨线程拷贝
