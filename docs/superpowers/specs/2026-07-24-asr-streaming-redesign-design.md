# ASR 流式识别重构设计（ponytail 精简版）

**日期**: 2026-07-24
**原则**: QProcess stdin/stdout 替代 Named Pipe，单文件编译替代 CMake，QLabel 替代自定义 Overlay。

---

## 一、架构

```
WeMeetClient.exe (32-bit)           WeMeetAsr.exe (64-bit)
─────────────────────────           ─────────────────────
AudioCapture 48kHz                    
  → 3:1 抽取 16kHz                   
  → m_process->write(PCM) ──stdin──→  cin.read() → AcceptWaveform()
                                       → 增量解码 → partial/final
  ← readyReadStandardOutput──stdout─  cout << JSON << endl
  → QLabel 字幕更新
  → QString 纪要累积
停止 → 纪要 JSON 直接落盘（已有数据）
```

- **IPC**: QProcess stdin/stdout — Qt 原生，零额外代码
- **Sherpa 内置 VAD**: 删掉 Speex `vad_processor` + ring buffer
- **无 whisper**: 彻底删除 `whisper_engine`、`whisper/` DLL

---

## 二、删除（~800 行）

| 文件 | 说明 |
|:---|:---|
| `asr/whisper_engine.h/.cpp` | whisper DLL 封装 |
| `asr/vad_processor.h/.cpp` | Speex VAD |
| `asr/asr_manager.h/.cpp` | 旧总控 |
| `asr/ring_buffer.h` | 环形缓冲 |
| `asr/whisper/` 目录 | whisper.cpp DLL + ggml (~10 文件) |
| `meeting_dialog` ASR 块 | `onAsrNotify`/`slot_asrToggle`/`m_pAsrManager`/PCM 旁路 |
| `kernel.cpp` ASR 信令 | `dealMeetingAsrControl`/`dealMeetingAsrNotify` |
| `WeMeetServer/Kernel` ASR 分发 | 服务端 1042/1043 处理 |
| `network/def.h` ASR 协议 | 1042/1043 结构体 |
| `WeMeetClient.pro` | FEATURE_ASR define + whisper lib 链接 |

---

## 三、新增（~200 行）

### 3.1 `asr/asr_client.h/.cpp`（~100 行）

```cpp
class AsrClient : public QObject {
    Q_OBJECT
public:
    void start();                             // 启动 WeMeetAsr.exe
    void stop();                              // 关 stdin → wait → 关进程
    void sendPcm(const int16_t* data, int n); // 48kHz→16kHz 抽取后写 stdin
    bool isRunning() const;

signals:
    void sig_partialResult(const QString& text);
    void sig_finalResult(const QString& text);
    void sig_error(const QString& msg);

private:
    QProcess* m_process = nullptr;
    QByteArray m_stdoutBuf;   // 粘包缓冲，解析 JSON 行
};
```

**关键实现**:
- `start()`: `m_process->start("WeMeetAsr.exe", {modelPath})`，无参数配置
- `sendPcm`: 复用 `AsrManager::resample48kTo16kFloat` → `m_process->write(pcm, 1920)`
- 读结果: `connect(m_process, &QProcess::readyReadStandardOutput, [this] { parseLines(); })`，主线程直接处理
- stop(): `m_process->closeWriteChannel()` → `waitForFinished(15000)`
- 无独立线程，无 HANDLE，无 Named Pipe

### 3.2 `WeMeetAsr/main.cpp`（~80 行）

单文件，编译命令:
```
g++ -m64 -O2 -std=c++17 main.cpp -o WeMeetAsr.exe -lsherpa-onnx
```

```cpp
int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);  // 二进制 I/O 性能

    SherpaOnnxOnlineRecognizerConfig cfg;
    cfg.model_config.sense_voice.model = argv[1];
    auto rec = CreateOnlineRecognizer(cfg);
    auto stream = rec->CreateStream();

    int16_t buf[960];
    while (std::cin.read((char*)buf, sizeof(buf))) {
        stream->AcceptWaveform(16000, buf, 960);

        while (rec->IsReady(stream.get())) {
            rec->DecodeStream(stream.get());
            auto t = rec->GetResult(stream.get());
            if (!t.empty())
                std::cout << R"({"type":"partial","text":")" << t << "\"}\n" << std::flush;
        }
        if (rec->IsEndpoint(stream.get())) {
            rec->DecodeStream(stream.get());
            auto t = rec->GetResult(stream.get());
            if (!t.empty())
                std::cout << R"({"type":"final","text":")" << t << "\"}\n" << std::flush;
            stream = rec->CreateStream();
        }
    }
    // stdin 关闭 → 进程自然退出
}
```

### 3.3 `meeting_dialog` 变更（~50 行）

- **删**: `m_pAsrManager` + `FEATURE_ASR` guard 块
- **加**: `AsrClient m_asrClient`（栈成员，不分配堆）
- **字幕**: 构造函数里 `QLabel* m_pCaptionLabel` 浮在视频区底部
- **纪要**: `QString m_minutesText`，`sig_finalResult` 追加
- **按钮**: `on_pb_asr_clicked` 直接调 `m_asrClient.start()` / `stop()`
- **音频旁路**: `initAudioPipe` lambda 中 `m_asrClient.sendPcm(...)`
- **停止**: 纪要直接写 JSON，不等（`m_minutesText` 已有所有 final 内容）

---

## 四、协议

客户端 → ASR: raw 16-bit PCM, 16kHz mono, 960 samples/帧 (20ms), 1920 bytes。stdin 流，关闭表示 EOF。

ASR → 客户端: stdout JSON 行，`\n` 分隔：

```json
{"type":"partial","text":"大家好今"}
{"type":"final","text":"大家好今天我们来讨论"}
```

---

## 五、实施步骤

1. 下载 Sherpa-ONNX Win64 SDK + SenseVoice-small.onnx
2. 编译 `WeMeetAsr.exe`（单文件 `g++ -m64`）
3. 写 `AsrClient`（QProcess stdin/stdout, ~100 行）
4. 删旧 ASR 代码（~800 行）
5. meeting_dialog 集成（~50 行）
6. 端到端测试
