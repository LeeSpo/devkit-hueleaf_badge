#include "gallery_internal.h"
#include "gallery_layout.h"
#include "runtime_state.h"
#include "slideshow.h"
#include "tap.h"
#include "esp_log.h"
#include "frame.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* ---- name picker (black/white page composed from host-rendered labels) ---- */
#define PK_COALESCE_MS 1200
#define PK_IDLE_MS    60000
static bool pk_on, pk_drawn, pk_dirty, pk_confirm;
static int pk_cur;
static TickType_t pk_last;

void gallery_label_path(char *dst, size_t cap, const char *bin)
{
    size_t l = strlen(bin);
    if (l > 4 && !strcasecmp(bin + l - 4, ".bin")) l -= 4;
    snprintf(dst, cap, GALLERY_LABEL_DIR "/%.*s.lbl", (int)l, bin);
}

static void draw_label_or_name(const char *name, int y, uint8_t ink)
{
    static uint8_t buf[PK_LABEL_MAX];
    char path[GALLERY_NAME_MAX + 32];
    gallery_label_path(path, sizeof(path), name);
    sd_lock();
    FILE *f = fopen(path, "rb");
    size_t got = f ? fread(buf, 1, sizeof(buf), f) : 0;
    if (f) fclose(f);
    sd_unlock();
    if (got >= 9 && !memcmp(buf, "HLL1", 4) && got >= 9u + buf[4]) {
        const uint8_t *q = buf + 5 + buf[4];
        int w = q[0] | q[1] << 8, h = q[2] | q[3] << 8;
        if (w > 0 && h > 0 && w <= SCREEN_WIDTH - PK_LABEL_X && h < PK_ROW_H &&
            (size_t)(q + 4 - buf) + (size_t)((w + 7) / 8) * h <= got) {
            frame_bits(gallery_frame, PK_LABEL_X, y + (PK_ROW_H - 2 - h) / 2, w, h, q + 4, ink);
            return;
        }
    }
    /* no label (uploaded by an older tool / copied by hand): ASCII file stem */
    char t[40];
    size_t l = strlen(name);
    if (l > 4 && !strcasecmp(name + l - 4, ".bin")) l -= 4;
    if (l > 33) snprintf(t, sizeof(t), "%.31s..", name);
    else snprintf(t, sizeof(t), "%.*s", (int)l, name);
    frame_text(gallery_frame, PK_LABEL_X, y + (PK_ROW_H - 2 - 14) / 2, t, 2, ink);
}

static void render_picker(int cur, int n, char (*names)[GALLERY_NAME_MAX])
{
    if (!gallery_invalidate_view()) { runtime_display_end(); return; }
    const int page = cur / PK_ROWS, pages = (n + PK_ROWS - 1) / PK_ROWS;
    frame_fill(gallery_frame, SCREEN_COLOR_WHITE);
    frame_bitmap_centered(gallery_frame, &k_msg_pick_title, 38, SCREEN_COLOR_BLACK);
    frame_rect(gallery_frame, 0, PK_Y0 - 8, SCREEN_WIDTH, 2, SCREEN_COLOR_BLACK);
    for (int r = 0; r < PK_ROWS; r++) {
        int i = page * PK_ROWS + r;
        if (i >= n) break;
        int y = PK_Y0 + r * PK_ROW_H;
        bool sel = i == cur;
        uint8_t fg = sel ? SCREEN_COLOR_WHITE : SCREEN_COLOR_BLACK;
        if (sel) frame_rect(gallery_frame, 0, y, SCREEN_WIDTH, PK_ROW_H - 2, SCREEN_COLOR_BLACK);
        char num[16];
        snprintf(num, sizeof(num), "%d.", i + 1);
        frame_text(gallery_frame, PK_NUM_RIGHT - frame_text_width(num, 2), y + (PK_ROW_H - 2 - 14) / 2, num, 2, fg);
        draw_label_or_name(names[r], y, fg);
    }
    const int fy = PK_Y0 + PK_ROWS * PK_ROW_H + 8;
    frame_rect(gallery_frame, 0, fy, SCREEN_WIDTH, 1, SCREEN_COLOR_BLACK);
    char pg[32];
    snprintf(pg, sizeof(pg), "%d/%d", page + 1, pages);
    frame_text(gallery_frame, (SCREEN_WIDTH - frame_text_width(pg, 2)) / 2, fy + 10, pg, 2, SCREEN_COLOR_BLACK);
    if (tap_enabled()) {
        frame_bitmap_centered(gallery_frame, &k_msg_pick_hint_tap, 690, SCREEN_COLOR_BLACK);
        frame_bitmap_centered(gallery_frame, &k_msg_pick_hint_tap2, 728, SCREEN_COLOR_BLACK);
    } else frame_bitmap_centered(gallery_frame, &k_msg_pick_hint, 698, SCREEN_COLOR_BLACK);
    ESP_LOGI("gallery", "picker page %d/%d cursor %d", page + 1, pages, cur + 1);
    if (screen_driver_init() != ESP_OK) { runtime_display_end(); return; }
    (void)screen_driver_show_mono_bitmap(gallery_frame, FRAME_UI_BYTES);
    runtime_display_end();
}

/* Returns ticks to wait before the picker needs attention, 0 = act now via
 * normal path, or portMAX_DELAY when the picker is idle-closed/inactive. */
TickType_t gallery_picker_step(void)
{
    static char names[PK_ROWS][GALLERY_NAME_MAX];
    gallery_lock();
    if (!pk_on) { gallery_unlock(); return portMAX_DELAY; }
    TickType_t el = xTaskGetTickCount() - pk_last;
    if (pk_confirm) {
        pk_on = pk_confirm = false;
        if (pk_cur != gallery.current && pk_cur < gallery.count) { strcpy(gallery.request, gallery.names[pk_cur]); gallery.force = true; }
        else if (pk_drawn) gallery.force = true;      /* screen shows the list: full-colour redraw */
        /* else: picker never drawn, current image still on screen -> nothing */
        pk_drawn = false;
        gallery_unlock();
        return portMAX_DELAY;
    }
    if (pk_dirty && el >= pdMS_TO_TICKS(PK_COALESCE_MS)) {
        if (!runtime_display_begin()) { gallery_unlock(); return pdMS_TO_TICKS(20); }
        int n = gallery.count, cur = pk_cur < gallery.count ? pk_cur : 0, base = cur / PK_ROWS * PK_ROWS;
        for (int r = 0; r < PK_ROWS && base + r < n; r++) strcpy(names[r], gallery.names[base + r]);
        pk_dirty = false;
        pk_drawn = true;
        gallery_unlock();
        render_picker(cur, n, names);           /* presses during this coalesce */
        return 1;
    }
    if (pk_dirty) { gallery_unlock(); return pdMS_TO_TICKS(PK_COALESCE_MS) - el; }
    if (el >= pdMS_TO_TICKS(PK_IDLE_MS)) {
        pk_on = false;
        if (pk_drawn) gallery.force = true;           /* back to the current image */
        pk_drawn = false;
        gallery_unlock();
        ESP_LOGI("gallery", "picker idle -> exit");
        return portMAX_DELAY;
    }
    TickType_t w = pdMS_TO_TICKS(PK_IDLE_MS) - el;
    gallery_unlock();
    return w;
}

/* Caller holds the gallery state lock. */
void gallery_picker_close_locked(void)
{
    if (pk_on && pk_drawn) gallery.force = true;
    pk_on = pk_drawn = pk_dirty = pk_confirm = false;
}

/* Browsing: one step per refresh; presses while an image is being drawn are
 * dropped (same rule as double-tap), so nothing piles up behind a slow refresh. */
static bool nav_locked(int delta)
{
    if (gallery.rendering || gallery.pending != 0) return false;
    gallery.pending = delta;
    return true;
}

static void pk_page_next_locked(void)
{
    int next = (pk_cur / PK_ROWS + 1) * PK_ROWS;
    pk_cur = next >= gallery.count ? 0 : next;
    pk_dirty = true; pk_last = xTaskGetTickCount();
}

bool gallery_picker_open(void) { return pk_on; }

bool gallery_btn_boot_short(void)
{
    bool ok = true;
    gallery_lock();
    if (runtime_input_blocked()) { gallery_unlock(); return false; }
    if (pk_on && gallery.count > 0) { pk_cur = (pk_cur + 1) % gallery.count; pk_dirty = true; pk_last = xTaskGetTickCount(); }
    else ok = nav_locked(-1);
    gallery_unlock();
    if (ok) { slideshow_activity(); gallery_kick(); }
    return ok;
}

/* Picker: with tap_next on, PEK moves the cursor up (double-tap pages);
 * with it off, PEK keeps paging so nobody is stuck stepping one row at a time. */
bool gallery_btn_pek_short(void)
{
    bool ok = true;
    gallery_lock();
    if (runtime_input_blocked()) { gallery_unlock(); return false; }
    if (pk_on && gallery.count > 0) {
        if (tap_enabled()) { pk_cur = (pk_cur - 1 + gallery.count) % gallery.count; pk_dirty = true; pk_last = xTaskGetTickCount(); }
        else pk_page_next_locked();
    } else ok = nav_locked(+1);
    gallery_unlock();
    if (ok) { slideshow_activity(); gallery_kick(); }
    return ok;
}

bool gallery_btn_boot_long(void)
{
    bool ok = true;
    gallery_lock();
    if (runtime_input_blocked()) { gallery_unlock(); return false; }
    if (pk_on) { pk_confirm = true; pk_last = xTaskGetTickCount(); }
    else if (gallery.count > 0) {
        /* open on the page of the current image, cursor on it; drawn after the
         * coalescing delay, so open+confirm in quick succession never refreshes */
        pk_on = true; pk_drawn = false; pk_confirm = false; pk_dirty = true;
        pk_cur = (gallery.current >= 0 && gallery.current < gallery.count) ? gallery.current : 0;
        pk_last = xTaskGetTickCount();
    } else ok = false;
    gallery_unlock();
    if (ok) slideshow_activity();
    gallery_kick();
    return ok;
}

bool gallery_tap_next(void)
{
    if (!gallery_is_ready()) return false;
    gallery_lock();
    if (runtime_input_blocked()) { gallery_unlock(); return false; }
    bool ok;
    if (pk_on) { ok = gallery.count > 0; if (ok) pk_page_next_locked(); }
    else ok = nav_locked(+1);
    gallery_unlock();
    if (ok) { slideshow_activity(); gallery_kick(); }
    return ok;
}
