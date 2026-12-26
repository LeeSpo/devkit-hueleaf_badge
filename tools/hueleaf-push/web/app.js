import { $, api, msg, NOPORT } from "./ui.js";
import { createDevice } from "./device.js";
import { createEditor } from "./editor.js";
import { createGallery } from "./gallery.js";
import { createUpload } from "./upload.js";

const device = createDevice(syncControls);
const editor = createEditor(syncControls);
const gallery = createGallery({device, syncControls, refresh, pollPlayback});
const upload = createUpload({device, editor, syncControls, refresh});

function syncControls() {
    device.render();
    upload.render();
    gallery.render();
}

const views = ["upload", "library", "display"];
function showView(view, focus = false) {
    if (!views.includes(view)) return;
    for (const name of views) {
        const active = name === view,
            tab = $("tab-" + name);
        $("view-" + name).hidden = !active;
        tab.setAttribute("aria-selected", String(active));
        tab.tabIndex = active ? 0 : -1;
    }
    if (focus) $("tab-" + view).focus();
    if (view === "upload") editor.layout();
}
for (const [index, view] of views.entries()) {
    const tab = $("tab-" + view);
    tab.onclick = () => showView(view);
    tab.onkeydown = (e) => {
        let next;
        if (e.key === "ArrowRight") next = (index + 1) % views.length;
        else if (e.key === "ArrowLeft") next = (index + views.length - 1) % views.length;
        else if (e.key === "Home") next = 0;
        else if (e.key === "End") next = views.length - 1;
        else return;
        e.preventDefault();
        showView(views[next], true);
    };
}
$("returnupload").onclick = () => showView("upload", true);

let selectedPort = "";
let lastPorts = "";
let portRequest = 0;
async function ports(manual) {
    const request = ++portRequest;
    let j;
    try {
        j = await api("/api/ports");
    } catch (e) {
        return;
    }
    if (request !== portRequest || device.busy || device.batchActive) return j;
    const key = JSON.stringify(j.ports);
    const s = $("port");
    const had = s.value;
    const changed = key !== lastPorts;
    if (changed || manual) {
        lastPorts = key;
        s.innerHTML = "";
        const ph = document.createElement("option");
        ph.value = "";
        ph.textContent = j.ports.length ? "— 选择端口 —" : "（无可用端口）";
        s.appendChild(ph);
        for (const p of j.ports) {
            const o = document.createElement("option");
            o.value = p.device;
            o.textContent =
                (p.hueleaf ? "★ HueLeaf " : "") +
                p.device +
                (p.desc && p.desc !== "n/a" ? " " + p.desc : "");
            s.appendChild(o);
        }
        if (had && gallery.planDirty() && !j.ports.some(p => p.device === had)) {
            const lost = document.createElement("option"); lost.value = had;
            lost.textContent = had + "（已断开，修改已保留）"; s.appendChild(lost);
            device.generation++;
            device.connected = false;
            syncControls();
        }
        s.value = [...s.options].some((o) => o.value === had) && had ? had : "";
    }
    if (!s.value && j.default) {
        s.value = j.default;
    }
    $("notice").textContent = j.ports.some((p) => p.hueleaf) ? "" : NOPORT;
    const reconnected = changed && !device.connected && s.value && j.ports.some(p => p.device === s.value);
    if (s.value !== had || manual || reconnected) await refresh();
    return j;
}

$("rescan").onclick = () => ports(true);
$("refresh").onclick = async () => {
    if (gallery.planDirty() && !confirm("重新读取将放弃尚未保存的修改，继续？")) return;
    gallery.discardDraft();
    await refresh();
};
$("port").onchange = async () => {
    if (gallery.planDirty() && !confirm("切换设备将放弃尚未保存的修改，继续？")) {
        $("port").value = selectedPort; return;
    }
    gallery.reset();
    device.info = null;
    await refresh();
};

async function refresh() {
    if (device.busy) return;
    const mine = ++device.generation,
        port = $("port").value;
    const stale = () => mine !== device.generation || port !== $("port").value;
    if (port && port !== selectedPort) {
        gallery.reset();
        device.info = null;
        selectedPort = port;
    }
    device.connected = false;
    syncControls();
    if (!port) {
        return gallery.empty("未连接设备，已保留最后确认的计划与未保存修改");
    }
    gallery.empty("读取中…");
    let i;
    try {
        i = await api("/api/info?port=" + encodeURIComponent(port));
        if (stale()) return;
        // Publish INFO and its list together. A write between them would invalidate
        // the pending list and leave the library stuck on the loading message.
        const waiting = i.ready === false || ["refreshing", "maintenance"].includes(i.state);
        const readList = !i.usb_preview_ready && !waiting && i.state !== "fault";
        const inventory = readList ? await api("/api/list?port=" + encodeURIComponent(port)) : null;
        if (stale()) return;
        device.info = i;
        device.connected = readList ? inventory.connected : true;
        if (i.upload_session_supported) device.batchActive = !!i.upload_session_active;
        if (!readList) syncControls();
        if (i.usb_preview_ready) return gallery.draw();
        if (waiting) {
            gallery.empty(i.ready === false ? "设备正在启动…" : "相框正在刷新或维护…");
            setTimeout(refresh, 1000);
            return;
        }
        if (i.state === "fault") return gallery.empty("TF 卡故障，请检查卡并重启相框", "err");
        if (!i.upload_no_refresh) msg("设备固件不支持静默上传，请先升级到 1.4.0 或更新版本");
        gallery.acceptInventory(inventory);
        if (i.storage_cache_valid === false && !device.batchActive) setTimeout(refresh, 1000);
    } catch (e) {
        if (stale()) return;
        if (e.deviceStatus === -9) {
            if (i) {
                device.connected = true;
                device.info = { ...i, state: "maintenance" };
                if (i.upload_session_supported) device.batchActive = !!i.upload_session_active;
            }
            syncControls();
            gallery.empty("设备忙碌，稍后自动更新…");
            setTimeout(refresh, 1000);
            return;
        }
        device.connected = false;
        device.batchActive = false;
        syncControls();
        gallery.empty("读取失败：" + e.message, "err");
    }
}

let pollingGeneration = null;
async function pollPlayback() {
    if (pollingGeneration === device.generation || device.busy || device.batchActive ||
        !device.connected || document.hidden) return;
    const port = $("port").value, generation = device.generation;
    pollingGeneration = generation;
    try {
        const i = await api("/api/info?port=" + encodeURIComponent(port));
        if (port !== $("port").value || generation !== device.generation || device.busy) return;
        const galleryChanged = device.info && (i.n !== device.info.n || i.ready !== device.info.ready ||
            i.usb_preview_ready !== device.info.usb_preview_ready);
        const pictureChanged = device.info?.name !== i.name;
        device.info = i;
        if (galleryChanged) await refresh();
        else if (pictureChanged) gallery.draw();
        else syncControls();
    } catch {
        if (generation === device.generation) {
            device.connected = false;
            syncControls();
        }
    } finally {
        if (pollingGeneration === generation) pollingGeneration = null;
    }
}
setInterval(pollPlayback, 2000);

syncControls();
ports(true);
setInterval(() => ports(false), 3000);
