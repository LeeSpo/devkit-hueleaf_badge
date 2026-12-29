#!/usr/bin/env python3
"""hueleaf-push — convert images and push them to a HueLeaf over USB (no Wi-Fi).

  hueleaf-push photo.jpg                 # convert and display (with or without a TF card)
  hueleaf-push photo.jpg --preview out.png   # local dithered preview only
  hueleaf-push photo.jpg --mode illustration --orientation landscape --fit pad
  hueleaf-push --gui                     # desktop GUI (browser)
  hueleaf-push --order b.bin a.bin       # display order (img/index.txt)
  hueleaf-push --list | --info | --delete NAME | --show NAME | --log
  hueleaf-push --firmware build/hueleaf_gallery.bin   # copies to TF update/ and reboots
"""
from __future__ import annotations

import argparse, datetime, hashlib, json, os, re, struct, sys, time, zlib

import hlformat as F
from hlserial import open_serial

MAGIC = b"HLP1"
CMD = dict(PING=0, INFO=1, LIST=2, UP_BEGIN=3, UP_DATA=4, UP_END=5, DELETE=6, SHOW=7,
           NAV=8, LOG=9, REBOOT=10, SET_TIME=11, STRIP=12, BOOT_STOCK=13, SET_ORDER=14, LABELS=15,
           UPLOAD_SESSION=16, SLIDESHOW=17, SLIDESHOW_SELECTION=18, SET_SLIDESHOW_SELECTION=19, REMOTE=20,
           PREVIEW_BEGIN=21, PREVIEW_DATA=22, PREVIEW_END=23, SET_ORDER_INDEX=24)
STATUS = {0: "ok", -1: "error", -2: "crc/verify mismatch", -3: "unknown command", -4: "not found",
          -5: "bad argument", -6: "no TF card", -7: "I/O error", -8: "device not ready", -9: "device busy", -10: "out of memory"}
CHUNK = 4096
MAX_PAYLOAD = 8192
CARD_FILENAME = re.compile(r"[A-Za-z0-9_-][A-Za-z0-9._-]{0,54}\.bin")
# Existing firmware holds the shared TF/EPD SPI lock during a full refresh.
# Storage commands (including INFO's card check) can legitimately wait ~30 s.
STORAGE_COMMANDS = frozenset(("INFO", "LIST", "LABELS", "UP_BEGIN", "UP_DATA", "UP_END",
                              "SHOW", "DELETE", "SET_ORDER", "SET_ORDER_INDEX", "SLIDESHOW",
                              "SLIDESHOW_SELECTION", "SET_SLIDESHOW_SELECTION"))
STORAGE_TIMEOUT = 60.0


class GalleryError(RuntimeError):
    """An actionable gallery conflict or an unsupported request size."""


class DeviceError(RuntimeError):
    """A valid device reply rejected an operation; the connection is intact."""
    def __init__(self, command, status):
        self.command, self.status = command, status
        super().__init__(f"{command}: {STATUS.get(status, status)}")


def frame(cmd: int, seq: int, payload: bytes = b"") -> bytes:
    body = struct.pack("<BBHI", cmd, seq & 0xFF, 0, len(payload)) + payload
    return MAGIC + body + struct.pack("<I", zlib.crc32(body))


def parse_reply(raw: bytes):
    if raw[:4] != MAGIC:
        raise ValueError("magic")
    cmd, seq, _, ln = struct.unpack("<BBHI", raw[4:12])
    body = raw[4:12 + ln]
    if zlib.crc32(body) != struct.unpack("<I", raw[12 + ln:16 + ln])[0]:
        raise ValueError("crc")
    status = struct.unpack("<i", raw[12:16])[0]
    return cmd, seq, status, raw[16:12 + ln]


class Device:
    def __init__(self, port, timeout: float = 3.0):
        """port: device path/COM name, or an already-open serial-like object."""
        if isinstance(port, str):
            self.s = open_serial(port)
        else:
            self.s = port
        self.timeout, self.seq = timeout, 0

    def _read_frame(self, deadline):
        buf = b""
        while time.time() < deadline:
            buf += self.s.read(max(1, self.s.in_waiting))
            i = buf.find(MAGIC)
            if i < 0:
                buf = buf[-3:]
                continue
            buf = buf[i:]
            if len(buf) >= 12:
                ln = struct.unpack("<I", buf[8:12])[0]
                if len(buf) >= 16 + ln:
                    return buf[:16 + ln]
        return None

    def call(self, name: str, payload: bytes = b"", retries: int = 4, timeout=None):
        cmd = CMD[name]
        if timeout is None:
            timeout = max(self.timeout, STORAGE_TIMEOUT) if name in STORAGE_COMMANDS else self.timeout
        if len(payload) > MAX_PAYLOAD:
            raise GalleryError("请求超出固件的单包大小限制")
        # Retransmit the same request identity so a lost commit ACK is replayable.
        self.seq = (self.seq + 1) & 0xFF
        request = frame(cmd, self.seq, payload)
        for _ in range(retries):
            self.s.write(request)
            deadline = time.time() + timeout
            while True:
                raw = self._read_frame(deadline)
                if raw is None:
                    break
                try:
                    rc, rs, st, data = parse_reply(raw)
                except ValueError:
                    continue
                if rc == cmd | 0x80 and rs == self.seq:
                    if st == -2 and name not in ("UP_END", "PREVIEW_END"):
                        break           # corrupted on the wire: resend
                    return st, data
        raise TimeoutError(f"{name}: no valid reply")

    def ok(self, name, payload=b"", **kw):
        st, data = self.call(name, payload, **kw)
        if st != 0:
            raise DeviceError(name, st)
        return data

    def wait_ready(self, timeout: float = 180.0, *, allow_preview: bool = False) -> dict:
        """Keep the port open while startup (including the first EPD refresh) finishes."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                info = json.loads(self.ok("INFO", retries=1,
                                          timeout=min(self.timeout, deadline - time.monotonic())))
                # Older firmware may not advertise readiness.
                if info.get("ready", True) is not False or (allow_preview and info.get("usb_preview_ready")):
                    return info
            except TimeoutError:
                pass    # USB protocol may not be available immediately after opening.
            remaining = deadline - time.monotonic()
            if remaining > 0:
                time.sleep(min(1.0, remaining))
        raise TimeoutError("等待相框就绪超时，请检查 TF 卡，并用 --info --log 查看状态")

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass

    def upload_session(self, action: int):
        """0 end, 1 begin, 2 keepalive; call only after capability negotiation."""
        return self.ok("UPLOAD_SESSION", bytes([action]))

    def set_slideshow(self, enabled: bool, interval_min: int, tap_wake: bool | None = None):
        """Persist timed deep-sleep playback; negotiate slideshow_supported first."""
        if type(enabled) is not bool or type(interval_min) is not int or not 1 <= interval_min <= 10080:
            raise ValueError("换图间隔必须是1～10080的整数分钟")
        if tap_wake is not None and type(tap_wake) is not bool:
            raise ValueError("拍击唤醒必须是布尔值")
        payload = struct.pack("<BI", enabled, interval_min)
        if tap_wake is not None:
            payload += bytes([tap_wake])
        return self.ok("SLIDESHOW", payload)

    def slideshow_selection(self) -> dict:
        """Paged, consistent full inventory (up to 300 images), not legacy LIST."""
        items, token, total, flags = [], 0, None, None
        while True:
            raw = self.ok("SLIDESHOW_SELECTION", struct.pack("<HQ", len(items), token))
            if len(raw) < 15:
                raise ValueError("无效的轮播名单响应")
            current, count, start, page, mode = struct.unpack_from("<QHHHB", raw)
            if (not current or count > 300 or start != len(items) or page > 64
                    or start + page > count or (not page and start != count)
                    or mode & ~3 or (token and (current != token or count != total or mode != flags))):
                raise ValueError("轮播名单已变化或响应无效，请刷新后重试")
            token, total, flags = current, count, mode
            off = 15
            for _ in range(page):
                if off + 2 > len(raw):
                    raise ValueError("轮播名单响应不完整")
                selected, n = raw[off:off + 2]
                off += 2
                if selected > 1 or not 1 <= n <= 63 or off + n > len(raw):
                    raise ValueError("无效的轮播图片记录")
                name = raw[off:off + n].decode("utf-8", errors="strict")
                if any(c in name for c in ("\x00", "\n", "\r", "/", "\\")):
                    raise ValueError("无效的轮播图片名称")
                items.append({"id": name, "selected": bool(selected)})
                off += n
            if off != len(raw) or len({it["id"] for it in items}) != len(items):
                raise ValueError("轮播名单含重复或多余数据")
            if len(items) == total:
                return {"token": f"{token:016x}", "custom": bool(flags & 1),
                        "fault": bool(flags & 2), "items": items}

    def set_slideshow_selection(self, snapshot: dict, names: list[str]):
        """Commit a name-selected subset against an exact inventory snapshot."""
        inventory = [it["id"] for it in snapshot["items"]]
        if (not isinstance(names, list) or any(not isinstance(n, str) for n in names)
                or len(names) != len(set(names)) or not set(names) <= set(inventory)):
            raise ValueError("轮播名单无效，请刷新后重新勾选")
        bits = bytearray((len(inventory) + 7) // 8)
        selected = set(names)
        for i, name in enumerate(inventory):
            if name in selected:
                bits[i // 8] |= 1 << (i % 8)
        return self.ok("SET_SLIDESHOW_SELECTION",
                       struct.pack("<QH", int(snapshot["token"], 16), len(inventory)) + bits)

    def list(self) -> list[str]:
        """Images on the card in display order (index.txt first, rest A-Z)."""
        return [l for l in self.ok("LIST").decode(errors="replace").splitlines() if l]

    def delete(self, name: str):
        self.ok("DELETE", name.encode())

    def set_indexed_order(self, snapshot: dict, names: list[str]):
        positions = {it["id"]: i for i, it in enumerate(snapshot["items"])}
        if not names or len(set(names)) != len(names) or not set(names) <= positions.keys():
            raise GalleryError("图库顺序含重复或未知图片，请刷新后重试")
        payload = struct.pack(f"<QH{len(names)}H", int(snapshot["token"], 16), len(positions),
                              *(positions[n] for n in names))
        self.ok("SET_ORDER_INDEX", payload)

    def set_order(self, names: list[str]):
        """Keep legacy partial orders and empty (alphabetical) resets."""
        payload = "".join(n + "\n" for n in names).encode()
        if len(payload) > MAX_PAYLOAD:
            if not json.loads(self.ok("INFO")).get("indexed_order_supported"):
                raise GalleryError("图片顺序超过旧固件的传输上限，请升级固件后再保存")
            return self.set_indexed_order(self.slideshow_selection(), names)
        for n in names:
            if not CARD_FILENAME.fullmatch(n):
                raise ValueError(f"bad name: {n!r}")
        self.ok("SET_ORDER", payload)

    def resolve_image_name(self, stem: str, display: str, info: dict) -> str:
        """Retain existing names on FAT, disambiguate lossy or case-only matches."""
        if info.get("slideshow_selection_supported"):
            names = [it["id"] for it in self.slideshow_selection()["items"]]
        else:
            names = self.list()
            if len(names) < info.get("n", 0):
                raise GalleryError("旧固件返回的图库不完整，无法检查重名，请升级固件")
        existing = {n.casefold(): n for n in names}
        base = card_name(stem)
        suffix = hashlib.blake2s(stem.encode(), digest_size=6).hexdigest()
        alternate = f"{base[:-4][:37]}-{suffix}.bin"
        # The picker stores at most 255 UTF-8 bytes. Longer names need the
        # full stem in the suffix even if the unsuffixed name is still free.
        stored_label = display.encode()[:255].decode(errors="ignore")
        choices = (base, alternate) if display == stored_label else (alternate,)
        matches = [existing[n.casefold()] for n in choices if n.casefold() in existing]
        if matches:
            # FAT ignores case. Look up the actual stored spelling, and never
            # mistake a truncated legacy LABELS response for a matching label.
            lookup = info.get("label_lookup_supported")
            labels = {} if lookup else self.labels()
            for current in matches:
                if lookup:
                    labels = self.labels(current)
                label = labels.get(current)
                if label == stored_label or (label is None and current[:-4] == stem == display and lookup):
                    return current
        if len(names) >= 300:
            raise GalleryError("图库已满（300 张），请先删除图片")
        for candidate in choices:
            if candidate.casefold() not in existing:
                return candidate
        raise GalleryError("卡上已有同名文件，无法确认图片名称，请换一个名称再发送")

    def upload_image(self, name: str, fr: bytes, display: str | None = None, progress=True) -> bool:
        """Upload an image, then its picker name label. Returns False if the
        firmware is too old for labels (image is still uploaded)."""
        self.upload(0, name, fr, progress)
        return self.upload_label(name, display or os.path.splitext(name)[0])

    def upload_label(self, name: str, display: str) -> bool:
        import hlpicker
        try:
            self.upload(2, name, hlpicker.make_label(display), progress=False)
            return True
        except RuntimeError as e:
            if "bad argument" in str(e) or "unknown command" in str(e):
                return False        # firmware < 1.2.0
            raise

    def labels(self, name: str = "") -> dict[str, str]:
        """card name -> display name (images uploaded with a label)."""
        st, data = self.call("LABELS", name.encode())
        if st == -3:
            return {}
        if st != 0:
            raise DeviceError("LABELS", st)
        out = {}
        for line in data.decode(errors="replace").splitlines():
            if "\t" in line:
                k, v = line.split("\t", 1)
                out[k] = v
        return out

    def upload(self, kind: int, name: str, blob: bytes, progress=True):
        """progress: True = stderr bar, False = silent, callable(done, total)."""
        self.ok("UP_BEGIN", struct.pack("<BII", kind, len(blob), zlib.crc32(blob)) + name.encode())
        self._send_chunks("UP_DATA", blob, progress)
        self.ok("UP_END")

    def show_preview(self, frame: bytes, progress=True):
        """Display one frame on a device that advertised usb_preview_ready."""
        if len(frame) != F.FRAME_BYTES:
            raise ValueError("invalid panel frame size")
        crc = struct.pack("<I", zlib.crc32(frame))
        self.ok("PREVIEW_BEGIN", crc)
        self._send_chunks("PREVIEW_DATA", frame, progress)
        if progress is True:
            print("图片已传输，等待墨水屏刷新…", file=sys.stderr, flush=True)
        self.ok("PREVIEW_END", crc, timeout=130, retries=2)

    def _send_chunks(self, command, blob, progress):
        t0 = time.time()
        for off in range(0, len(blob), CHUNK):
            self.ok(command, struct.pack("<I", off) + blob[off:off + CHUNK])
            if callable(progress):
                progress(min(off + CHUNK, len(blob)), len(blob))
            elif progress:
                done = min(off + CHUNK, len(blob))
                bar = int(30 * done / len(blob))
                rate = done / max(time.time() - t0, 1e-3) / 1024
                sys.stderr.write(f"\r[{'#' * bar}{'.' * (30 - bar)}] {done * 100 // len(blob):3d}% {rate:6.1f} KiB/s")
        if progress is True:
            sys.stderr.write("\n")


ESPRESSIF_VID = 0x303A


def find_ports():
    """[(device, description, likely_hueleaf)], likely ESP32 first."""
    from serial.tools import list_ports
    out = []
    for p in list_ports.comports():
        if any(k in p.device for k in ("Bluetooth", "debug-console", "wlan-debug")):
            continue        # macOS pseudo ports
        if p.device.startswith("/dev/tty.") and sys.platform == "darwin":
            continue        # macOS: use the /dev/cu.* twin (no DCD wait)
        hit = p.vid == ESPRESSIF_VID or "JTAG" in (p.description or "")
        out.append((p.device, p.description or "", hit))
    out.sort(key=lambda t: (not t[2], t[0]))
    return out


def auto_port():
    c = [d for d, _, hit in find_ports() if hit]
    return c[0] if c else None


def display_stem(path: str) -> str:
    return os.path.splitext(os.path.basename(path))[0].strip() or "img"


def card_name(display: str) -> str:
    """Legacy first-choice filename. Resolve against the card before auto-upload."""
    stem = display.strip() or "img"
    base = re.sub(r"[^A-Za-z0-9._-]+", "_", stem).strip("._")
    if not stem.isascii():
        base = (base[:40] + "-" if base else "img-") + f"{zlib.crc32(stem.encode()):08x}"[:6]
    return (base or "img")[:50] + ".bin"


def safe_name(path: str) -> str:
    return card_name(display_stem(path))


def main(argv=None):
    ap = argparse.ArgumentParser(prog="hueleaf-push", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", nargs="?")
    ap.add_argument("-p", "--port", default=os.environ.get("HUELEAF_PORT"),
                    help="serial port (e.g. /dev/ttyACM0, COM5); env HUELEAF_PORT")
    ap.add_argument("--name", help="name on card (default from file name)")
    ap.add_argument("--label", help="name shown in the on-device picker (default: file name, any language)")
    ap.add_argument("--rotate", type=int, default=0, choices=[0, 90, 180, 270], help="rotate CCW first")
    ap.add_argument("--fit", choices=["crop", "pad"], default="crop",
                    help="crop = fill panel and crop edges; pad = whole image with white border")
    ap.add_argument("--mode", choices=F.MODES, default=None,
                    help="photo = Floyd-Steinberg (default); fine = experimental multiscale search; "
                         "illustration = flat nearest colour")
    ap.add_argument("--orientation", choices=F.ORIENTATIONS, default=None,
                    help="landscape rotates 90 deg so a wide picture fills the panel (overrides --rotate)")
    ap.add_argument("--no-dither", action="store_true", help="same as --mode illustration")
    ap.add_argument("--chroma", type=float, default=F.CHROMA_W,
                    help="chroma weight (photo and fine's initial pass: source-adaptive; neutral greys stay black/white)")
    ap.add_argument("--preview", metavar="OUT.png", help="write dithered preview and exit")
    ap.add_argument("--save-bin", metavar="OUT.bin", help="write packed frame (copy to TF img/ manually)")
    ap.add_argument("--no-show", action="store_true")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--info", action="store_true")
    ap.add_argument("--log", action="store_true")
    ap.add_argument("--delete", metavar="NAME")
    ap.add_argument("--show", metavar="NAME")
    ap.add_argument("--next", action="store_true")
    ap.add_argument("--prev", action="store_true")
    ap.add_argument("--strip", choices=["on", "off"])
    ap.add_argument("--set-time", action="store_true", help="set device RTC to this PC's local time")
    ap.add_argument("--firmware", metavar="APP.bin", help="stage a matching standalone app on TF and reboot (no release installer BINs)")
    ap.add_argument("--order", nargs="*", metavar="NAME",
                    help="set display order (writes img/index.txt); no names = alphabetical")
    ap.add_argument("--ports", action="store_true", help="list serial ports and exit")
    ap.add_argument("--gui", action="store_true", help="open the desktop GUI in your browser")
    ap.add_argument("--stock", action="store_true", help="legacy v1 only: reboot once into the stock firmware")
    a = ap.parse_args(argv)
    F.CHROMA_W = a.chroma
    style = a.mode or ("illustration" if a.no_dither else "photo")
    if a.gui:
        import hueleaf_gui
        return hueleaf_gui.main(port=a.port)
    if a.ports:
        for dev, desc, hit in find_ports():
            print(f"{'*' if hit else ' '} {dev}  {desc}")
        return 0

    if a.image and (a.preview or a.save_bin):
        ids, fr = F.convert(a.image, a.rotate, a.fit, style=style, orientation=a.orientation)
        if a.preview:
            F.render_frame(fr).save(a.preview)
            print(f"preview -> {a.preview}")
        if a.save_bin:
            open(a.save_bin, "wb").write(fr)
            print(f"frame -> {a.save_bin} ({len(fr)} bytes)")
        return 0
    if a.firmware:
        with open(a.firmware, "rb") as file:
            blob = file.read()
        if blob[:1] != b"\xe9" or blob[32:36] != b"\x32\x54\xcd\xab":
            sys.exit("TF 升级需要独立应用镜像。请用 USB 安装器安装 Release 的完整 BIN。")
    a.port = a.port or auto_port()
    if not a.port:
        ap.error("no HueLeaf found; pass --port (or set HUELEAF_PORT); see --ports")
    d = Device(a.port)
    if a.image:
        _, fr = F.convert(a.image, a.rotate, a.fit, style=style, orientation=a.orientation)
        info = d.wait_ready(allow_preview=True)
        if info.get("usb_preview_ready"):
            if a.no_show:
                ap.exit(1, "仅保存图片需要插入 TF 卡。\n")
            d.show_preview(fr)
            print("已通过 USB 显示图片")
        else:
            stem = display_stem(a.image)
            display = a.label or stem
            try:
                name = a.name or d.resolve_image_name(stem, display, info)
            except GalleryError as e:
                ap.exit(1, f"{e}\n")
            if not name.endswith(".bin"):
                name += ".bin"
            if not CARD_FILENAME.fullmatch(name):
                ap.exit(1, "卡上文件名无效，请使用不超过 55 字符的英文、数字、点、连字符或下划线作为文件名。\n")
            if not d.upload_image(name, fr, display):
                print("note: firmware < 1.2.0, no picker label uploaded")
            print(f"uploaded {name}")
            if not a.no_show:
                d.ok("SHOW", name.encode())
    if a.firmware:
        d.upload(1, "firmware.bin", blob)
        d.ok("REBOOT")
        print("firmware staged; device rebooting to apply")
    if a.set_time:
        print("等待相框就绪后同步电脑时间（启动刷新可能需要约 30 秒）…", flush=True)
        try:
            d.wait_ready()
            n = datetime.datetime.now()
            d.ok("SET_TIME", struct.pack("<HBBBBB", n.year, n.month, n.day, n.hour, n.minute, n.second))
        except (TimeoutError, RuntimeError, OSError) as e:
            ap.exit(1, f"校时失败：{e}\n")
        print(f"已同步电脑本地时间：{n:%Y-%m-%d %H:%M:%S}；屏幕时间随下次图片刷新更新")
    if a.strip:
        d.ok("STRIP", bytes([a.strip == "on"]))
    if a.delete:
        d.ok("DELETE", a.delete.encode())
    if a.show:
        d.ok("SHOW", a.show.encode())
    if a.next or a.prev:
        d.ok("NAV", struct.pack("<b", 1 if a.next else -1))
    if a.order is not None:
        try:
            d.set_order(a.order)
        except GalleryError as e:
            ap.exit(1, f"{e}\n")
    if a.list:
        print(d.ok("LIST").decode(errors="replace"), end="")
    if a.info:
        print(json.dumps(json.loads(d.ok("INFO")), indent=2, ensure_ascii=False))
    if a.log:
        print(d.ok("LOG").decode(errors="replace"))
    if a.stock:
        d.ok("BOOT_STOCK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
