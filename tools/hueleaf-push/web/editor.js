import { $, api, msg } from "./ui.js";

export function createEditor(syncControls) {
    const image = {
        frameId: null, src: null, filename: "", rawImg: null,
        rot: 0, scale: 1, ox: 0, oy: 0, width: 0, height: 0
    };
    function setPane(img, url) {
        img.src = url;
        if (img.nextElementSibling && img.nextElementSibling.tagName === "SPAN")
            img.nextElementSibling.style.display = "none";
    }
    /* ---- free placement editor: panel px coordinates, same rounding as hlformat.placement_box ---- */
    const PW = 480,
        PH = 720;
    let PMM = [52.1, 78.2],
        pxmm = 96 / 25.4,
        settings = {};
    let ikey = "";
    function rotDims() {
        return image.rot % 180
            ? [image.rawImg.naturalHeight, image.rawImg.naturalWidth]
            : [image.rawImg.naturalWidth, image.rawImg.naturalHeight];
    }
    function preset(m) {
        clearSnapGuides();
        [image.width, image.height] = rotDims();
        image.scale = (m === "pad" ? Math.min : Math.max)(PW / image.width, PH / image.height);
        image.ox = (PW - image.width * image.scale) / 2;
        image.oy = (PH - image.height * image.scale) / 2;
    }
    function fillScale() {
        return Math.max(PW / image.width, PH / image.height);
    }
    function rotImage() {
        const c = document.createElement("canvas");
        [image.width, image.height] = rotDims();
        c.width = image.width;
        c.height = image.height;
        const g = c.getContext("2d");
        g.translate(image.width / 2, image.height / 2);
        g.rotate((image.rot * Math.PI) / 180);
        g.drawImage(image.rawImg, -image.rawImg.naturalWidth / 2, -image.rawImg.naturalHeight / 2);
        $("raw").src = image.rot ? c.toDataURL("image/jpeg", 0.9) : image.rawImg.src;
    }
    // Snap distances are measured in CSS pixels, so the feel stays consistent
    // across preview sizes. A wider release radius avoids jitter near a guide.
    const SNAP_ENTER_PX = 6,
        SNAP_RELEASE_PX = 10;
    const SNAP_GUIDES = {
        x: ["snap-left", "snap-center-x", "snap-right"],
        y: ["snap-top", "snap-center-y", "snap-bottom"]
    };
    function clearSnapGuides() {
        for (const ids of Object.values(SNAP_GUIDES)) {
            for (const id of ids) $(id).hidden = true;
        }
    }
    function showSnapGuides(x, y) {
        clearSnapGuides();
        for (const [axis, match] of [
            ["x", x],
            ["y", y]
        ]) {
            if (match) $(SNAP_GUIDES[axis][match.index]).hidden = false;
        }
    }
    function snapAxis(position, imageSize, frameSize, cssScale, previous = null) {
        const targets = [0, (frameSize - imageSize) / 2, frameSize - imageSize];
        if (previous) {
            const value = targets[previous.index];
            if (Math.abs(position - value) * cssScale <= SNAP_RELEASE_PX) {
                return { value, index: previous.index };
            }
        }
        let nearest = null,
            distance = SNAP_ENTER_PX;
        // Prefer the center guide when equal-sized image/frame edges coincide.
        for (const index of [1, 0, 2]) {
            const delta = Math.abs(position - targets[index]) * cssScale;
            if (delta <= distance && (!nearest || delta < distance)) {
                nearest = { value: targets[index], index };
                distance = delta;
            }
        }
        return nearest;
    }
    function layout() {
        if (!image.rawImg || !$("frame").clientWidth) return;
        const k = $("frame").clientWidth / PW,
            r = $("raw");
        const x = Math.round(image.ox),
            y = Math.round(image.oy),
            w = Math.max(1, Math.round(image.width * image.scale)),
            h = Math.max(1, Math.round(image.height * image.scale));
        Object.assign(r.style, {
            left: x * k + "px",
            top: y * k + "px",
            width: w * k + "px",
            height: h * k + "px"
        });
        const z = image.scale / fillScale();
        $("zs").value = Math.round(Math.log(z) * 100);
        $("zpct").disabled = false;
        $("zpct").value = Number((z * 100).toFixed(2));
    }
    let ctimer = 0;
    function changed(keepGuides = false) {
        if (!keepGuides) clearSnapGuides();
        layout();
        invalidate();
        clearTimeout(ctimer);
        ctimer = setTimeout(() => {
            savePlace();
            convert();
        }, 350);
    }
    function savePlace() {
        if (!ikey) return;
        const v = { rot: image.rot, scale: image.scale, ox: image.ox, oy: image.oy };
        settings.placements = settings.placements || {};
        settings.placements[ikey] = v;
        api("/api/settings", { placements: { [ikey]: v } }).catch(() => {});
    }
    function zoomAt(f, px, py) {
        const s2 = Math.min(Math.max(image.scale * f, fillScale() * 0.1), fillScale() * 20);
        f = s2 / image.scale;
        image.ox = px - (px - image.ox) * f;
        image.oy = py - (py - image.oy) * f;
        image.scale = s2;
        changed();
    }
    (() => {
        const e = $("edit");
        let d = null;
        const move = (ev) => {
            if (!d || ev.pointerId !== d.pointerId) return;
            const k = $("frame").clientWidth / PW;
            if (!k) return;
            d.last = ev;
            const x = d.ox + (ev.clientX - d.x) / k,
                y = d.oy + (ev.clientY - d.y) / k;
            const enabled = $("snap").checked && !ev.altKey;
            d.snapX = enabled ? snapAxis(x, image.width * image.scale, PW, k, d.snapX) : null;
            d.snapY = enabled ? snapAxis(y, image.height * image.scale, PH, k, d.snapY) : null;
            image.ox = d.snapX ? d.snapX.value : x;
            image.oy = d.snapY ? d.snapY.value : y;
            showSnapGuides(d.snapX, d.snapY);
            layout();
        };
        e.addEventListener("pointerdown", (ev) => {
            if (!image.rawImg || d || ev.button !== 0 || ev.isPrimary === false) return;
            clearTimeout(ctimer);
            clearSnapGuides();
            invalidate();
            d = { x: ev.clientX, y: ev.clientY, ox: image.ox, oy: image.oy, pointerId: ev.pointerId };
            e.setPointerCapture(ev.pointerId);
            e.classList.add("drag");
        });
        e.addEventListener("pointermove", move);
        const up = (ev) => {
            if (!d || ev.pointerId !== d.pointerId) return;
            if (ev.type === "pointerup") move(ev);
            const pointerId = d.pointerId;
            d = null;
            if (e.hasPointerCapture(pointerId)) e.releasePointerCapture(pointerId);
            e.classList.remove("drag");
            changed(true);
        };
        e.addEventListener("pointerup", up);
        e.addEventListener("pointercancel", up);
        e.addEventListener("lostpointercapture", up);
        $("snap").onchange = () => {
            clearSnapGuides();
            if (d && d.last) move(d.last);
        };
        // Alt / Option also works without an extra pointer movement.
        for (const type of ["keydown", "keyup"]) {
            document.addEventListener(type, (ev) => {
                if (ev.key !== "Alt" || !d || !d.last) return;
                move({
                    pointerId: d.pointerId,
                    clientX: d.last.clientX,
                    clientY: d.last.clientY,
                    altKey: type === "keydown"
                });
            });
        }
        e.addEventListener(
            "wheel",
            (ev) => {
                if (!image.rawImg || d) return;
                ev.preventDefault();
                const b = $("frame").getBoundingClientRect(),
                    k = b.width / PW;
                zoomAt(
                    Math.exp(-ev.deltaY * 0.0015),
                    (ev.clientX - b.left) / k,
                    (ev.clientY - b.top) / k
                );
            },
            { passive: false }
        );
    })();
    $("zs").oninput = () => {
        if (!image.rawImg) return;
        zoomAt((fillScale() * Math.exp($("zs").value / 100)) / image.scale, PW / 2, PH / 2);
    };
    $("zpct").onchange = () => {
        if (!image.rawImg) return;
        const pct = Number($("zpct").value);
        if (!Number.isFinite(pct) || pct <= 0) {
            layout();
            return;
        }
        zoomAt((fillScale() * pct) / 100 / image.scale, PW / 2, PH / 2);
    };
    $("zpct").onkeydown = (ev) => {
        if (ev.key === "Enter") $("zpct").blur();
    };
    $("bfill").onclick = () => {
        if (image.rawImg) {
            preset("crop");
            changed();
        }
    };
    $("bfit").onclick = () => {
        if (image.rawImg) {
            preset("pad");
            changed();
        }
    };
    $("breset").onclick = () => {
        if (image.rawImg) {
            image.rot = 0;
            rotImage();
            preset("crop");
            changed();
        }
    };
    $("brot").onclick = () => {
        if (!image.rawImg) return;
        const cx = (PW / 2 - image.ox) / image.scale,
            cy = (PH / 2 - image.oy) / image.scale,
            h0 = image.height; /* keep the frame centre on the same picture point */
        image.rot = (image.rot + 90) % 360;
        rotImage();
        const nx = h0 - cy,
            ny = cx;
        image.ox = PW / 2 - nx * image.scale;
        image.oy = PH / 2 - ny * image.scale;
        changed();
    };
    window.addEventListener("resize", layout);
    $("showd").onchange = () => ($("dimg").style.visibility = $("showd").checked ? "" : "hidden");
    async function imgKey(dataUrl, f) {
        try {
            const h = await crypto.subtle.digest("SHA-1", new TextEncoder().encode(dataUrl));
            return [...new Uint8Array(h)].map((b) => b.toString(16).padStart(2, "0")).join("");
        } catch (e) {
            return f.name + ":" + f.size + ":" + f.lastModified;
        }
    }
    let cseq = 0,
        converting = false,
        pendingConversion = false,
        loading = false,
        loadseq = 0;
    function invalidate() {
        ++cseq;
        image.frameId = null;
        syncControls();
        $("dimg").classList.add("stale");
    }
    async function convert() {
        if (!image.src || loading) return;
        invalidate();
        if (converting) {
            pendingConversion = true;
            return;
        }
        converting = true;
        const my = cseq;
        msg("");
        $("hint").textContent =
            $("mode").value === "fine" ? "精细转换中，请稍候（首次使用需要准备计算组件）…" : "转换中…";
        try {
            const j = await api("/api/convert", {
                image: image.src,
                filename: image.filename,
                include_fitted: false,
                mode: $("mode").value,
                place: { rotate: (360 - image.rot) % 360, scale: image.scale, ox: image.ox, oy: image.oy }
            });
            if (my !== cseq) return; /* a newer conversion is in flight */
            image.frameId = j.id;
            $("dimg").src = j.preview;
            $("dimg").classList.remove("stale");
            setPane($("prev"), j.preview);
            if (!$("name").dataset.touched) $("name").value = j.name;
            syncControls();
            $("hint").textContent =
                j.coverage < 0.75 ? "留白较多，画面会显得很小：可以点「铺满」或「旋转 90°」。" : "";
        } catch (e) {
            if (my === cseq) {
                $("hint").textContent = "";
                msg(e.message);
            }
        } finally {
            converting = false;
            if (pendingConversion) {
                pendingConversion = false;
                convert();
            }
        }
    }
    function load(f) {
        if (!f) return;
        if (!f.type.startsWith("image/")) return msg("请拖入图片文件（JPG/PNG 等）");
        const mine = ++loadseq;
        loading = true;
        clearSnapGuides();
        invalidate();
        clearTimeout(ctimer);
        $("name").dataset.touched = "";
        const fail = () => {
            if (mine === loadseq) {
                loading = false;
                image.src = null;
                msg("无法识别这个图片文件");
            }
        };
        const r = new FileReader();
        r.onerror = fail;
        r.onload = async () => {
            const data = r.result,
                key = await imgKey(data, f);
            if (mine !== loadseq) return;
            const im = new Image();
            im.onload = () => {
                if (mine !== loadseq) return;
                loading = false;
                image.src = data;
                image.filename = f.name;
                ikey = key;
                image.rawImg = im;
                $("ph").style.display = "none";
                const p = (settings.placements || {})[ikey];
                if (p && p.scale > 0) {
                    image.rot = p.rot || 0;
                    rotImage();
                    image.scale = p.scale;
                    image.ox = p.ox;
                    image.oy = p.oy;
                } else {
                    image.rot = 0;
                    rotImage();
                    preset("crop");
                }
                layout();
                $("dimg").classList.add("stale");
                convert();
            };
            im.onerror = fail;
            im.src = data;
        };
        r.readAsDataURL(f);
    }
    $("drop").onclick = () => $("file").click();
    $("file").onchange = (e) => load(e.target.files[0]);
    ["dragover", "dragenter"].forEach((ev) =>
        $("drop").addEventListener(ev, (e) => {
            e.preventDefault();
            $("drop").classList.add("over");
        })
    );
    ["dragleave", "drop"].forEach((ev) =>
        $("drop").addEventListener(ev, (e) => {
            e.preventDefault();
            $("drop").classList.remove("over");
        })
    );
    document.addEventListener("dragover", (e) => e.preventDefault());
    document.addEventListener("drop", (e) => {
        e.preventDefault();
        load(e.dataTransfer.files[0]);
    });
    $("mode").onchange = convert;
    $("name").oninput = () => ($("name").dataset.touched = 1);
    let zmode = "mm";
    function zoom(z) {
        if (z === "0" || z === 0) {
            $("zoom").classList.remove("on");
            $("zoom").hidden = true;
            return;
        }
        if (z === "cal") return openCal();
        zmode = z;
        let w, h, cap;
        if (z === "mm") {
            w = PMM[0] * pxmm;
            h = PMM[1] * pxmm;
            cap = `实际尺寸 ${PMM[0].toFixed(1)} × ${PMM[1].toFixed(1)} mm（不准请点「校准尺寸」）`;
        } else if (z === "px") {
            w = PW / devicePixelRatio;
            h = PH / devicePixelRatio;
            cap = "像素 1:1：一个屏幕像素 = 相框一个像素";
        } else {
            w = PW * 2;
            h = PH * 2;
            cap = "2× 放大";
        }
        $("zimg").style.width = w + "px";
        $("zimg").style.height = h + "px";
        $("zcap").textContent = cap;
        $("zoom").hidden = false;
        $("zoom").classList.add("on");
    }
    $("prev").onclick = () => {
        if (!image.frameId) return;
        $("zimg").src = $("prev").src;
        zoom("mm");
    };
    $("zoom").onclick = (e) => {
        const z = e.target.dataset && e.target.dataset.z;
        if (z !== undefined) zoom(z);
        else if (e.target.id === "zoom") zoom(0);
        else zoom(zmode === "mm" ? "px" : "mm");
    };
    function calShow(v) {
        $("card").style.width = 85.6 * v + "px";
        $("card").style.height = 53.98 * v + "px";
        $("calv").textContent = (v * 25.4).toFixed(0) + " px/英寸";
    }
    function openCal() {
        $("calr").value = pxmm;
        calShow(pxmm);
        $("calib").hidden = false;
        $("calib").classList.add("on");
    }
    $("calr").oninput = () => calShow(+$("calr").value);
    $("calreset").onclick = () => {
        $("calr").value = 96 / 25.4;
        calShow(96 / 25.4);
    };
    function closeCal() {
        $("calib").classList.remove("on");
        $("calib").hidden = true;
    }
    $("calno").onclick = closeCal;
    $("calok").onclick = () => {
        pxmm = +$("calr").value;
        settings.px_per_mm = pxmm;
        api("/api/settings", { px_per_mm: pxmm }).catch((e) => msg(e.message));
        closeCal();
        if ($("zoom").classList.contains("on")) zoom(zmode);
    };
    api("/api/settings")
        .then((j) => {
            settings = j.settings || {};
            PMM = j.panel_mm;
            if (settings.px_per_mm > 0) pxmm = settings.px_per_mm;
        })
        .catch(() => {});
    document.addEventListener("keydown", (e) => {
        if (e.key === "Escape") {
            zoom(0);
            closeCal();
        }
    });
    return { image, layout, rotImage, savePlace, changed, zoomAt };
}
