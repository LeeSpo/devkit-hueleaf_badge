# HueLeaf Base 备份、恢复与分区迁移

日常升级请使用 [USB 安装器](../../../tools/hueleaf-workspace/README.md)。若只是传图失败或串口繁忙，先退出其他串口程序、换数据线并重新连接。无需擦除设备。

## 找到正确的备份

1. 在安装器中查看状态，或从解压目录运行 `bash hueleaf.sh status`（Windows 用 `install.bat status`）。查看数据目录中的 `backups/`。如果指定过 `--backup-dir`，以安装日志给出的路径为准。
2. 要回到原厂，请找**这台设备首次迁移前**的整片备份及配套 `.bin.sha256`。用文件名、设备标识、日期和安装日志交叉核对。更新前产生的较新备份可能已经是 v2。不要使用其他相框的备份。
3. 文件大小应为 4 MiB（4,194,304 字节）。在备份目录用下面的只读命令核验，将示例文件名替换成实际文件名。缺少原始校验记录、大小或摘要不符、设备归属不明时请停止。

```sh
# macOS
shasum -a 256 -c "backup.bin.sha256"
# Linux
sha256sum -c "backup.bin.sha256"
```

```powershell
# Windows PowerShell
(Get-Item -LiteralPath '.\backup.bin').Length
(Get-FileHash -LiteralPath '.\backup.bin' -Algorithm SHA256).Hash
Get-Content -LiteralPath '.\backup.bin.sha256'
```

Windows 上将哈希与校验文件第一列逐字符比较，忽略大小写。校验只证明文件与记录一致，还需确认板卡和备份时间。

## 整片恢复（高级）

**整片恢复会覆盖当前分区、设置和蓝牙绑定。** 先备份当前状态和卡上重要照片。使用安装器 `preflight` 可另存当前 Flash。断开其他相框，关闭传图工具。在已安装 esptool 4.13.0 的环境下操作。按住 BOOT，短按 RST，再松开 BOOT，进入 USB 下载模式。

仅在已确认对应设备及完整备份后使用以下命令，将 `PORT` 替换为这台相框的串口，`backup.bin` 替换为核验过的备份路径。保持供电和连接直到写入及校验完成，然后复位。

```sh
python -m esptool --chip esp32c5 --port PORT write_flash 0x0 "backup.bin"
```

这里的输入必须是该设备的完整备份。Release 安装 BIN、单独应用镜像和图片文件都不能用这条命令恢复。

<details>
<summary>没有可用的迁移前备份</summary>

原厂示例镜像无法还原个人设置和原有绑定。保留当前备份，先核对原厂 Base 的具体版本，再查阅 [上游工程](https://github.com/osptek/devkit-hueleaf_base) 的恢复资料。不要为了尝试旧应用而擦除整片 Flash。迁移中断时保留首次备份，使用同版本的完整安装镜像重新预检。工具无法识别分区时停止操作，记录报错和固件版本，求助时勿附上完整备份。

</details>

## USB 安装与 TF 升级

- 从原厂或 v1 进入 v2 需要 USB 完整安装镜像。公开安装器在确认前会提示替换应用区，每次写入前创建完整备份。相同布局的例行升级会保留蓝牙绑定区。
- 已运行 v2 时，TF 卡 `/update/firmware.bin` 仅接受匹配的 ESP32-C5 应用镜像，项目标识为 `hueleaf_remote_v1`。成功处理后通常改名为 `firmware.bin.done`。TF 升级无法迁移布局。发布的合并安装 BIN 不适用于这里。
- 电脑安装器的高级选项 `--app-only` 限同布局本地应用。首次安装、迁移或不确定文件类型时使用默认安装流程。镜像标识和校验值不能证明发布者身份。

## 开发者参考

v2 使用 `remote-v1` 布局，保留 NVS、PHY 和双槽 OTA。分区与 [partitions.remote.csv](../partitions.remote.csv) 一致。传统版见 [历史归档](branches.md)。

| 名称 | 偏移 | 大小 |
| --- | --- | --- |
| nvs | 0x9000 | 0x6000 |
| phy_init | 0xF000 | 0x1000 |
| otadata | 0x10000 | 0x2000 |
| remote_nvs | 0x12000 | 0xE000 |
| ota_0 | 0x20000 | 0x1F0000 |
| ota_1 | 0x210000 | 0x1F0000 |

以下开关属于**源码候选包的 `install/flash_install.py`**。公开安装 ZIP 使用上面的交互流程。

- 首次迁移须显式 `--migrate-replace-stock`。脚本检查 eFuse 安全状态、NVS/PHY 边界及分区是否重叠，无法保留时拒绝迁移。迁移擦除范围为 `[0x10000, 0x400000)`，随后写入引导程序、分区表、OTA 启动信息和应用。
- 首次迁移、布局未知或显式迁移重试时强制新建整片备份。同布局重试也会擦除 `remote_nvs`，日常更新请勿使用迁移开关。
- 同布局例行更新可复用 24 小时内同一芯片且通过校验的备份。`--force-backup` 强制新建，`--skip-backup` 仅允许非迁移更新，`--preflight-only` 只做预检。
