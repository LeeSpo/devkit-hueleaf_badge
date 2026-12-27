"""Negative cases to keep the serial fixture aligned with firmware admission."""
import json
import struct
import zlib

import pytest

from fake_hueleaf import FakeHueLeaf
import hueleaf_push as P


def begin_label(device, data, size=None):
    header = struct.pack("<BII", 2, len(data) if size is None else size, zlib.crc32(data))
    device.ok("UP_BEGIN", header + b"photo.bin")


def test_numeric_versions_and_protected_operations():
    fake = FakeHueLeaf(fw="1.10.0-dev")
    d = P.Device(fake)
    info = json.loads(d.ok("INFO"))
    assert info["upload_session_supported"] and info["upload_no_refresh"]
    d.upload_session(1)
    assert d.call("STRIP", b"\0")[0] == -9
    assert not fake.strip_values and fake.strip
    d.upload_session(0)
    begin_label(d, b"123456789")
    assert d.call("STRIP", b"\0")[0] == -9
    assert d.call("UPLOAD_SESSION", b"\x01")[0] == -9
    assert not fake.session_active


def test_offsets_overflow_and_repeat_chunk():
    fake = FakeHueLeaf()
    d = P.Device(fake)
    data = b"123456789"
    begin_label(d, data)
    chunk = struct.pack("<I", 0) + data[:4]
    assert d.call("UP_DATA", struct.pack("<I", 123) + data) == (-5, struct.pack("<I", 0))
    d.ok("UP_DATA", chunk)
    d.ok("UP_DATA", chunk)
    assert d.call("UP_DATA", struct.pack("<I", 4) + data) == (-5, struct.pack("<I", 4))
    d.ok("UP_DATA", struct.pack("<I", 4) + data[4:])
    d.ok("UP_END")
    assert fake.labels == {"photo.bin": data}
    assert d.call("UP_END")[0] == -5  # new sequence, not a retry


@pytest.mark.parametrize("bad_size", [True, False])
def test_bad_length_or_crc_does_not_replace_previous_file(bad_size):
    fake = FakeHueLeaf()
    fake.labels["photo.bin"] = b"old"
    d = P.Device(fake)
    data = b"123456789"
    begin_label(d, data, 10 if bad_size else 9)
    d.ok("UP_DATA", bytes(4) + (data if bad_size else b"987654321"))
    assert d.call("UP_END")[0] == -2
    assert fake.labels == {"photo.bin": b"old"}


def test_lost_commit_ack_does_not_write_twice(monkeypatch):
    fake = FakeHueLeaf()
    d = P.Device(fake)
    data = b"123456789"
    begin_label(d, data)
    d.ok("UP_DATA", bytes(4) + data)
    read = d._read_frame

    def drop_first_ack(deadline):
        assert read(deadline)
        monkeypatch.setattr(d, "_read_frame", read)
        return None

    monkeypatch.setattr(d, "_read_frame", drop_first_ack)
    d.ok("UP_END", retries=2)
    assert fake.commands.count(P.CMD["UP_END"]) == 1
    assert fake.labels["photo.bin"] == data


def test_commit_retry_expires(monkeypatch):
    now = 100
    monkeypatch.setattr("fake_hueleaf.monotonic", lambda: now)
    d = P.Device(FakeHueLeaf())
    data = b"123456789"
    begin_label(d, data)
    d.ok("UP_DATA", bytes(4) + data)
    d.ok("UP_END")
    now += 120
    d.seq -= 1  # resend with the original sequence number
    assert d.call("UP_END")[0] == -5


def test_label_lookup_requires_a_complete_card_name():
    d = P.Device(FakeHueLeaf())
    for name in (b"photo", b".hidden.bin", b"a/b.bin", b"a\0b.bin", b"x" * 56 + b".bin"):
        assert d.call("LABELS", name)[0] == -5
    assert d.ok("LABELS", b"photo.bin") == b""
