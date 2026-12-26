#include "gallery_internal.h"
#include "runtime_state.h"
#include "slideshow.h"
#include "axp2101.h"
#include "esp_log.h"
#include "frame.h"
#include "pcf8563.h"
#include <stdio.h>
#include <string.h>

uint8_t gallery_frame[FRAME_UI_BYTES] = {0};
static char s_last_time[24] = "--:--";

static void draw_strip(int cur, int n)
{
    bool en = false, present = false;
    int soc = -1;
    (void)axp2101_gauge_status(&en, &present, &soc);
    pcf8563_time_t t;
    if (pcf8563_get_time(&t) == ESP_OK && t.year >= 2024)
        snprintf(s_last_time, sizeof(s_last_time), "%02u-%02u %02u:%02u", t.month, t.day, t.hour, t.minute);
    char bat[12], pos[16];
    if (soc >= 0) snprintf(bat, sizeof(bat), "%d%%", soc); else strcpy(bat, "--%");
    snprintf(pos, sizeof(pos), "%d/%d", cur + 1, n);
    const int y0 = SCREEN_HEIGHT - FRAME_STRIP_H, ty = y0 + 7;
    frame_rect(gallery_frame, 0, y0, SCREEN_WIDTH, FRAME_STRIP_H, SCREEN_COLOR_WHITE);
    frame_rect(gallery_frame, 0, y0, SCREEN_WIDTH, 1, SCREEN_COLOR_BLACK);
    /* battery glyph + % (left), n/N (centre), RTC time (right) */
    frame_rect(gallery_frame, 8, ty, 22, 14, SCREEN_COLOR_BLACK);
    frame_rect(gallery_frame, 10, ty + 2, 18, 10, SCREEN_COLOR_WHITE);
    if (soc > 0) frame_rect(gallery_frame, 11, ty + 3, 16 * soc / 100 + 1, 8,
                            soc <= 15 ? SCREEN_COLOR_RED : SCREEN_COLOR_BLACK);
    frame_rect(gallery_frame, 30, ty + 4, 3, 6, SCREEN_COLOR_BLACK);
    frame_text(gallery_frame, 40, ty, bat, 2, SCREEN_COLOR_BLACK);
    frame_text(gallery_frame, (SCREEN_WIDTH - frame_text_width(pos, 2)) / 2, ty, pos, 2, SCREEN_COLOR_BLACK);
    frame_text(gallery_frame, SCREEN_WIDTH - 8 - frame_text_width(s_last_time, 2), ty, s_last_time, 2, SCREEN_COLOR_BLACK);
}

typedef struct { FILE *file; size_t offset; bool strip; } remote_frame_stream_t;
static esp_err_t remote_read_frame(void *context, uint8_t *out, size_t cap, size_t *received)
{
    remote_frame_stream_t *s = context;
    size_t count = SCREEN_FRAME_BYTES - s->offset;
    if (count > cap) count = cap;
    if (fread(out, 1, count, s->file) != count) return ESP_FAIL;
    for (size_t i = 0; i < count; i++) {
        size_t off = s->offset + i;
        int x = SCREEN_WIDTH - 1 - off / (SCREEN_HEIGHT / 2);
        int y = (off % (SCREEN_HEIGHT / 2)) * 2;
        if (!s->strip || y < SCREEN_HEIGHT - FRAME_STRIP_H) continue;
        size_t pixel = (size_t)x * SCREEN_HEIGHT + y;
        uint8_t a = (gallery_frame[pixel >> 3] & (0x80 >> (pixel & 7))) ? 1 : 0;
        pixel++;
        uint8_t b = (gallery_frame[pixel >> 3] & (0x80 >> (pixel & 7))) ? 1 : 0;
        out[i] = (a << 4) | b;
    }
    s->offset += count; *received = count; return ESP_OK;
}

esp_err_t gallery_render_index(int i, int n, const char *name, bool *refreshed)
{
    if (refreshed) *refreshed = false;
    if (!runtime_display_begin()) return ESP_ERR_INVALID_STATE;
    char path[GALLERY_NAME_MAX + 16];
    snprintf(path, sizeof(path), GALLERY_DIR "/%s", name);
    sd_lock();
    FILE *f = fopen(path, "rb");
    uint64_t content = UINT64_C(14695981039346656037);
    uint8_t chunk[1024];
    size_t total = 0, got_chunk;
    bool mono_image = true;
    while (f && (got_chunk = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        total += got_chunk;
        content = gallery_fingerprint(content, chunk, got_chunk);
        for (size_t j = 0; mono_image && j < got_chunk; j++)
            if (chunk[j] & 0xee) mono_image = false; /* only ink 0/1 in both nibbles */
        if (total > SCREEN_FRAME_BYTES) break;
    }
    if (!f || total != SCREEN_FRAME_BYTES || ferror(f) || fseek(f, 0, SEEK_SET) != 0) {
        if (f) fclose(f);
        sd_unlock(); gallery_forget_view(); runtime_display_end(); return ESP_FAIL;
    }
    const char *reason = gallery_refresh_reason(name, content);
    if (!reason) {
        esp_err_t err = fclose(f) == 0 ? ESP_OK : ESP_FAIL;
        sd_unlock();
        ESP_LOGI("gallery", "keep %s: physical image unchanged", name);
        runtime_display_end(); return err;
    }
    ESP_LOGI("gallery", "refresh %s: %s", name, reason);
    if (!gallery_invalidate_view()) {
        fclose(f); sd_unlock(); runtime_display_end(); return ESP_FAIL;
    }
    esp_err_t init = screen_driver_init();
    if (init != ESP_OK) { fclose(f); sd_unlock(); runtime_display_end(); return init; }
    esp_err_t result = ESP_OK;
    if (mono_image && screen_driver_mono_fast_enabled()) {
        /* Reuse the UI canvas; the driver owns the separate previous plane.
         * Decode the complete desired frame before displaying anything. */
        size_t offset = 0;
        while (offset < SCREEN_FRAME_BYTES) {
            size_t count = SCREEN_FRAME_BYTES - offset;
            if (count > sizeof(chunk)) count = sizeof(chunk);
            if (fread(chunk, 1, count, f) != count) { result = ESP_FAIL; break; }
            for (size_t j = 0; j < count; j++) {
                size_t at = offset + j;
                int x = SCREEN_WIDTH - 1 - at / (SCREEN_HEIGHT / 2);
                int y = (at % (SCREEN_HEIGHT / 2)) * 2;
                frame_set(gallery_frame, x, y, chunk[j] >> 4);
                frame_set(gallery_frame, x, y + 1, chunk[j] & 0x0f);
            }
            offset += count;
        }
        if (result == ESP_OK) {
            if (gallery.strip) draw_strip(i, n);
            ESP_LOGI("gallery", "black/white image via MonoFast: %s", name);
            result = screen_driver_show_mono_bitmap(gallery_frame, FRAME_UI_BYTES);
        }
    } else {
        screen_driver_mono_stash_lost();
        if (gallery.strip) { frame_fill(gallery_frame, SCREEN_COLOR_WHITE); draw_strip(i, n); }
        remote_frame_stream_t stream = {.file=f, .strip=gallery.strip};
        result = screen_driver_show_card_stream(remote_read_frame, &stream);
    }
    if (fclose(f) != 0 && result == ESP_OK) result = ESP_FAIL;
    if (result == ESP_OK) {
        gallery_view_saved(i, n, name, content);
        if (refreshed) *refreshed = true;
    }
    sd_unlock(); runtime_display_end();
    return result;
}

/* Black/white UI screens (picker, messages) go through here. */
esp_err_t gallery_show_ui_frame(uint8_t *f)
{
    if (!runtime_display_begin()) return ESP_ERR_INVALID_STATE;
    if (!gallery_invalidate_view()) { runtime_display_end(); return ESP_FAIL; }
    esp_err_t init = screen_driver_init();
    if (init != ESP_OK) { runtime_display_end(); return init; }
    esp_err_t err = screen_driver_show_mono_bitmap(f, FRAME_UI_BYTES);
    runtime_display_end();
    return err;
}

static esp_err_t show_message(const msg_bitmap_t *title, const char *hint)
{
    frame_fill(gallery_frame, SCREEN_COLOR_WHITE);
    frame_bitmap_centered(gallery_frame, title, SCREEN_HEIGHT / 2 - 30, SCREEN_COLOR_BLACK);
    if (hint) {
        int x = (SCREEN_WIDTH - frame_text_width(hint, 3)) / 2;
        frame_text(gallery_frame, x, SCREEN_HEIGHT / 2 + 40, hint, 3, SCREEN_COLOR_BLACK);
    }
    return gallery_show_ui_frame(gallery_frame);
}
esp_err_t gallery_show_message_no_tf(void) { return show_message(&k_msg_no_tf, "SEND A PHOTO OVER USB"); }

esp_err_t gallery_show_empty(void) { return show_message(&k_msg_no_img, NULL); }

static esp_err_t render_startup_frame(bool retain_if_possible)
{
    char name[GALLERY_NAME_MAX] = "";
    gallery_lock();
    int n = gallery.count, cur = gallery.current;
    if (n > 0) {
        if (cur < 0 || cur >= n) cur = gallery.current = 0;
        strlcpy(name, gallery.names[cur], sizeof(name));
    }
    gallery.force = false;  /* gallery_rescan(true) must not trigger a second boot draw. */
    gallery_unlock();

    esp_err_t err;
    bool refreshed = false;
    if (n == 0) {
        err = gallery_show_empty();
    } else if (retain_if_possible && gallery_display_matches(name)) {
        gallery_forget_view(); /* The frame is assumed, not physically verified here. */
        ESP_LOGI("gallery", "startup: retain unchanged %s", name);
        err = ESP_OK;
    } else {
        gallery_forget_view();
        err = gallery_render_index(cur, n, name, &refreshed);
    }
    if (err == ESP_OK && refreshed) gallery_save_position();
    if (err != ESP_OK) slideshow_frame_done(false);
    return err;
}

esp_err_t gallery_render_initial(void)
{
    /* Cold start and OTA validation must perform an actual physical refresh. */
    return render_startup_frame(false);
}

esp_err_t gallery_retain_initial(void)
{
    /* With the status strip disabled, preserve an unchanged physical frame. */
    return render_startup_frame(true);
}

/* Startup only: retain a verified unchanged frame unless the display settings or content changed. */
esp_err_t gallery_render_scheduled(const char *previous)
{
    char name[GALLERY_NAME_MAX] = "";
    gallery_lock();
    int n = gallery.count, found = gallery_find_locked(previous);
    int target = gallery_auto_target_locked(found);
    bool retained_only = target < 0 || target == found;
    if (target < 0) target = found >= 0 ? found : gallery.current;
    if (n > 0) strlcpy(name, gallery.names[target], sizeof(name));
    gallery.force = false;
    gallery_unlock();
    if (n == 0) return gallery_render_initial();
    if (retained_only && !gallery_display_matches(name)) retained_only = false;
    if (!retained_only) gallery_forget_view(); /* status strip or changed file needs fresh values */
    esp_err_t err = retained_only ? ESP_OK : gallery_render_index(target, n, name, NULL);
    if (err == ESP_OK) {
        gallery_lock(); gallery.current = target; gallery_unlock();
        if (!retained_only) gallery_save_position();
    }
    if (err != ESP_OK) slideshow_frame_done(false);
    return err;
}

/* On wake, a matching physical frame includes the last drawn status strip. */
static esp_err_t restore_wake_frame(const char *previous, bool remote_wake)
{
    char name[GALLERY_NAME_MAX] = "";
    gallery_lock();
    int n = gallery.count, found = gallery_find_locked(previous);
    if (remote_wake) {
        gallery.pending = 0;
        gallery.request[0] = 0;
    }
    if (found >= 0) {
        gallery.current = found;
        strlcpy(name, gallery.names[found], sizeof(name));
    } else if (remote_wake) {
        gallery.current = n > 0 ? 0 : -1;
    }
    if (found >= 0 || remote_wake) gallery.force = false;
    gallery_unlock();
    if (found < 0) return gallery_render_initial();
    if (gallery_display_matches(name)) return ESP_OK;
    gallery_forget_view();
    esp_err_t err = gallery_render_index(found, n, name, NULL);
    if (err == ESP_OK) gallery_save_position();
    if (err != ESP_OK) slideshow_frame_done(false);
    return err;
}

esp_err_t gallery_restore_retained(const char *previous)
{
    return restore_wake_frame(previous, false);
}

esp_err_t gallery_restore_remote(const char *previous)
{
    return restore_wake_frame(previous, true);
}
