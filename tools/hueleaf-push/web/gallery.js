import { $, api, msg } from "./ui.js";

// Keep the last confirmed playback plan separate from unsaved edits.
export function createGallery({device, syncControls, refresh, pollPlayback}) {
    const draft = {
        orderDirty: false, selectionDirty: false, settingsDirty: false,
        conflict: false, unknown: false
    };
    let items = [], savedItems = [], selectionMeta = null, selectionNames = new Set();

    function discardDraft() {
        draft.settingsDirty = draft.selectionDirty = draft.orderDirty = draft.conflict = false;
    }

    function reset() {
        discardDraft();
        draft.unknown = false;
        items = [];
        savedItems = [];
        selectionMeta = null;
        selectionNames.clear();
    }

    function acceptInventory(j) {
        const changed = selectionMeta && j.selection && selectionMeta.token !== j.selection.token;
        if (planDirty() && changed) draft.conflict = true;
        savedItems = j.items.map(it => ({...it, selected: typeof it.selected === "boolean" ? it.selected : !j.selection}));
        if (!draft.orderDirty && !draft.conflict) items = savedItems.map(it => ({...it}));
        selectionMeta = j.selection || null;
        draft.unknown = false;
        if (!draft.selectionDirty)
            selectionNames = new Set(items.filter((it) => it.selected).map((it) => it.id));
        else
            selectionNames = new Set(
                items.filter((it) => selectionNames.has(it.id)).map((it) => it.id)
            );
        draw();
    }

    function planDirty() { return draft.settingsDirty || draft.selectionDirty || draft.orderDirty; }
    function nextSavedPicture() {
        const selected = savedItems.filter(it => it.selected);
        if (!selected.length || !device.info) return null;
        const current = savedItems.findIndex(it => it.id === device.info.name);
        for (let step = 1; step <= savedItems.length; step++) {
            const it = savedItems[(current + step) % savedItems.length];
            if (it.selected) return it;
        }
        return null;
    }
    function renderPlaybackSummary() {
        const i = device.info, next = nextSavedPicture();
        if (device.connected && i && i.usb_preview_ready) {
            $("playback-status").textContent = "图库和轮播需要 TF 卡";
            for (const id of ["playback-plan", "playback-next", "playback-note"]) $(id).textContent = "";
            return;
        }
        const current = savedItems.find(it => it.id === (i && i.name));
        const selected = savedItems.filter(it => it.selected).length;
        let status = "未连接设备";
        if (i) {
            const reason = i.slideshow_status || (selectionMeta && selectionMeta.fault ? "fault" :
                !i.slideshow_enabled ? "off" : !savedItems.length ? "empty" : !selected ? "no_selection" :
                selected === 1 && current && current.selected ? "single_hold" : i.slideshow_state);
            status = ({off:"轮播已关闭", fault:"轮播异常，已暂停", starting:"设备正在准备图库",
                empty:"没有图片，不会自动换图", no_selection:"没有参与图片，不会自动换图",
                single_hold:"仅一张参与，保持当前图片", usb_paused:"轮播已开启 · 连接电脑期间暂停",
                busy:"轮播已开启 · 等待当前操作结束", waiting:"轮播已开启 · 等待下次换图"})[reason] ||
                (i.slideshow_enabled ? "轮播已开启" : "轮播已关闭");
        }
        $("playback-status").textContent = !device.connected && i ? "已断开 · 以下为最后确认的计划" : status;
        $("playback-plan").textContent = i ? `设备设置：${i.slideshow_enabled ? "开启" : "关闭"} · 每 ${i.slideshow_interval_min} 分钟 · ${selected}／${savedItems.length} 张参与` : "连接相框后读取轮播状态。";
        $("playback-next").textContent = i ? `当前显示：${current ? current.label : i.name || "暂无"}${current && !current.selected ? "（不参与轮播）" : ""} · 计划下一张：${next ? next.id === i.name ? "保持当前图片" : next.label : "无"}` : "";
        let note = i && i.slideshow_enabled && next && next.id !== i.name ?
            `拔掉电脑后，若无其他换图操作，约 ${i.slideshow_interval_min} 分钟开始切换到「${next.label}」。` : "";
        if (selectionMeta) note += selectionMeta.custom ? " 自定义名单：新图需手动勾选。" : " 默认全部参与：新图自动加入。";
        if (i) note += i.slideshow_behavior_version >= 2 ? " 查看菜单、拍醒和读取状态不重新计时；实际换图后重新计时。" : " 旧固件：查看菜单、拍醒等操作可能重新计时，状态条开启时可能刷新同图。";
        if (draft.unknown) note = "设备当前设置尚未确认，请重新读取；这里保留上次确认结果。";
        $("playback-note").textContent = note;
    }

    function render() {
        const {ready} = device;
        const saving = device.operation === "plan";
        $("orderstatus").textContent = draft.orderDirty
            ? "顺序已调整，尚未保存；请点「保存更改」"
            : "列表顺序同时用于手动选图和定时轮播";
        $("orderstatus").dataset.dirty = String(draft.orderDirty);
        const slideKnown =
            ready &&
            device.info.slideshow_supported === true &&
            typeof device.info.slideshow_enabled === "boolean" &&
            Number.isInteger(device.info.slideshow_interval_min);
        for (const id of ["slideshow", "slideinterval"])
            $(id).disabled = device.locked || !slideKnown;
        const tapWakeKnown =
            slideKnown &&
            device.info.tap_wake_supported === true &&
            typeof device.info.tap_wake === "boolean";
        $("tapwake").disabled = device.locked || !tapWakeKnown || !!device.info.remote_sleep_managed;
        if (slideKnown && !draft.settingsDirty) {
            $("slideshow").checked = device.info.slideshow_enabled;
            $("slideinterval").value = device.info.slideshow_interval_min;
            $("tapwake").checked = tapWakeKnown && device.info.tap_wake;
        }
        $("tapwakestatus").textContent = device.info && device.info.remote_sleep_managed
            ? "蓝牙遥控模式自动管理拍醒；关闭轮播不会关闭遥控或拍醒。"
            : !device.connected
            ? "连接相框后可设置拍击唤醒"
            : !ready
              ? "设备尚未就绪"
              : !tapWakeKnown
                ? "当前固件不支持拍击唤醒，请升级固件"
                : device.info.slideshow_behavior_version >= 2
                  ? "普通轮播模式：正常拍醒保留画面，换图时间不变；开启会增加待机耗电。"
                  : "旧固件：拍醒可能刷新当前图并重新计时；开启会增加待机耗电。";
        $("slidestatus").textContent = saving && draft.settingsDirty
            ? "正在保存定时设置…"
            : !device.connected
              ? "连接相框后可设置"
              : !ready
                ? "设备尚未就绪"
                : !slideKnown
                  ? "当前固件不支持定时换图，请升级固件"
                  : draft.settingsDirty
                    ? `定时设置尚未保存（设备当前${device.info.slideshow_enabled ? "已开启" : "已关闭"}，间隔 ${device.info.slideshow_interval_min} 分钟）；请点「保存更改」`
                    : !device.info.slideshow_enabled
                      ? "定时换图已关闭"
                      : {
                            usb_paused: "已启用，连接电脑期间暂停",
                            fault: "定时换图发生错误，已保持唤醒；请检查设备日志",
                            empty: "图库为空，已保持唤醒",
                            awake_window: "已启用，操作窗口结束后进入深睡"
                        }[device.info.slideshow_state] || "定时深睡轮播已启用";
        const selectionKnown =
            ready && device.info.slideshow_selection_supported === true && selectionMeta;
        for (const id of ["selectall", "selectnone"])
            $(id).disabled = device.locked || !selectionKnown;
        $("selectionstatus").textContent = saving && draft.selectionDirty
            ? "正在保存轮播名单…"
            : !device.connected
              ? "连接后可勾选轮播图片"
              : !ready
                ? "设备尚未就绪"
                : !device.info.slideshow_selection_supported
                  ? "当前固件不支持指定轮播图片，请升级固件"
                  : !selectionMeta
                    ? "正在读取轮播名单…"
                    : `${selectionNames.size}／${items.length} 张参与定时轮播${draft.selectionDirty ? "（尚未保存）" : selectionMeta.fault ? "（名单读取异常，自动轮播暂停；请重新勾选保存）" : selectionMeta.custom ? "（自定义名单）" : "（默认全部参与）"}`;
        $("saveplan").disabled = device.locked || !ready ||
            !planDirty() || draft.conflict || draft.unknown;
        $("plan-dirty").textContent = draft.unknown ? "保存结果尚未确认，请重新读取设备" :
            draft.conflict ? "图库已变化，请重新读取并核对修改" : planDirty() ? "有未保存的修改" : !device.connected ? "连接相框后可编辑" : "所有更改已保存";
        renderPlaybackSummary();
        for (const b of $("cards").querySelectorAll("button"))
            b.disabled = device.locked || !ready;
        for (const b of $("cards").querySelectorAll("input"))
            b.disabled = device.locked || !selectionKnown;
    }

    // Gallery rows and independent ordering / playback-selection drafts.
    function empty(text, cls) {
        $("cards").innerHTML = "";
        const li = document.createElement("li");
        li.className = "empty " + (cls || "");
        li.textContent = text;
        $("cards").appendChild(li);
    }
    function draw() {
        const ul = $("cards");
        if (device.connected && device.info && device.info.usb_preview_ready) {
            empty("插入 TF 卡后可使用图库");
            syncControls();
            return;
        }
        if (!items.length) {
            empty("卡上还没有图片");
            syncControls();
            return;
        }
        const savedNext = nextSavedPicture();
        ul.innerHTML = "";
        items.forEach((it, i) => {
            const li = document.createElement("li");
            li.innerHTML =
                "<span class=n></span><span class=t></span><button title='上移'>↑</button><button title='下移'>↓</button><button title='在相框上显示'>显示</button><button title='删除'>✕</button><input type='checkbox' title='参与定时轮播' aria-label='参与定时轮播'>";
            const check = li.querySelectorAll("input")[0];
            check.checked = selectionNames.has(it.id);
            check.onchange = () => {
                if (check.disabled) return;
                if (check.checked) selectionNames.add(it.id);
                else selectionNames.delete(it.id);
                draft.selectionDirty = true;
                syncControls();
            };
            li.children[0].textContent = i + 1 + ".";
            const badges = [];
            if (device.info && it.id === device.info.name) badges.push("当前显示");
            if (savedNext && savedNext.id === it.id && it.id !== device.info.name) badges.push("计划下一张");
            li.children[1].textContent = it.label + (badges.length ? " · " + badges.join(" · ") : "");
            li.children[1].title = it.label;
            const b = li.querySelectorAll("button");
            const mv = (d) => {
                const k = i + d;
                if (device.locked || k < 0 || k >= items.length) return;
                [items[k], items[i]] = [items[i], items[k]];
                draft.orderDirty = true;
                draw();
            };
            b[0].onclick = () => mv(-1);
            b[1].onclick = () => mv(1);
            b[2].onclick = () => pictureAction("show", it);
            b[3].onclick = () => pictureAction("delete", it);
            ul.appendChild(li);
        });
        syncControls();
    }

    async function pictureAction(action, it) {
        if (device.locked || !device.ready) return;
        if (action === "delete" && !confirm("从相框删除「" + it.label + "」？")) return;
        if (!device.begin(action)) return;
        try {
            await api("/api/" + action, { port: $("port").value, name: it.id });
        } catch (e) {
            msg(e.message);
            return;
        } finally {
            device.end();
        }
        if (action === "delete") return refresh();
        msg("正在切换照片，请等待屏幕刷新完成。", "success");
        await pollPlayback();
    }

    $("slideshow").onchange =
        $("slideinterval").oninput =
        $("tapwake").onchange =
            () => {
                draft.settingsDirty =
                    !device.info ||
                    $("slideshow").checked !== device.info.slideshow_enabled ||
                    Number($("slideinterval").value) !== device.info.slideshow_interval_min ||
                    (device.info.tap_wake_supported === true &&
                        !device.info.remote_sleep_managed && $("tapwake").checked !== device.info.tap_wake);
                syncControls();
            };
    function selectPictures(all) {
        if ($(all ? "selectall" : "selectnone").disabled) return;
        selectionNames = new Set(all ? items.map(it => it.id) : []);
        draft.selectionDirty = true;
        draw();
    }
    $("selectall").onclick = () => selectPictures(true);
    $("selectnone").onclick = () => selectPictures(false);

    function applyResult(j) {
        const confirmed = j.confirmed || [];
        if (confirmed.includes("order")) draft.orderDirty = false;
        if (confirmed.includes("selection")) draft.selectionDirty = false;
        if (confirmed.includes("settings")) draft.settingsDirty = false;
        draft.unknown = !!j.state_unknown;
        if (j.info) device.info = j.info;
        const labels = new Map([...savedItems, ...items].map(it => [it.id, it.label]));
        if (j.selection) {
            selectionMeta = {...j.selection};
            savedItems = j.selection.items.map(it => ({...it, label: labels.get(it.id) || it.id}));
        } else if (j.order) savedItems = j.order.map(id => ({...(savedItems.find(it => it.id === id) || {id}), label: labels.get(id) || id}));
        if (!draft.orderDirty) items = savedItems.map(it => ({...it}));
        if (!draft.selectionDirty) selectionNames = new Set(savedItems.filter(it => it.selected).map(it => it.id));
        draft.conflict = j.failed === "read";
        const stageNames = {order:"图库顺序", selection:"轮播名单", settings:"定时设置", read:"读取设备"};
        msg(j.ok ? "所有更改已保存并读回确认。" :
            `${confirmed.length ? "已保存：" + confirmed.map(k => stageNames[k]).join("、") + "。" : ""}${stageNames[j.failed] || "保存"}未确认：${j.error || "请重新读取设备"}。未完成的修改已保留。`, j.ok ? "success" : "error");
    }

    $("saveplan").onclick = async () => {
        if ($("saveplan").disabled || device.busy) return;
        const body = {port: $("port").value, token: selectionMeta && selectionMeta.token};
        if (draft.orderDirty) body.order = items.map(it => it.id);
        if (draft.selectionDirty) body.names = items.filter(it => selectionNames.has(it.id)).map(it => it.id);
        if (draft.settingsDirty) {
            const interval = Number($("slideinterval").value);
            if (!Number.isInteger(interval) || interval < 1 || interval > 10080)
                return msg("换图间隔必须是1～10080的整数分钟");
            body.settings = {enabled: $("slideshow").checked, interval_min: interval};
            if (device.info.tap_wake_supported && !device.info.remote_sleep_managed)
                body.settings.tap_wake = $("tapwake").checked;
        }
        if (!device.begin("plan")) return;
        msg("");
        try {
            applyResult(await api("/api/slideshow-plan", body));
        } catch (e) {
            draft.unknown = true;
            msg("保存结果未确认，修改已保留。请重新读取设备核对。" + e.message);
        } finally {
            device.end();
            draw();
        }
    };

    window.addEventListener("beforeunload", (e) => {
        if (planDirty()) {
            e.preventDefault();
            e.returnValue = "";
        }
    });

    return { draft, planDirty, discardDraft, reset, acceptInventory, render, empty, draw,
        get savedItems() { return savedItems; } };
}
