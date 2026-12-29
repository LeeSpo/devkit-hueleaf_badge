#!/usr/bin/env python3
"""Generate exactly two new-format release assets, without accessing hardware."""
import argparse
import importlib.util
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

from firmware_image import Firmware, build_image

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[1]
TOOLS = SOURCE / "firmware/hueleaf-gallery/tools"
INSTALLER_FILES = ("hueleaf.py", "bootstrap.py", "paths.py", "support.py", "firmware_image.py",
                   "installer.py", "release_client.py", "requirements-install.txt", "hueleaf.sh",
                   "install.command", "install.bat")


def installer_zip(path):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        def add(source, target):
            archive.write(source, "hueleaf-installer/" + target)
        for name in INSTALLER_FILES:
            add(HERE / name, name)
        guide = (HERE / "README.md").read_text(encoding="utf-8").split("\n## 源码开发\n", 1)[0]
        archive.writestr("hueleaf-installer/README.md", guide.rstrip() + "\n\n许可文件见 licenses/。\n")
        for name in ("hl_preflight.py", "remote_layout.py"):
            add(TOOLS / name, "_" + name)
        for name in ("LICENSE", "LICENSE-APACHE-2.0", "LICENSE-CC-BY-NC-SA-4.0"):
            add(SOURCE / name, "licenses/" + name)
        # Keep the GUI usable from the installer ZIP, including all web assets.
        gui = SOURCE / "tools/hueleaf-push"
        tracked = subprocess.check_output(
            ["git", "-C", str(gui), "ls-files", "-z", "--", ":(glob)*.py", "web/"]
        ).decode("utf-8").split("\0")
        for name in sorted(filter(None, tracked)):
            source = gui / name
            if source.is_symlink():
                raise ValueError("安装包不包含软链接：" + name)
            add(source, "gui/" + name)
        add(gui / "requirements.txt", "gui/requirements.txt")
        # Ship only the two user sections. The checkout launchers and tests aren't in the ZIP.
        guide = (gui / "README.md").read_text(encoding="utf-8")
        usage = guide[guide.index("## 使用传图界面"):guide.index("## 界面代码与维护")]
        commands = guide[guide.index("## 命令行"):guide.index("## 测试")]
        archive.writestr("hueleaf-installer/gui/README.md",
                         "# 传图工具\n\n从上级目录的安装器选择「打开传图 GUI」。\n\n" + usage + commands)


def release_notes(version, commit):
    """Render the matching user notes only. Never borrow results from a different tag."""
    history = (TOOLS.parent / "docs/release-notes.md").read_text(encoding="utf-8")
    sections = re.split(r"^# ", history, flags=re.MULTILINE)
    header = f"HueLeaf v2 · {version}\n"
    changes = next((s[len(header):].partition("\n---\n")[0].strip()
                    for s in sections if s.startswith(header)), None)
    url = f"https://github.com/LeeSpo/devkit-hueleaf_badge/blob/{commit}"
    return f"""适用于 **OSPTEK 原厂 HueLeaf Base**（ESP32-C5，3.7 英寸六色屏）。社区维护。

## 本次更新

{changes or "本标签未提供专门的使用限制和实板验收记录。变更见下方提交摘要。"}

## 下载与安装

1. 解压 `hueleaf-installer.zip`，内含电脑安装器和传图工具。准备 Python 3.12.x 和 USB 数据线。
2. Windows 打开 `install.bat`，macOS 打开 `install.command`，Linux 运行 `bash hueleaf.sh`。
3. 选「安装固件」，输入 `v{version}` 或选择同版 `hueleaf-firmware-{version}.bin`。安装 BIN 仅供 USB 安装器使用，请勿改名放入 TF 卡升级目录。

**首次安装**　从原厂或 v1 迁移会替换原厂应用区。保留这台设备的整片备份及同名校验文件。

**已有 v2**　同布局升级保留蓝牙绑定区。建议同步更新电脑工具。图库和轮播需 FAT32 卡，Android 客户端独立分发。

**来源与验证**　[源码 `{commit[:12]}`]({url}/README.md) · [安装说明]({url}/tools/hueleaf-workspace/README.md) · [分区与恢复]({url}/firmware/hueleaf-gallery/docs/flash-layout.md)。自动构建与主机测试不包含真机验收。
"""


def checked_build(build):
    sys.path.insert(0, str(TOOLS))
    try:
        spec = importlib.util.spec_from_file_location("hueleaf_release_build", TOOLS / "build_candidate.py")
        checker = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(checker)
        return checker.check(build)
    finally:
        sys.path.remove(str(TOOLS))


def package_release(build, output):
    build, output = Path(build).resolve(), Path(output).resolve()
    # Verify checkout provenance here, then exercise the same reader as the installer.
    record = checked_build(build)
    version = record["firmware_version"]
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", version):
        raise ValueError("固件版本不能用作附件文件名")
    if output.exists():
        raise ValueError(f"输出目录已存在，请使用新目录：{output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".hueleaf-release-", dir=output.parent) as temporary:
        stage = Path(temporary) / "assets"
        stage.mkdir()
        firmware = stage / f"hueleaf-firmware-{version}.bin"
        firmware.write_bytes(build_image(build, record))
        Firmware.read(firmware)
        installer_zip(stage / "hueleaf-installer.zip")
        # Refuse artifacts whose bound sources changed during packaging.
        checked_build(build)
        stage.rename(output)
    print("新格式附件：", output / "hueleaf-installer.zip")
    print("固件安装镜像：", output / firmware.name)
    return output


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    package_release(args.build_dir, args.output_dir)
