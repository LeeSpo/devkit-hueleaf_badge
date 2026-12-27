import struct
import zlib

import pytest

import gui_images
import gui_jobs
import gui_devices
import hueleaf_push as P
from fake_hueleaf import FakeHueLeaf


@pytest.fixture
def session(gui_http, connect_fake):
    fake = connect_fake(FakeHueLeaf(["original.bin"], fw="1.5.0"))
    gui_images._frames["frame"] = ("photo", b"\x55" * P.F.FRAME_BYTES)
    return fake, gui_http


def test_cardless_gui_and_cli_show_the_same_frame_without_storage(session, monkeypatch, capsys):
    fake, client = session
    expected = gui_images._frames["frame"][1]
    pending, displayed = bytearray(), []

    def handle(cmd, seq, payload):
        fake.commands.append(cmd)
        if cmd == P.CMD["INFO"]:
            return fake._reply(cmd, seq, 0, b'{"ready":false,"tf":false,"usb_preview_ready":true}')
        if cmd == P.CMD["PREVIEW_BEGIN"]:
            assert payload == struct.pack("<I", zlib.crc32(expected))
            pending.clear()
        elif cmd == P.CMD["PREVIEW_DATA"]:
            assert struct.unpack_from("<I", payload)[0] == len(pending)
            pending.extend(payload[4:])
        else:
            assert cmd == P.CMD["PREVIEW_END"]
            assert payload == struct.pack("<I", zlib.crc32(pending))
            displayed.append(bytes(pending))
        return fake._reply(cmd, seq, 0)

    monkeypatch.setattr(fake, "handle", handle)
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE", "preview": True})["job"]
    job = client.wait_job(jid)
    assert job["state"] == "ok" and job["preview"] is True and job["done"] == len(expected)
    assert not fake.session_active and set(fake.files) == {"original.bin"}

    monkeypatch.setattr(P.F, "convert", lambda *args, **kw: (None, expected))
    assert P.main(["--port", "FAKE", "photo.jpg"]) == 0
    assert displayed == [expected, expected]
    assert "已通过 USB 显示图片" in capsys.readouterr().out

    with pytest.raises(SystemExit) as error:
        P.main(["--port", "FAKE", "--no-show", "photo.jpg"])
    assert error.value.code == 1 and fake.commands[-1] == P.CMD["INFO"]
    assert len(displayed) == 2


def test_card_inserted_after_preview_choice_does_not_save_to_card(session):
    fake, client = session
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE", "preview": True})["job"]
    job = client.wait_job(jid)
    assert job["state"] == "error" and "退出无卡显示" in job["error"]
    assert fake.commands == [P.CMD["INFO"]]


def test_three_uploads_then_finish_without_refresh_or_reboot(session):
    fake, client = session
    for name in ["one", "two", "three"]:
        jid = client.call("/api/send", {"id": "frame", "name": name, "port": "FAKE"})["job"]
        assert client.wait_job(jid)["state"] == "ok"
        assert fake.files[P.card_name(name)] == b"\x55" * 172800
        assert P.card_name(name) in fake.labels
    assert P.CMD["SHOW"] not in fake.commands
    assert P.CMD["REBOOT"] not in fake.commands
    assert len(client.call("/api/list?port=FAKE")["items"]) == 4
    assert fake.session_active
    cached = gui_devices._devs["FAKE"]
    assert client.call("/api/session", {"port": "FAKE", "action": 2})["active"]
    assert client.call("/api/session", {"port": "FAKE", "action": 0}) == {"active": False, "supported": True}
    assert client.call("/api/session", {"port": "FAKE", "action": 0})["active"] is False
    assert not fake.session_active and gui_devices._devs["FAKE"] is cached and fake.closes == 0
    assert P.CMD["REBOOT"] not in fake.commands and P.CMD["SHOW"] not in fake.commands


def test_auto_names_preserve_distinct_photos_and_overwrite_only_matching_labels(session):
    fake, client = session
    def send(name):
        jid = client.call("/api/send", {"id": "frame", "port": "FAKE", "name": name})["job"]
        job = client.wait_job(jid)
        assert job["state"] == "ok"
        return job["name"]

    names = ["Trip 1", "Trip+1", "Trip_1", "trip_1", "x"*50+"1", "x"*50+"2",
             "图"*86+"1", "图"*86+"2"]
    paths = [send(n) for n in names]
    assert len({p.casefold() for p in paths}) == len(names)
    assert paths[0] == "Trip_1.bin"
    for name, path in zip(names, paths):
        assert send(name) == path
    assert len(fake.files) == len(names)+1
    # Deleting a colliding original must not create a second copy of its sibling.
    del fake.files[paths[0]]
    assert send(names[1]) == paths[1]


def test_cli_uses_resolved_name_for_show_and_validates_explicit_names(session, monkeypatch):
    fake, _ = session
    monkeypatch.setattr(P.F, "convert", lambda *args, **kw: (None, gui_images._frames["frame"][1]))
    assert P.main(["--port", "FAKE", "Trip 1.jpg"]) == 0
    fake.files["Trip_1.bin"] = b"original"
    assert P.main(["--port", "FAKE", "Trip+1.jpg"]) == 0
    assert fake.files["Trip_1.bin"] == b"original" and len(fake.files) == 3
    assert fake.commands[-1] == P.CMD["SHOW"]
    with pytest.raises(SystemExit):
        P.main(["--port", "FAKE", "--name", "x"*56, "demo.jpg"])
    assert len(fake.files) == 3


def test_job_cache_keeps_running_and_latest_results(session, monkeypatch):
    _, client = session
    monkeypatch.setattr(gui_jobs, "MAX_FINISHED_JOBS", 2)
    gui_jobs._jobs["slow"] = {"state": "running"}
    ids = []
    for n in range(3):
        jid = client.call("/api/send", {"id": "frame", "port": "FAKE", "name": str(n)})["job"]
        assert client.wait_job(jid)["state"] == "ok"
        ids.append(jid)
    assert set(gui_jobs._jobs) == {"slow", *ids[1:]}
    assert client.json("/api/job?id=" + ids[0])[0] == 404


def test_pending_upload_reserves_port_before_worker_starts(session, monkeypatch):
    fake, client = session
    from types import SimpleNamespace
    workers = []

    class DeferredThread:
        def __init__(self, target, daemon):
            self.target = target

        def start(self):
            workers.append(self.target)

    monkeypatch.setattr(gui_jobs, "threading", SimpleNamespace(Thread=DeferredThread))
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE"})["job"]
    for path, body in [("/api/reboot", {"port": "FAKE"}),
                       ("/api/send", {"id": "frame", "port": "FAKE"}),
                       ("/api/strip", {"port": "FAKE", "on": False}),
                       ("/api/session", {"port": "FAKE", "action": 0}),
                       ("/api/show", {"name": "original.bin", "port": "FAKE"})]:
        assert client.json(path, body)[0] == 409
    assert fake.commands == []
    workers.pop()()
    assert client.wait_job(jid)["state"] == "ok"
    assert client.call("/api/reboot", {"port": "FAKE"})["ok"] is True


def test_strip_switch_uses_existing_command_and_device_state(session):
    fake, client = session
    original_files = dict(fake.files)
    assert client.call("/api/info?port=FAKE")["strip"] is True
    for on in (False, True):
        assert client.call("/api/strip", {"port": "FAKE", "on": on}) == {"ok": True}
        assert client.call("/api/info?port=FAKE")["strip"] is on
    assert fake.strip_values == [b"\x00", b"\x01"]
    assert set(fake.commands) == {P.CMD["INFO"], P.CMD["STRIP"]}
    assert fake.files == original_files and not gui_devices._operations


@pytest.mark.parametrize("body", [
    {}, {"port": "FAKE"}, {"on": False}, {"port": "", "on": False},
    {"port": "  ", "on": False}, {"port": 1, "on": False},
    *({"port": "FAKE", "on": value} for value in (None, 0, 1, "off", [], {})),
    [], True,
])
def test_strip_rejects_invalid_arguments_without_device_access(session, body):
    fake, client = session
    assert client.json("/api/strip", body)[0] == 400
    assert fake.commands == [] and not gui_devices._operations


def test_strip_disconnect_releases_port_and_can_be_read_again(session, monkeypatch):
    fake, client = session
    original = fake.handle

    def unplug(cmd, seq, payload):
        if cmd == P.CMD["STRIP"]:
            raise OSError("device not configured")
        return original(cmd, seq, payload)

    monkeypatch.setattr(fake, "handle", unplug)
    assert client.json("/api/strip", {"port": "FAKE", "on": False})[0] == 500
    assert "FAKE" not in gui_devices._devs and not gui_devices._operations
    monkeypatch.setattr(fake, "handle", original)
    assert client.call("/api/info?port=FAKE")["strip"] is True
    assert client.call("/api/strip", {"port": "FAKE", "on": False}) == {"ok": True}


def test_old_firmware_rejected_before_writing(session):
    fake, client = session
    fake.fw = "1.3.4"
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE"})["job"]
    job = client.wait_job(jid)
    assert job["state"] == "error" and "升级" in job["error"]
    assert fake.commands == [P.CMD["INFO"]]
    assert "FAKE" in gui_devices._devs and fake.closes == 0
    assert not gui_devices._operations


def test_valid_error_reply_keeps_connection_for_next_operation(session):
    fake, client = session
    client.call("/api/info?port=FAKE")
    cached = gui_devices._devs["FAKE"]
    assert client.json("/api/show", {"port": "FAKE", "name": "missing.bin"})[0] == 500
    assert gui_devices._devs["FAKE"] is cached and fake.closes == 0
    assert client.call("/api/info?port=FAKE")["ready"] is True


def test_upload_during_startup_does_not_reopen_port(session, monkeypatch):
    fake, client = session
    original = fake.handle

    def starting(cmd, seq, payload):
        if cmd == P.CMD["INFO"]:
            fake.commands.append(cmd)
            return fake._reply(cmd, seq, 0, b'{"ready":false,"upload_no_refresh":true}')
        return original(cmd, seq, payload)

    monkeypatch.setattr(fake, "handle", starting)
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE"})["job"]
    job = client.wait_job(jid)
    assert job["state"] == "error" and "启动" in job["error"]
    assert "FAKE" in gui_devices._devs and fake.closes == 0
    cached = gui_devices._devs["FAKE"]
    monkeypatch.setattr(fake, "handle", original)
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE"})["job"]
    assert client.wait_job(jid)["state"] == "ok"
    assert gui_devices._devs["FAKE"] is cached and fake.closes == 0
    assert P.CMD["REBOOT"] not in fake.commands and P.CMD["SHOW"] not in fake.commands


def test_lost_reboot_ack_is_not_retried(session, monkeypatch):
    fake, client = session
    original = fake.handle

    def lose_ack(cmd, seq, payload):
        if cmd == P.CMD["REBOOT"]:
            fake.commands.append(cmd)
            return
        return original(cmd, seq, payload)

    monkeypatch.setattr(fake, "handle", lose_ack)
    assert client.call("/api/reboot", {"port": "FAKE"}) == {"ok": False, "uncertain": True}
    assert fake.commands.count(P.CMD["REBOOT"]) == 1
    assert "FAKE" not in gui_devices._devs and not gui_devices._operations


def test_upload_disconnect_keeps_preview_and_releases_connection(session, monkeypatch):
    fake, client = session
    original = fake.handle

    def unplug(cmd, seq, payload):
        if cmd == P.CMD["UP_DATA"]:
            raise OSError("device not configured")
        return original(cmd, seq, payload)

    monkeypatch.setattr(fake, "handle", unplug)
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE"})["job"]
    assert client.wait_job(jid)["state"] == "error"
    assert "frame" in gui_images._frames and "FAKE" not in gui_devices._devs and not gui_devices._operations
    monkeypatch.setattr(fake, "handle", original)
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE"})["job"]
    assert client.wait_job(jid)["state"] == "ok"
    assert P.CMD["REBOOT"] not in fake.commands


def test_port_removal_closes_cached_connection(session, monkeypatch):
    fake, client = session
    client.call("/api/info?port=FAKE")
    monkeypatch.setattr(P, "find_ports", lambda: [])
    assert client.call("/api/ports")["ports"] == []
    assert "FAKE" not in gui_devices._devs and fake.closes == 1


def test_control_lines_are_idle_before_serial_open(monkeypatch):
    import serial
    import hlserial
    monkeypatch.setattr(hlserial.sys, "platform", "win32")
    events = []

    class Serial:
        def __init__(self, **kwargs):
            assert kwargs["port"] is None
            self.dtr = self.rts = True

        def open(self):
            events.append((self.port, self.dtr, self.rts))

        def close(self):
            events.append("close")

    monkeypatch.setattr(serial, "Serial", Serial)
    d = P.Device("FAKE")
    assert events == [("FAKE", False, False)]
    d.close()
    assert events[-1] == "close"


def test_expired_heartbeat_does_not_start_new_session(session):
    fake, client = session
    assert client.call("/api/session", {"port": "FAKE", "action": 2}) == {"active": False, "supported": True}
    assert fake.commands == [P.CMD["INFO"]]


def test_display_stays_blocked_until_finish(session):
    fake, client = session
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE"})["job"]
    assert client.wait_job(jid)["state"] == "ok"
    for path, body in [("/api/show", {"name": "original.bin"}), ("/api/strip", {"on": False})]:
        status, reply = client.json(path, {"port": "FAKE", **body})
        assert status == 409 and reply["device_status"] == -9
    assert fake.closes == 0 and fake.session_active and fake.strip
    client.call("/api/session", {"port": "FAKE", "action": 0})
    assert client.call("/api/show", {"port": "FAKE", "name": "original.bin"}) == {"ok": True}


def test_old_firmware_finishes_without_new_command(session):
    fake, client = session
    fake.fw = "1.4.0"
    jid = client.call("/api/send", {"id": "frame", "port": "FAKE"})["job"]
    assert client.wait_job(jid)["state"] == "ok"
    assert client.call("/api/session", {"port": "FAKE", "action": 0}) == {"active": False, "supported": False}
    assert P.CMD["UPLOAD_SESSION"] not in fake.commands
    assert P.CMD["REBOOT"] not in fake.commands and P.CMD["SHOW"] not in fake.commands


@pytest.mark.parametrize("body", [
    {}, {"port": "FAKE", "action": 1}, {"port": "FAKE", "action": True},
    {"port": "FAKE", "action": "end"}, {"port": "", "action": 0}, [],
])
def test_session_invalid_arguments_do_not_touch_device(session, body):
    fake, client = session
    assert client.json("/api/session", body)[0] == 400 and not fake.commands
