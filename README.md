# HueLeaf 彩叶相册固件

**适用于 OSPTEK 原厂 HueLeaf Base · ESP32-C5 · 3.7 英寸六色墨水屏（480 × 720）**

[下载固件和电脑工具](https://github.com/LeeSpo/devkit-hueleaf_badge/releases) · [安装与备份](tools/hueleaf-workspace/README.md) · [传图指南](tools/hueleaf-push/README.md) · [English](README_EN.md)

把喜欢的照片通过 USB 存进 TF 卡，拔线后用机身按键翻页，也可以让相框按时换图。相框日常看图无需手机或 Wi-Fi。这个项目由社区维护，与 OSPTEK 官方固件独立。

<p align="center"><img src="docs/images/device_photo.jpg" alt="原厂 HueLeaf Base 六色墨水屏实物" width="380"></p>

| 想做什么 | 需要准备 |
| --- | --- |
| 随身看图、按键选图、定时轮播 | 原厂 Base 和 FAT32 格式的 microSD / TF 卡 |
| 安装固件、整理图库、设置时间 | Windows、macOS 或 Linux 电脑，USB 数据线，Python **3.12.x** |
| 用手机遥控已有图库 | v2 固件、Android 客户端和蓝牙。首次设置需要电脑 |
| 不插卡直接显示一张图 | 开发版功能，需要相互兼容的固件与电脑工具。v2.0.0 请使用 TF 卡 |

> **刷入前请确认型号。** 本项目面向上述原厂 Base。仅凭屏幕尺寸或芯片型号无法判断兼容性。从原厂或 v1 迁移到 v2 会替换原厂应用区。请保留安装器生成的本机整片备份和同名 `.sha256`，恢复原布局时需要它们。

## 下载与安装

1. 打开 [Releases](https://github.com/LeeSpo/devkit-hueleaf_badge/releases)，选择没有 **Pre-release** 标记的 **HueLeaf v2.x** 固件。首次运行需联网安装依赖，无需下载 Source code、Git 或 ESP-IDF。
2. 下载并完整解压 **`hueleaf-installer.zip`**，里面已含传图工具。安装器可按版本下载固件。想手动选择时，再下载同一版本的 **`hueleaf-firmware-版本.bin`**。
3. 备份卡上重要照片。关机后插好 FAT32 卡，确认卡上没有遗留的 `/update/firmware.bin`。用 USB 数据线连接相框，启动解压后的安装器。

| 系统 | 启动方式 |
| --- | --- |
| Windows | 双击 `install.bat` |
| macOS | 双击 `install.command`，或在解压目录运行 `bash hueleaf.sh` |
| Linux | 在解压目录运行 `bash hueleaf.sh` |

4. 选「安装固件」，选版本或输入本地安装 BIN 路径，核对串口。工具先读取并备份 4 MiB Flash。记下备份路径，确认迁移提示后再允许写入。等待安装完成，期间不要断电。
5. **已有 v2 的用户**也可以用这个流程升级。同布局更新保留蓝牙绑定区。建议同时更新电脑工具。

**三种 BIN 用途不同。** Release 的安装 BIN 交给安装器，图片 BIN 放在 `/img/`，TF 升级只接受匹配当前布局的应用镜像。请勿把安装包改名放进升级目录，也不要将它当整片备份写入。

使用 v2.0.0 随附的旧版安装器时，建议直接选版本号。旧版可以接受普通 BIN，选择本地文件前务必核对文件名和来源。

## 第一张照片

1. 在安装器中选「打开传图 GUI」。首次启动会下载图片转换依赖，随后浏览器打开本机页面。
2. 选择相框串口，在「传图片」里拖入图片，调整裁切和旋转，查看六色预览。
3. 点「发送到相框」。提示已保存后可继续发送。全部发完点 **「结束传图」**，恢复机身按键。
4. 打开「图库与轮播」，在刚上传的照片旁点 **「显示」**。传图时会保留原画面，点显示后才会换图。

更多操作见 [批量传图、排序和命令行](tools/hueleaf-push/README.md)。

## 看图和轮播

图库就绪后可按下表操作。正在刷新或传图时请先等当前操作结束。

| 操作 | 看图时 | 黑白选图菜单中 |
| --- | --- | --- |
| 短按 BOOT | 上一张 | 光标向下 |
| 长按 BOOT 约 1 秒 | 打开选图菜单 | 显示选中照片 |
| 短按电源键 | 下一张 | 向下翻页。开启敲击翻页后改为光标向上 |
| 连敲两下（`tap_next=1`） | 下一张 | 向下翻页 |

- **定时换图**　在「图库与轮播」勾选照片、设置间隔，点「保存更改」。电脑数据连接期间暂停计时，拔线后开始。相框会在两次换图之间深睡。长按电源键关机后轮播停止。
- **显示设置**　在「相框显示」可以隐藏底部时间、电量和序号。重新显示照片时会更新状态栏。
- **Android 遥控**　[客户端源码与构建方法](android/hueleaf-remote/README.md) 独立提供。v2.0.0 的两个附件中没有 APK，目前尚无单独发布的 APK。已有客户端时，通过 USB 在「相框显示」设置手机蓝牙遥控 PIN，重启后在手机输入相同 PIN 并扫描。蓝牙用于遥控，照片通过电脑传入。

<details>
<summary>手动管理 TF 卡、配置文件和命令行</summary>

| 卡内路径 | 用途 |
| --- | --- |
| `/img/*.bin` | 每张 172800 字节的六色点阵图，用电脑工具转换生成 |
| `/img/index.txt` | 可选，每行一个文件名，未指定时按文件名排序 |
| `/img/slideshow.txt` | 可选，轮播名单 |
| `/img/.labels/` | 电脑生成的名称标签，供选图菜单显示 |
| `/hueleaf.cfg` | 每行一项 `键=值`，支持以 `#` 开头的注释 |

`slideshow_enabled=1` 开启轮播，`slideshow_interval_min=60` 设置分钟数（1～10080）。`tap_wake=1` 控制普通轮播的双击唤醒，蓝牙遥控模式独立管理唤醒。`tap_next=1` 开启敲击翻页，`mono_fast=0` 关闭黑白快刷。后两项会记住明确设置的值，恢复时请写回 `tap_next=0` 或 `mono_fast=1` 并重启。

解压目录运行 `bash hueleaf.sh gui`，Windows 可用 `install.bat gui`。在源码仓库根目录用 `./tools/hueleaf-workspace/hueleaf.sh gui`。如已准备好 Python 环境，可在 `tools/hueleaf-push/` 运行 `python3 hueleaf_gui.py`。

</details>

## 常见问题与恢复

**找不到串口？** 换用能传输数据的 USB 线，关闭占用串口的程序。仍无法进入下载模式时，按住 BOOT，短按 RST，再松开 BOOT。返回安装器重新选择端口。

**屏幕闪动、换图需要等一会儿？** 六色全屏刷新可能需要几十秒。黑白菜单使用 MonoFast，首次进入或周期清理也可能全屏闪动。请等刷新完成再操作。

**想回到原厂系统？** 先找到这台相框首次迁移前的备份，按 [备份核验与恢复指南](firmware/hueleaf-gallery/docs/flash-layout.md) 核对。只想更新相册固件时直接用安装器，无需擦除整片 Flash。

## 开发与历史资料

公开稳定版以 [Releases](https://github.com/LeeSpo/devkit-hueleaf_badge/releases) 为准。`dev` 包含尚未发布的功能。传统保留原厂应用的 v1 已归档。

- [固件开发](firmware/hueleaf-gallery/README.md) · [分支和版本](firmware/hueleaf-gallery/docs/branches.md) · [更新记录](firmware/hueleaf-gallery/docs/release-notes.md)
- [蓝牙协议](firmware/hueleaf-gallery/docs/ble-protocol.md) · [遥控与休眠](firmware/hueleaf-gallery/docs/remote-control.md) · [软件测试记录](firmware/hueleaf-gallery/docs/remote-validation.md)
- [OSPTEK 上游工程](https://github.com/osptek/devkit-hueleaf_base) · [原厂原理图](hardware/HueLeaf_Base_Schematic_V1.0.pdf) · [原厂位号图](hardware/HueLeaf_Base_Placement.pdf) · [原厂示例](examples/)

## 许可与致谢

本项目采用 [GPL-3.0](LICENSE)。[MonoFast 波形驱动](firmware/hueleaf-gallery/main/screen_driver/mono_fast.c) 移植自 kirmisaki 的 [FrameFilm](https://github.com/kirmisaki/FrameFilm)（GPL-3.0-or-later）。上游示例保留 [Apache-2.0](LICENSE-APACHE-2.0) 许可。`hardware/` 和 `docs/` 的硬件资料与文档采用 [CC BY-NC-SA 4.0](LICENSE-CC-BY-NC-SA-4.0)。其余第三方组件沿用各自许可。
