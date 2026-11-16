#include "gallery.h"
#include "runtime_state.h"
#include "slideshow.h"
#include "remote.h"
#include "esp_timer.h"
#include "tap.h"
#include <dirent.h>
#include <errno.h>
#include <unistd.h>
#include "file_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "axp2101.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "frame.h"
#include "nvs.h"
#include "pcf8563.h"
#include "screen_driver.h"
#include "esp_attr.h"

static const char *TAG = "gallery";
#define NVS_NS "hlgal"            /* own namespace inside the shared stock NVS */
/* Shared label bounds with the picker (layout mirrors hlpicker.py). */
#define PK_ROW_H      40
#define PK_LABEL_X    68
#define PK_LABEL_MAX  (5 + 255 + 4 + 51 * 32)

static char s_names[GALLERY_MAX][GALLERY_NAME_MAX];
static int s_n, s_cur = -1;
static bool s_selected[GALLERY_MAX], s_selection_custom, s_selection_fault;
#define SELECTION_HEADER "HLSEL1\n"
#define SELECTION_TMP GALLERY_DIR "/.slideshow.tmp"
/* Lost USB replies may retry a committed save using its old snapshot token. */
static struct {
    uint64_t before, after;
    uint16_t total;
    uint8_t bits[GALLERY_SELECTION_BYTES];
} s_selection_commit;
static bool s_strip = true;
static uint8_t s_frame[FRAME_UI_BYTES];
static SemaphoreHandle_t s_sd, s_state;
static TaskHandle_t s_task;
static int s_pending;                       /* accumulated nav delta */
static char s_request[GALLERY_NAME_MAX];    /* explicit show(name) */
static bool s_force;                         /* recheck content even at same index */
static volatile bool s_rendering;            /* image refresh in progress */
static bool s_ready;
static void kick(void);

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
static uint64_t fingerprint(uint64_t hash, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len--) hash = (hash ^ *p++) * UINT64_C(1099511628211);
    return hash;
}
static uint64_t view_checksum(void)
{
    return fingerprint(UINT64_C(14695981039346656037), &s_view, offsetof(__typeof__(s_view), checksum));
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
        content = fingerprint(content, chunk, got);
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

static bool display_frame_matches(const char *name)
{
    bool rtc_match = s_view.magic == VIEW_MAGIC && s_view.inverse == ~VIEW_MAGIC &&
                     s_view.checksum == view_checksum() && s_view.strip == s_strip &&
                     !strcmp(s_view.name, name);
    bool nvs_match = s_persisted_view_loaded && s_persisted_view.valid &&
                     s_persisted_view.strip == s_strip && !strcmp(s_persisted_view.name, name);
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
static void view_saved(int cur, int count, const char *name, uint64_t content)
{
    memset(&s_view, 0, sizeof(s_view));
    s_view.magic = VIEW_MAGIC; s_view.inverse = ~VIEW_MAGIC;
    s_view.content = content; s_view.cur = cur; s_view.count = count; s_view.strip = s_strip;
    strlcpy(s_view.name, name, sizeof(s_view.name));
    s_view.checksum = view_checksum();
    bool changed = strcmp(s_last_photo, name) || s_last_content != content;
    strlcpy(s_last_photo, name, sizeof(s_last_photo));
    s_last_content = content;
    if (changed) slideshow_frame_done(true);
}

bool gallery_is_ready(void) { return __atomic_load_n(&s_ready, __ATOMIC_ACQUIRE); }
void gallery_set_ready(bool ready) { runtime_set_ready(ready); __atomic_store_n(&s_ready, ready, __ATOMIC_RELEASE); }

static void publish_state(void)
{
    runtime_publish_gallery(s_cur, s_n,
        s_cur >= 0 && s_cur < s_n ? s_names[s_cur] : "", s_strip);
    int selected = 0;
    for (int i = 0; i < s_n; i++) selected += s_selected[i];
    runtime_publish_slideshow(selected, s_cur >= 0 && s_cur < s_n && s_selected[s_cur],
                              s_selection_custom, s_selection_fault);
}
static void state_unlock(void)
{
    publish_state();
    xSemaphoreGive(s_state);
}

/* Caller holds the gallery state lock before reserving an upload guard. */
static bool upload_can_start(void)
{
    return !s_rendering && !s_pending && !s_request[0] && !s_force;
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
    return ESP_OK;
}
static char s_last_time[24] = "--:--";

void sd_lock(void) { xSemaphoreTakeRecursive(s_sd, portMAX_DELAY); }
void sd_unlock(void) { xSemaphoreGiveRecursive(s_sd); }

static int cmp_name(const void *a, const void *b) { return strcmp(a, b); }

static bool valid_entry(const char *n)
{
    size_t l = strlen(n);
    if (l < 5 || l >= GALLERY_NAME_MAX || n[0] == '.' || strcasecmp(n + l - 4, ".bin")) return false;
    char path[GALLERY_NAME_MAX + 16];
    struct stat st;
    snprintf(path, sizeof(path), GALLERY_DIR "/%s", n);
    return stat(path, &st) == 0 && st.st_size == SCREEN_FRAME_BYTES;
}

static void nvs_save(void)
{
    char name[GALLERY_NAME_MAX] = "";
    persisted_view_t shown = {0};
    xSemaphoreTake(s_state, portMAX_DELAY);
    int cur = s_cur;
    bool strip = s_strip;
    if (cur >= 0 && cur < s_n) strlcpy(name, s_names[cur], sizeof(name));
    state_unlock();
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

/* Caller owns SD and state locks. Absence means legacy all-images mode;
 * a header-only file is an explicit empty list. Corruption fails closed. */
static void selection_load(void)
{
    memset(s_selected, 0, sizeof(s_selected));
    s_selection_custom = s_selection_fault = false;
    if (!file_store_recover(GALLERY_SELECTION_PATH)) { s_selection_fault = true; return; }
    FILE *f = fopen(GALLERY_SELECTION_PATH, "rb");
    if (!f) {
        if (errno == ENOENT) {
            for (int i = 0; i < s_n; i++) s_selected[i] = true;
        } else s_selection_fault = true;
        return;
    }
    s_selection_custom = true;
    char line[GALLERY_NAME_MAX];
    bool good = true;
    for (size_t i = 0; i < sizeof(SELECTION_HEADER) - 1; i++)
        if (fgetc(f) != SELECTION_HEADER[i]) good = false;
    int entries = 0, c;
    size_t len = 0;
    while (good && (c = fgetc(f)) != EOF) {
        if (c != '\n') {
            if (len >= sizeof(line) - 1 || c < 32) { good = false; break; }
            line[len++] = (char)c;
            continue;
        }
        if (++entries > GALLERY_MAX) { good = false; break; }
        line[len] = 0;
        if (len < 5 || len >= GALLERY_NAME_MAX || line[0] == '.' ||
            strcasecmp(line + len - 4, ".bin")) { good = false; break; }
        for (size_t i = 0; i < len; i++)
            if ((unsigned char)line[i] < 32 || line[i] == '/' || line[i] == '\\') good = false;
        for (int i = 0; good && i < s_n; i++)
            if (!strcmp(line, s_names[i])) s_selected[i] = true;
        len = 0;
    }
    if (len || ferror(f)) good = false;
    if (fclose(f) != 0) good = false;
    s_selection_fault = !good;
    if (!good) memset(s_selected, 0, sizeof(s_selected));
}

/* The token identifies names, order, selection and fault state, not transient
 * display position. All pages and the compact save must refer to that snapshot. */
static uint64_t selection_token(void)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (int i = 0; i < s_n; i++) {
        for (const unsigned char *p = (const unsigned char *)s_names[i]; ; p++) {
            hash = (hash ^ *p) * UINT64_C(1099511628211);
            if (!*p) break;
        }
        hash = (hash ^ s_selected[i]) * UINT64_C(1099511628211);
    }
    hash = (hash ^ s_selection_custom) * UINT64_C(1099511628211);
    hash = (hash ^ s_selection_fault) * UINT64_C(1099511628211);
    return hash ? hash : 1;
}

/* Reject malformed UTF-8, embedded NUL and control characters. Whitespace in
 * otherwise valid names is preserved; blank names fall back in the client. */
static bool label_utf8_valid(const uint8_t *text, size_t len)
{
    for (size_t i = 0; i < len;) {
        uint32_t cp = text[i++], min = 0;
        int extra = 0;
        if (cp >= 0xc2 && cp <= 0xdf) { cp &= 0x1f; extra = 1; min = 0x80; }
        else if (cp >= 0xe0 && cp <= 0xef) { cp &= 0x0f; extra = 2; min = 0x800; }
        else if (cp >= 0xf0 && cp <= 0xf4) { cp &= 7; extra = 3; min = 0x10000; }
        else if (cp >= 0x80) return false;
        if (i + extra > len) return false;
        while (extra--) {
            uint8_t c = text[i++];
            if ((c & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (c & 0x3f);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) ||
            (cp < 32 && cp != '\t' && cp != '\n' && cp != '\r') || cp == 0x7f) return false;
    }
    return true;
}

/* Caller owns SD. Read only the bounded text/header, validate the bitmap's
 * dimensions/file length without bringing the bitmap into the BLE response. */
static size_t label_read(const char *name, uint8_t text[255])
{
    char path[GALLERY_NAME_MAX + 32];
    uint8_t hdr[5], dims[4];
    gallery_label_path(path, sizeof(path), name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = 0;
    if (fread(hdr, 1, 5, f) == 5 && !memcmp(hdr, "HLL1", 4) && hdr[4] &&
        fread(text, 1, hdr[4], f) == hdr[4] && fread(dims, 1, 4, f) == 4) {
        unsigned w = dims[0] | dims[1] << 8, h = dims[2] | dims[3] << 8;
        size_t expected = 9u + hdr[4] + ((w + 7) / 8) * h;
        if (w && w <= SCREEN_WIDTH - PK_LABEL_X && h && h < PK_ROW_H &&
            expected <= PK_LABEL_MAX && label_utf8_valid(text, hdr[4]) &&
            !fseek(f, 0, SEEK_END) && ftell(f) == (long)expected && !ferror(f)) n = hdr[4];
    }
    if (fclose(f) != 0) n = 0;
    return n;
}

static esp_err_t selection_read(uint16_t start, uint64_t token, uint8_t *out, size_t cap, size_t *len, bool labels)
{
    if (cap < 15) return ESP_ERR_INVALID_ARG;
    if (labels) sd_lock();
    xSemaphoreTake(s_state, portMAX_DELAY);
    uint64_t current = selection_token();
    if ((token && token != current) || start > s_n) {
        state_unlock();
        if (labels) sd_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(current >> (8 * i));
    out[8] = (uint8_t)s_n; out[9] = (uint8_t)(s_n >> 8);
    out[10] = (uint8_t)start; out[11] = (uint8_t)(start >> 8);
    out[14] = s_selection_custom | (s_selection_fault << 1);
    size_t off = 15;
    int count = 0;
    for (int i = start; i < s_n && count < 64; i++, count++) {
        size_t n = strlen(s_names[i]);
        uint8_t text[255];
        size_t label_len = labels ? label_read(s_names[i], text) : 0;
        if (off + 2 + n + (labels ? 1 + label_len : 0) > cap) break;
        out[off++] = s_selected[i]; out[off++] = (uint8_t)n;
        memcpy(out + off, s_names[i], n); off += n;
        if (labels) {
            out[off++] = (uint8_t)label_len;
            memcpy(out + off, text, label_len); off += label_len;
        }
    }
    out[12] = (uint8_t)count; out[13] = (uint8_t)(count >> 8);
    *len = off;
    bool stalled = labels && start < s_n && !count;
    state_unlock();
    if (labels) sd_unlock();
    return stalled ? ESP_ERR_INVALID_ARG : ESP_OK;
}

esp_err_t gallery_selection_read(uint16_t start, uint64_t token, uint8_t *out, size_t cap, size_t *len)
{
    return selection_read(start, token, out, cap, len, false);
}

esp_err_t gallery_selection_labels_read(uint16_t start, uint64_t token, uint8_t *out, size_t cap, size_t *len)
{
    return selection_read(start, token, out, cap, len, true);
}

esp_err_t gallery_selection_save(uint64_t token, uint16_t total, const uint8_t *bits, size_t len)
{
    sd_lock();
    xSemaphoreTake(s_state, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    uint64_t current = selection_token();
    if (total > GALLERY_MAX || len != (total + 7u) / 8 ||
        (total % 8 && (bits[len - 1] >> (total % 8)))) err = ESP_ERR_INVALID_ARG;
    else if (token != current || total != s_n) {
        bool retry = token == s_selection_commit.before && current == s_selection_commit.after &&
                     total == s_selection_commit.total && !memcmp(bits, s_selection_commit.bits, len);
        state_unlock(); sd_unlock();
        return retry ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    if (err != ESP_OK) { state_unlock(); sd_unlock(); return err; }
    FILE *f = fopen(SELECTION_TMP, "wb");
    bool good = f != NULL;
    if (f) {
        good = fputs(SELECTION_HEADER, f) >= 0;
        for (int i = 0; good && i < s_n; i++)
            if (bits[i / 8] & (1u << (i % 8)))
                good = fprintf(f, "%s\n", s_names[i]) >= 0;
        if (fflush(f) != 0) good = false;
        if (fsync(fileno(f)) != 0) good = false;
        if (fclose(f) != 0) good = false;
        if (good) good = file_store_replace(SELECTION_TMP, GALLERY_SELECTION_PATH);
    }
    if (good) {
        for (int i = 0; i < s_n; i++) s_selected[i] = (bits[i / 8] & (1u << (i % 8))) != 0;
        s_selection_custom = true; s_selection_fault = false;
        s_selection_commit.before = token; s_selection_commit.after = selection_token();
        s_selection_commit.total = total;
        memcpy(s_selection_commit.bits, bits, len);
    } else unlink(SELECTION_TMP);
    state_unlock();
    sd_unlock();
    if (good) { runtime_invalidate_space(); slideshow_activity(); }
    return good ? ESP_OK : ESP_FAIL;
}

/* Caller holds state lock. Scan the complete gallery order, wrapping once. */
static int auto_target(int previous)
{
    if (s_selection_fault) return -1;
    for (int step = 1; step <= s_n; step++) {
        int i = (previous + step) % s_n;
        if (s_selected[i]) return i;
    }
    return -1;
}

/* Optional index.txt (one file name per line) sets the order; files not
 * listed follow alphabetically. Unknown/invalid lines are skipped. */
int gallery_rescan(bool redraw)
{
    sd_lock();
    xSemaphoreTake(s_state, portMAX_DELAY);
    char keep[GALLERY_NAME_MAX] = "";
    if (s_cur >= 0 && s_cur < s_n) strcpy(keep, s_names[s_cur]);
    mkdir(GALLERY_DIR, 0777);
    s_n = 0;
    FILE *ix = fopen(GALLERY_INDEX, "r");
    if (ix) {
        char line[GALLERY_NAME_MAX + 8];
        while (s_n < GALLERY_MAX && fgets(line, sizeof(line), ix)) {
            line[strcspn(line, "\r\n")] = 0;
            bool dup = false;
            for (int i = 0; i < s_n && !dup; i++) dup = !strcmp(s_names[i], line);
            if (!dup && valid_entry(line)) strcpy(s_names[s_n++], line);
        }
        fclose(ix);
    }
    /* Files not named in index.txt (e.g. freshly uploaded) follow, sorted. */
    int listed = s_n;
    DIR *d = opendir(GALLERY_DIR);
    struct dirent *e;
    while (d && s_n < GALLERY_MAX && (e = readdir(d))) {
        if (!valid_entry(e->d_name)) continue;
        bool dup = false;
        for (int i = 0; i < listed && !dup; i++) dup = !strcmp(s_names[i], e->d_name);
        if (!dup) strcpy(s_names[s_n++], e->d_name);
    }
    if (d) closedir(d);
    if (s_n > listed) qsort(s_names[listed], s_n - listed, GALLERY_NAME_MAX, cmp_name);
    int found = -1;
    for (int i = 0; keep[0] && i < s_n; i++) if (!strcmp(s_names[i], keep)) found = i;
    if (found >= 0) s_cur = found;
    else if (s_cur >= s_n) s_cur = s_n - 1;
    selection_load();
    int n = s_n;
    state_unlock();
    sd_unlock();
    ESP_LOGI(TAG, "scan: %d images", n);
    if (redraw) {
        xSemaphoreTake(s_state, portMAX_DELAY);
        s_force = true;
        state_unlock();
        kick();
    }
    return n;
}

esp_err_t gallery_init(void)
{
    esp_err_t err = gallery_prepare();
    if (err != ESP_OK) return err;
    gallery_rescan(true);
    char name[GALLERY_NAME_MAX] = "";
    int32_t idx = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(name);
        nvs_get_str(h, "cur", name, &len);
        nvs_get_i32(h, "curi", &idx);
        uint8_t st = 1;
        if (nvs_get_u8(h, "strip", &st) == ESP_OK) s_strip = st;
        nvs_close(h);
    }
    persisted_view_load();
    /* Keyed by file name: deleting other files doesn't shift the position.
     * If the file itself is gone, fall back to the old numeric slot. */
    s_cur = -1;
    for (int i = 0; i < s_n; i++) if (!strcmp(s_names[i], name)) s_cur = i;
    if (s_cur < 0 && s_n) s_cur = idx >= 0 && idx < s_n ? idx : 0;
    publish_state();
    return ESP_OK;
}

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
    frame_rect(s_frame, 0, y0, SCREEN_WIDTH, FRAME_STRIP_H, SCREEN_COLOR_WHITE);
    frame_rect(s_frame, 0, y0, SCREEN_WIDTH, 1, SCREEN_COLOR_BLACK);
    /* battery glyph + % (left), n/N (centre), RTC time (right) */
    frame_rect(s_frame, 8, ty, 22, 14, SCREEN_COLOR_BLACK);
    frame_rect(s_frame, 10, ty + 2, 18, 10, SCREEN_COLOR_WHITE);
    if (soc > 0) frame_rect(s_frame, 11, ty + 3, 16 * soc / 100 + 1, 8,
                            soc <= 15 ? SCREEN_COLOR_RED : SCREEN_COLOR_BLACK);
    frame_rect(s_frame, 30, ty + 4, 3, 6, SCREEN_COLOR_BLACK);
    frame_text(s_frame, 40, ty, bat, 2, SCREEN_COLOR_BLACK);
    frame_text(s_frame, (SCREEN_WIDTH - frame_text_width(pos, 2)) / 2, ty, pos, 2, SCREEN_COLOR_BLACK);
    frame_text(s_frame, SCREEN_WIDTH - 8 - frame_text_width(s_last_time, 2), ty, s_last_time, 2, SCREEN_COLOR_BLACK);
}

#ifdef CONFIG_HL_REMOTE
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
        uint8_t a = (s_frame[pixel >> 3] & (0x80 >> (pixel & 7))) ? 1 : 0;
        pixel++;
        uint8_t b = (s_frame[pixel >> 3] & (0x80 >> (pixel & 7))) ? 1 : 0;
        out[i] = (a << 4) | b;
    }
    s->offset += count; *received = count; return ESP_OK;
}
#endif

static esp_err_t render_index(int i, int n, const char *name, bool *refreshed)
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
#ifdef CONFIG_HL_REMOTE
    bool mono_image = true;
#endif
    while (f && (got_chunk = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        total += got_chunk;
        content = fingerprint(content, chunk, got_chunk);
#ifdef CONFIG_HL_REMOTE
        for (size_t j = 0; mono_image && j < got_chunk; j++)
            if (chunk[j] & 0xee) mono_image = false; /* only ink 0/1 in both nibbles */
#endif
        if (total > SCREEN_FRAME_BYTES) break;
    }
    if (!f || total != SCREEN_FRAME_BYTES || ferror(f) || fseek(f, 0, SEEK_SET) != 0) {
        if (f) fclose(f);
        sd_unlock(); s_view.magic = 0; runtime_display_end(); return ESP_FAIL;
    }
    if (s_view.magic == VIEW_MAGIC && !strcmp(s_view.name, name) && s_view.content == content &&
        s_view.strip == s_strip) {
        esp_err_t err = fclose(f) == 0 ? ESP_OK : ESP_FAIL;
        sd_unlock();
        ESP_LOGI(TAG, "keep %s: physical image unchanged", name);
        runtime_display_end(); return err;
    }
    ESP_LOGI(TAG, "refresh %s: %s", name, s_view.magic != VIEW_MAGIC ? "unknown/covered frame" :
        strcmp(s_view.name, name) ? "different image" : s_view.content != content ? "file updated" : "strip changed");
    if (!persisted_view_invalidate()) {
        fclose(f); sd_unlock(); runtime_display_end(); return ESP_FAIL;
    }
    s_view.magic = 0;  /* Any unsuccessful display must be retried. */
#ifdef CONFIG_HL_REMOTE
    esp_err_t init = screen_driver_init();
    if (init != ESP_OK) { fclose(f); sd_unlock(); runtime_display_end(); return init; }
#endif
#ifdef CONFIG_HL_REMOTE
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
                frame_set(s_frame, x, y, chunk[j] >> 4);
                frame_set(s_frame, x, y + 1, chunk[j] & 0x0f);
            }
            offset += count;
        }
        if (result == ESP_OK) {
            if (s_strip) draw_strip(i, n);
            ESP_LOGI(TAG, "black/white image via MonoFast: %s", name);
            result = screen_driver_show_mono_bitmap(s_frame, FRAME_UI_BYTES);
        }
    } else {
        screen_driver_mono_stash_lost();
        if (s_strip) { frame_fill(s_frame, SCREEN_COLOR_WHITE); draw_strip(i, n); }
        remote_frame_stream_t stream = {.file=f, .strip=s_strip};
        result = screen_driver_show_card_stream(remote_read_frame, &stream);
    }
    if (fclose(f) != 0 && result == ESP_OK) result = ESP_FAIL;
    if (result == ESP_OK) {
        view_saved(i, n, name, content);
        if (refreshed) *refreshed = true;
    }
    sd_unlock(); runtime_display_end();
    return result;
#else
    screen_driver_mono_stash_lost();   /* legacy 4bpp buffer holds image data */
    size_t got = f ? fread(s_frame, 1, SCREEN_FRAME_BYTES, f) : 0;
    bool io_error = f && ferror(f);
    if (f && fclose(f) != 0) io_error = true;
    sd_unlock();
    if (got != SCREEN_FRAME_BYTES || io_error) {
        ESP_LOGE(TAG, "read %s: %u bytes", path, (unsigned)got);
        runtime_display_end();
        return ESP_FAIL;
    }
    if (s_strip) draw_strip(i, n);
    ESP_LOGI(TAG, "show %d/%d %s", i + 1, n, name);
    esp_err_t err = screen_driver_show_frame(s_frame, SCREEN_FRAME_BYTES);
    if (err == ESP_OK) {
        view_saved(i, n, name, content);
        if (refreshed) *refreshed = true;
    }
    runtime_display_end();
    return err;
#endif
}

/* Black/white UI screens (picker, messages) go through here. */
esp_err_t gallery_show_ui_frame(uint8_t *f)
{
    if (!runtime_display_begin()) return ESP_ERR_INVALID_STATE;
    if (!persisted_view_invalidate()) { runtime_display_end(); return ESP_FAIL; }
    s_view.magic = 0;
#ifdef CONFIG_HL_REMOTE
    esp_err_t init = screen_driver_init();
    if (init != ESP_OK) { runtime_display_end(); return init; }
    esp_err_t err = screen_driver_show_mono_bitmap(f, FRAME_UI_BYTES);
#else
    esp_err_t err = screen_driver_show_mono(f, SCREEN_FRAME_BYTES);
#endif
    runtime_display_end();
    return err;
}

static esp_err_t show_bitmaps(const msg_bitmap_t *a, const msg_bitmap_t *b)
{
    frame_fill(s_frame, SCREEN_COLOR_WHITE);
    frame_bitmap_centered(s_frame, a, SCREEN_HEIGHT / 2 - 30, SCREEN_COLOR_BLACK);
    if (b) frame_bitmap_centered(s_frame, b, SCREEN_HEIGHT / 2 + 50, SCREEN_COLOR_BLACK);
    return gallery_show_ui_frame(s_frame);
}
esp_err_t gallery_show_message_no_tf(void) { return show_bitmaps(&k_msg_no_tf, &k_msg_hint); }

static esp_err_t render_startup_frame(bool retain_if_possible)
{
    char name[GALLERY_NAME_MAX] = "";
    xSemaphoreTake(s_state, portMAX_DELAY);
    int n = s_n, cur = s_cur;
    if (n > 0) {
        if (cur < 0 || cur >= n) cur = s_cur = 0;
        strlcpy(name, s_names[cur], sizeof(name));
    }
    s_force = false;  /* gallery_rescan(true) must not trigger a second boot draw. */
    state_unlock();

    esp_err_t err;
    bool refreshed = false;
    if (n == 0) {
        err = show_bitmaps(&k_msg_no_img, NULL);
    } else if (retain_if_possible && display_frame_matches(name)) {
        s_view.magic = 0; /* The frame is assumed, not physically verified here. */
        ESP_LOGI(TAG, "startup: retain unchanged %s", name);
        err = ESP_OK;
    } else {
        s_view.magic = 0;
        err = render_index(cur, n, name, &refreshed);
    }
    if (err == ESP_OK && refreshed) nvs_save();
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
    xSemaphoreTake(s_state, portMAX_DELAY);
    int n = s_n, found = -1;
    for (int i = 0; i < n; i++) if (!strcmp(s_names[i], previous)) found = i;
    int target = auto_target(found);
    bool retained_only = target < 0 || target == found;
    if (target < 0) target = found >= 0 ? found : s_cur;
    if (n > 0) strlcpy(name, s_names[target], sizeof(name));
    s_force = false;
    state_unlock();
    if (n == 0) return gallery_render_initial();
    if (retained_only && !display_frame_matches(name)) retained_only = false;
    if (!retained_only) s_view.magic = 0; /* status strip or changed file needs fresh values */
    esp_err_t err = retained_only ? ESP_OK : render_index(target, n, name, NULL);
    if (err == ESP_OK) {
        xSemaphoreTake(s_state, portMAX_DELAY); s_cur = target; state_unlock();
        if (!retained_only) nvs_save();
    }
    if (err != ESP_OK) slideshow_frame_done(false);
    return err;
}

/* IMU/USB wake: the panel's physical frame survived. Restore the matching
 * logical position without display I/O when the status strip is disabled.
 * The status strip also survives; it represents the last physical update. */
esp_err_t gallery_restore_retained(const char *previous)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    int found = -1;
    for (int i = 0; i < s_n; i++) if (!strcmp(s_names[i], previous)) found = i;
    char name[GALLERY_NAME_MAX] = "";
    int n = s_n;
    if (found >= 0) {
        s_cur = found;
        if (n > 0) strlcpy(name, s_names[found], sizeof(name));
        s_force = false;
    }
    state_unlock();
    if (found < 0) return gallery_render_initial();
    if (display_frame_matches(name)) {
        return ESP_OK;
    }
    s_view.magic = 0;
    esp_err_t err = render_index(found, n, name, NULL);
    if (err == ESP_OK) nvs_save();
    if (err != ESP_OK) slideshow_frame_done(false);
    return err;
}

/* ---- name picker (black/white page composed from host-rendered labels) ---- */
/* Layout: keep in sync with tools/hueleaf-push/hlpicker.py */
#define PK_ROWS       14
#define PK_Y0         80
#define PK_NUM_RIGHT  58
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
            frame_bits(s_frame, PK_LABEL_X, y + (PK_ROW_H - 2 - h) / 2, w, h, q + 4, ink);
            return;
        }
    }
    /* no label (uploaded by an older tool / copied by hand): ASCII file stem */
    char t[40];
    size_t l = strlen(name);
    if (l > 4 && !strcasecmp(name + l - 4, ".bin")) l -= 4;
    if (l > 33) snprintf(t, sizeof(t), "%.31s..", name);
    else snprintf(t, sizeof(t), "%.*s", (int)l, name);
    frame_text(s_frame, PK_LABEL_X, y + (PK_ROW_H - 2 - 14) / 2, t, 2, ink);
}

static void render_picker(int cur, int n, char (*names)[GALLERY_NAME_MAX])
{
    if (!persisted_view_invalidate()) { runtime_display_end(); return; }
    s_view.magic = 0; /* Returning to the same image must restore the covered ink. */
    const int page = cur / PK_ROWS, pages = (n + PK_ROWS - 1) / PK_ROWS;
    frame_fill(s_frame, SCREEN_COLOR_WHITE);
    frame_bitmap_centered(s_frame, &k_msg_pick_title, 38, SCREEN_COLOR_BLACK);
    frame_rect(s_frame, 0, PK_Y0 - 8, SCREEN_WIDTH, 2, SCREEN_COLOR_BLACK);
    for (int r = 0; r < PK_ROWS; r++) {
        int i = page * PK_ROWS + r;
        if (i >= n) break;
        int y = PK_Y0 + r * PK_ROW_H;
        bool sel = i == cur;
        uint8_t fg = sel ? SCREEN_COLOR_WHITE : SCREEN_COLOR_BLACK;
        if (sel) frame_rect(s_frame, 0, y, SCREEN_WIDTH, PK_ROW_H - 2, SCREEN_COLOR_BLACK);
        char num[16];
        snprintf(num, sizeof(num), "%d.", i + 1);
        frame_text(s_frame, PK_NUM_RIGHT - frame_text_width(num, 2), y + (PK_ROW_H - 2 - 14) / 2, num, 2, fg);
        draw_label_or_name(names[r], y, fg);
    }
    const int fy = PK_Y0 + PK_ROWS * PK_ROW_H + 8;
    frame_rect(s_frame, 0, fy, SCREEN_WIDTH, 1, SCREEN_COLOR_BLACK);
    char pg[32];
    snprintf(pg, sizeof(pg), "%d/%d", page + 1, pages);
    frame_text(s_frame, (SCREEN_WIDTH - frame_text_width(pg, 2)) / 2, fy + 10, pg, 2, SCREEN_COLOR_BLACK);
    if (tap_enabled()) {
        frame_bitmap_centered(s_frame, &k_msg_pick_hint_tap, 690, SCREEN_COLOR_BLACK);
        frame_bitmap_centered(s_frame, &k_msg_pick_hint_tap2, 728, SCREEN_COLOR_BLACK);
    } else frame_bitmap_centered(s_frame, &k_msg_pick_hint, 698, SCREEN_COLOR_BLACK);
    ESP_LOGI(TAG, "picker page %d/%d cursor %d", page + 1, pages, cur + 1);
#ifdef CONFIG_HL_REMOTE
    if (screen_driver_init() != ESP_OK) { runtime_display_end(); return; }
    (void)screen_driver_show_mono_bitmap(s_frame, FRAME_UI_BYTES);
#else
    (void)screen_driver_show_mono(s_frame, SCREEN_FRAME_BYTES);
#endif
    runtime_display_end();
}

/* Returns ticks to wait before the picker needs attention, 0 = act now via
 * normal path, or portMAX_DELAY when the picker is idle-closed/inactive. */
static TickType_t picker_step(void)
{
    static char names[PK_ROWS][GALLERY_NAME_MAX];
    xSemaphoreTake(s_state, portMAX_DELAY);
    if (!pk_on) { state_unlock(); return portMAX_DELAY; }
    TickType_t el = xTaskGetTickCount() - pk_last;
    if (pk_confirm) {
        pk_on = pk_confirm = false;
        if (pk_cur != s_cur && pk_cur < s_n) { strcpy(s_request, s_names[pk_cur]); s_force = true; }
        else if (pk_drawn) s_force = true;      /* screen shows the list: full-colour redraw */
        /* else: picker never drawn, current image still on screen -> nothing */
        pk_drawn = false;
        state_unlock();
        return portMAX_DELAY;
    }
    if (pk_dirty && el >= pdMS_TO_TICKS(PK_COALESCE_MS)) {
        if (!runtime_display_begin()) { state_unlock(); return pdMS_TO_TICKS(20); }
        int n = s_n, cur = pk_cur < s_n ? pk_cur : 0, base = cur / PK_ROWS * PK_ROWS;
        for (int r = 0; r < PK_ROWS && base + r < n; r++) strcpy(names[r], s_names[base + r]);
        pk_dirty = false;
        pk_drawn = true;
        state_unlock();
        render_picker(cur, n, names);           /* presses during this coalesce */
        return 1;
    }
    if (pk_dirty) { state_unlock(); return pdMS_TO_TICKS(PK_COALESCE_MS) - el; }
    if (el >= pdMS_TO_TICKS(PK_IDLE_MS)) {
        pk_on = false;
        if (pk_drawn) s_force = true;           /* back to the current image */
        pk_drawn = false;
        state_unlock();
        ESP_LOGI(TAG, "picker idle -> exit");
        return portMAX_DELAY;
    }
    TickType_t w = pdMS_TO_TICKS(PK_IDLE_MS) - el;
    state_unlock();
    return w;
}

static void gallery_task(void *arg)
{
    (void)arg;
    /* Main has rendered or intentionally retained the initial frame. */
    bool first = false, empty_shown = s_n == 0;
    TickType_t wait = portMAX_DELAY;
    for (;;) {
        if (!first) ulTaskNotifyTake(pdTRUE, wait);
        if (!first && (wait = picker_step()) != portMAX_DELAY) continue;
        for (;;) {      /* drain: presses during a refresh coalesce */
            xSemaphoreTake(s_state, portMAX_DELAY);
            int n = s_n, target = s_cur;
            if (s_request[0]) {
                for (int i = 0; i < n; i++) if (!strcmp(s_names[i], s_request)) target = i;
                s_request[0] = 0;
            }
            if (n > 0) {
                if (target < 0) target = s_pending > 0 ? -1 : 0;
                target = ((target + s_pending) % n + n) % n;  /* wrap both ends */
            }
            bool changed = n > 0 && (target != s_cur || first || empty_shown || s_force || s_pending);
            s_pending = 0;
            s_force = false;
            char name[GALLERY_NAME_MAX] = "";
            if (n > 0) strcpy(name, s_names[target]);
            if (changed) s_rendering = true;
            state_unlock();
            if (n == 0) {
                if (!empty_shown) {
                    if (show_bitmaps(&k_msg_no_img, NULL) == ESP_ERR_INVALID_STATE) {
                        vTaskDelay(pdMS_TO_TICKS(20)); continue;
                    }
                    empty_shown = true;
                }
                first = false;
                break;
            }
            empty_shown = false;
            if (!changed && !first) break;
            first = false;
            bool refreshed;
            esp_err_t render_err = render_index(target, n, name, &refreshed);
            xSemaphoreTake(s_state, portMAX_DELAY);
            bool save = render_err == ESP_OK && (refreshed || target != s_cur);
            if (render_err == ESP_OK) s_cur = target;
            state_unlock();
            if (save) nvs_save();
            if (render_err != ESP_OK && render_err != ESP_ERR_INVALID_STATE) slideshow_frame_done(false);
            xSemaphoreTake(s_state, portMAX_DELAY);
            s_rendering = false;
            if (render_err == ESP_ERR_INVALID_STATE) {
                s_force = true;
                if (!s_request[0] && !s_pending) strlcpy(s_request, name, sizeof(s_request));
            }
            state_unlock();
            if (render_err != ESP_ERR_INVALID_STATE && runtime_remote_operation_pending()) {
                runtime_remote_operation_end(); remote_render_done(render_err == ESP_OK);
            }
            if (render_err == ESP_ERR_INVALID_STATE) vTaskDelay(pdMS_TO_TICKS(20));
            xSemaphoreTake(s_state, portMAX_DELAY);
            bool more = s_pending != 0 || s_request[0] || s_force;
            state_unlock();
            if (!more) break;
        }
    }
}

esp_err_t gallery_start_task(void)
{
    return xTaskCreate(gallery_task, "gallery", 6144, NULL, 4, &s_task) == pdPASS
        ? ESP_OK : ESP_ERR_NO_MEM;
}

static void kick(void) { if (s_task) xTaskNotifyGive(s_task); }

/* caller holds s_state */
static void picker_close_locked(void)
{
    if (pk_on && pk_drawn) s_force = true;
    pk_on = pk_drawn = pk_dirty = pk_confirm = false;
}

/* Browsing: one step per refresh; presses while an image is being drawn are
 * dropped (same rule as double-tap), so nothing piles up behind a slow refresh. */
static bool nav_locked(int delta)
{
    if (s_rendering || s_pending != 0) return false;
    s_pending = delta;
    return true;
}

static void pk_page_next_locked(void)
{
    int next = (pk_cur / PK_ROWS + 1) * PK_ROWS;
    pk_cur = next >= s_n ? 0 : next;
    pk_dirty = true; pk_last = xTaskGetTickCount();
}

bool gallery_picker_open(void) { return pk_on; }

bool gallery_btn_boot_short(void)
{
    bool ok = true;
    xSemaphoreTake(s_state, portMAX_DELAY);
    if (runtime_input_blocked()) { state_unlock(); return false; }
    if (pk_on && s_n > 0) { pk_cur = (pk_cur + 1) % s_n; pk_dirty = true; pk_last = xTaskGetTickCount(); }
    else ok = nav_locked(-1);
    state_unlock();
    if (ok) { slideshow_activity(); kick(); }
    return ok;
}

/* Picker: with tap_next on, PEK moves the cursor up (double-tap pages);
 * with it off, PEK keeps paging so nobody is stuck stepping one row at a time. */
bool gallery_btn_pek_short(void)
{
    bool ok = true;
    xSemaphoreTake(s_state, portMAX_DELAY);
    if (runtime_input_blocked()) { state_unlock(); return false; }
    if (pk_on && s_n > 0) {
        if (tap_enabled()) { pk_cur = (pk_cur - 1 + s_n) % s_n; pk_dirty = true; pk_last = xTaskGetTickCount(); }
        else pk_page_next_locked();
    } else ok = nav_locked(+1);
    state_unlock();
    if (ok) { slideshow_activity(); kick(); }
    return ok;
}

bool gallery_btn_boot_long(void)
{
    bool ok = true;
    xSemaphoreTake(s_state, portMAX_DELAY);
    if (runtime_input_blocked()) { state_unlock(); return false; }
    if (pk_on) { pk_confirm = true; pk_last = xTaskGetTickCount(); }
    else if (s_n > 0) {
        /* open on the page of the current image, cursor on it; drawn after the
         * coalescing delay, so open+confirm in quick succession never refreshes */
        pk_on = true; pk_drawn = false; pk_confirm = false; pk_dirty = true;
        pk_cur = (s_cur >= 0 && s_cur < s_n) ? s_cur : 0;
        pk_last = xTaskGetTickCount();
    } else ok = false;
    state_unlock();
    if (ok) slideshow_activity();
    kick();
    return ok;
}

bool gallery_tap_next(void)
{
    if (!gallery_is_ready()) return false;
    xSemaphoreTake(s_state, portMAX_DELAY);
    if (runtime_input_blocked()) { state_unlock(); return false; }
    bool ok;
    if (pk_on) { ok = s_n > 0; if (ok) pk_page_next_locked(); }
    else ok = nav_locked(+1);
    state_unlock();
    if (ok) { slideshow_activity(); kick(); }
    return ok;
}

void gallery_nav(int delta)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    if (runtime_input_blocked()) { state_unlock(); return; }
    picker_close_locked();
    s_pending += delta;
    state_unlock();
    slideshow_activity();
    kick();
}

esp_err_t gallery_show_name(const char *name)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    if (runtime_input_blocked()) { state_unlock(); return ESP_ERR_INVALID_STATE; }
    int found = -1;
    for (int i = 0; i < s_n; i++) if (!strcmp(s_names[i], name)) found = i;
    if (found >= 0) { picker_close_locked(); strlcpy(s_request, name, sizeof(s_request)); s_pending = 0; s_force = true; }
    state_unlock();
    if (found < 0) return ESP_ERR_NOT_FOUND;
    slideshow_activity();
    kick();
    return ESP_OK;
}

void gallery_set_strip(bool on)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    if (runtime_input_blocked()) { state_unlock(); return; }
    if (s_strip == on) { state_unlock(); return; }
    s_strip = on;
    s_force = true;
    state_unlock();
    nvs_save();
    slideshow_activity();
    kick();
}

void gallery_get_state(int *cur, int *n, char *name, size_t cap, bool *strip)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    *cur = s_cur; *n = s_n; *strip = s_strip;
    strlcpy(name, (s_cur >= 0 && s_cur < s_n) ? s_names[s_cur] : "", cap);
    state_unlock();
}

void gallery_list(void (*cb)(const char *, void *), void *ctx)
{
    /* All callers take SD before state; callbacks may recursively take SD. */
    sd_lock();
    xSemaphoreTake(s_state, portMAX_DELAY);
    for (int i = 0; i < s_n; i++) cb(s_names[i], ctx);
    state_unlock();
    sd_unlock();
}


bool gallery_upload_session_begin(void)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    bool ok = upload_can_start() && !pk_on &&
              runtime_session_begin(esp_timer_get_time() / 1000);
    state_unlock();
    return ok;
}
bool gallery_upload_file_begin(void)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    bool ok = upload_can_start() && !pk_on &&
              runtime_file_begin(esp_timer_get_time() / 1000);
    state_unlock();
    return ok;
}

bool gallery_auto_next(void)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    int target = auto_target(s_cur);
    bool ok = s_ready && target >= 0 && target != s_cur && !pk_on && upload_can_start() &&
              !runtime_input_blocked() && slideshow_due();
    if (ok) strlcpy(s_request, s_names[target], sizeof(s_request));
    state_unlock();
    if (ok) kick();
    return ok;
}

bool gallery_sleep_begin(void)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    bool ok = s_ready &&
#ifndef CONFIG_HL_REMOTE
              s_n > 0 &&
#endif
              !pk_on && upload_can_start() && runtime_sleep_begin();
    state_unlock();
    return ok;
}

esp_err_t gallery_remote_request(int delta, const char *name)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    int found = -1;
    if (name) for (int i = 0; i < s_n; i++) if (!strcmp(s_names[i], name)) found = i;
    esp_err_t err = !s_ready ? ESP_ERR_INVALID_STATE :
        !s_n || (name && found < 0) ? ESP_ERR_NOT_FOUND :
        !upload_can_start() || runtime_input_blocked() ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK && !runtime_remote_operation_begin()) err = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        picker_close_locked(); s_force = true;
        if (name) strlcpy(s_request, name, sizeof(s_request)); else s_pending = delta;
    }
    state_unlock();
    if (err == ESP_OK) { slideshow_activity(); kick(); }
    return err;
}

esp_err_t gallery_restore_remote(const char *previous)
{
    xSemaphoreTake(s_state, portMAX_DELAY);
    int found = -1;
    for (int i = 0; i < s_n; i++) if (!strcmp(s_names[i], previous)) found = i;
    s_cur = found >= 0 ? found : (s_n > 0 ? 0 : -1);
    s_force = false; s_pending = 0; s_request[0] = 0;
    state_unlock();
    if (found < 0) return gallery_render_initial();
    if (display_frame_matches(s_names[found])) {
        return ESP_OK;
    }
    s_view.magic = 0;
    esp_err_t err = render_index(found, s_n, s_names[found], NULL);
    if (err == ESP_OK) nvs_save();
    if (err != ESP_OK) slideshow_frame_done(false);
    return err;
}
