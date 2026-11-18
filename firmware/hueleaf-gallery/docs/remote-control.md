# HueLeaf v2 · BLE 挂件遥控

v2 从 2.0.0 开始仅维护蓝牙遥控版，包含固件、USB配置、电脑BLE调试客户端及 [Android App](../../../android/hueleaf-remote/README.md)。传统版在 v1.5.0 归档，见[版本政策](branches.md)。`remote-v1` 继续作为分区／协议标识，不是固件主版本。
硬件：ESP32-C5 + MSA321 INT1 GPIO4；无需改板。仅使用独立全空间配置，见[布局](flash-layout.md)。

## 状态与功耗

深睡保图（BLE关闭，MSA321正常125Hz双击检测）→双击→精简启动→BLE等待→加密连接/密钥认证→
挂载TF及恢复图库→按需显示→断连重连窗口→安全深睡。
深睡时短按电源键可直接唤醒并恢复本地图库，不需要先拍醒或连接手机。唤醒的这次短按只保留当前画面；图库就绪后再短按才翻页。低功耗核复用 USB 检测的 500 ms 周期，通过 I²C 读取 AXP2101 锁存的短按状态，不要求持续按住按键；这条路径不依赖 `tap_wake`。长按仍由电源芯片执行硬件关机。

双击唤醒后的精简等待阶段也接受实体按键，无需手机连接：BOOT短按上一张、长按打开选图列表，电源键短按下一张。
第一次完整按键动作触发图库初始化，并在就绪后执行一次；拍醒本身不会自动翻页。
本地操作从就绪及每次有效操作起保留 `idle_ms`（默认120秒），手机断连不缩短该窗口；
无人操作后恢复深睡。实体按键不授予BLE认证，手机连接仍须独立验证密钥。
无人连接默认30秒：前3秒广播100..150ms，随后800..1000ms；后续震动不续时。
窗口内连接后，系统配对及认证限60秒，允许用户确认 Android 配对弹窗；未认证断连不会续原广播期限。
OS 配对密钥持久保存，睡醒后无需反复系统配对。断连重连10秒；有效操作空闲120秒。
USB 连接期间始终允许新的手机连接；断开 USB 后仍遵守上述省电窗口。
BLE modem sleep+主晶振+自动light sleep；精简等待不启动TF、屏幕及按键工作任务，
仅由启动任务每10ms检查BOOT，PMIC中断置位时读取电源键状态。
连接后的按键/传感器任务仍可能周期唤醒CPU，但空闲间隙允许省电；不是深睡电流。
MSA321/PMIC/指示灯等仍耗电，须量整板电流；不承诺具体续航。

OTA 待验证启动仍走完整显示验证，不能靠蓝牙快捷启动确认固件有效。普通启动/唤醒在图片及显示设置未变化时保留可靠画面，状态条不会单独触发刷新。
遥控模式独立于轮播开启。USB主机连接暂停深睡。写卡/上传/刷新/待确认indication阻止深睡。
等待阶段没有图库ready也能回睡；已初始化外设按实际状态恢复/卸载。
RTC保留信息有版本和SHA256校验，复位/无效标记不复用拍醒路径。

## 内存与显示

remote-v1 **保留 MonoFast**，默认启用；名称选择器和黑白提示页使用原 FrameFilm 波形。
图库文件经完整检查，只有每个像素都使用黑/白（0/1）编码且 MonoFast 开启时才进入同一黑白差分路径；
直接复用 UI 画布完成转换，再合成底部状态条，不新增整帧缓冲。任一像素含彩色编码时仍走原 OTP 刷新，
包括被状态条覆盖的彩色像素；不将彩色内容转换成快刷黑白图。底部状态条保持黑白。

为适配 ESP32-C5 内部 SRAM，使用以下固定缓冲：

| 用途 | 大小 | 布局/说明 |
|---|---:|---|
| 黑白 UI 当前帧 | 43,200 B（42.19 KiB） | 逻辑 x 正序、y 正序，MSB 优先，1 为白 |
| MonoFast 上一帧状态 | 43,200 B | 独立平面，控制器顺序；成功后才作为有效基线 |
| MonoFast 编码批次 | 1,440 B | 分块编码 old/new 状态，直接写面板 |
| 彩色 SPI 暂存 | 2,048 B | TF 流式读取，不申请 172,800 B 完整彩色帧 |
| USB 协议工作区 | 8,208 B | 单请求串行复用 RX/TX/文本，HLP1 最大负载仍为 8,192 B |
| TF 升级暂存 | 1,024 B | 固定小块用于 SHA256 和 OTA 写入，无新增临时大块分配 |

黑白 UI 的完整画布会与有效前帧逐像素比较，自动计算逻辑脏矩形；选择器、提示页沿用现有入口即可使用。
画面完全相同时不写 SPI、不触发刷新、不改变显示 generation，也不增加清理计数。
新增 `screen_driver_update_mono_bitmap()` 可把小块行优先 1bpp 数据合成到调用者完整画布，
不增加完整帧缓冲；格式、回退和使用示例见[黑白局部更新](mono-partial-refresh.md)。
变化帧仍发送完整面板 RAM，不使用硬件窗口或短写，不支持保留彩色背景的黑白局刷。

首次 MonoFast 的 full_clear、默认每 20 次有变化的稳态更新 mono_clear、BUSY 校验和彩色切换时的复位/OTP 恢复保持。
SPI/刷新失败使上一帧基线失效；物理 OTP 回退成功才可报告成功，下次快刷重新完整初始化。
`hueleaf.cfg` 的 `mono_fast=0` 或 NVS 中的旧设置仍有效，禁用时把 1bpp UI 分块扩展为 OTP 流。
归档的 v1 传统版使用原 4bpp 位内暂存方案，不再作为当前构建目标。

当前双平面版静态链接 HP SRAM 余量为 65,766 B（约 64.22 KiB）；这是链接余量，不是运行时
可用堆保证。BLE 动态分配、任务栈、TF 挂载和加密峰值必须在真机检查，见[验证记录](remote-validation.md)。
TF/屏幕共享 SPI2：每块读卡前释放 panel SPI 锁，读后重新获取；gallery SD 锁与屏幕锁贯穿操作。
无人连接且无按键的轻量等待阶段仍不访问 TF、不初始化/刷新屏幕；MonoFast 只在明确需要显示 UI 时调用。

## 构建（工作区根目录）

```bash
source local/bin/dev-env.sh
python devkit-hueleaf_base/firmware/hueleaf-gallery/tools/build_candidate.py --remote \
  --build-dir "$PWD/local/builds/remote-control/gallery/v5.5.4"
bash devkit-hueleaf_base/firmware/hueleaf-gallery/tools/package.sh \
  "$PWD/local/builds/remote-control/gallery/v5.5.4" "$PWD/local/artifacts/remote-v1-candidate"
```

也可运行 `./local/bin/hueleaf-local.sh build`，或在仓库根目录执行 `./tools/hueleaf-workspace/hueleaf.sh build`；v2 固件统一构建蓝牙遥控版。使用新的输出目录，打包时会自动校验来源与产物。
安装器路径在产物install/flash_install.py；首次加`--migrate-replace-stock --backup-dir "$PWD/local/backups"`。
备份恢复与断电风险见[布局与迁移](flash-layout.md)。不要用裸idf flash迁移。

## USB设置与电脑调试

```bash
cd devkit-hueleaf_base/tools/hueleaf-push
python hueleaf_remote_config.py /dev/cu.usbmodemXXX --provision /安全目录/pendant-key.json --reboot
python hueleaf_remote_config.py /dev/cu.usbmodemXXX
python hueleaf_remote_config.py /dev/cu.usbmodemXXX --options 30000 120000 10000 0 3 --reboot
# 单独环境安装可选依赖：pip install bleak
python hueleaf_ble.py --key /安全目录/pendant-key.json list
python hueleaf_ble.py --key /安全目录/pendant-key.json next
python hueleaf_ble.py --key /安全目录/pendant-key.json show --name photo.bin
```

配置写入remote_nvs，重启应用；撤销`--revoke --reboot`，停用`--enable no --reboot`。
停用BLE遥控后仍是 v2 分区与固件，使用USB/实体操作和轮播策略，不会恢复原厂或切换到 v1；再启用需USB。凭据不写进源码或提交。
OS首次配对可能耗时，建议先插USB完成配置和BLE验证；BLE密钥认证不是OS系统配对码。
多设备时用`--address`选择，macOS使用OS UUID而非MAC。

## 误唤醒与故障

双击硬件判定可能被走路触发。窗口固定、无卡访问、不刷屏降低代价，不等于消除误唤醒。
可设置cooldown_ms>0：连续after次无人认证后暂时关闭IMU唤醒，用定时器恢复。
冷却时双击无效；优先保证轮播期限，不将冷却定时唤醒当换图。默认关闭。
计数在RTC，不在每次误唤醒时写Flash。
无卡在认证后报告not-ready并保留原图；睡眠准备/外设故障保持唤醒，需USB诊断或复位。
不在故障状态反复睡醒。NVS读取异常不擦除凭据。

协议、帧示例及客户端约束见[BLE协议](ble-protocol.md)。

## 验证状态

构建/主机测试由执行记录报告；无线时序、实际RAM余量和整板功耗仍需真机。
不得把编译通过、软件计时器设置成功当作已证明省电或续航验收。

打包产物包含 docs/ 完整协议与验收文件。USB查询额外提供remote任务栈最低余量；实际任务堆栈与
控制器动态分配必须真机验证。USB远程版本驱动环形缓冲缩为1024/512字节，HLP1仍分块收发。


## 刷新与休眠规则

断连、重新连接、认证及查询状态/图库不刷新屏幕。休眠唤醒及普通启动会保留可靠且未变化的电子纸画面，状态条表示上次实际画面更新时的信息。已成功显示的相同文件、相同内容及相同状态条设置再次被选择时，也不会重复刷新；单图图库的上一张/下一张采用相同规则。显示请求仍返回原有 ACK 和完成通知，手机无需升级协议。

文件内容变化（包括同名覆盖）、切换图片、状态条设置变化、菜单覆盖或上次显示失败后，
执行必要刷新。上传仍保留 `upload_no_refresh` 行为，文件提交不会擅自切换当前画面。

深睡前持有 `ESP_PM_NO_LIGHT_SLEEP` 锁，清除自动浅睡眠遗留的 TIMER 唤醒，再按
轮播/冷却期限设置专用定时器；轮播与冷却均关闭时，只保留双击唤醒。
有效保留状态下，提前或意外的定时唤醒走保留画面的轻量启动；到期轮播仍正常换图。
冷启动仅在没有可靠的上次显示记录、图片内容变化或画面被菜单覆盖等情况下刷新；OTA 验证始终保留完整显示检查。

USB `--log` 可读取跨深睡/看门狗重启保留的最近 4 KiB 日志，包括启动原因、唤醒源、
保留状态校验、休眠定时值及刷屏/跳过原因。掉电、棕断电或日志结构无效时清空；
日志不写入 Flash/NVS，不含 PIN 或配对密钥。
