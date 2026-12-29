import base64
import io
from PIL import Image, ImageDraw
import pytest
import hlformat as F
import hueleaf_push as P
import gui_images
import gui_devices
from fake_hueleaf import FakeHueLeaf

FINE = pytest.param("fine", marks=pytest.mark.fine_frame)


@pytest.mark.parametrize("data", [b"", b"\xff" * 128, b"\xe9" + bytes(191)])
def test_tf_update_rejects_non_app_before_opening_port(tmp_path, data, monkeypatch):
    path = tmp_path / "firmware.bin"
    path.write_bytes(data)
    monkeypatch.setattr(P, "Device", lambda port: pytest.fail("wrong BIN reached serial port"))
    with pytest.raises(SystemExit, match="独立应用镜像"):
        P.main(["--port", "fixture", "--firmware", str(path)])


def gradient():
    img = Image.new("RGB", (600, 900))
    d = ImageDraw.Draw(img)
    for y in range(900):
        d.line([(0, y), (599, y)], fill=(y * 255 // 899, 120, 255 - y * 255 // 899))
    return img


@pytest.fixture(scope="module")
def photo_gradient():
    return F.convert(gradient(), style="photo")


def test_illustration_is_flat_and_photo_dithers(photo_gradient):
    img = Image.new("RGB", (480, 720), (0xC6, 0x3B, 0x35))
    ImageDraw.Draw(img).rectangle([100, 100, 300, 500], fill=(0x31, 0x5E, 0xAE))
    ids, _ = F.convert(img, style="illustration")
    assert ids[0] == 3 and ids[300 * 480 + 200] == 5 and set(ids) == {3, 5}
    flat, _ = F.convert(gradient(), style="illustration")
    dith, _ = photo_gradient
    changes = lambda a: sum(a[i] != a[i + 1] for i in range(0, len(a) - 1))
    assert changes(dith) > 5 * changes(flat)      # dithering -> many more transitions


def test_preview_uses_only_panel_palette_and_matches_frame(photo_gradient):
    ids, fr = photo_gradient
    png = F.render_frame(fr)
    assert png.size == (480, 720)
    assert {c for _, c in png.getcolors(10)} <= {rgb for _, rgb in F.PALETTE}
    assert png.tobytes() == bytes(c for i in ids for c in F.INK_RGB[i])


def assert_grey_preview(preview, frame):
    assert preview.size == (480, 720)
    assert preview.tobytes() == F.render_frame(frame).tobytes()
    ids = F.unpack(frame)
    # Ink coverage averages reflected light. Mid-grey in sRGB needs about 24% white.
    assert set(ids) == {0, 1} and 0.22 < ids.count(1) / len(ids) < 0.25


@pytest.mark.parametrize("style", ["photo", FINE])
def test_gui_placement_preview_matches_stored_frame(monkeypatch, style):
    import hueleaf_gui as G
    monkeypatch.setattr(gui_images, "_frames", {})
    image = io.BytesIO()
    Image.new("RGB", (120, 180), (128, 128, 128)).save(image, "PNG")
    result = G.convert("data:image/png;base64," + base64.b64encode(image.getvalue()).decode(),
                       "grey.png", style, "crop", "portrait",
                       place={"rotate": 0, "scale": 4, "ox": 0, "oy": 0})
    _, frame = gui_images._frames[result["id"]]
    preview = Image.open(io.BytesIO(base64.b64decode(result["preview"].split(",", 1)[1])))
    assert_grey_preview(preview, frame)


@pytest.mark.parametrize("style", ["photo", FINE])
def test_cli_preview_and_binary_match(tmp_path, monkeypatch, style):
    source, preview, binary = (tmp_path / name for name in ("grey.png", "preview.png", "frame.bin"))
    Image.new("RGB", (120, 180), (128, 128, 128)).save(source)
    monkeypatch.setattr(F, "CHROMA_W", F.CHROMA_W)
    assert P.main([str(source), "--mode", style, "--chroma", "18",
                   "--preview", str(preview), "--save-bin", str(binary)]) == 0
    frame = binary.read_bytes()
    assert len(frame) == 172800 and F.CHROMA_W == 18
    with Image.open(preview) as image:
        assert_grey_preview(image, frame)


def test_pack_unpack_roundtrip_random():
    import random
    rnd = random.Random(1)
    inks = sorted(F.VALID_INKS)
    ids = [rnd.choice(inks) for _ in range(F.WIDTH * F.HEIGHT)]
    assert F.unpack(F.pack(ids)) == ids


def test_orientation_and_fit():
    wide = Image.new("RGB", (1200, 800), (0, 0, 0))
    ImageDraw.Draw(wide).rectangle([0, 0, 50, 799], fill=(0xF4, 0xF3, 0xE8))  # white left edge
    assert F.orientation_rotate(wide, "auto") == 270
    assert F.orientation_rotate(wide, "portrait") == 0
    ids, _ = F.convert(wide, style="illustration", orientation="landscape", mode="pad")
    # landscape: image left edge -> panel top (rotated 90 deg clockwise), no border along the long side
    assert ids[5 * 480 + 240] == 1 and ids[700 * 480 + 240] == 0
    # pad of a 3:2 picture in a 2:3 panel without rotation -> white borders top/bottom
    ids, _ = F.convert(Image.new("RGB", (1200, 800), (0, 0, 0)), style="illustration", mode="pad")
    assert ids[5 * 480 + 240] == 1 and ids[360 * 480 + 240] == 0
    ids, _ = F.convert(Image.new("RGB", (1200, 800), (0, 0, 0)), style="illustration", mode="crop")
    assert set(ids) == {0}


def test_protocol_list_delete_order_upload():
    fake = FakeHueLeaf(["a.bin", "b.bin", "c.bin"], corrupt_first=True)
    d = P.Device(fake, timeout=0.5)
    assert d.list() == ["a.bin", "b.bin", "c.bin"]       # survives one CRC-error resend
    d.set_order(["c.bin", "a.bin"])
    assert fake.index == ["c.bin", "a.bin"] and d.list() == ["c.bin", "a.bin", "b.bin"]
    d.delete("a.bin")
    assert d.list() == ["c.bin", "b.bin"]
    try:
        d.delete("nope.bin")
        raise AssertionError
    except RuntimeError as e:
        assert "not found" in str(e)
    _, fr = F.convert(gradient(), style="illustration")
    seen = []
    d.upload(0, "new.bin", fr, progress=lambda done, total: seen.append(done))
    assert fake.files["new.bin"] == fr and seen[-1] == len(fr)
    d.set_order([])
    assert fake.index is None
    for bad in ["../x.bin", "x.png", ".hidden.bin"]:
        try:
            d.set_order([bad])
            raise AssertionError(bad)
        except ValueError:
            pass


@pytest.mark.parametrize("style", ["illustration", FINE])
def test_gui_server_convert_and_device_endpoints(gui_http, connect_fake, style):
    fake = connect_fake(FakeHueLeaf(["a.bin", "b.bin"], fw="1.4.0"))
    assert b"HueLeaf" in gui_http.fetch("/")[2]
    b = io.BytesIO(); gradient().save(b, "PNG")
    r = gui_http.call("/api/convert", {"image": "data:image/png;base64," + base64.b64encode(b.getvalue()).decode(),
                              "filename": "海边 My Photo.png", "mode": style, "fit": "pad",
                              "orientation": "landscape"})
    assert r["name"] == "海边 My Photo" and r["coverage"] < 0.75 and r["preview"].startswith("data:image/png")
    assert r["fitted"].startswith("data:image/png")  # default response for older clients
    CARD = P.card_name("海边 My Photo")
    job = gui_http.call("/api/send", {"id": r["id"], "port": "FAKE"})["job"]
    j = gui_http.wait_job(job)
    assert j["state"] == "ok", j
    assert P.CMD["SHOW"] not in fake.commands and P.CMD["REBOOT"] not in fake.commands
    preview = Image.open(io.BytesIO(base64.b64decode(r["preview"].split(",", 1)[1])))
    assert preview.tobytes() == F.render_frame(fake.files[CARD]).tobytes()
    assert CARD.startswith("My_Photo-") and CARD.endswith(".bin")
    lst = gui_http.call("/api/list?port=FAKE")
    assert lst["connected"] and [i["id"] for i in lst["items"]] == [CARD, "a.bin", "b.bin"]
    assert [i["label"] for i in lst["items"]] == ["海边 My Photo", "a", "b"]
    assert gui_http.call("/api/list?port=") == {"connected": False, "items": []}
    gui_http.call("/api/order", {"port": "FAKE", "names": ["b.bin", "a.bin"]})
    gui_http.call("/api/delete", {"port": "FAKE", "name": "a.bin"})
    assert [i["id"] for i in gui_http.call("/api/list?port=FAKE")["items"]] == ["b.bin", CARD]
    fake.files.clear()
    assert gui_http.call("/api/list?port=FAKE") == {"connected": True, "items": []}


@pytest.mark.parametrize("placement", [None, dict(rotate=0, scale=8, ox=0, oy=0)])
def test_gui_previews_do_one_fit_and_one_encode(monkeypatch, placement):
    import hueleaf_gui as G
    from unittest.mock import Mock
    fit = "place_image" if placement else "fit_image"
    fit_fn = Mock(wraps=getattr(F, fit))
    encode = Mock(wraps=gui_images._png_data_url)
    monkeypatch.setattr(F, fit, fit_fn)
    monkeypatch.setattr(gui_images, "_png_data_url", encode)
    monkeypatch.setattr(F, "unpack", lambda _: pytest.fail("reuse the existing ink ids"))
    result = G.convert("data:,"+base64.b64encode(_png()).decode(), "x.png", "illustration",
                       "crop", "portrait", placement, include_fitted=False)
    assert result["preview"].startswith("data:image/png") and "fitted" not in result
    assert fit_fn.call_count == encode.call_count == 1


def test_send_failure_is_plain_chinese(gui_http, monkeypatch, capsys):
    import hueleaf_gui as G, serial
    def boom(port):
        raise serial.SerialException("[Errno 13] could not open port /dev/ttyS0: Permission denied")
    monkeypatch.setattr(gui_devices, "device", boom)
    gui_images._frames["frame"] = ("photo", b"\x55" * F.FRAME_BYTES)
    job = G.start_send("frame", "", "/dev/ttyS0", True)
    result = gui_http.wait_job(job)
    assert result["state"] == "error"
    assert result["error"] == "连不上设备：没插好或没权限（也可能被其他程序占用）"
    assert "Traceback" in capsys.readouterr().err       # details in terminal only


def _png():
    b = io.BytesIO(); Image.new("RGB", (60, 90), (200, 50, 50)).save(b, "PNG"); return b.getvalue()


def test_error_mapping():
    import hueleaf_gui as G
    assert G.friendly_error(TimeoutError("LIST: no valid reply")).startswith("设备没有响应")
    assert G.friendly_error(RuntimeError("UP_END: crc/verify mismatch")).startswith("传输校验失败")
    assert G.friendly_error(OSError(16, "Resource busy")).startswith("连不上设备")
    assert G.friendly_error(FileNotFoundError("COM7")).startswith("连不上设备")
    assert G.friendly_error(RuntimeError("SET_ORDER: unknown command")).startswith("设备固件太旧")
    assert "Error" not in G.friendly_error(ZeroDivisionError("x"))


def test_port_preselection_only_hueleaf(monkeypatch):
    import hueleaf_gui as G
    monkeypatch.setattr(G, "DEFAULT_PORT", None)
    assert G.default_port([("/dev/ttyS0", "n/a", False), ("COM3", "Bluetooth", False)]) is None
    assert G.default_port([("/dev/ttyS0", "", False), ("/dev/cu.usbmodemTEST", "USB JTAG", True)]) == "/dev/cu.usbmodemTEST"
    monkeypatch.setattr(G, "DEFAULT_PORT", "COM9")
    assert G.default_port([]) == "COM9"


def test_card_names_unique_for_cjk():
    a, b = P.card_name("海边日落"), P.card_name("山间晨雾")
    assert a != b and a.isascii() and a.endswith(".bin")
    assert P.card_name("My Photo") == "My_Photo.bin" and P.safe_name("dir/My Photo.png") == "My_Photo.bin"


def test_label_roundtrip_and_ellipsis():
    import hlpicker as K
    name, w, h, data = K.parse_label(K.make_label("海边日落 2024"))
    assert name == "海边日落 2024" and h == K.LABEL_H and 20 < w <= K.LABEL_W
    long = "很长的名字" * 30
    name, w, h, _ = K.parse_label(K.make_label(long))
    assert long.startswith(name) and len(name.encode()) <= 255 and w <= K.LABEL_W   # ellipsis-truncated
    assert len(K.make_label(long)) <= K.LABEL_MAX_BYTES <= 4096


def test_picker_page_is_black_white_with_inverted_cursor():
    import hlpicker as K
    labels = [K.make_label(f"图片 {i}") for i in range(30)]
    im = K.render_page(labels, cursor=17)               # page 2, row 4
    assert {c for _, c in im.getcolors(10)} <= {F.INK_RGB[0], F.INK_RGB[1]}
    y = K.PK_Y0 + 3 * K.PK_ROW_H + 1
    row = [im.getpixel((x, y)) for x in range(F.WIDTH)]
    assert row.count(F.INK_RGB[0]) > 0.9 * F.WIDTH      # selected row = black bar
    y2 = K.PK_Y0 + 4 * K.PK_ROW_H + 1
    assert [im.getpixel((x, y2)) for x in range(F.WIDTH)].count(F.INK_RGB[1]) > 0.9 * F.WIDTH


def test_labels_upload_delete_and_old_firmware():
    fake = FakeHueLeaf(["a.bin"])
    d = P.Device(fake, timeout=0.5)
    _, fr = F.convert(Image.new("RGB", (480, 720), (255, 255, 255)), style="illustration")
    assert d.upload_image(P.card_name("日落"), fr, "日落", progress=False)
    assert d.labels() == {P.card_name("日落"): "日落"}
    d.delete(P.card_name("日落"))
    assert d.labels() == {}
    old = FakeHueLeaf([], fw="1.1.0")
    d = P.Device(old, timeout=0.5)
    assert d.upload_image("x.bin", fr, "x", progress=False) is False and "x.bin" in old.files
    assert d.labels() == {}
