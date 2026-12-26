#include "gallery_internal.h"
#include "runtime_state.h"
#include "slideshow.h"
#include "remote.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

gallery_state_t gallery = {0};
static SemaphoreHandle_t s_sd, s_state;
static TaskHandle_t s_task;
static bool s_ready;

bool gallery_is_ready(void) { return __atomic_load_n(&s_ready, __ATOMIC_ACQUIRE); }
void gallery_set_ready(bool ready) { runtime_set_ready(ready); __atomic_store_n(&s_ready, ready, __ATOMIC_RELEASE); }

static void publish_state(void)
{
    runtime_publish_gallery(gallery.current, gallery.count,
        gallery.current >= 0 && gallery.current < gallery.count ? gallery.names[gallery.current] : "", gallery.strip);
    gallery_selection_publish_locked();
}

void gallery_lock(void)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
}

void gallery_unlock(void)
{
    publish_state();
    xSemaphoreGive(s_state);
}

/* Caller holds the gallery state lock before reserving an upload guard. */
static bool upload_can_start(void)
{
    return !gallery.rendering && !gallery.pending && !gallery.request[0] && !gallery.force;
}

esp_err_t gallery_prepare(void)
{
    if (s_sd && s_state) return ESP_OK;
    s_sd = xSemaphoreCreateRecursiveMutex();
    s_state = xSemaphoreCreateMutex();
    if (!s_sd || !s_state) {
        if (s_sd) vSemaphoreDelete(s_sd);
        if (s_state) vSemaphoreDelete(s_state);
        s_sd = s_state = NULL;
        return ESP_ERR_NO_MEM;
    }
    gallery.current = -1;
    gallery.strip = true;
    return ESP_OK;
}

void sd_lock(void) { xSemaphoreTakeRecursive(s_sd, portMAX_DELAY); }
void sd_unlock(void) { xSemaphoreGiveRecursive(s_sd); }

esp_err_t gallery_init(void)
{
    esp_err_t err = gallery_prepare();
    if (err != ESP_OK) return err;
    gallery_rescan(true);
    gallery_load_position();
    publish_state();
    return ESP_OK;
}

static void gallery_task(void *arg)
{
    (void)arg;
    /* Main has rendered or intentionally retained the initial frame. */
    bool empty_shown = gallery.count == 0;
    TickType_t wait = portMAX_DELAY;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, wait);
        if ((wait = gallery_picker_step()) != portMAX_DELAY) continue;
        for (;;) {      /* drain: presses during a refresh coalesce */
            gallery_lock();
            int n = gallery.count, target = gallery.current;
            if (gallery.request[0]) {
                int requested = gallery_find_locked(gallery.request);
                if (requested >= 0) target = requested;
                gallery.request[0] = 0;
            }
            if (n > 0) {
                if (target < 0) target = gallery.pending > 0 ? -1 : 0;
                target = ((target + gallery.pending) % n + n) % n;  /* wrap both ends */
            }
            bool changed = n > 0 && (target != gallery.current || empty_shown || gallery.force || gallery.pending);
            gallery.pending = 0;
            gallery.force = false;
            char name[GALLERY_NAME_MAX] = "";
            if (n > 0) strcpy(name, gallery.names[target]);
            if (changed) gallery.rendering = true;
            gallery_unlock();
            if (n == 0) {
                if (!empty_shown) {
                    if (gallery_show_empty() == ESP_ERR_INVALID_STATE) {
                        vTaskDelay(pdMS_TO_TICKS(20)); continue;
                    }
                    empty_shown = true;
                }
                break;
            }
            empty_shown = false;
            if (!changed) break;
            bool refreshed;
            esp_err_t render_err = gallery_render_index(target, n, name, &refreshed);
            gallery_lock();
            bool save = render_err == ESP_OK && (refreshed || target != gallery.current);
            if (render_err == ESP_OK) gallery.current = target;
            gallery_unlock();
            if (save) gallery_save_position();
            if (render_err != ESP_OK && render_err != ESP_ERR_INVALID_STATE) slideshow_frame_done(false);
            gallery_lock();
            gallery.rendering = false;
            if (render_err == ESP_ERR_INVALID_STATE) {
                gallery.force = true;
                if (!gallery.request[0] && !gallery.pending) strlcpy(gallery.request, name, sizeof(gallery.request));
            }
            gallery_unlock();
            if (render_err != ESP_ERR_INVALID_STATE && runtime_remote_operation_pending()) {
                runtime_remote_operation_end(); remote_render_done(render_err == ESP_OK);
            }
            if (render_err == ESP_ERR_INVALID_STATE) vTaskDelay(pdMS_TO_TICKS(20));
            gallery_lock();
            bool more = gallery.pending != 0 || gallery.request[0] || gallery.force;
            gallery_unlock();
            if (!more) break;
        }
    }
}

esp_err_t gallery_start_task(void)
{
    return xTaskCreate(gallery_task, "gallery", 6144, NULL, 4, &s_task) == pdPASS
        ? ESP_OK : ESP_ERR_NO_MEM;
}

void gallery_kick(void) { if (s_task) xTaskNotifyGive(s_task); }

void gallery_nav(int delta)
{
    gallery_lock();
    if (runtime_input_blocked()) { gallery_unlock(); return; }
    gallery_picker_close_locked();
    gallery.pending += delta;
    gallery_unlock();
    slideshow_activity();
    gallery_kick();
}

esp_err_t gallery_show_name(const char *name)
{
    gallery_lock();
    if (runtime_input_blocked()) { gallery_unlock(); return ESP_ERR_INVALID_STATE; }
    int found = gallery_find_locked(name);
    if (found >= 0) {
        gallery_picker_close_locked();
        strlcpy(gallery.request, name, sizeof(gallery.request));
        gallery.pending = 0;
        gallery.force = true;
    }
    gallery_unlock();
    if (found < 0) return ESP_ERR_NOT_FOUND;
    slideshow_activity();
    gallery_kick();
    return ESP_OK;
}

void gallery_set_strip(bool on)
{
    gallery_lock();
    if (runtime_input_blocked()) { gallery_unlock(); return; }
    if (gallery.strip == on) { gallery_unlock(); return; }
    gallery.strip = on;
    gallery.force = true;
    gallery_unlock();
    gallery_save_position();
    slideshow_activity();
    gallery_kick();
}

void gallery_get_state(int *cur, int *n, char *name, size_t cap, bool *strip)
{
    gallery_lock();
    *cur = gallery.current; *n = gallery.count; *strip = gallery.strip;
    strlcpy(name, (gallery.current >= 0 && gallery.current < gallery.count) ? gallery.names[gallery.current] : "", cap);
    gallery_unlock();
}

bool gallery_upload_session_begin(void)
{
    gallery_lock();
    bool ok = upload_can_start() && !gallery_picker_open() &&
              runtime_session_begin(esp_timer_get_time() / 1000);
    gallery_unlock();
    return ok;
}
bool gallery_upload_file_begin(void)
{
    gallery_lock();
    bool ok = upload_can_start() && !gallery_picker_open() &&
              runtime_file_begin(esp_timer_get_time() / 1000);
    gallery_unlock();
    return ok;
}

bool gallery_auto_next(void)
{
    gallery_lock();
    int target = gallery_auto_target_locked(gallery.current);
    bool ok = s_ready && target >= 0 && target != gallery.current && !gallery_picker_open() && upload_can_start() &&
              !runtime_input_blocked() && slideshow_due();
    if (ok) strlcpy(gallery.request, gallery.names[target], sizeof(gallery.request));
    gallery_unlock();
    if (ok) gallery_kick();
    return ok;
}

bool gallery_sleep_begin(void)
{
    gallery_lock();
    bool ok = s_ready && !gallery_picker_open() && upload_can_start() && runtime_sleep_begin();
    gallery_unlock();
    return ok;
}

esp_err_t gallery_remote_request(int delta, const char *name)
{
    gallery_lock();
    int found = name ? gallery_find_locked(name) : -1;
    esp_err_t err = !s_ready ? ESP_ERR_INVALID_STATE :
        !gallery.count || (name && found < 0) ? ESP_ERR_NOT_FOUND :
        !upload_can_start() || runtime_input_blocked() ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK && !runtime_remote_operation_begin()) err = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        gallery_picker_close_locked(); gallery.force = true;
        if (name) strlcpy(gallery.request, name, sizeof(gallery.request)); else gallery.pending = delta;
    }
    gallery_unlock();
    if (err == ESP_OK) { slideshow_activity(); gallery_kick(); }
    return err;
}
