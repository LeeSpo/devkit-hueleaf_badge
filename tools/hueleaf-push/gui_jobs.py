"""Background uploads and job snapshots. Device I/O never holds the jobs lock."""
from __future__ import annotations

import json
import threading
import uuid

import hueleaf_push as P
from gui_devices import claim_port, release_port, with_device
from gui_errors import SettingsVerificationError, UpgradeRequired, friendly_error, log_error
from gui_images import get_frame

_jobs: dict[str, dict] = {}
_cache_lock = threading.Lock()
MAX_FINISHED_JOBS = 50


def job_snapshot(jid: str) -> dict | None:
    with _cache_lock:
        job = _jobs.get(jid)
        return job.copy() if job else None


def _transfer(d, fr, display, show, preview, update):
    def prog(done, total):
        update(done=done)

    info = json.loads(d.ok("INFO"))
    if preview is not False and info.get("usb_preview_ready"):
        update(preview=True)
        d.show_preview(fr, progress=prog)
        return
    if preview is True:
        raise SettingsVerificationError("设备已退出无卡显示模式，请刷新设备状态后重试")
    if not info.get("upload_no_refresh"):
        raise UpgradeRequired("设备固件不支持静默上传，请先升级到 1.4.0 或更新版本")
    if not info.get("ready"):
        raise P.DeviceError("upload", -8)
    if info.get("upload_session_supported") and not show:
        d.upload_session(2 if info.get("upload_session_active") else 1)
        update(session_active=True)
    name = d.resolve_image_name(display, display, info)
    update(name=name)
    if not d.upload_image(name, fr, display, progress=prog):
        raise UpgradeRequired("图片已保存，但名称写入失败，请升级设备固件")
    if show:
        d.ok("SHOW", name.encode())


def start_send(fid: str, name: str, port: str, show: bool = False, *, preview: bool | None = None) -> str:
    suggested, fr = get_frame(fid)
    display = (name or "").strip() or suggested
    name = P.card_name(display)
    claim_port(port, "send")
    jid = uuid.uuid4().hex
    job = {"done": 0, "total": len(fr), "state": "running", "name": name, "error": None}
    with _cache_lock:
        _jobs[jid] = job

    def update(**fields):
        with _cache_lock:
            job.update(fields)

    def run():
        state, error = "ok", None
        try:
            with_device(port, lambda d: _transfer(d, fr, display, show, preview, update))
        except Exception as e:
            log_error("send", e)
            state, error = "error", friendly_error(e)
        finally:
            release_port(port)
            with _cache_lock:
                # Move to completion order. A slow transfer can finish after newer ones.
                _jobs.pop(jid)
                job.update(state=state, error=error)
                _jobs[jid] = job
                finished = [key for key, value in _jobs.items() if value["state"] != "running"]
                for key in finished[:-MAX_FINISHED_JOBS]:
                    del _jobs[key]

    try:
        threading.Thread(target=run, daemon=True).start()
    except Exception:
        release_port(port)
        with _cache_lock:
            _jobs.pop(jid, None)
        raise
    return jid
