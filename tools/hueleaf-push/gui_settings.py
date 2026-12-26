"""Local calibration and per-image placement preferences."""
from __future__ import annotations

import json
import os
import threading

SETTINGS_PATH = os.environ.get("HUELEAF_SETTINGS") or os.path.join(os.path.expanduser("~"), ".hueleaf", "settings.json")
_settings_lock = threading.Lock()
MAX_PLACEMENTS = 500


def load_settings(path: str | None = None) -> dict:
    try:
        with open(path or SETTINGS_PATH, encoding="utf-8") as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


def save_settings(patch: dict, path: str | None = None) -> dict:
    """Merge patch into the settings file. 'placements' entries merge by key
    (value None deletes); oldest entries are dropped beyond MAX_PLACEMENTS."""
    path = path or SETTINGS_PATH
    with _settings_lock:
        d = load_settings(path)
        for k, v in patch.items():
            if k == "placements" and isinstance(v, dict):
                pl = d.get("placements") or {}
                for pk, pv in v.items():
                    pl.pop(pk, None)
                    if pv is not None:
                        pl[pk] = pv
                while len(pl) > MAX_PLACEMENTS:
                    pl.pop(next(iter(pl)))
                d["placements"] = pl
            else:
                d[k] = v
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(d, f, ensure_ascii=False)
        os.replace(tmp, path)
        return d
