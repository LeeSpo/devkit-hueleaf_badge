"""Convert an image once and keep a bounded set of sendable frames."""
from __future__ import annotations

import base64
import io
import threading
import uuid

from PIL import Image, ImageOps

import hlformat as F
import hueleaf_push as P

_frames: dict[str, tuple[str, bytes]] = {}     # id -> (suggested name, frame)
_cache_lock = threading.Lock()
MAX_FRAMES = 50


def get_frame(fid: str) -> tuple[str, bytes]:
    with _cache_lock:
        if fid not in _frames:
            raise KeyError("convert first")
        return _frames[fid]


def _png_data_url(img: Image.Image) -> str:
    b = io.BytesIO()
    img.save(b, "PNG")
    return "data:image/png;base64," + base64.b64encode(b.getvalue()).decode()


def convert(data_url: str, filename: str, mode: str, fit: str, orientation: str,
            place: dict | None = None, *, include_fitted: bool = True) -> dict:
    raw = base64.b64decode(data_url.split(",", 1)[-1])
    img = Image.open(io.BytesIO(raw))
    img.load()
    rot = int(place.get("rotate", 0)) % 360 if place else F.orientation_rotate(img, orientation)
    fitted = F.fit_panel(img, rot, fit, place)
    ids, fr = F.encode_panel(fitted, mode)
    fid = uuid.uuid4().hex
    name = P.display_stem(filename or "img")
    with _cache_lock:
        _frames[fid] = (name, fr)
        if len(_frames) > MAX_FRAMES:
            _frames.pop(next(iter(_frames)))
    w, h = ImageOps.exif_transpose(img).size
    if rot % 180:
        w, h = h, w
    if place:
        x, y, bw, bh = F.placement_box((w, h), float(place["scale"]), float(place["ox"]), float(place["oy"]))
        vis = max(0, min(x + bw, F.WIDTH) - max(x, 0)) * max(0, min(y + bh, F.HEIGHT) - max(y, 0))
        cov = vis / (F.WIDTH * F.HEIGHT)
    elif fit == "pad":
        rw, rh = F.WIDTH / w, F.HEIGHT / h
        cov = min(rw, rh) / max(rw, rh)     # share of the panel covered by the picture
    else:
        cov = 1.0
    result = {"id": fid, "name": name, "coverage": round(cov, 3),
              "preview": _png_data_url(F.preview(ids))}
    if include_fitted:
        result["fitted"] = _png_data_url(fitted)
    return result
