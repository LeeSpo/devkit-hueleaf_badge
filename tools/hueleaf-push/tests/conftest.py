"""One isolated loopback server per GUI test, with no physical serial access."""
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import sys
import threading
import time
import urllib.error
import urllib.request

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import gui_devices
import gui_images
import gui_jobs
import hueleaf_gui
import hueleaf_push as push
from fake_hueleaf import SlideshowDevice


_NO_BODY = object()  # A POST containing JSON null is different from a GET.


def pytest_configure(config):
    config.addinivalue_line("markers", "fine_frame: run a full-resolution fine-mode conversion")


class GuiClient:
    def __init__(self, port):
        self.origin = f"http://127.0.0.1:{port}"

    def fetch(self, path, body=_NO_BODY, *, method=None, headers=None):
        request = urllib.request.Request(self.origin + path, method=method, headers=headers or {})
        if body is not _NO_BODY:
            request.data = json.dumps(body).encode()
            request.add_header("Content-Type", "application/json")
        # Fine conversion can include Numba compilation on a cold CI runner.
        timeout = 60 if path == "/api/convert" else 5
        try:
            response = urllib.request.urlopen(request, timeout=timeout)
        except urllib.error.HTTPError as error:
            response = error
        with response:
            return response.status, response.headers, response.read()

    def json(self, path, body=_NO_BODY, **kwargs):
        status, _, raw = self.fetch(path, body, **kwargs)
        return status, json.loads(raw)

    def call(self, path, body=_NO_BODY):
        status, reply = self.json(path, body)
        assert status == 200, (path, status, reply)
        return reply

    def wait_job(self, jid):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            job = self.call("/api/job?id=" + jid)
            if job["state"] != "running":
                return job
            time.sleep(0.01)
        pytest.fail(f"upload {jid} did not finish")


@pytest.fixture
def gui_http(monkeypatch):
    monkeypatch.setattr(gui_devices, "_devs", {})
    monkeypatch.setattr(gui_devices, "_operations", {})
    monkeypatch.setattr(gui_images, "_frames", {})
    monkeypatch.setattr(gui_jobs, "_jobs", {})
    monkeypatch.setattr(push, "open_serial", lambda port: pytest.fail(f"Unexpected USB access: {port}"))
    with ThreadingHTTPServer(("127.0.0.1", 0), hueleaf_gui.H) as server:
        # Let server_close() join handlers even when the client timed out.
        server.daemon_threads = False
        thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True)
        thread.start()
        try:
            yield GuiClient(server.server_port)
        finally:
            server.shutdown()
            thread.join(timeout=5)
    for device in gui_devices._devs.values():
        device.close()
    assert not thread.is_alive()


@pytest.fixture
def connect_fake(monkeypatch):
    device = push.Device

    def connect(fake):
        monkeypatch.setattr(push, "Device", lambda port: device(fake, timeout=0.02))
        return fake

    return connect


@pytest.fixture
def slideshow(gui_http, connect_fake):
    fake = connect_fake(SlideshowDevice())
    return fake, lambda body: gui_http.json("/api/slideshow", body)
