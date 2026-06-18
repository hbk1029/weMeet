# 代码精进修复报告

**日期**: 2026-06-03  
**范围**: 视频会议系统客户端 + 服务端  
**变更统计**: 44 文件, +161 / -798 行  

---

## 一、废弃代码清理

### 1.1 已删除的死文件

| 文件 | 原因 |
|------|------|
| `VideoApi/common.h` | 零引用，宏已移至 `h264_encoder.h` |
| `AudioApi/audioapi.pri` | 未被 `.pro` 引用 |
| `AudioApi/audio_read.h/.cpp` | 旧 Qt Multimedia 音频采集，已被 SDL2 替代 |
| `AudioApi/audio_write.h/.cpp` | 旧 Qt Multimedia 音频播放，已被 SDL2 替代 |
| `VideoApi/video_write.h/.cpp` | 旧 QWidget+QPainter 渲染，已被 OpenGL 替代 |
| `AudioApi/vad_wrapper.h/.cpp` | VAD 语音检测，已禁用（注释"避免丢帧杂音"） |

### 1.2 已删除的死函数

| 文件 | 函数 | 原因 |
|------|------|------|
| `Net/TCPClient.h/.cpp` | `sendDataRaw()` | 全项目零调用（SendThread 已在会话18移除） |
| `kernel.h/.cpp` | `dealChatRq()` | 空桩函数，从未实现 |
| `kernel.h/.cpp` | `dealChatRs()` | 空桩函数，从未实现 |
| `kernel.h/.cpp` | `dealOfflineRq()` | 空桩函数，从未实现 |

### 1.3 已删除的调试代码

| 文件 | 内容 | 行数 |
|------|------|------|
| `Net/TCPClient.cpp` | `cout << ... << endl;` 调试输出 | 13 处 |
| `Net/udp_client.cpp` | `cout << ... << endl;` 调试输出 | 4 处 |
| `kernel.cpp` | `chat_debug` 文件写入 | 2 处 |
| `meetingdialog.cpp` | `chat_debug` 文件写入 | 1 处 |
| `Mediator/TCPClientMediator.cpp` | `chat_debug` 文件写入 + `QDir::mkpath` | 2 处 |
| `kernel.cpp` | 调试 qDebug + TODO 注释 | 2 处 |

### 1.4 已删除的死 include

| 文件 | Include | 原因 |
|------|---------|------|
| `kernel.cpp` | `QFileInfo`, `QFile`, `QTextStream`, `QDateTime` | 仅 chat_debug 使用 |
| `meetingdialog.cpp` | `QFile`, `QTextStream` | 仅 chat_debug 使用 |
| `TCPClientMediator.cpp` | `QFile`, `QTextStream`, `QDateTime`, `QDir`, `QCoreApplication` | 仅 chat_debug 使用 |
| `udp_client.cpp` | `iostream` | 仅 cout 使用 |
| `meetingdialog.h` | `audio_read.h`, `audio_write.h`, `video_write.h` | 对应类已删除 |
| `audio_common.h` | `QAudioInput`, `QAudioOutput`, `QAudioFormat`, `QAudioDeviceInfo` | 仅已删除的旧音频类使用 |

---

## 二、条件编译死代码清理

### 2.1 USE_SDL2（始终定义 → 删除 `#else` 分支）

| 文件 | 位置 | 删除内容 |
|------|------|---------|
| `meetingdialog.h` | getAudioWrite() | `Audio_Write*` 死分支 |
| `meetingdialog.h` | 成员变量 | `m_pAudioRead` / `m_pAudioWrite` |
| `meetingdialog.cpp` | 初始化列表 | `m_pAudioRead(nullptr)` 等 |
| `meetingdialog.cpp` | setMeetingInfo() | 旧 Audio_Read/Audio_Write 初始化（~15行） |
| `meetingdialog.cpp` | on_pb_microphone_clicked() | `slot_startRecord/pauseRecord` 路径 |
| `meetingdialog.cpp` | setMutedByHost() | `slot_pauseRecord` 路径 |

### 2.2 USE_OPENGL（始终定义 → 删除 `#else` 分支）

| 文件 | 位置 | 删除内容 |
|------|------|---------|
| `meetingdialog.h` | getVideoWrite() | `Video_Write*` 死分支 |
| `meetingdialog.h` | 成员变量 | `Video_Write*` 死成员 |
| `meetingdialog.cpp` | 渲染器创建 | `new Video_Write(...)` 路径 |
| `meetingdialog.cpp` | 本地预览 | JPEG 编码绕行路径（含已不存在的 `slot_recvVideoFrame` 调用） |

### 2.3 USE_H264（始终定义 → 删除 `#else` 分支 + 空守卫）

| 文件 | 删除内容 |
|------|---------|
| `video_read.cpp` | `#else` 分支：JPEG 编码路径（~35行） |
| `video_read.cpp` | 4 处无 `#else` 的 `#ifdef USE_H264 / #endif` 空壳 |

### 2.4 USE_VAD（已注释 → 删除所有 `#ifdef` 块）

| 文件 | 删除内容 |
|------|---------|
| `sdl_audio_read.h` | `VadWrapper* m_pVad` 成员 + 前向声明 |
| `sdl_audio_read.cpp` | VAD 初始化 + VAD 检测逻辑（~25行） |
| `audio_common.h` | 已注释的 `//#define USE_VAD` |

---

## 三、using namespace std 统一

**规则**: 所有 `.h/.cpp` 文件添加 `using namespace std;`，零 `std::` 前缀残留。

### 3.1 修复不一致（3 文件）

已有 `using namespace std;` 但仍混用 `std::` 前缀：

| 文件 | 移除的 `std::` 前缀 |
|------|-------------------|
| `meetingdialog.h` | `std::atomic`, `std::memory_order_acquire`, `std::set` |
| `sdl_audio_read.h` | `std::memory_order_acquire`, `std::list`, `std::mutex`, `std::atomic` |
| `WeMeetServer/Net/udp_relay.cpp` | `std::lock_guard<std::mutex>`, `std::remove_if`, `std::pair` |

### 3.2 新增 using namespace std（23 文件）

客户端：`kernel.h/.cpp`, `meetingdialog.cpp`, `sdl_audio_read.cpp`, `sdl_audio_write.h/.cpp`, `screen_share.h/.cpp`, `video_read.h/.cpp`, `encode_worker.h/.cpp`, `media_recorder.h`, `rtp_packeter.h`, `rtcp_manager.h/.cpp`, `udp_client_mediator.h`, `vad_wrapper.cpp`, `myfacedetect.h/.cpp`

服务端：`WeMeetServer/Kernel/Kernel.h/.cpp`, `Net/udp_relay.h`, `Net/TCPServer.h/.cpp`

### 3.3 已验证

- 客户端代码 **零** `std::` 前缀残留（`rtcp_manager.cpp` 中 `using namespace std::chrono;` 为有意保留）
- 编译通过

---

## 四、编译修复

| 问题 | 根因 | 修复 |
|------|------|------|
| `FRAME_RATE` 等宏未定义 | `VideoApi/common.h` 被删除，6 个视频宏丢失 | 宏迁移到 `h264_encoder.h`，`kernel.cpp` 恢复 `#include "h264_encoder.h"` |
| `cv::VideoCapture` 未定义 | `common.h` 中 OpenCV `highgui.hpp` 丢失 | `video_read.h` 直接包含 `<opencv2/highgui.hpp>` |
| `screen_share.h`/`encode_worker.h` 缺 OpenCV | 原来依赖 `common.h` 的传递包含 | 移除无用的 `#include "common.h"`（OpenCV 来自 `h264_encoder.h`） |

---

## 五、其他优化

| 项目 | 内容 |
|------|------|
| `audio_common.h` | 删除无用 `QAudio*` 头文件 + "回退到 Speex/Qt" 注释 |
| `meetingdialog.h/.cpp` | 删除 `audio_read.h`/`audio_write.h`/`video_write.h` include |
| `TCPClientMediator.cpp` | 删除未使用变量 `int type` |
| 陈旧 build 产物 | 删除 `network_send_worker`, `wav_recorder`, `wav_player`, `ffmpeg_decoder`, `ffmpeg_player`, `joindialog` 的 `.o/.cpp` |
| `WeMeetClient.pro` | 移除 8 个已删除文件的引用 |

---

## 六、变更文件统计

```
44 files changed, 161 insertions(+), 798 deletions(-)
```

| 类别 | 文件数 | 删除行数 |
|------|--------|---------|
| 删除整文件 | 12 | ~500 |
| 条件编译清理 | 4 | ~150 |
| 调试代码清理 | 5 | ~60 |
| using namespace std | 26 | ~50（净减少） |
| 编译修复 | 3 | ~30 |
| 其他清理 | 4 | ~10 |
