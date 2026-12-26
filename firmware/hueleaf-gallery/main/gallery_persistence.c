#include "gallery_internal.h"
#include "slideshow.h"
#include "screen_driver.h"
#include "nvs.h"
#include "esp_attr.h"
#include <stdio.h>
#include <string.h>

#define NVS_NS "hlgal"            /* own namespace inside the shared stock NVS */

/* Physical ink survives sleep; controller RAM/MonoFast baselines do not.
 * Never use the logical current index alone as evidence of displayed content. */
#define VIEW_MAGIC 0x56494531u
static RTC_DATA_ATTR struct {
    uint32_t magic, inverse;
    uint64_t content;
    char name[GALLERY_NAME_MAX];
    int cur, count;
    bool strip;
    uint64_t checksum;
} s_view;

/* A normal reset loses the RTC view record, while the ink remains visible.
 * Keep a conservative persistent identity of the last successful image
 * refresh so a no-status-bar boot can avoid redrawing an unchanged frame. */
typedef struct {
    bool valid;
    uint64_t content;
    char name[GALLERY_NAME_MAX];
    int cur, count;
    bool strip;
} persisted_view_t;
static persisted_view_t s_persisted_view;
static bool s_persisted_view_loaded;
/* Last completed photograph, independent of the menu currently covering it. */
static char s_last_photo[GALLERY_NAME_MAX];
static uint64_t s_last_content;
uint64_t gallery_fingerprint(uint64_t hash, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len--) hash = (hash ^ *p++) * UINT64_C(1099511628211);
    return hash;
}
static uint64_t view_checksum(void)
{
    return gallery_fingerprint(UINT64_C(14695981039346656037), &s_view, offsetof(__typeof__(s_view), checksum));
}

static void persisted_view_load(void)
{
    memset(&s_persisted_view, 0, sizeof(s_persisted_view));
    s_persisted_view_loaded = false;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    s_persisted_view_loaded = true;

    uint8_t valid = 0, strip = 0;
    int32_t cur = 0, count = 0;
    size_t len = sizeof(s_persisted_view.name);
    (void)nvs_get_u8(h, "dvalid", &valid);
    bool good = nvs_get_str(h, "dname", s_persisted_view.name, &len) == ESP_OK &&
                nvs_get_u64(h, "dhash", &s_persisted_view.content) == ESP_OK &&
                nvs_get_i32(h, "dcur", &cur) == ESP_OK &&
                nvs_get_i32(h, "dcount", &count) == ESP_OK &&
                nvs_get_u8(h, "dstrip", &strip) == ESP_OK &&
                memchr(s_persisted_view.name, 0, sizeof(s_persisted_view.name));
    if (good) {
        s_persisted_view.valid = valid == 1;
        strlcpy(s_last_photo, s_persisted_view.name, sizeof(s_last_photo));
        s_last_content = s_persisted_view.content;
        s_persisted_view.cur = cur;
        s_persisted_view.count = count;
        s_persisted_view.strip = strip != 0;
    } else {
        memset(&s_persisted_view, 0, sizeof(s_persisted_view));
    }
    nvs_close(h);
}

static bool persisted_view_invalidate(void)
{
    if (!s_persisted_view_loaded) persisted_view_load();
    if (s_persisted_view_loaded && !s_persisted_view.valid) return true;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool good = nvs_set_u8(h, "dvalid", 0) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (good) {
        s_persisted_view.valid = false;
        s_persisted_view_loaded = true;
    }
    return good;
}

static bool file_fingerprint(const char *name, uint64_t *out)
{
    char path[GALLERY_NAME_MAX + 16];
    snprintf(path, sizeof(path), GALLERY_DIR "/%s", name);
    uint8_t chunk[1024];
    uint64_t content = UINT64_C(14695981039346656037);
    size_t total = 0, got;
    bool good = false;

    sd_lock();
    FILE *f = fopen(path, "rb");
    while (f && (got = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        total += got;
        content = gallery_fingerprint(content, chunk, got);
        if (total > SCREEN_FRAME_BYTES) break;
    }
    if (f) {
        good = total == SCREEN_FRAME_BYTES && !ferror(f) && fgetc(f) == EOF && !ferror(f);
        if (fclose(f) != 0) good = false;
    }
    sd_unlock();
    if (good && out) *out = content;
    return good;
}

bool gallery_display_matches(const char *name)
{
    bool rtc_match = s_view.magic == VIEW_MAGIC && s_view.inverse == ~VIEW_MAGIC &&
                     s_view.checksum == view_checksum() && s_view.strip == gallery.strip &&
                     !strcmp(s_view.name, name);
    bool nvs_match = s_persisted_view_loaded && s_persisted_view.valid &&
                     s_persisted_view.strip == gallery.strip && !strcmp(s_persisted_view.name, name);
    if (!rtc_match && !nvs_match) return false;

    uint64_t content;
    if (!file_fingerprint(name, &content)) return false;
    return (rtc_match && content == s_view.content) ||
           (nvs_match && content == s_persisted_view.content);
}

void gallery_boot_init(bool retained)
{
    if (!retained || s_view.magic != VIEW_MAGIC || s_view.inverse != ~VIEW_MAGIC ||
        !memchr(s_view.name, 0, sizeof(s_view.name)) || s_view.checksum != view_checksum())
        s_view.magic = 0;
}
void gallery_view_saved(int cur, int count, const char *name, uint64_t content)
{
    memset(&s_view, 0, sizeof(s_view));
    s_view.magic = VIEW_MAGIC; s_view.inverse = ~VIEW_MAGIC;
    s_view.content = content; s_view.cur = cur; s_view.count = count; s_view.strip = gallery.strip;
    strlcpy(s_view.name, name, sizeof(s_view.name));
    s_view.checksum = view_checksum();
    bool changed = strcmp(s_last_photo, name) || s_last_content != content;
    strlcpy(s_last_photo, name, sizeof(s_last_photo));
    s_last_content = content;
    if (changed) slideshow_frame_done(true);
}

const char *gallery_refresh_reason(const char *name, uint64_t content)
{
    if (s_view.magic != VIEW_MAGIC) return "unknown/covered frame";
    if (strcmp(s_view.name, name)) return "different image";
    if (s_view.content != content) return "file updated";
    return s_view.strip != gallery.strip ? "strip changed" : NULL;
}

void gallery_forget_view(void)
{
    s_view.magic = 0;
}

bool gallery_invalidate_view(void)
{
    if (!persisted_view_invalidate()) return false;
    s_view.magic = 0;
    return true;
}

void gallery_load_position(void)
{
    char name[GALLERY_NAME_MAX] = "";
    int32_t idx = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(name);
        nvs_get_str(h, "cur", name, &len);
        nvs_get_i32(h, "curi", &idx);
        uint8_t st = 1;
        if (nvs_get_u8(h, "strip", &st) == ESP_OK) gallery.strip = st;
        nvs_close(h);
    }
    persisted_view_load();
    /* Keyed by file name: deleting other files doesn't shift the position.
     * If the file itself is gone, fall back to the old numeric slot. */
    gallery.current = gallery_find_locked(name);
    if (gallery.current < 0 && gallery.count) gallery.current = idx >= 0 && idx < gallery.count ? idx : 0;
}

void gallery_save_position(void)
{
    char name[GALLERY_NAME_MAX] = "";
    persisted_view_t shown = {0};
    gallery_lock();
    int cur = gallery.current;
    bool strip = gallery.strip;
    if (cur >= 0 && cur < gallery.count) strlcpy(name, gallery.names[cur], sizeof(name));
    gallery_unlock();
    if (s_view.magic == VIEW_MAGIC && s_view.inverse == ~VIEW_MAGIC &&
        s_view.checksum == view_checksum()) {
        shown.valid = true;
        shown.content = s_view.content;
        shown.cur = s_view.cur;
        shown.count = s_view.count;
        shown.strip = s_view.strip;
        strlcpy(shown.name, s_view.name, sizeof(shown.name));
    }

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    bool good = true;
    if (name[0] && nvs_set_str(h, "cur", name) != ESP_OK) good = false;
    if (nvs_set_i32(h, "curi", cur) != ESP_OK || nvs_set_u8(h, "strip", strip) != ESP_OK)
        good = false;
    if (shown.valid) {
        if (nvs_set_str(h, "dname", shown.name) != ESP_OK ||
            nvs_set_u64(h, "dhash", shown.content) != ESP_OK ||
            nvs_set_i32(h, "dcur", shown.cur) != ESP_OK ||
            nvs_set_i32(h, "dcount", shown.count) != ESP_OK ||
            nvs_set_u8(h, "dstrip", shown.strip ? 1 : 0) != ESP_OK ||
            nvs_set_u8(h, "dvalid", 1) != ESP_OK)
            good = false;
    }
    if (good && nvs_commit(h) != ESP_OK) good = false;
    nvs_close(h);
    if (good && shown.valid) {
        s_persisted_view = shown;
        s_persisted_view_loaded = true;
    }
}
