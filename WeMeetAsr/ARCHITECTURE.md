# ASR 多人并发架构设计说明

## 一、线程模型（3 线程）

```
┌─ AudioCallback 线程 ──────────────────────────────┐
│  onAudioData(userId, pcm)                          │
│    → UserAsrSession[userId].pushAudio()            │
│    → EnergyVadState.processFrame()                 │
│    → if speech_end → 从 CircularBuffer 切片        │
│    → push to TaskQueue ──────────────┐             │
└──────────────────────────────────────┼─────────────┘
                                       │ mutex+condvar
┌─ DecodeWorker 线程 ─────────────────┼─────────────┐
│  loop:                               │             │
│    → wait for task                   │             │
│    → OfflineRecognizer.Decode()     ←┘             │
│    → AsrCallback(result)                           │
└────────────────────────────────────────────────────┘
```

**为什么单 worker 而非线程池**：
- SenseVoice 推理已占满一核（CPU-bound）
- 多线程并行推理 = CPU 颠簸 = 总吞吐反而下降
- 单 worker 保证 OfflineRecognizer 独占访问（非线程安全）

## 二、内存管理

| 组件 | 大小 | 释放时机 |
|:---|:---|:---|
| OfflineRecognizer | ~937MB | AsrManager 析构 |
| CircularBuffer × 10 | ~19MB | UserAsrSession 析构 |
| TaskQueue 中 segment | 按段大小 (~500KB) | Decode 后销毁 |
| DecodeTask::pcm | 移动语义，零拷贝 | processTask 返回后 |

**段数据流**：UserAsrSession → DecodeTask（std::move）→ OfflineStream → 销毁。全程移动语义，只有一次 vector 分配。

## 三、VAD 参数调优

```
speechStartEnergyMultiplier = 2.0   ← 比环境噪声高 2x → 触发语音开始
speechEndEnergyMultiplier   = 1.2   ← 接近环境噪声 → 判定为静音
energySmoothingAlpha        = 0.95  ← 大值 → 慢适应 → 避免短促噪声误触发
speechStartFrames = 10             ← 200ms@60ms/frame → 避免敲击键盘误触
speechEndFrames   = 50             ← 1.0s@60ms/frame → 尾静音，平衡截断完整性和延迟
minSpeechFrames   = 15             ← 300ms → 丢弃咳嗽/单字
```

## 四、并发安全

| 资源 | 保护机制 | 持有者 |
|:---|:---|:---|
| m_sessions | m_sessionsMutex | AudioCallback 线程 |
| m_taskQueue | m_queueMutex + condition_variable | AudioCallback (push) / Worker (pop) |
| m_recognizer | 独占（仅 Worker 线程访问） | Worker 线程 |
| UserAsrSession::m_vad | 与 User 绑定，单线程访问 | AudioCallback 线程 |
| OfflineStream | 栈变量，不跨线程 | Worker 线程 |

## 五、背压处理

TaskQueue 上限 20 个任务。超出时丢弃最旧任务 → 宁可丢旧段也不阻塞音频线程 → 不影响实时音频采集。

## 六、待改进的生产化需求

1. **段数据提取**：当前 `collectSegment()` 是桩实现。生产代码需要双缓冲：
   - CircularBuffer 存原始音频（不消费）
   - VAD 仅做标记（segmentStart/End 偏移）
   - 截断时从 CircularBuffer 按偏移切片

2. **模型加载进度**：10s 加载期间可定时输出进度（如果有回调）

3. **结果缓存+合并**：同一用户短时间多个段可合并为一条纪要条目
