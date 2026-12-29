# HueLeaf Base 安装与传图

适用于 OSPTEK 原厂 Base（ESP32-C5，3.7 英寸六色屏）。[固件下载](https://github.com/LeeSpo/devkit-hueleaf_badge/releases) · [相册使用说明](https://github.com/LeeSpo/devkit-hueleaf_badge#readme) · [恢复指南](https://github.com/LeeSpo/devkit-hueleaf_badge/blob/main/firmware/hueleaf-gallery/docs/flash-layout.md)

## 初次使用

准备 **Python 3.12.x**、USB 数据线和 FAT32 格式的 TF 卡。首次运行需要联网安装依赖。日常安装无需 Git、ESP-IDF 或编译器。

1. 在 Releases 选择正式的 HueLeaf v2.x，解压 `hueleaf-installer.zip`。它包含安装器、传图界面和命令行工具。
2. Windows 双击 `install.bat`，macOS 双击 `install.command`，Linux 在解压目录运行 `bash hueleaf.sh`。
3. 接好相框，选「安装固件」。输入列表序号、标签（如 `v2.0.0`）或本地 `hueleaf-firmware-版本.bin` 路径。安装器可下载固件。访问 GitHub 不便时可先手动下载。列表会优先显示正式版本，标有「预发布」的版本供测试使用。
4. 核对串口。工具先检查设备并保存 4 MiB 整片备份，再请求确认。首次从原厂或 v1 迁移会替换原厂应用区。保存这台相框的首次备份和同名 `.sha256`，写入时不要断开连接。同布局更新保留蓝牙绑定区。
5. 安装完成后选「打开传图 GUI」，首次使用会补齐图片转换依赖。浏览器打开本机页面后，选择相框，在「传图片」中拖入照片，点「发送到相框」。完成后点「结束传图」，在「图库与轮播」里点「显示」。

## 备份在哪里

菜单选「查看状态和备份位置」，也可以运行 `status`。以安装时打印的实际路径为准。独立安装包将备份存入下表目录的 `backups` 子目录，下载文件在 `downloads`，Python 环境在 `venvs`。

| 系统 | 默认数据目录 |
| --- | --- |
| Windows | `%LOCALAPPDATA%\HueLeaf` |
| macOS | `~/Library/Application Support/HueLeaf` |
| Linux | `$XDG_DATA_HOME/hueleaf` 或 `~/.local/share/hueleaf` |

`HUELEAF_DATA_DIR` 可覆盖数据目录，`--backup-dir` 可单独指定备份位置。备份可能包含本机配置和配对信息，请勿公开。

## 命令行

在解压目录执行。Windows 将 `bash hueleaf.sh` 换为 `install.bat`，端口换成实际值。版本号只作示例。

```sh
bash hueleaf.sh status
bash hueleaf.sh releases
bash hueleaf.sh preflight ./hueleaf-firmware-2.0.0.bin --port COM5
bash hueleaf.sh install v2.0.0
bash hueleaf.sh gui
```

`preflight` 只检查并备份，不擦写设备。`install` 每次也会备份。`--yes` 跳过最终确认，仍执行检查、备份和布局核对。安装器创建的虚拟环境使用 `esptool==4.13.0` 和 pyserial。如果找到的 Python 版本不对，可设置 `HUELEAF_PYTHON` 指向 Python 3.12。访问 GitHub API 受限时可选设置 `GH_TOKEN` 或 `GITHUB_TOKEN`，公开发布通常无需令牌。

## 如何区分 BIN 文件

| 文件 | 用法 |
| --- | --- |
| `hueleaf-firmware-版本.bin` | USB 安装器使用。内含引导程序、分区表、启动信息、应用及安装信息，按区域写入。请勿整片写入或改名放到 TF 卡升级 |
| `/img/*.bin` | 图片数据，使用传图工具管理 |
| 整片备份和配套 `.sha256` | 仅用于恢复对应设备，不能当作安装镜像 |
| 单独的 HueLeaf 应用 BIN | 仅用于匹配现有布局的高级更新。首次迁移必须使用完整安装镜像 |

本文描述当前目录的安装器。v2.0.0 附带的旧版没有 `--app-only` 开关，能直接接收普通 BIN，建议在旧版中按固件版本号安装。

当前默认入口要求完整安装镜像。高级用户可执行 `bash hueleaf.sh preflight ./hueleaf_gallery.bin --app-only`，核对后使用 `install` 代替 `preflight`。该选项只接受本地应用，校验镜像结构、芯片、项目标识、已有布局和分区大小，写入 OTA 启动信息与应用槽 0。镜像若附带 SHA-256 会校验摘要。这些检查不验证发布者身份，请只使用可信来源。

## 源码开发

从仓库根目录执行。源码启动器默认使用仓库同级的 `local/`，可用 `HUELEAF_SOURCE` 指定源码。`setup-dev.sh` 准备 ESP-IDF v5.5.4 和 Python 3.12。构建按分支、项目、SDK 和布局隔离。

```sh
./tools/hueleaf-workspace/setup-dev.sh
./tools/hueleaf-workspace/hueleaf-local.sh test --quick
./tools/hueleaf-workspace/hueleaf-local.sh build
./tools/hueleaf-workspace/hueleaf-local.sh test
./tools/hueleaf-workspace/hueleaf-local.sh
```

`hueleaf-local.sh install` 使用已核对来源的工作区构建。`hueleaf.sh install` 接收公开发布标签或安装镜像。v2 只构建 `remote-v1`，复现传统版见 [分支与归档](../../firmware/hueleaf-gallery/docs/branches.md)。[Android 客户端](../../android/hueleaf-remote/README.md) 独立发布。

### 打包和测试

日常修改可用 `test --quick`，跳过精细模式的整帧转换，C 测试关闭 ASan 和 UBSan。两种模式都检查备份、布局迁移、镜像校验和传图协议，不需要连接设备。

发布前用默认的 `test`。它依次运行 pytest 和 `firmware/hueleaf-gallery/test_host/run.sh`，包含整帧转换，并对图库、协议和屏幕相关的 C 测试启用内存和未定义行为检测。需要 C 编译器和 Node.js。CI 也运行这两步。指定 `HUELEAF_TEST_BUILD` 可要求 pytest 检查该构建目录中的应用和分区表。Android 单元测试独立运行。

只测安装器或打包已有构建时，可单独执行相应命令。

```sh
python -m pytest -q tools/hueleaf-workspace/tests
python tools/hueleaf-workspace/package_release.py --build-dir /path/to/build --output-dir /path/to/new-release-assets
```

输出目录必须尚不存在。工具检查构建来源、输出和安装镜像，生成安装器 ZIP 与固件 BIN 两个附件。发布工作流只为新标签创建 Release。测试使用模拟设备，覆盖打包、下载、独立启动、预检、迁移、取消与镜像校验。安装器遵循仓库 [GPL-3.0](../../LICENSE)，压缩包内附许可证。
