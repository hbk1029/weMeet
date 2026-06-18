## 硬性规定

- **媒体流（音频/视频/屏幕共享）必须走 RTP/RTCP over UDP**，禁止回退 TCP
- 信令（登录/会议控制/聊天等）走 TCP，媒体与信令严格分离
- 服务端源码在 `WeMeetServer/`，本地修改后须 `scp` 同步到 VM 再编译

## 关键路径

- 客户端：Qt 5.15.2 MinGW 8.1 **32bit**
- 编译：`qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"` → `mingw32-make -f Makefile.Release`
- 编译前确认 32 位工具链优先（`.qmake.stash` 可能被 Qt Creator 污染）
- 服务端：VMware Ubuntu 22.04 `D:\VirtualMachines\Ubuntu22.04 (64)\`（桥接网络，IP `192.168.91.197`）
- VM 启动：VMware GUI 启动（桥接模式），SSH `hbk@192.168.91.197`
- 服务端源码路径：VM `~/Desktop/QtSave/WeMeetServer/`
- 服务端编译：`ssh hbk@192.168.91.197 "cd ~/Desktop/QtSave/WeMeetServer && make clean && make"`
- 服务端启动：`ssh hbk@192.168.91.197 "cd ~/Desktop/QtSave/WeMeetServer && pkill WeMeetServer; nohup ./WeMeetServer > /tmp/wemeet_server.log 2>&1 &"`
- MySQL：`mysql -u root -p"Hbk_20041029" wechat_db`
- 本地代码同步到 VM：`scp -r WeMeetServer/* hbk@192.168.91.197:~/Desktop/QtSave/WeMeetServer/`

## 测试要求

- 必须启动两个客户端实例（不同账号）
- 同机双客户端只能一个开摄像头（cam0 独占）
- 扬声器测试需耳机配合，避免同机声学回声
