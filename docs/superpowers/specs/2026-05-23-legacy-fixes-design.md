# 遗留问题修复 — 设计文档

日期: 2026-05-23
范围: 视频会议系统客户端 WeMeetClient

---

## 修复 #1: 视频帧率对齐

**问题:** `FRAME_RATE=10` vs 编码器 `time_base={1,15}` 不匹配
**位置:** `VideoApi/common.h:9`, `VideoApi/h264_encoder.cpp:43`

**修改:**
- `common.h`: `#define FRAME_RATE (10)` → `#define FRAME_RATE (15)`
- 副作用: `video_read.cpp:144` timer 间隔自动从 90ms → 57ms，摄像头采集帧率增至 15fps

**风险:** 低。15fps 比 10fps 多 50% 数据量，但带宽影响极小（H.264 超低码率 400kbps 下每帧仅 1-3KB）。

---

## 修复 #2: 音频编码器栈缓冲区安全化

**问题:** `OpusEncoder::slot_encode` 中 `opusData[4096]` 栈数组通过信号传递
**位置:** `AudioApi/opus_encoder.cpp:37-52`, `AudioApi/opus_encoder.h`

**修改:**
- `opus_encoder.h`: 新增成员 `QByteArray m_encodedBuffer`
- `opus_encoder.cpp:slot_encode`: 删除 `unsigned char opusData[4096]`，改用 `m_encodedBuffer`
  - 编码: `m_encodedBuffer.resize(4096)` → `opus_encode(..., (unsigned char*)m_encodedBuffer.data(), 4096)`
  - 发送: `m_encodedBuffer.resize(nbBytes)` → `emit sig_encodedData(m_encodedBuffer.constData(), nbBytes)`

**风险:** 极低。QByteArray 的 `constData()` 在同对象下次编码前保持有效，emit 时数据已复制到事件队列（QueuedConnection 场景）。

---

## 修复 #3: 会议历史持久化

**问题:** `FriendList::m_meetingHistory` 纯内存，重启丢失
**位置:** `friendlist.h:63`, `friendlist.cpp:237-268`

**修改:**
- `friendlist.h`: 新增方法声明 `void saveMeetingHistory()`
- `friendlist.cpp`:
  - `addMeetingHistory()` 末尾调用 `saveMeetingHistory()`
  - `updateMeetingStatus()` 末尾调用 `saveMeetingHistory()`
  - 新增 `saveMeetingHistory()`: 将 `m_meetingHistory` 序列化为 JSON 数组写入 `records/meeting_history.json`
  - `loadMeetingHistory()` 改名为 `loadMeetingHistoryFromFile()`: 从 JSON 文件读取并反序列化
  - 构造函数中调用 `loadMeetingHistoryFromFile()`

**JSON 格式:**
```json
[
  {"id": "12345", "timeStr": "05-23 14:30", "isActive": false},
  {"id": "12344", "timeStr": "05-22 09:15", "isActive": false}
]
```

**风险:** 低。JSON 文件在 `records/` 目录下，共用现有录制目录。文件不存在时跳过加载。

---

## 修复 #4: 废弃 FFmpeg API 清理

**问题:** `av_init_packet`, `avcodec_close`, `avcodec_register_all` 已废弃
**位置:** `VideoApi/video_decoder.cpp`, `VideoApi/video_decoder.h`

**修改:**
- `video_decoder.cpp:processQueue()`:
  - `AVPacket packet; av_init_packet(&packet)` → `AVPacket* pkt = av_packet_alloc()`
  - `packet.data = ...; packet.size = ...` → `pkt->data = ...; pkt->size = ...`
  - `avcodec_send_packet(m_pDecCtx, &packet)` → `avcodec_send_packet(m_pDecCtx, pkt)`
  - 函数末尾增加 `av_packet_free(&pkt)`
- `video_decoder.cpp:initH264Decoder()`:
  - 删除 `avcodec_register_all()` 调用
- `video_decoder.cpp:releaseH264Decoder()`:
  - 删除 `avcodec_close(m_pDecCtx)` 调用（`avcodec_free_context` 内部会调用）
- `video_decoder.h`: 无结构变更

**风险:** 低。`av_packet_alloc`/`av_packet_free` 是 FFmpeg 4.0+ 的标准替代 API，项目中已绑定的 ffmpeg-4.2.2 完全支持。

---

## 测试验证

1. **帧率修复:** 编译运行，检查 `video_read` 日志中采集间隔从 ~90ms 变为 ~57ms
2. **栈缓冲区:** 编译通过即可；跨线程连接变为 QueuedConnection 仍正常工作
3. **历史持久化:** 创建/加入会议后退出应用，重启查看历史列表是否保留；会议结束后检查状态更新
4. **FFmpeg API:** 编译无 deprecated 警告（`-Wdeprecated`）；视频解码功能正常

## 回退

所有修改可通过 `git checkout` 单文件回退，无数据库迁移，无配置文件变更。
