# remote-v1 MonoFast 软件验证记录

验证日期：2026-11-10。分支 remote-control，基线提交 `01c3bfb`，修订位于未提交工作树；
具体源码 SHA256、base commit 和 SDK 配置由安装包 build_provenance.json 记录。

## 已执行

- 基线：Python 246 passed、2 skipped；C 主机检查通过；两种旧构建源码指纹检查通过。
- 修订版：ESP-IDF v5.5.4 / ESP32-C5，remote-v1 与传统保留原厂配置均构建通过，无编译警告。
  两种构建均为 `CONFIG_HL_MONO_FAST=y`，remote-v1 保留 BLE 与省电设置。
- Python：252 passed，2 skipped。跳过项依赖源码目录 build/ 的旧预检镜像；实际产物在工作区
  local/builds/remote-control/monofast/，其布局、provenance 和包内哈希另行检查。
- C 主机检查通过；新增真实编码器/屏幕驱动检查以 AddressSanitizer 和 UndefinedBehaviorSanitizer 运行通过。
- 紧凑编码：45 帧及所有 full_clear/mono_clear 传输平面逐字节匹配 FrameFilm 参考实现；
  覆盖全黑、全白、随机图案、非对称边缘像素、只读当前帧与前后保护字节。
- 故障恢复：SPI 部分写入、REF 不拉 BUSY、POF 不释放 BUSY，均使旧基线失效；下一帧清理恢复。
- 实际屏幕驱动：快刷 → 共享 SPI 读卡彩色 OTP → 快刷；运行时禁用和编译禁用的流式 OTP；
  部分快刷失败后的 OTP 回退、回退失败错误传播、深睡/恢复后的首次清理，均通过。
- 实际图库：传统与 remote-v1 两种路径的整文件测试均通过 ASan/UBSan；验证选择器与
  外部 UI 缓冲均进入 MonoFast 接口，显示失败释放准入，彩色图片继续走流式读取。
- USB：真实 RX/响应地址重叠、最大负载、重复上传 ACK、长列表、二进制响应及 CRC 通过；
  HLP1 wire 和最大负载保持兼容，升级场景继续通过。
- 原遥控策略、图库 300 图分页、迁移备份/擦写边界等回归继续通过。
- 新候选包包含完整文档、源码指纹与文件 SHA256；无设备刷写。

## 内存预算

| 项目 | 原 remote-v1 | 保留 MonoFast 后 |
|---|---:|---:|
| UI 当前帧 | 43,200 B | 43,200 B |
| MonoFast 上一帧 | 0 | 43,200 B |
| MonoFast 编码批次 | 未链接 | 1,440 B |
| USB RX/TX/文本常驻区合计 | 24,608 B | 8,208 B |
| TF 升级缓冲 | 4,096 B | 1,024 B |
| HP SRAM 已链接 | 229,858 B | 255,162 B |
| HP SRAM 链接后余量 | 91,070 B | 65,766 B |

波形、驱动代码和少量元数据也影响 SRAM。链接余量不是运行时堆保证。

## 2026-11-10：多余刷屏修订

发现 `remote.c` 深睡分支仅在轮播/冷却需要时设置 TIMER，却未清除 ESP-IDF 自动浅睡眠
设置的旧 TIMER。SDK `components/esp_pm/pm_impl.c` 的 tickless idle 路径会反复设置该
共享唤醒源；SDK 关闭自动浅睡眠时也会显式清除它以免影响深睡。旧固件因此可能立即
定时唤醒，再进入重绘旧图的普通启动。此机制已在主机模拟复现。

修订包含深睡准备 PM 锁、定时器清理、提前定时唤醒保图、RTC 物理画面指纹，以及
跨休眠/看门狗的 RTC 日志。内容指纹使用 64 位 FNV-1a，仅用于跳过相同画面，
不用于安全或文件真实性校验；在已有 SD 与显示互斥保护下以 1 KiB 缓冲读完整文件，
同一文件句柄回卷后才进入显示流。MonoFast 的控制器/RAM 基线仍独立失效。

新增主机验证覆盖真实 remote 协调器的浅睡眠遗留定时器、准备期间自动改写定时器、
连续 10 次断连/唤醒/认证/STATUS/LIST、完成事件与 ACK 顺序、断连中的完成事件、
轮播定时器、冷却结束、OTA/损坏标记及失败路径锁释放。真实 gallery worker 验证
重复显示、单图导航、同名文件更新、状态条、菜单恢复、失败重试与无刷新完成通知；
同时验证 RTC 日志边界与跨重启保留。
