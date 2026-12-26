import { $, api, msg, NOPORT } from "./ui.js";

// Silent uploads and the explicit batch-session finish action.
export function createUpload({device, editor, refresh, syncControls}) {
    function render() {
        const {ready, previewReady, batchActive, connected, info: deviceInfo, busy} = device;
        const sending = device.operation === "send", finishing = device.operation === "finish";
        $("sessionnotice").hidden = !batchActive;
        $("uploadstate").textContent = sending
            ? "正在发送"
            : finishing
              ? "正在结束传图"
              : batchActive
                ? "传图会话中"
                : editor.image.frameId
                  ? "可发送"
                  : "待选择图片";
        $("send").disabled = !editor.image.frameId || busy || device.unavailable || !(previewReady || (ready && deviceInfo.upload_no_refresh));
        $("send").textContent = previewReady ? "发送并显示" : "发送到相框";
        $("name-field").hidden = !!previewReady;
        $("finish").hidden = !!previewReady;
        $("finish").disabled = busy || !batchActive || !ready;

        $("uploadhint").textContent =
            previewReady ? "无 TF 卡时，图片通过 USB 直接显示，拔掉 USB 后墨水屏会保留画面。"
            : connected && deviceInfo && !deviceInfo.upload_no_refresh
                ? "设备固件不支持静默上传，请先升级到 1.4.0 或更新版本"
                : batchActive
                  ? "图片已逐张保存，可继续发送。全部完成后点「结束传图」，恢复按键、图库操作和相框设置，画面保持原样。"
                  : "可逐张连续发送；全部完成后点「结束传图」，恢复相框按键，画面保持原样。";
        if (
            !previewReady && connected &&
            deviceInfo &&
            deviceInfo.upload_no_refresh &&
            !deviceInfo.upload_session_supported
        )
            $("uploadhint").textContent += " 当前固件缺少整批按键保护，升级到 1.5.0 后可用。";
    }

    $("send").onclick = async () => {
        const port = $("port").value,
            bar = $("bar");
        if (!port) return msg(NOPORT);
        if ($("send").disabled || !device.begin("send")) return;
        const preview = device.previewReady;
        msg("");
        bar.classList.remove("failed");
        bar.value = 0;
        $("pct").textContent = "连接中…";
        try {
            const { job } = await api("/api/send", {
                id: editor.image.frameId,
                name: $("name").value,
                port,
                show: false,
                preview
            });
            if (!preview) device.batchActive = true;
            syncControls();
            for (;;) {
                const j = await api("/api/job?id=" + job);
                bar.value = j.done / j.total;
                $("pct").textContent =
                    j.done === j.total ? (preview ? "校验并刷新屏幕中…" : "校验并保存中…") : Math.floor((100 * j.done) / j.total) + "%";
                if (j.state === "ok") {
                    $("pct").textContent = preview ? "✓ 已显示，可继续发送下一张" : "✓ 已保存，可继续发送下一张";
                    break;
                }
                if (j.state === "error") throw new Error(j.error);
                await new Promise((r) => setTimeout(r, 250));
            }
        } catch (e) {
            bar.classList.add("failed");
            bar.value = 0;
            $("pct").textContent = "✗ 发送失败";
            msg(e.message);
        } finally {
            device.end();
            await refresh();
        }
    };
    $("finish").onclick = async () => {
        if ($("finish").disabled || !device.begin("finish")) return;
        msg("");
        try {
            await api("/api/session", { port: $("port").value, action: 0 });
            device.closeSession();
            $("pct").textContent = "✓ 传图已结束，画面保持原样";
            setTimeout(refresh, 1000);
        } catch (e) {
            msg("结束传图未确认，请重试。" + e.message);
        } finally {
            device.end();
        }
    };
    async function keepalive() {
        if (!device.connected || !device.batchActive || !device.info?.upload_session_supported) return;
        if (!device.begin("keepalive")) return;
        try {
            const j = await api("/api/session", { port: $("port").value, action: 2 });
            if (!j.active) {
                device.closeSession();
                msg("传图会话已结束；下一次发送会重新开始。", "info");
            }
        } catch (e) {
            device.batchActive = false;
            device.connected = false;
            device.info = null;
            msg("连接中断，请重新检测。相框会在停止传输后最多两分钟恢复按键。" + e.message);
        } finally {
            device.end();
        }
    }
    setInterval(keepalive, 10000);
    return { render, keepalive };
}
