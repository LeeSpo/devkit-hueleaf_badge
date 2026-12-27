"""Serial test double for HLP1 framing, upload and gallery commands."""
from dataclasses import dataclass, field
import json
import re
from time import monotonic
import struct
import zlib

import hlformat as F
import hueleaf_push as P


@dataclass
class Upload:
    kind: int
    name: str
    size: int
    crc: int
    data: bytearray = field(default_factory=bytearray)


COMMIT_LEASE_SECONDS = 120  # runtime_state.h UPLOAD_LEASE_MS


def card_name(raw, *, normalize=False):
    if normalize:
        raw = raw[:59].split(b"\0", 1)[0]
        if not raw.lower().endswith(b".bin"):
            raw += b".bin"
    if not 5 <= len(raw) <= 59 or not re.fullmatch(rb"[a-z0-9_-][a-z0-9_.-]*\.bin", raw, re.I):
        return None
    return raw.decode("ascii")


VISUAL = {P.CMD[key] for key in (
    "SHOW", "NAV", "STRIP", "DELETE", "SET_ORDER", "SET_ORDER_INDEX",
    "SLIDESHOW", "SET_SLIDESHOW_SELECTION",
)}


class FakeHueLeaf:
    """Serial-like object emulating the firmware protocol (proto.c)."""
    def __init__(self, files=(), corrupt_first=False, fw="1.2.0"):
        self.fw = fw
        self.strip = True
        self.session_active = False
        self.strip_values = []
        self.labels = {}
        self.files = {n: b"\0" * F.FRAME_BYTES for n in files}
        self.index = None
        self.rx, self.tx = b"", b""
        self.corrupt_first = corrupt_first
        self.up = None
        self.last_commit = None
        self.commit_expiry = 0
        self.commands = []
        self.closes = 0

    @property
    def version(self):
        return tuple(map(int, self.fw.split("-", 1)[0].split(".")))

    @property
    def in_waiting(self):
        return len(self.tx)

    def read(self, n):
        out, self.tx = self.tx[:n], self.tx[n:]
        return out

    def close(self):
        self.closes += 1

    def order(self):
        listed = [n for n in (self.index or []) if n in self.files]
        return listed + sorted(n for n in self.files if n not in listed)

    def write(self, data):
        self.rx += data
        while len(self.rx) >= 16:
            ln = struct.unpack("<I", self.rx[8:12])[0]
            if len(self.rx) < 16 + ln:
                return
            fr, self.rx = self.rx[:16 + ln], self.rx[16 + ln:]
            assert fr[:4] == b"HLP1" and ln <= P.MAX_PAYLOAD
            cmd, seq = fr[4], fr[5]
            assert zlib.crc32(fr[4:12 + ln]) == struct.unpack("<I", fr[12 + ln:])[0]
            if self.corrupt_first:
                self.corrupt_first = False
                self._reply(cmd, seq, -2)
                continue
            payload = fr[12:12 + ln]
            # Apply admission before dispatch, including subclass commands.
            if (self.last_commit and self.last_commit[:3] == (cmd, seq, payload)
                    and monotonic() < self.commit_expiry):
                self.commit_expiry = monotonic() + COMMIT_LEASE_SECONDS
                self._reply(cmd, seq, self.last_commit[3])
                continue
            self.last_commit = None
            if ((self.session_active or self.up) and cmd in VISUAL) or (self.up and cmd == P.CMD["REBOOT"]):
                self.commands.append(cmd)
                self._reply(cmd, seq, -9)
                continue
            self.handle(cmd, seq, payload)

    def _reply(self, cmd, seq, st, data=b""):
        self.tx += b"junk" + P.frame(cmd | 0x80, seq, struct.pack("<i", st) + data)

    def handle(self, cmd, seq, p):
        C = P.CMD
        self.commands.append(cmd)
        if cmd == C["INFO"]:
            return self._reply(cmd, seq, 0, json.dumps({"fw": self.fw, "ready": True, "strip": self.strip,
                               "upload_no_refresh": self.version >= (1, 4, 0),
                               "upload_session_supported": self.version >= (1, 5, 0),
                               "upload_session_active": self.session_active}).encode())
        if cmd == C["STRIP"]:
            self.strip_values.append(p)
            self.strip = bool(p and p[0])
            return self._reply(cmd, seq, 0)
        if cmd == C["UPLOAD_SESSION"]:
            if self.version < (1, 5, 0):
                return self._reply(cmd, seq, -3)
            if p == b"\0":
                if self.up is not None:
                    return self._reply(cmd, seq, -9)
                self.session_active = False
            elif p == b"\1":
                if self.up:
                    return self._reply(cmd, seq, -9)
                self.session_active = True
            elif p == b"\2":
                if not self.session_active:
                    return self._reply(cmd, seq, -5)
            else:
                return self._reply(cmd, seq, -5)
            return self._reply(cmd, seq, 0)
        if cmd == C["REBOOT"]:
            return self._reply(cmd, seq, 0)
        if cmd == C["LIST"]:
            return self._reply(cmd, seq, 0, "".join(n + "\n" for n in self.order()).encode())
        if cmd == C["DELETE"]:
            n = p.decode()
            self.labels.pop(n, None)
            return self._reply(cmd, seq, 0 if self.files.pop(n, None) is not None else -4)
        if cmd == C["LABELS"]:
            if self.version < (1, 2, 0):
                return self._reply(cmd, seq, -3)
            import hlpicker
            requested = card_name(p)
            if p and not requested:
                return self._reply(cmd, seq, -5)
            names = [requested] if p else self.order()
            out = "".join(f"{n}\t{hlpicker.parse_label(self.labels[n])[0]}\n" for n in names if n in self.labels)
            return self._reply(cmd, seq, 0, out.encode())
        if cmd == C["SET_ORDER"]:
            names = [l for l in p.decode().split("\n") if l]
            self.index = names or None
            return self._reply(cmd, seq, 0)
        if cmd == C["UP_BEGIN"]:
            if len(p) < 10:
                return self._reply(cmd, seq, -5)
            kind, size, crc = struct.unpack_from("<BII", p)
            name = "firmware.bin" if kind == 1 else card_name(p[9:], normalize=True)
            if not name:
                return self._reply(cmd, seq, -5)
            if kind == 0 and size != F.FRAME_BYTES:
                return self._reply(cmd, seq, -5)
            if kind == 1 and not 0 < size <= 0x1F0000:
                return self._reply(cmd, seq, -5)
            if kind == 2 and (self.version < (1, 2, 0) or not 9 <= size <= 4096):
                return self._reply(cmd, seq, -5)
            if kind not in (0, 1, 2):
                return self._reply(cmd, seq, -5)
            self.up = Upload(kind, name, size, crc)
            return self._reply(cmd, seq, 0)
        if cmd == C["UP_DATA"]:
            if not self.up or len(p) < 4:
                return self._reply(cmd, seq, -5)
            offset, = struct.unpack_from("<I", p)
            chunk = p[4:]
            expected = len(self.up.data)
            if offset + len(chunk) == expected:
                return self._reply(cmd, seq, 0)  # duplicate after a lost ACK
            if offset != expected or offset + len(chunk) > self.up.size:
                return self._reply(cmd, seq, -5, struct.pack("<I", expected))
            self.up.data.extend(chunk)
            return self._reply(cmd, seq, 0)
        if cmd == C["UP_END"]:
            if not self.up or p:
                return self._reply(cmd, seq, -5)
            upload, self.up = self.up, None
            valid = len(upload.data) == upload.size and zlib.crc32(upload.data) == upload.crc
            if valid:
                if upload.kind == 1:
                    self.firmware = bytes(upload.data)
                else:
                    target = self.labels if upload.kind == 2 else self.files
                    target[upload.name] = bytes(upload.data)
            status = 0 if valid else -2
            self.last_commit = (cmd, seq, p, status)
            self.commit_expiry = monotonic() + COMMIT_LEASE_SECONDS
            return self._reply(cmd, seq, status)
        if cmd == C["SHOW"]:
            return self._reply(cmd, seq, 0 if p.decode() in self.files else -4)
        self._reply(cmd, seq, -3)


class SlideshowDevice(FakeHueLeaf):
    def __init__(self):
        super().__init__(["photo.bin"], fw="1.5.0")
        self.supported = True
        self.tap_supported, self.tap_wake = True, False
        self.payloads = []
        self.enabled, self.minutes, self.write_error = False, 60, 0
        self.ignore_write = False

    def handle(self, cmd, seq, payload):
        if cmd == P.CMD["INFO"]:
            self.commands.append(cmd)
            return self._reply(cmd, seq, 0, json.dumps({
                "fw": self.fw, "ready": True, "upload_no_refresh": True,
                "upload_session_supported": True, "upload_session_active": self.session_active,
                "slideshow_supported": self.supported, "slideshow_enabled": self.enabled,
                "slideshow_interval_min": self.minutes, "slideshow_state": "usb_paused",
                "tap_wake_supported": self.tap_supported, "tap_wake": self.tap_wake,
            }).encode())
        if cmd == P.CMD["SLIDESHOW"]:
            self.commands.append(cmd)
            if self.write_error:
                return self._reply(cmd, seq, self.write_error)
            self.payloads.append(payload)
            if self.ignore_write:
                return self._reply(cmd, seq, 0)
            self.enabled, self.minutes = struct.unpack("<BI", payload[:5])
            if len(payload) == 6:
                assert self.tap_supported
                self.tap_wake = bool(payload[5])
            self.enabled = bool(self.enabled)
            return self._reply(cmd, seq, 0)
        return super().handle(cmd, seq, payload)
