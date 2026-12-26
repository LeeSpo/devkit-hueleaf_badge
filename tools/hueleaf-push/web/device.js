import { $, api, msg } from "./ui.js";

// One exclusive operation per device. Reads issued before a write become stale.
export function createDevice(syncControls) {
    const device = {
        connected: false,
        info: null,
        batchActive: false,
        generation: 0,
        operation: null,
        get busy() { return this.operation !== null; },
        get ready() { return this.connected && !!this.info && this.info.ready !== false; },
        get previewReady() { return this.connected && this.info?.usb_preview_ready === true; },
        get unavailable() {
            return ["starting", "refreshing", "maintenance", "fault", "sleeping"].includes(this.info?.state);
        },
        get locked() { return this.busy || this.batchActive || this.unavailable; },
        begin(operation) {
            if (this.busy) return false;
            this.generation++;
            this.operation = operation;
            syncControls();
            return true;
        },
        end() {
            this.operation = null;
            syncControls();
        },
        closeSession() {
            this.batchActive = false;
            if (this.info) {
                this.info.upload_session_active = false;
                if (this.info.state === "uploading") this.info.state = "idle";
            }
        },
        render
    };

    function render() {
        const { ready, info: deviceInfo, connected, busy, batchActive } = device;
        const changingDisplay = device.operation === "display";
        const i = deviceInfo;
        if (connected && i) {
            $("dev").textContent =
                `固件 ${i.fw} · 电量 ${i.battery < 0 ? "—" : i.battery + "%"} · ${i.tf === false ? "无 TF 卡" : "剩余 " + (i.storage_cache_valid === false ? "读取中…" : Math.round(i.free_kb / 1024) + " MB")}${i.state ? " · " + ({ starting: "启动中", idle: "空闲", refreshing: "刷屏中", uploading: "传图中", maintenance: "维护中", fault: "存储故障" }[i.state] || i.state) : ""}`;
        } else $("dev").textContent = "";
        $("save-remote-pin").disabled = busy || batchActive || !connected;
        $("remote-pin").disabled = busy || batchActive || !connected;
        const stripKnown = ready && typeof deviceInfo.strip === "boolean",
            fullimage = $("fullimage");
        fullimage.disabled = device.locked || !stripKnown;
        if (!changingDisplay) {
            fullimage.checked = !!stripKnown && !deviceInfo.strip;
            fullimage.indeterminate = !stripKnown;
        }
        $("displaystatus").textContent = changingDisplay
            ? "正在设置，请等待相框刷新…"
            : !connected
              ? "连接相框后可设置"
              : !ready
                ? "设备尚未就绪"
                : !stripKnown
                  ? "设备未提供状态栏设置"
                  : deviceInfo.strip
                    ? "当前显示底部状态栏"
                    : "纯图片显示已启用";
        $("port").disabled = busy || batchActive;
        $("rescan").disabled = busy;
        $("refresh").disabled = busy;
    }

    $("save-remote-pin").onclick = async () => {
        if ($("save-remote-pin").disabled) return;
        const pin = $("remote-pin").value;
        if (!/^[0-9]{4}$/.test(pin)) { $("remote-pin-status").textContent = "请输入恰好 4 位数字。"; return; }
        if (!confirm("设置 PIN 会替换设备原有随机密钥，使旧手机凭据失效。4 位 PIN 可被离线穷举；确认继续？")) return;
        if (!device.begin("pin")) return;
        $("remote-pin-status").textContent = "正在通过 USB 写入…";
        try {
            await api("/api/remote-pin", {port: $("port").value, pin});
            $("remote-pin").value = "";
            $("remote-pin-status").textContent = "已保存。请重启相框后，在手机输入相同 PIN。";
        } catch (e) {
            $("remote-pin-status").textContent = e.message;
        } finally {
            device.end();
        }
    };

    $("fullimage").onchange = async () => {
        if ($("fullimage").disabled || !device.begin("display")) return;
        const port = $("port").value, on = !$("fullimage").checked;
        msg("");
        try {
            await api("/api/strip", { port, on });
            device.info = { ...device.info, strip: on };
        } catch (e) {
            msg(e.message);
            // A failed ACK may still mean the setting was applied.
            try {
                device.info = await api("/api/info?port=" + encodeURIComponent(port));
                device.connected = true;
            } catch {
                device.connected = false;
                device.info = null;
            }
        } finally {
            device.end();
        }
    };
    return device;
}
