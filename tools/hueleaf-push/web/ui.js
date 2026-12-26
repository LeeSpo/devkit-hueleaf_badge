// Shared DOM and same-origin JSON helpers.
export const $ = (id) => document.getElementById(id);
export const NOPORT = "未检测到 HueLeaf，请插上 USB";
export const msg = (text, kind = "error") => {
    const el = $("msg");
    el.textContent = text || "";
    el.dataset.kind = kind;
    el.hidden = !text;
};

export async function api(path, body) {
    let r;
    try {
        r = await fetch(
            path,
            body
                ? {
                      method: "POST",
                      headers: { "Content-Type": "application/json" },
                      body: JSON.stringify(body)
                  }
                : {}
        );
    } catch (e) {
        throw new Error("界面和后台程序断开了，请重新运行启动脚本");
    }
    const j = await r.json().catch(() => ({ error: "操作失败，请重试" }));
    if (!r.ok) {
        const e = new Error(j.error || "操作失败，请重试");
        e.deviceStatus = j.device_status;
        throw e;
    }
    return j;
}
