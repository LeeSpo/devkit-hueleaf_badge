"""Translate device and processing failures for the local UI."""
import sys
import traceback

import hueleaf_push as P


class PortBusy(RuntimeError):
    pass


class UpgradeRequired(RuntimeError):
    pass


class SettingsVerificationError(RuntimeError):
    pass


def friendly_error(e: BaseException) -> str:
    """Plain-Chinese message for the UI; details go to the terminal only."""
    if isinstance(e, (PortBusy, UpgradeRequired, SettingsVerificationError, P.GalleryError)):
        return str(e)
    t = f"{type(e).__name__}: {e}".lower()
    if "device busy" in t:
        return "相框正在刷新、传图或维护，请稍后重试；传图期间请先点「结束传图」再操作显示设置"
    if "fine mode dependencies" in t:
        return "精细模式组件未安装，请重新运行环境安装脚本，或安装 requirements.txt 中的依赖"
    if isinstance(e, TimeoutError) or "no valid reply" in t:
        return "设备没有响应：请确认相框已开机、已刷新版固件，然后重试"
    if "crc" in t or "verify mismatch" in t:
        return "传输校验失败（数据在 USB 线上出错），请重试或换一根数据线"
    if any(k in t for k in ("errno 13", "permission", "access is denied", "errno 2", "no such file",
                            "could not open port", "errno 16", "busy", "filenotfound",
                            "device not configured", "errno 6", "serialexception", "write failed")):
        return "连不上设备：没插好或没权限（也可能被其他程序占用）"
    if "device not ready" in t:
        return "设备正在启动或等待 TF 卡，请稍后刷新；持续失败可读取设备日志"
    if "no tf card" in t:
        return "设备里没有检测到 TF 卡"
    if isinstance(e, P.DeviceError) and e.command.startswith("PREVIEW_") and e.status == -7:
        return "相框未能完成屏幕刷新，请重试或读取设备日志"
    if "not found" in t:
        return "卡上找不到这张图片（可能已被删除），请刷新列表"
    if "unknown command" in t:
        return "设备固件太旧，不支持这个操作，请先升级固件"
    if "out of memory" in t:
        return "设备可用内存不足，定时设置未保存；请升级包含内存修复的固件"
    if "i/o error" in t:
        return "TF 卡读写失败，请检查卡是否插好或已满"
    if "convert first" in t:
        return "请先拖入一张图片"
    if "cannot identify image" in t or "unidentifiedimage" in t:
        return "无法识别这个图片文件"
    return "操作失败，请重试（详细信息见终端窗口）"


def log_error(where: str, e: BaseException):
    sys.stderr.write(f"[hueleaf-gui] {where} failed:\n")
    traceback.print_exception(e, file=sys.stderr)
