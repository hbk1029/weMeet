# ASR 流式识别重构 — 实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 用独立 64 位进程 + Sherpa-ONNX + SenseVoice 替代 whisper DLL，实现实时字幕 + 自动纪要

**Architecture:** 客户端通过 QProcess stdin/stdout 与 64 位 WeMeetAsr.exe 通信，发 raw PCM 收 JSON 文本。Sherpa 内置 VAD 替代 Speex。停止时纪要直接落盘，不等待。

**Tech Stack:** Qt 5.15.2 MinGW 32-bit (client) + Sherpa-ONNX Win64 SDK (ASR process), C++17

**Spec:** `docs/superpowers/specs/2026-07-24-asr-streaming-redesign-design.md`

**Key decisions:**
- QProcess stdin/stdout 替代 Named Pipe（Qt 原生，零额外代码）
- `g++ -m64` 单命令编译 WeMeetAsr.exe，不要 CMake
- QLabel 做字幕，不要自定义 widget
- 48kHz→16kHz 用简单 3:1 抽取（已有 resample48kTo16kFloat 逻辑可复用）
- ASR 按钮不再走服务端协议，纯本地控制

---

## 文件清单

| 操作 | 文件 | 职责 |
|:---|:---|:---|
| Create | `asr/asr_client.h` | AsrClient QProcess 封装 |
| Create | `asr/asr_client.cpp` | 实现 |
| Create | `WeMeetAsr/main.cpp` | 64-bit Sherpa-ONNX 推理进程 |
| Delete | `asr/whisper_engine.h` | 删除 |
| Delete | `asr/whisper_engine.cpp` | 删除 |
| Delete | `asr/vad_processor.h` | 删除 |
| Delete | `asr/vad_processor.cpp` | 删除 |
| Delete | `asr/asr_manager.h` | 删除 |
| Delete | `asr/asr_manager.cpp` | 删除 |
| Delete | `asr/ring_buffer.h` | 删除 |
| Delete | `asr/whisper/` 目录 | 删除（DLL + lib + ggml 源码引用） |
| Modify | `meeting_dialog.h` | -ASR 成员 +AsrClient +字幕 QLabel |
| Modify | `meeting_dialog.cpp` | 简化 ASR 控制流 + 字幕/纪要逻辑 |
| Modify | `kernel.h` | -ASR 信令声明 |
| Modify | `kernel.cpp` | -ASR 信令 slot + 分发 |
| Modify | `WeMeetClient.pro` | -FEATURE_ASR define -whisper lib 链接 |
| Modify | `network/def.h` | -1042/1043 结构体 |
| Modify | `WeMeetServer/Kernel/Kernel.h` | -ASR handler 声明 |
| Modify | `WeMeetServer/Kernel/Kernel.cpp` | -ASR handler + 分发注册 |
| Modify | `WeMeetServer/Net/def.h` | -1042/1043 同步删除 |

---

### Task 1: 环境准备 — 下载 Sherpa-ONNX SDK + SenseVoice 模型

- [ ] **Step 1: 下载 Sherpa-ONNX Win64 SDK**

从 sherpa-onnx releases 下载预编译 Windows x64 包:
```
https://github.com/k2-fsa/sherpa-onnx/releases
选 sherpa-onnx-vX.X.X-win-x64.tar.bz2
```

解压到 `D:\SDKs\sherpa-onnx\`，确认:
```
D:\SDKs\sherpa-onnx\
├── include/sherpa-onnx/c-api/cxx-api.h
├── lib/libsherpa-onnx.dll.a
├── lib/sherpa-onnx.dll
└── bin/sherpa-onnx.dll
```

- [ ] **Step 2: 下载 SenseVoice-small 模型**

```
https://github.com/k2-fsa/sherpa-onnx/releases
下载 sherpa-onnx-sense-voice-zh-en-ja-ko-yue-small.tar.bz2
或单个文件: sense-voice-small-onnx/model.onnx
```

复制到:
```
release/models/sense-voice-small.onnx
```

**校验**: `ls -la release/models/sense-voice-small.onnx` 显示 ~100MB

- [ ] **Step 3: 验证 Sherpa SDK 可链接**

写一个最小测试:
```cpp
// test_sherpa.cpp
#include "sherpa-onnx/c-api/cxx-api.h"
int main() {
    SherpaOnnxOnlineRecognizerConfig cfg;
    return 0;
}
```

编译:
```bash
g++ -m64 -std=c++17 test_sherpa.cpp -I D:/SDKs/sherpa-onnx/include \
    -L D:/SDKs/sherpa-onnx/lib -lsherpa-onnx -o test_sherpa.exe
```

预期: 编译成功，链接成功（可运行但不做推理）

---

### Task 2: 编写 WeMeetAsr.exe（64 位 Sherpa 推理进程）

**Files:** Create `WeMeetAsr/main.cpp`

- [ ] **Step 1: 写 main.cpp**

```cpp
// WeMeetAsr/main.cpp
// 编译: g++ -m64 -O2 -std=c++17 main.cpp -I D:/SDKs/sherpa-onnx/include -L D:/SDKs/sherpa-onnx/lib -lsherpa-onnx -o WeMeetAsr.exe
#include <iostream>
#include <string>
#include "sherpa-onnx/c-api/cxx-api.h"

// JSON 转义——只处理字符串中出现的 " 和 \
static std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else out += c;
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: WeMeetAsr.exe <model_path>" << std::endl;
        return 1;
    }
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    // 初始化
    SherpaOnnxOnlineRecognizerConfig cfg;
    cfg.model_config.sense_voice.model = argv[1];
    cfg.model_config.sense_voice.use_itn = 1;  // 逆文本正则化
    auto rec = SherpaOnnxCreateOnlineRecognizer(&cfg);
    if (!rec) {
        std::cout << R"({"type":"error","message":"model init failed"})" << "\n" << std::flush;
        return 1;
    }
    auto stream = SherpaOnnxCreateOnlineStream(rec);

    // 主循环: 读 stdin → 喂 Sherpa → 写 stdout
    int16_t buf[960];  // 60ms @ 16kHz
    while (std::cin.read(reinterpret_cast<char*>(buf), sizeof(buf))) {
        SherpaOnnxOnlineStreamAcceptWaveform(stream, 16000, buf, 960);

        while (SherpaOnnxIsOnlineStreamReady(rec, stream)) {
            SherpaOnnxDecodeOnlineStream(rec, stream);
        }
        auto result = SherpaOnnxGetOnlineStreamResult(rec, stream);
        std::string text(result ? result : "");
        if (!text.empty()) {
            std::cout << R"({"type":"partial","text":")" << jsonEscape(text) << "\"}\n"
                      << std::flush;
        }

        if (SherpaOnnxIsOnlineStreamEndpoint(rec, stream)) {
            auto finalText = SherpaOnnxGetOnlineStreamResult(rec, stream);
            std::string ft(finalText ? finalText : "");
            if (!ft.empty()) {
                std::cout << R"({"type":"final","text":")" << jsonEscape(ft) << "\"}\n"
                          << std::flush;
            }
            SherpaOnnxDestroyOnlineStream(stream);
            stream = SherpaOnnxCreateOnlineStream(rec);
        }
    }
    // stdin EOF → 处理尾帧
    SherpaOnnxOnlineStreamInputFinished(stream);
    while (SherpaOnnxIsOnlineStreamReady(rec, stream)) {
        SherpaOnnxDecodeOnlineStream(rec, stream);
    }
    auto finalText = SherpaOnnxGetOnlineStreamResult(rec, stream);
    std::string ft(finalText ? finalText : "");
    if (!ft.empty()) {
        std::cout << R"({"type":"final","text":")" << jsonEscape(ft) << "\"}\n" << std::flush;
    }

    SherpaOnnxDestroyOnlineStream(stream);
    SherpaOnnxDestroyOnlineRecognizer(rec);
    return 0;
}
```

- [ ] **Step 2: 编译 WeMeetAsr.exe**

```bash
# 确认 64-bit g++ 可用
which x86_64-w64-mingw32-g++ 2>/dev/null || echo "使用 MSYS2/MinGW64 的 g++"

# 如果在 MSYS2 MinGW64 环境:
g++ -m64 -O2 -std=c++17 main.cpp \
    -I D:/SDKs/sherpa-onnx/include \
    -L D:/SDKs/sherpa-onnx/lib \
    -lsherpa-onnx -o WeMeetAsr.exe

# 复制到客户端目录
cp WeMeetAsr.exe D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient/release/
```

- [ ] **Step 3: 冒烟测试 WeMeetAsr.exe**

```bash
cd D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient/release/
# 无输入立即 EOF → 应正常退出，无崩溃
./WeMeetAsr.exe models/sense-voice-small.onnx < /dev/null
echo "exit code: $?"
# 预期: 退出码 0，stderr 无崩溃信息
```

---

### Task 3: 编写 AsrClient（QProcess 封装）

**Files:** Create `asr/asr_client.h`, `asr/asr_client.cpp`

- [ ] **Step 1: 写 asr_client.h**

```cpp
// asr/asr_client.h
#pragma once
#include <QObject>
#include <QProcess>
#include <QByteArray>

// QProcess stdin/stdout 驱动的 ASR 客户端
// 用法: start(modelPath) → sendPcm() 循环 → 收 sig_partialResult/sig_finalResult → stop()
class AsrClient : public QObject
{
    Q_OBJECT
public:
    explicit AsrClient(QObject* parent = nullptr);
    ~AsrClient();

    void start(const QString& modelPath);  // 启动 WeMeetAsr.exe
    void stop();                            // 关 stdin, 等 final, 关进程
    void sendPcm(const int16_t* pcm48k, int samples48k);  // 48kHz→16kHz 抽取后写 stdin
    bool isRunning() const { return m_process && m_process->state() == QProcess::Running; }

signals:
    void sig_partialResult(const QString& text);   // 增量字幕
    void sig_finalResult(const QString& text);     // 整句确认（纪要）
    void sig_error(const QString& msg);

private slots:
    void onStdoutReady();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);

private:
    QProcess* m_process = nullptr;
    QByteArray m_stdoutBuf;       // stdout 行缓冲（粘包处理）
    QByteArray m_pcmAccumulator;  // PCM 累积缓冲（48kHz → 16kHz 3:1 抽取）
};
```

- [ ] **Step 2: 写 asr_client.cpp**

```cpp
// asr/asr_client.cpp
#include "asr_client.h"
#include "tracelog.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>

AsrClient::AsrClient(QObject* parent) : QObject(parent) {}

AsrClient::~AsrClient()
{
    if (isRunning()) stop();
}

void AsrClient::start(const QString& modelPath)
{
    if (isRunning()) return;

    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::SeparateChannels);

    QString exePath = QCoreApplication::applicationDirPath() + "/WeMeetAsr.exe";
    if (!QFile::exists(exePath)) {
        TRACE("ASR_CLIENT exe not found: %s", exePath.toUtf8().constData());
        Q_EMIT sig_error("WeMeetAsr.exe 未找到");
        return;
    }
    if (!QFile::exists(modelPath)) {
        TRACE("ASR_CLIENT model not found: %s", modelPath.toUtf8().constData());
        Q_EMIT sig_error("ASR 模型文件未找到");
        return;
    }

    connect(m_process, &QProcess::readyReadStandardOutput,
            this, &AsrClient::onStdoutReady);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &AsrClient::onProcessFinished);

    m_process->start(exePath, {modelPath});
    m_stdoutBuf.clear();
    m_pcmAccumulator.clear();

    TRACE("ASR_CLIENT process started pid=%lld",
          m_process->processId());

    // 等待启动——150ms 够加载 100MB 模型到内存 + 初始化
    if (!m_process->waitForStarted(5000)) {
        TRACE("ASR_CLIENT process start timeout");
        Q_EMIT sig_error("ASR 进程启动超时");
        m_process->deleteLater();
        m_process = nullptr;
    }
}

void AsrClient::stop()
{
    if (!m_process || m_process->state() != QProcess::Running) return;

    TRACE("ASR_CLIENT stopping");
    // 发送剩余累积的 PCM
    if (!m_pcmAccumulator.isEmpty()) {
        m_process->write(m_pcmAccumulator);
        m_pcmAccumulator.clear();
    }
    m_process->closeWriteChannel();  // 关闭 stdin → ASR 进程感知 EOF

    if (!m_process->waitForFinished(15000)) {
        TRACE("ASR_CLIENT wait timeout, terminating");
        m_process->terminate();
        m_process->waitForFinished(2000);
    }
    m_process->deleteLater();
    m_process = nullptr;
    TRACE("ASR_CLIENT stopped");
}

void AsrClient::sendPcm(const int16_t* pcm48k, int samples48k)
{
    if (!m_process || m_process->state() != QProcess::Running) return;

    // 3:1 抽取: 48kHz → 16kHz
    // 每 20ms 帧: 960 samples@48kHz → 320 samples@16kHz
    int outSamples = samples48k / 3;
    m_pcmAccumulator.reserve(m_pcmAccumulator.size() + outSamples * (int)sizeof(int16_t));

    const int16_t* end = pcm48k + (outSamples * 3);
    for (const int16_t* src = pcm48k; src < end; src += 3)
        m_pcmAccumulator.append(reinterpret_cast<const char*>(src), sizeof(int16_t));

    // 累积到 960 samples (60ms @ 16kHz) 再发送，与 Sherpa 期望对齐
    if (m_pcmAccumulator.size() >= 1920) {  // 960 × 2 bytes
        m_process->write(m_pcmAccumulator);
        m_pcmAccumulator.clear();
    }
}

void AsrClient::onStdoutReady()
{
    m_stdoutBuf += m_process->readAllStandardOutput();

    while (true) {
        int idx = m_stdoutBuf.indexOf('\n');
        if (idx < 0) break;
        QByteArray line = m_stdoutBuf.left(idx);
        m_stdoutBuf.remove(0, idx + 1);

        if (line.isEmpty()) continue;
        QJsonDocument doc = QJsonDocument::fromJson(line);
        if (!doc.isObject()) continue;

        QJsonObject obj = doc.object();
        QString type = obj["type"].toString();
        QString text = obj["text"].toString();
        if (type == "partial")
            Q_EMIT sig_partialResult(text);
        else if (type == "final")
            Q_EMIT sig_finalResult(text);
        else if (type == "error")
            Q_EMIT sig_error(text);
    }
}

void AsrClient::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
    if (status == QProcess::CrashExit)
        Q_EMIT sig_error(QString("ASR 进程崩溃 (exit=%1)").arg(exitCode));
}
```

- [ ] **Step 3: 编译验证**

```bash
cd D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient
# 确保 asr_client.cpp 被 qmake 生成的 Makefile 编译
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release -j4
# 预期: 编译通过, 无错误
```

---

### Task 4: 删除旧 ASR 代码

**Files:** Delete 9 文件, Modify 6 文件

- [ ] **Step 1: 删除 asr/ 目录旧文件**

```bash
cd D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient
rm asr/whisper_engine.h asr/whisper_engine.cpp
rm asr/vad_processor.h asr/vad_processor.cpp
rm asr/asr_manager.h asr/asr_manager.cpp
rm asr/ring_buffer.h
rm asr/whisper.h
# 保留 asr/asr_client.h asr/asr_client.cpp（新文件）
```

保留 `asr/whisper/` 目录下的 DLL 文件（libwhisper.dll 等），但删除源码引用。等待后一步清理 .pro 文件后，再决定是否删除 DLL。

- [ ] **Step 2: 清理 WeMeetClient.pro**

移除:
```
# 删掉这些行:
DEFINES += FEATURE_ASR
```
以及 whisper 库链接:
```
# 删掉:
D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient/asr/whisper/libwhisper.dll.a
D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient/asr/whisper/libggml.dll.a
D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient/asr/whisper/libggml-base.dll.a
D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient/asr/whisper/libggml-cpu.dll.a
```

同时移除 SOURCES 中旧的 asr 文件引用，保留 `asr/asr_client.cpp`。

- [ ] **Step 3: 清理 network/def.h**

删除 1042/1043 相关的结构体和 define:

```cpp
// 删除这些行:
#define _DEF_MEETING_ASR_CONTROL    (_DEF_PROTOCOL_BASE + 42)
#define _DEF_MEETING_ASR_NOTIFY     (_DEF_PROTOCOL_BASE + 43)

// 以及对应的结构体 _STRU_MEETING_ASR_CONTROL 和 _STRU_MEETING_ASR_NOTIFY
// 以及 _DEF_PROTOCOL_COUNT 从 46 改为 44
```

- [ ] **Step 4: 清理 kernel.h**

删除 ASR 声明:
```cpp
// 删除:
void slot_asrControl(int meetingId, int action);
void dealMeetingAsrNotify(const char* data, int len, int sockfd);
```

- [ ] **Step 5: 清理 kernel.cpp**

删除 ASR 函数实现:

删除 `slot_asrControl()` — 查找 `void Kernel::slot_asrControl`，删除整个函数。
删除 `dealMeetingAsrNotify()` — 查找 `void Kernel::dealMeetingAsrNotify`，删除整个函数。
删除构造函数中 ASR 信号连接 — 查找 `sig_asrControl`，删除 connect 行。
删除 dispatch 表中的 `_DEF_MEETING_ASR_NOTIFY` 注册 — 查找 `_DEF_MEETING_ASR_NOTIFY`，删除对应的 if 分支。

- [ ] **Step 6: 清理 meeting_dialog.h**

删除:
```cpp
// 删除 FEATURE_ASR 相关的所有声明:
// - m_pAsrManager
// - m_asrActive
// - slot_asrToggle()
// - onAsrNotify()
// - #include "asr/asr_manager.h" (如果有)
// - #include "asr/vad_processor.h" (如果有)
```

- [ ] **Step 7: 清理 meeting_dialog.cpp 中旧 ASR 代码块**

删除所有 `#ifdef FEATURE_ASR` / `#endif` 包围的旧代码块:
- `slot_asrToggle()` 函数
- `onAsrNotify()` 函数
- `initAudioPipe` 中 PCM feed to AsrManager 的块
- 构造函数中 pb_asr 连接

- [ ] **Step 8: 清理服务端**

在 VM 上同步修改:
```bash
# 删除 WeMeetServer 中的 ASR handler
ssh hbk@172.20.10.13
cd ~/Desktop/QtSave/WeMeetServer
# 编辑 Kernel/Kernel.h: 删除 dealMeetingAsrControl 声明
# 编辑 Kernel/Kernel.cpp: 删除 dealMeetingAsrControl 实现 + dispatch 注册
# 编辑 Net/def.h: 同步删除 1042/1043
```

- [ ] **Step 9: 编译验证（空壳状态）**

```bash
cd D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release clean
mingw32-make -f Makefile.Release -j4
# 预期: 编译通过, 无 unresolved reference
```

---

### Task 5: meeting_dialog 集成 — 字幕 + 纪要 + 按钮

**Files:** Modify `meeting_dialog.h`, `meeting_dialog.cpp`

- [ ] **Step 1: meeting_dialog.h 新增成员**

在 `meeting_dialog.h` 的 private 区域添加:

```cpp
// ASR 流式识别
AsrClient* m_asrClient = nullptr;
QLabel* m_pCaptionLabel = nullptr;
QString m_minutesText;          // 纪要累积
int m_lastMinutesUserId = 0;    // 上一句的用户 ID

// 纪要相关
void saveMinutes();
```

在类前添加 include:
```cpp
#include "asr/asr_client.h"
#include <QLabel>
```

- [ ] **Step 2: 构造函数中初始化 ASR**

在 `MeetingDialog::MeetingDialog()` 构造函数中（在 `initAudioPipe()` 之前）:

```cpp
// ASR 客户端
m_asrClient = new AsrClient(this);
connect(m_asrClient, &AsrClient::sig_partialResult, this, [this](const QString& text) {
    if (m_pCaptionLabel) {
        m_pCaptionLabel->setText(text);
        m_pCaptionLabel->setVisible(!text.isEmpty());
    }
});
connect(m_asrClient, &AsrClient::sig_finalResult, this, [this](const QString& text) {
    // 追加纪要
    if (!text.isEmpty()) {
        m_minutesText += QString("[%1] %2\n")
            .arg(QDateTime::currentDateTime().toString("hh:mm:ss"))
            .arg(text);
    }
    // 清除字幕
    if (m_pCaptionLabel) m_pCaptionLabel->setText("");
});
connect(m_asrClient, &AsrClient::sig_error, this, [this](const QString& msg) {
    appendSystemMsg(QString::fromUtf8("语音识别: ") + msg);
});
```

- [ ] **Step 3: 创建字幕 QLabel**

在构造函数中，UI 布局完成后:

```cpp
// 字幕浮层：视频区域底部，半透明黑底白字
m_pCaptionLabel = new QLabel(ui->wdg_videoArea);
m_pCaptionLabel->setAlignment(Qt::AlignCenter);
m_pCaptionLabel->setWordWrap(true);
m_pCaptionLabel->setStyleSheet(
    "QLabel { background: rgba(0,0,0,180); color: white; font-size: 18px;"
    "  font-family: Microsoft YaHei; padding: 12px 24px; border-radius: 8px; }");
m_pCaptionLabel->setVisible(false);
m_pCaptionLabel->setGeometry(
    ui->wdg_videoArea->width() / 4,
    ui->wdg_videoArea->height() - 80,
    ui->wdg_videoArea->width() / 2,
    60);
```

- [ ] **Step 4: 音频旁路 — initAudioPipe 中接入 ASR**

在 `initAudioPipe` 的音频 lambda 中（AudioDsp 处理之后），添加:

```cpp
// 在 mixAudioFrames(frame) 之后:
m_asrClient->sendPcm(
    reinterpret_cast<const int16_t*>(frame.constData()),
    frame.size() / sizeof(int16_t));
```

注意：不检查 `isRunning()` —— `sendPcm` 内部已有 guard，进程不在时直接 return 零开销。

- [ ] **Step 5: ASR 按钮逻辑**

覆写 `on_pb_asr_clicked`:

```cpp
void MeetingDialog::on_pb_asr_clicked()
{
    if (!m_asrClient) return;

    if (m_asrClient->isRunning()) {
        m_asrClient->stop();
        ui->pb_asr->setText(QString::fromUtf8("语音识别"));
        ui->pb_asr->setStyleSheet(btnGray);
        if (m_pCaptionLabel) m_pCaptionLabel->setVisible(false);
        saveMinutes();
    } else {
        QString modelPath = QCoreApplication::applicationDirPath()
                            + "/models/sense-voice-small.onnx";
        m_minutesText.clear();
        ui->pb_asr->setText(QString::fromUtf8("停止识别"));
        ui->pb_asr->setStyleSheet(
            "QPushButton { background: #FF4D4F; color: white; border-radius: 8px;"
            "  font-size: 14px; font-family: Microsoft YaHei; border: none; padding: 8px 16px; }"
            "QPushButton:hover { background: #FF7875; }");
        m_asrClient->start(modelPath);
    }
}
```

- [ ] **Step 6: saveMinutes 实现**

```cpp
void MeetingDialog::saveMinutes()
{
    if (m_minutesText.isEmpty()) return;

    QString dir = "C:/temp/";
    QDir().mkpath(dir);
    QString path = dir + QString("meeting_minutes_%1_%2.txt")
                          .arg(m_meetingId)
                          .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"));

    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        f.write(m_minutesText.toUtf8());
        f.close();
        appendSystemMsg(QString::fromUtf8("纪要已保存: ") + path);
    }
}
```

- [ ] **Step 7: 清理/退出时停止 ASR**

在 `cleanupLocalMeeting()` 或退出函数中添加:

```cpp
if (m_asrClient && m_asrClient->isRunning()) {
    m_asrClient->stop();
}
```

在析构函数中不需要特殊处理 —— `AsrClient` 是 `this` 的子 QObject，Qt 会自动析构。

- [ ] **Step 8: 编译验证**

```bash
cd D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release -j4
# 预期: 编译通过
```

---

### Task 6: 端到端测试

- [ ] **Step 1: 部署服务端**

```bash
# 同步服务端代码（已删除 ASR handler）
scp -r WeMeetServer/* hbk@172.20.10.13:~/Desktop/QtSave/WeMeetServer/
ssh hbk@172.20.10.13 "cd ~/Desktop/QtSave/WeMeetServer && pkill WeMeetServer; make clean && make && nohup ./WeMeetServer > /tmp/wemeet_server.log 2>&1 &"
```

- [ ] **Step 2: 启动单客户端测试 ASR 进程启动**

```bash
cd D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient/release
start WeMeetClient.exe
```

操作:
1. 登录 → 创建会议
2. 点击"语音识别"
3. 观察: 按钮变"停止识别"（红色），无崩溃
4. 检查任务管理器: `WeMeetAsr.exe` 进程存在
5. 内存: WeMeetAsr.exe ~300-400MB（模型加载）

- [ ] **Step 3: 测试实时字幕**

操作:
1. 对麦克风说话 "大家好我是测试"
2. 期望: 视频区底部出现半透明字幕，逐字刷新
3. 停顿后字幕消失

- [ ] **Step 4: 测试纪要保存**

操作:
1. 说 3-5 句话，句间停顿
2. 点击"停止识别"
3. 检查: `C:\temp\meeting_minutes_*.txt` 存在
4. 内容包含说的话（近似即可，SenseVoice tiny 模型精度有限）

- [ ] **Step 5: 测试异常场景**

a) 模型文件不存在:
```
删除或改名 sense-voice-small.onnx → 启动 ASR → 期望: 系统消息显示错误，不崩溃
```

b) 快速启停:
```
点击"语音识别" → 立即点"停止识别" → 期望: 无崩溃
```

c) ASR 进程崩溃:
```
手动 taskkill 关闭 WeMeetAsr.exe → 期望: 客户端不崩溃，系统消息显示错误
```

- [ ] **Step 6: 检查无回归**

```bash
# 基本功能: 登录、创建会议、加入会议、音视频通话、屏幕共享、录制
ls /c/temp/wemeet_trace_*.log | tail -2  # 检查无 SIGSEGV/断言
```
