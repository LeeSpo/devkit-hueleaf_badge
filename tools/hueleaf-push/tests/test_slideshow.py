import struct

import pytest

import gui_devices
import hueleaf_push as P
from fake_hueleaf import SlideshowDevice


def test_slideshow_persists_without_refresh_or_reboot(slideshow):
    fake, call = slideshow
    for enabled, minutes in [(True, 30), (True, 10080), (False, 10080), (True, 1)]:
        status, result = call({"port": "FAKE", "enabled": enabled, "interval_min": minutes})
        assert status == 200 and result["ok"]
        assert result["info"]["slideshow_enabled"] is enabled
        assert result["info"]["slideshow_interval_min"] == minutes
        assert fake.commands[-3:] == [P.CMD["INFO"], P.CMD["SLIDESHOW"], P.CMD["INFO"]]
        assert fake.enabled == enabled and fake.minutes == minutes
    assert P.CMD["SHOW"] not in fake.commands and P.CMD["REBOOT"] not in fake.commands
    assert fake.closes == 0 and not gui_devices._operations


@pytest.mark.parametrize("body", [None, [], True, {},
    {"port": "FAKE", "enabled": 1, "interval_min": 30},
    {"port": "FAKE", "enabled": True, "interval_min": True},
    {"port": "FAKE", "enabled": True, "interval_min": "30"},
    *({"port": "FAKE", "enabled": True, "interval_min": v} for v in [0, -1, 10081, 1.5]),
    {"port": "FAKE", "enabled": True, "interval_min": 60, "tap_wake": 1},
    {"port": "FAKE", "enabled": True, "interval_min": 60, "tap_wake": None},
    {"port": "", "enabled": False, "interval_min": 60}])
def test_invalid_slideshow_does_not_touch_device(slideshow, body):
    fake, call = slideshow
    assert call(body)[0] == 400
    assert not fake.commands


def test_old_firmware_and_write_failure_keep_settings_and_connection(slideshow):
    fake, call = slideshow
    body = {"port": "FAKE", "enabled": True, "interval_min": 30}
    fake.supported = False
    assert call(body)[0] == 500
    assert P.CMD["SLIDESHOW"] not in fake.commands
    fake.supported = True
    fake.write_error = -7
    status, result = call(body)
    assert status == 500 and result["device_status"] == -7
    assert not fake.enabled and fake.minutes == 60 and not fake.closes
    fake.write_error = 0
    fake.session_active = True
    assert call(body)[0] == 409
    fake.session_active = False
    assert call(body)[0] == 200


def test_success_ack_without_applied_settings_is_not_reported_as_saved(slideshow):
    fake, call = slideshow
    fake.ignore_write = True
    status, result = call({"port": "FAKE", "enabled": True, "interval_min": 20})
    assert status == 500 and "读回" in result["error"]
    assert "info" not in result and not fake.enabled and fake.minutes == 60
    assert not fake.closes


def test_slideshow_command_encoding_and_validation():
    fake = SlideshowDevice()
    with_device = P.Device(fake, timeout=0.02)
    with_device.set_slideshow(True, 10080)
    assert fake.enabled and fake.minutes == 10080 and len(fake.payloads[-1]) == 5
    with_device.set_slideshow(True, 30, True)
    assert fake.tap_wake and fake.payloads[-1] == struct.pack("<BIB", 1, 30, 1)
    with_device.set_slideshow(False, 60)
    assert fake.tap_wake and len(fake.payloads[-1]) == 5  # legacy command preserves option
    for invalid in [1, "true", []]:
        before = len(fake.commands)
        with pytest.raises(ValueError):
            with_device.set_slideshow(True, 60, invalid)
        assert len(fake.commands) == before
    for enabled, minutes in [(1, 30), (True, True), (True, 0), (True, 1.5), (False, 10081)]:
        before = len(fake.commands)
        with pytest.raises(ValueError):
            with_device.set_slideshow(enabled, minutes)
        assert len(fake.commands) == before
