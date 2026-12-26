"""Gallery inventory, slideshow validation and verified device writes."""
import json
import re

import hueleaf_push as P
from gui_errors import SettingsVerificationError, UpgradeRequired, friendly_error


def display_name(card_name: str) -> str:
    return card_name[:-4] if card_name.lower().endswith(".bin") else card_name


def inventory(d):
    info = json.loads(d.ok("INFO"))
    if info.get("slideshow_selection_supported"):
        selection = d.slideshow_selection()
        labels = d.labels()
        return {"connected": True, "selection": {k: selection[k] for k in ("token", "custom", "fault")},
                "items": [{**it, "label": labels.get(it["id"]) or display_name(it["id"])}
                          for it in selection["items"]]}
    names, labels = d.list(), d.labels()
    return {"connected": True, "items": [{"id": n, "label": labels.get(n) or display_name(n)} for n in names]}


def valid_settings(setting):
    return (isinstance(setting, dict) and type(setting.get("enabled")) is bool
            and type(setting.get("interval_min")) is int and 1 <= setting["interval_min"] <= 10080
            and ("tap_wake" not in setting or type(setting["tap_wake"]) is bool))


def valid_token(token):
    return isinstance(token, str) and bool(re.fullmatch(r"[0-9a-f]{16}", token))


def valid_names(names):
    return (isinstance(names, list) and len(names) <= 300
            and all(isinstance(n, str) for n in names) and len(set(names)) == len(names))


def valid_plan(body):
    if not set(body) & {"order", "names", "settings"}:
        return False
    for key in ("order", "names"):
        if key in body:
            if not valid_names(body[key]):
                return False
            if any(not n or len(n.encode()) >= 64 or any(c in n for c in "/\\\n\r\0") for n in body[key]):
                return False
    if "names" in body or body.get("token") is not None:
        if not valid_token(body.get("token")):
            return False
    return "settings" not in body or valid_settings(body["settings"])


def save_selection(d, body):
    info = json.loads(d.ok("INFO"))
    if not info.get("slideshow_selection_supported"):
        raise UpgradeRequired("设备固件尚不支持指定轮播图片，请升级固件")
    snapshot = d.slideshow_selection()
    if snapshot["token"] != body["token"]:
        raise P.DeviceError("SET_SLIDESHOW_SELECTION", -9)
    if not set(body["names"]) <= {it["id"] for it in snapshot["items"]}:
        raise P.DeviceError("SET_SLIDESHOW_SELECTION", -5)
    d.set_slideshow_selection(snapshot, body["names"])
    return d.slideshow_selection()


def set_slideshow(d, body, info=None):
    if info is None:
        info = json.loads(d.ok("INFO"))
    if not info.get("slideshow_supported"):
        raise UpgradeRequired("设备固件尚不支持定时深睡轮播，请升级固件")
    if "tap_wake" in body and not info.get("tap_wake_supported"):
        raise UpgradeRequired("设备固件尚不支持拍击唤醒，请升级固件")
    d.set_slideshow(body["enabled"], body["interval_min"], body.get("tap_wake"))
    saved = json.loads(d.ok("INFO"))
    expected = {"slideshow_enabled": body["enabled"],
                "slideshow_interval_min": body["interval_min"]}
    if "tap_wake" in body:
        expected["tap_wake"] = body["tap_wake"]
    if any(type(saved.get(key)) is not type(value) or saved[key] != value
           for key, value in expected.items()):
        raise SettingsVerificationError("设备读回的定时设置与提交值不一致，未确认保存成功；请重新读取设备状态后重试")
    return saved


def save_slideshow_plan(d, body):
    """Compose existing commands; report confirmed steps, never imply atomicity."""
    result = {"ok": False, "confirmed": [], "failed": None}

    def read_settings():
        result["info"] = json.loads(d.ok("INFO"))

    def read_inventory():
        if result["info"].get("slideshow_selection_supported"):
            result["selection"] = d.slideshow_selection()
            result["order"] = [it["id"] for it in result["selection"]["items"]]
        else:
            result["order"] = d.list()

    stage = "read"
    try:
        read_settings()
        read_inventory()
        if "order" in body or "names" in body:
            if "selection" in result and result["selection"]["token"] != body.get("token"):
                raise SettingsVerificationError("图库已变化，请重新核对后保存；本次尚未写入")
            if "order" in body and set(body["order"]) != set(result["order"]):
                raise SettingsVerificationError("图库已变化，请重新核对后保存；本次尚未写入")
            if "names" in body and ("selection" not in result or not set(body["names"]) <= set(result["order"])):
                raise SettingsVerificationError("轮播名单与当前图库不匹配")
        if "order" in body:
            stage = "order"
            if body["order"] and result["info"].get("indexed_order_supported"):
                d.set_indexed_order(result["selection"], body["order"])
            else:
                d.set_order(body["order"])
            read_inventory()  # Reordering changes the selection snapshot token.
            if result["order"] != body["order"]:
                raise SettingsVerificationError("图片顺序读回不一致")
            result["confirmed"].append(stage)
        if "names" in body:
            stage = "selection"
            d.set_slideshow_selection(result["selection"], body["names"])
            read_inventory()
            actual = {it["id"] for it in result["selection"]["items"] if it["selected"]}
            if actual != set(body["names"]) or result["selection"].get("fault"):
                raise SettingsVerificationError("轮播名单读回不一致")
            result["confirmed"].append(stage)
        if "settings" in body:
            stage = "settings"
            result["info"] = set_slideshow(d, body["settings"], result["info"])
            result["confirmed"].append(stage)
        result["ok"] = True
    except Exception as e:
        result["failed"], result["error"] = stage, friendly_error(e)
    # Never return a pre-write snapshot as the actual state after an uncertain ACK.
    for key in ("info", "selection", "order"):
        result.pop(key, None)
    try:
        read_settings()
        read_inventory()
    except Exception as e:
        result["ok"], result["failed"], result["error"] = False, "read", friendly_error(e)
        result["state_unknown"] = True
        for key in ("info", "selection", "order"):
            result.pop(key, None)
    return result
