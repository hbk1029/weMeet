# RTC 标准媒体输入

`generate_media.py` 生成 `standard-media/v1` 确定性素材，供 RTC-T4/T5 的离线分析和负例测试使用。生成物不提交到仓库；真实双客户端测试仍由测试构建中的 Synthetic QImage/PCM 源产生同规格输入。

```powershell
python test/fixtures/generate_media.py --output test/artifacts/fixtures/standard-media-v1
python test/analyzer/media_dump.py `
  --reference-dir test/artifacts/fixtures/standard-media-v1 `
  --receiver-dir <双客户端运行目录的 guest> `
  --write-wav
```

契约：

- 音频为 48 kHz、单声道、PCM S16LE、20 ms/帧；基础 440 Hz，每 2 秒加入一次同步 beep。
- 摄像头为 640×480、屏幕为 1280×720、25 FPS；同步 beep 开始时屏幕源右上区域出现白色标记。标记只占局部，避免测试素材自身制造全帧码率突发。
- 每个 TSV 同时记录 `frame_id`、`capture_ms` 和 `arrival_ms`。跨进程对齐使用媒体包携带的 `capture_ms`，不把本地到达时钟当作共享时钟。
- 视频参考每秒保存一张无损 PNG，但 `_frames.tsv` 保留每一帧时间线；接收端 PCM/PNG 仅存在于 `FEATURE_RTC_MEDIA_QUALITY_ANALYSIS` 测试构建。
- 缺少素材或接收证据时分析结果必须为 `missing`/`not_evaluated`，不能填 `0`。
