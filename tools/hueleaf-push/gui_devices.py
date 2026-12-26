"""USB connection reuse and exclusive operations shared by all GUI requests."""
from __future__ import annotations

import json
import threading

import hlble
import hueleaf_push as P
from gui_errors import PortBusy, SettingsVerificationError, UpgradeRequired, log_error

_dev_lock = threading.Lock()
_devs: dict[str, P.Device] = {}
_op_lock = threading.Lock()
_operations: dict[str, str] = {}


def device(port: str) -> P.Device:
    d = _devs.get(port)
    if d is None:
        d = _devs[port] = P.Device(port)
    return d


def forget_device(port: str):
    """Caller holds _dev_lock."""
    d = _devs.pop(port, None)
    if d:
        d.close()


def claim_port(port: str, operation: str):
    # Reserve before starting a worker, so a reboot cannot overtake an upload.
    with _op_lock:
        if port in _operations:
            raise PortBusy("设备正在传输或执行其他操作，请完成后再试")
        _operations[port] = operation


def release_port(port: str):
    with _op_lock:
        _operations.pop(port, None)


def with_device(port: str, fn):
    with _dev_lock:
        try:
            return fn(device(port))
        except (P.DeviceError, UpgradeRequired, SettingsVerificationError, P.GalleryError):
            # A valid error reply (e.g. not ready/not found) is not a broken
            # USB link. Reopening can reset the device on affected hosts.
            raise
        except Exception:
            forget_device(port)            # reopen next time (unplugged etc.)
            raise


def change_device(port: str, fn):
    claim_port(port, "change")
    try:
        return with_device(port, fn)
    finally:
        release_port(port)


def reboot_device(port: str) -> dict:
    claim_port(port, "reboot")
    try:
        with _dev_lock:
            try:
                device(port).ok("REBOOT", retries=1)
                return {"ok": True}
            except (TimeoutError, OSError) as e:
                # The ACK may have been lost during USB re-enumeration. Probe
                # readiness/uptime in the UI; never resend this command.
                log_error("reboot confirmation", e)
                return {"ok": False, "uncertain": True}
            finally:
                forget_device(port)
    finally:
        release_port(port)


def upload_session_device(port: str, action: int) -> dict:
    def go(d):
        info = json.loads(d.ok("INFO"))
        if not info.get("upload_session_supported"):
            return {"active": False, "supported": False}
        if action == 2 and not info.get("upload_session_active"):
            return {"active": False, "supported": True}
        d.upload_session(action)
        return {"active": action != 0, "supported": True}
    return change_device(port, go)


def detected_ports(default_port):
    found = P.find_ports()
    # Do not queue behind a transfer merely to enumerate ports.
    if _dev_lock.acquire(blocking=False):
        try:
            present = {p for p, _, _ in found}
            for port in list(_devs):
                if port not in present:
                    forget_device(port)
        finally:
            _dev_lock.release()
    return {"ports": [{"device": p, "desc": s, "hueleaf": h} for p, s, h in found],
            "default": default_port(found)}


def set_remote_pin(d, pin: str):
    key = hlble.pin_key(pin)
    current = json.loads(d.ok("REMOTE", b"\x00", retries=1))
    if current.get("layout") != "remote-v1":
        raise UpgradeRequired("设备未运行 remote-v1 固件，不能设置蓝牙遥控 PIN")
    # A lost ACK or a failed enable can leave a partially applied setup.
    try:
        d.ok("REMOTE", b"\x01" + key, retries=1)
        d.ok("REMOTE", b"\x04\x01", retries=1)
    except (TimeoutError, OSError, P.DeviceError) as e:
        raise SettingsVerificationError("PIN 可能已写入但未完全确认；请保持 USB 连接，重新设置相同 PIN 后再重启") from e
