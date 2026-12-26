#!/usr/bin/env python3
"""HueLeaf desktop GUI: a local web page served by the Python stdlib.

    python3 hueleaf_gui.py            # opens http://127.0.0.1:<port>/ in your browser

Why a browser UI: no extra dependency (Tkinter is missing/broken on several
macOS Python builds and can't preview drag-and-drop without add-ons), it looks
the same on macOS and Windows, and drag-and-drop of images is native in every
browser. Frontend files live in web/ beside this script; no frontend build is
required. The server only listens on 127.0.0.1.
"""
from __future__ import annotations

import json
import os
import re
import sys
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hlformat as F
import hueleaf_push as P
import gui_devices as devices
import gui_gallery as gallery
from gui_devices import change_device, with_device
from gui_errors import PortBusy, friendly_error, log_error
from gui_gallery import save_slideshow_plan
from gui_images import convert
from gui_jobs import job_snapshot, start_send
from gui_settings import load_settings, save_settings

# Explicit routes keep unrelated files and local settings out of the web server.
WEB_DIR = Path(__file__).resolve().parent / "web"
WEB_ASSETS = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/web/styles.css": ("styles.css", "text/css; charset=utf-8"),
    **{f"/web/{name}.js": (f"{name}.js", "text/javascript; charset=utf-8")
       for name in ("app", "ui", "device", "editor", "upload", "gallery")},
}


def valid_port(body):
    return isinstance(body, dict) and isinstance(body.get("port"), str) and bool(body["port"].strip())


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, code, body, ctype="application/json"):
        if not isinstance(body, bytes):
            body = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _route(self, method):
        u = urlparse(self.path)
        try:
            if method == "GET":
                return self._get(u.path, {k: v[0] for k, v in parse_qs(u.query).items()})
            # same-origin only: block other web pages from driving the device
            origin = self.headers.get("Origin")
            if origin and origin != f"http://{self.headers.get('Host')}":
                return self._send(403, {"error": "cross-origin"})
            try:
                n = int(self.headers.get("Content-Length") or 0)
                if n < 0:
                    raise ValueError
                body = json.loads(self.rfile.read(n) or b"{}")
            except ValueError:
                return self._send(400, {"error": "无效的 JSON 请求"})
            return self._post(u.path, body)
        except PortBusy as e:
            return self._send(409, {"error": friendly_error(e)})
        except P.DeviceError as e:
            return self._send(409 if e.status == -9 else 500,
                              {"error": friendly_error(e), "device_status": e.status})
        except Exception as e:
            log_error(u.path, e)
            return self._send(500, {"error": friendly_error(e)})

    def _get(self, r, q):
        if r in WEB_ASSETS:
            filename, content_type = WEB_ASSETS[r]
            try:
                content = (WEB_DIR / filename).read_bytes()
            except FileNotFoundError:
                return self._send(404, {"error": "界面文件缺失，请确认 web/ 目录完整"})
            return self._send(200, content, content_type)
        if r == "/api/ports":
            return self._send(200, devices.detected_ports(default_port))
        if r == "/api/settings":
            d = load_settings()
            return self._send(200, {"settings": d, "panel_mm": F.PANEL_MM,
                                    "panel_px": [F.WIDTH, F.HEIGHT]})
        if r == "/api/job":
            snapshot = job_snapshot(q["id"])
            if snapshot is None:
                return self._send(404, {"error": "任务不存在或记录已过期，请刷新设备状态"})
            return self._send(200, snapshot)
        if r == "/api/list":
            if not q.get("port"):
                return self._send(200, {"connected": False, "items": []})
            return self._send(200, with_device(q["port"], gallery.inventory))
        if r == "/api/info":
            kw = {"retries": 1, "timeout": 1} if q.get("probe") else {}
            return self._send(200, json.loads(with_device(q["port"], lambda d: d.ok("INFO", **kw))))
        return self._send(404, {"error": "not found"})

    def _post(self, r, body):
        if r == "/api/convert":
            return self._send(200, convert(body["image"], body.get("filename", ""),
                                           body.get("mode", "photo"), body.get("fit", "crop"),
                                           body.get("orientation", "portrait"), body.get("place"),
                                           include_fitted=body.get("include_fitted", True)))
        if r == "/api/settings":
            save_settings(body)
            return self._send(200, {"ok": True})
        if r == "/api/send":
            return self._send(200, {"job": start_send(body["id"], body.get("name"), body["port"],
                                                      body.get("show", False), preview=body.get("preview"))})
        if r == "/api/reboot":
            return self._send(200, devices.reboot_device(body["port"]))
        if r == "/api/remote-pin":
            host = self.headers.get("Host", "")
            allowed_hosts = {f"127.0.0.1:{self.server.server_port}", f"localhost:{self.server.server_port}"}
            if (host not in allowed_hosts or self.headers.get("Origin") != f"http://{host}"
                    or self.headers.get_content_type() != "application/json"):
                return self._send(403, {"error": "请从本机 HueLeaf 界面设置 PIN"})
            if (not valid_port(body) or not isinstance(body.get("pin"), str)
                    or not re.fullmatch(r"[0-9]{4}", body["pin"])):
                return self._send(400, {"error": "请选择设备并输入4位数字 PIN"})
            change_device(body["port"], lambda d: devices.set_remote_pin(d, body["pin"]))
            return self._send(200, {"ok": True})
        if r == "/api/session":
            if not valid_port(body) or type(body.get("action")) is not int or body["action"] not in (0, 2):
                return self._send(400, {"error": "无效的传图会话参数"})
            return self._send(200, devices.upload_session_device(body["port"], body["action"]))
        if r == "/api/strip":
            if not valid_port(body) or not isinstance(body.get("on"), bool):
                return self._send(400, {"error": "请选择设备，并提供有效的状态栏开关值"})
            change_device(body["port"], lambda d: d.ok("STRIP", bytes([body["on"]])))
            return self._send(200, {"ok": True})
        if r == "/api/slideshow-plan":
            if not valid_port(body) or not gallery.valid_plan(body):
                return self._send(400, {"error": "无效的轮播修改，请检查间隔与图片名单"})
            return self._send(200, change_device(body["port"], lambda d: save_slideshow_plan(d, body)))
        if r == "/api/slideshow":
            if not valid_port(body) or not gallery.valid_settings(body):
                return self._send(400, {"error": "请选择设备；换图间隔必须是1～10080的整数分钟"})
            saved = change_device(body["port"], lambda d: gallery.set_slideshow(d, body))
            return self._send(200, {"ok": True, "info": saved})
        if r == "/api/slideshow-selection":
            if (not valid_port(body) or not gallery.valid_token(body.get("token"))
                    or not gallery.valid_names(body.get("names"))):
                return self._send(400, {"error": "无效的轮播名单，请刷新后重试"})
            selection = change_device(body["port"], lambda d: gallery.save_selection(d, body))
            return self._send(200, {"ok": True, "selection": selection})
        if r == "/api/delete":
            change_device(body["port"], lambda d: d.delete(body["name"]))
            return self._send(200, {"ok": True})
        if r == "/api/show":
            change_device(body["port"], lambda d: d.ok("SHOW", body["name"].encode()))
            return self._send(200, {"ok": True})
        if r == "/api/order":
            change_device(body["port"], lambda d: d.set_order(body["names"]))
            return self._send(200, {"ok": True})
        return self._send(404, {"error": "not found"})

    def do_GET(self):
        self._route("GET")

    def do_POST(self):
        self._route("POST")


DEFAULT_PORT = None


def default_port(ports) -> str | None:
    """Preselect only an explicit --port or a likely HueLeaf; never a random system port."""
    if DEFAULT_PORT:
        return DEFAULT_PORT
    hits = [d for d, _, hit in ports if hit]
    return hits[0] if hits else None


def main(port=None, listen_port=0, open_browser=True):
    global DEFAULT_PORT
    DEFAULT_PORT = port
    missing = [name for name, _ in WEB_ASSETS.values() if not (WEB_DIR / name).is_file()]
    if missing:
        print(f"界面文件缺失：{', '.join(missing)}；请保留 hueleaf_gui.py 同目录的 web/ 文件夹", file=sys.stderr)
        return 1
    srv = ThreadingHTTPServer(("127.0.0.1", listen_port), H)
    url = f"http://127.0.0.1:{srv.server_address[1]}/"
    print(f"HueLeaf GUI: {url}  (Ctrl+C 退出)")
    if open_browser:
        threading.Timer(0.3, webbrowser.open, (url,)).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    return 0


if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser(description="HueLeaf desktop GUI (local web page)")
    ap.add_argument("-p", "--port", default=os.environ.get("HUELEAF_PORT"), help="serial port")
    ap.add_argument("--listen", type=int, default=0, help="HTTP port (default: random free)")
    ap.add_argument("--no-browser", action="store_true")
    a = ap.parse_args()
    sys.exit(main(a.port, a.listen, not a.no_browser))
