# 音视频本地录制设计文档

**日期：** 2026-05-25
**状态：** 已确认
**目标：** 将现有的音频 WAV 录制升级为音视频 MP4 录制（本地麦克风 + 远端音频混音 + 视频画面合成 MP4）

---

## 1. 背景与动机

### 当前状态
- `WavRecorder`：本地麦克风 PCM → WAV 文件，仅录制本地端麦克风输入
- `WavPlayer`：WAV 文件播放
- 无视频录制能力
- 无混音能力（回放时听不到远端参与者声音）

### 目标
- 音视频同步录制为 MP4 文件
- 音频：本地麦克风 + 远端参与者混合
- 视频：主画面（摄像头或屏幕共享）

---

## 2. 架构设计

```
MeetingDialog (主线程)
  ├─ 音频混合路径 ──────────────────────┐
  │  本地 PCM + 远端解码 PCM → 混音 ────→ writeAudioFrame()
  │                                                       │
  ├─ 视频路径 ──────────────────────────┐                  │
  │  sig_decodedImage/sig_localPreview  │                  │
  │  选取主画面帧 ──────────────────────→ writeVideoFrame() │
  │                                         │              │
  │                                         ▼              ▼
  │                                ┌──────────────────────────┐
  │                                │  MediaRecorder           │
  │                                │  (独立 QThread)          │
  │                                │                          │
  │                                │  PCM → AAC Encoder       │
  │                                │  QImage → H.264 Encoder  │
  │                                │  二者 → MP4 Muxer        │
  │                                │  → recording.mp4         │
  │                                └──────────────────────────┘
```

### 关键决策
- **重编码方案**：拦截解码后的 QImage，用独立 H.264 编码器重新编码（可靠、PTS 简单）
- **容器格式**：MP4（兼容性最好）
- **线程模型**：MediaRecorder 独占 QThread，所有 FFmpeg 操作离线执行

---

## 3. MediaRecorder 类接口

```cpp
class MediaRecorder : public QObject {
    Q_OBJECT
public:
    explicit MediaRecorder(QObject *parent = nullptr);
    ~MediaRecorder();

    void startRecording(const QString &filePath);
    void stopRecording();
    bool isRecording() const;

    void writeAudioFrame(const QByteArray &pcmData);
    void writeVideoFrame(const QImage &image);

signals:
    void sig_recordingStarted(const QString &filePath);
    void sig_recordingStopped(const QString &filePath);
    void sig_recordingError(const QString &error);
};
```

### 编码参数

| 轨 | 编码器 | 参数 |
|----|--------|------|
| 音频 | AAC LC | 48000Hz, mono, 96kbps, S16LE→FLTP |
| 视频 | H.264 | 640×480, 15fps, 2Mbps, ultrafast, baseline |
| 容器 | MP4 | libavformat, interleaved write |

### PTS 策略
- 音频：`m_audioPts += 960`（每帧 20ms = 960 samples）
- 视频：`m_videoPts += 1`，按 15fps time_base={1,15} 换算
- 统一对时基 {1,48000} 做 `av_rescale_q` 转换

---

## 4. MeetingDialog 集成

### 音频混合
- 本地麦克风 PCM：`SDLAudioRead::SIG_sendAudioFrame` (1920 bytes, S16LE)
- 远端解码 PCM：`OpusDecoder::sig_decodedData` (1920 bytes, S16LE)
- 混音：逐采样 int16 相加 + 限幅 [-32768, 32767]
- 发送给 `MediaRecorder::writeAudioFrame()`
- `WavRecorder` 代码保留不动

### 视频选取
- `VideoDecoder::sig_decodedImage`（远端摄像头/屏幕共享）
- `sig_localPreviewFrame`（本地预览）
- 按主画面优先级：屏幕共享 > 摄像头
- 发送给 `MediaRecorder::writeVideoFrame()`

### UI 增强
- `lb_recordTimer`：`HH:MM:SS` 录制时长，`QTimer(1s)` 更新
- `pb_record`：红色脉冲指示灯样式
- 录制中按钮变红 `#FF4D4F`，停止恢复灰 `#E5E6EB`

---

## 5. 文件变更

| 操作 | 文件 | 说明 |
|------|------|------|
| **新建** | `VideoApi/media_recorder.h` | MediaRecorder 类声明 |
| **新建** | `VideoApi/media_recorder.cpp` | AAC/H.264 编码 + MP4 混流实现 |
| **修改** | `meetingdialog.h` | 新增 MediaRecorder/QTimer/混音缓冲 |
| **修改** | `meetingdialog.cpp` | 混音逻辑、视频路由、录制启停 UI |
| **修改** | `meetingdialog.ui` | 新增 `lb_recordTimer` 标签 |
| **修改** | `WeMeetClient.pro` | 添加 media_recorder.h/.cpp |

---

## 6. 测试计划

### 冒烟用例
1. **音频录制**：启动录制 → 说话 → 停止录制 → `ffprobe` 检查 AAC 轨 → VLC 播放验证有音
2. **视频录制**：开启摄像头 → 录制 → 停止 → `ffprobe` 检查 H.264 轨 → VLC 播放验证有画
3. **混音**：远端有人说话 → 本地录制 → 回放能听到双方声音
4. **屏幕共享录制**：开启屏幕共享 → 录制 → 视频轨为 960×540 内容
5. **多次录制**：第二次录制不崩溃，文件不冲突（时间戳文件名）

### 禁止事项
- 不 mock 任何核心依赖（FFmpeg、信号链路均用真数据）
- 测试时开两个客户端验证远端音频
