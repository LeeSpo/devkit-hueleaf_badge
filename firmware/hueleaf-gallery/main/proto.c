#include "proto.h"
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "axp2101.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fw_update.h"
#include "file_store.h"
#include "gallery.h"
#include "runtime_state.h"
#include "slideshow.h"
#include "remote.h"

#include "logbuf.h"
#include "pcf8563.h"
#include "screen_driver.h"
#include "tf_card.h"
#include "version.h"

/* One protocol task owns one request until the reply is fully written. All
 * command inputs must be consumed before composing response text at +16.
 * No handler may retain a pointer into this workspace after returning. */
static uint8_t s_packet[12 + PROTO_MAX_PAYLOAD + 4];
#define REPLY_DATA_MAX (PROTO_MAX_PAYLOAD - 4)
#define TXT_CAP REPLY_DATA_MAX

unsigned proto_crc32(unsigned crc, const void *data, unsigned len)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void reply(uint8_t cmd, uint8_t seq, int32_t status, const void *data, size_t len)
{
    if (len > REPLY_DATA_MAX) len = REPLY_DATA_MAX;
    /* Move first: data may alias request bytes or the response data area. */
    if (len) memmove(s_packet + 16, data, len);
    memcpy(s_packet, "HLP1", 4);
    s_packet[4] = cmd | 0x80; s_packet[5] = seq; s_packet[6] = s_packet[7] = 0;
    put32(s_packet + 8, len + 4);
    put32(s_packet + 12, (uint32_t)status);
    put32(s_packet + 16 + len, proto_crc32(0, s_packet + 4, 12 + len));
    size_t total = 20 + len, off = 0;
    while (off < total) {
        /* IDF enqueues each write atomically: it cannot exceed the TX ring
         * (512 bytes on remote-v1). Stream large INFO/LOG/LIST responses. */
        size_t chunk = total - off;
        if (chunk > 256) chunk = 256;
        int w = usb_serial_jtag_write_bytes(s_packet + off, chunk, pdMS_TO_TICKS(500));
        if (w <= 0) return;      /* host gone; drop */
        off += w;
    }
}

static bool read_exact(uint8_t *dst, size_t n, TickType_t to)
{
    size_t got = 0;
    while (got < n) {
        int r = usb_serial_jtag_read_bytes(dst + got, n - got, to);
        if (r <= 0) return false;
        got += r;
    }
    return true;
}

static bool safe_name(const char *n)
{
    size_t l = strlen(n);
    if (l < 1 || l > GALLERY_NAME_MAX - 5 || n[0] == '.') return false;
    for (size_t i = 0; i < l; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
            return false;
    }
    return true;
}
static void norm_name(char *dst, size_t cap, const uint8_t *src, size_t len)
{
    if (len >= cap - 4) len = cap - 5;
    memcpy(dst, src, len); dst[len] = 0;
    size_t l = strlen(dst);
    if (l < 4 || strcasecmp(dst + l - 4, ".bin")) strcat(dst, ".bin");
}

static void labels_cb(const char *name, void *ctx)
{
    char *out = ctx, path[GALLERY_NAME_MAX + 32];
    uint8_t hdr[5 + 255];
    gallery_label_path(path, sizeof(path), name);
    sd_lock();
    FILE *f = fopen(path, "rb");
    size_t got = f ? fread(hdr, 1, sizeof(hdr), f) : 0;
    if (f) fclose(f);
    sd_unlock();
    if (got < 5 || memcmp(hdr, "HLL1", 4) || got < 5u + hdr[4]) return;
    size_t l = strlen(out), need = strlen(name) + hdr[4] + 2;
    if (l + need + 1 >= PROTO_MAX_PAYLOAD - 8) return;
    char *o = out + l;
    strcpy(o, name); o += strlen(name); *o++ = '\t';
    for (int i = 0; i < hdr[4]; i++) { char c = hdr[5 + i]; *o++ = (c == '\n' || c == '\t') ? ' ' : c; }
    *o++ = '\n'; *o = 0;
}

/* upload state */
static FILE *s_up;
static uint32_t s_up_size, s_up_crc, s_up_off, s_up_run;
static uint8_t s_up_kind;
static char s_up_final[96];
#define UP_TMP_IMG GALLERY_DIR "/.upload.tmp"
#define UP_TMP_FW  "/sdcard/update/.upload.tmp"
#define UP_TMP_LBL GALLERY_LABEL_DIR "/.upload.tmp"
static const char *up_tmp(void) { return s_up_kind == 1 ? UP_TMP_FW : s_up_kind == 2 ? UP_TMP_LBL : UP_TMP_IMG; }

#define PREVIEW_TIMEOUT_MS 15000
static bool s_preview_ready;
static struct {
    int64_t deadline_ms;
    uint32_t offset, last_size, crc, running_crc;
    int32_t result;
    bool finished;
} s_preview;

void proto_set_preview_ready(bool ready)
{
    __atomic_store_n(&s_preview_ready, ready, __ATOMIC_RELEASE);
}

static bool preview_ready(void)
{
    return __atomic_load_n(&s_preview_ready, __ATOMIC_ACQUIRE);
}

static esp_err_t preview_close(bool refresh)
{
    esp_err_t err = screen_driver_frame_end(refresh);
    s_preview.deadline_ms = 0;
    runtime_display_end();
    return err;
}

static void preview_touch(void)
{
    s_preview.deadline_ms = esp_timer_get_time() / 1000 + PREVIEW_TIMEOUT_MS;
}

static int32_t preview_begin(const uint8_t *p, uint32_t len)
{
    if (len != 4) return -5;
    if (s_preview.deadline_ms) (void)preview_close(false);
    /* The card mount retry holds this lock and skips SPI while we own display. */
    sd_lock();
    bool ready = preview_ready();
    bool admitted = ready && runtime_display_begin();
    sd_unlock();
    if (!admitted) return ready ? -9 : -8;
    memset(&s_preview, 0, sizeof(s_preview));
    if (screen_driver_frame_begin() != ESP_OK) {
        runtime_display_end();
        return -7;
    }
    s_preview.crc = get32(p);
    preview_touch();
    return 0;
}

static int32_t preview_data(const uint8_t *p, uint32_t len)
{
    if (!s_preview.deadline_ms || len <= 4) return -5;
    uint32_t off = get32(p), n = len - 4;
    if (n == s_preview.last_size && off == s_preview.offset - n) {
        preview_touch();
        return 0; /* The ACK for the last chunk may have been lost. */
    }
    if (off != s_preview.offset || n > SCREEN_FRAME_BYTES - off) return -5;
    const unsigned inks = 0x6fu; /* controller codes 0, 1, 2, 3, 5, 6 */
    for (uint32_t i = 4; i < len; ++i) {
        if (!(inks & (1u << (p[i] >> 4))) || !(inks & (1u << (p[i] & 15)))) return -5;
    }
    if (screen_driver_frame_write(p + 4, n) != ESP_OK) {
        (void)preview_close(false);
        return -7;
    }
    s_preview.running_crc = proto_crc32(s_preview.running_crc, p + 4, n);
    s_preview.offset += n;
    s_preview.last_size = n;
    preview_touch();
    return 0;
}

static int32_t preview_end(const uint8_t *p, uint32_t len)
{
    if (len != 4 || get32(p) != s_preview.crc) return -5;
    if (!s_preview.deadline_ms) return s_preview.finished ? s_preview.result : -5;
    int32_t result = 0;
    if (s_preview.offset != SCREEN_FRAME_BYTES || s_preview.running_crc != s_preview.crc) result = -2;
    else if (!gallery_invalidate_view()) result = -7;
    if (preview_close(result == 0) != ESP_OK && result == 0) result = -7;
    s_preview.finished = true;
    s_preview.result = result;
    return result;
}

static void list_cb(const char *name, void *ctx)
{
    char *out = ctx; size_t l = strlen(out);
    if (l + strlen(name) + 2 < PROTO_MAX_PAYLOAD - 8) { strcat(out, name); strcat(out, "\n"); }
}

/* One host request at a time. Only replay an immediate retry of the same
 * commit, before storage admission: an order change can start a refresh. */
static struct {
    uint8_t cmd, seq;
    uint32_t len, payload_crc;
    int32_t status;
    int64_t until_ms;
} s_commit;

static void commit_reply(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len, int32_t status)
{
    s_commit.cmd = cmd;
    s_commit.seq = seq;
    s_commit.len = len;
    s_commit.payload_crc = proto_crc32(0, p, len);
    s_commit.status = status;
    s_commit.until_ms = esp_timer_get_time() / 1000 + UPLOAD_LEASE_MS;
    reply(cmd, seq, status, NULL, 0);
}

static void dispatch(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len)
{
    char *txt = (char *)s_packet + 16;
    char name[GALLERY_NAME_MAX];
    const bool ready = gallery_is_ready();
    const bool tf = tf_card_is_mounted();
    switch (cmd) {
    case CMD_PREVIEW_BEGIN: reply(cmd, seq, preview_begin(p, len), NULL, 0); return;
    case CMD_PREVIEW_DATA: reply(cmd, seq, preview_data(p, len), NULL, 0); return;
    case CMD_PREVIEW_END: reply(cmd, seq, preview_end(p, len), NULL, 0); return;
    }
    if (ready && tf_card_has_fault() && cmd != CMD_PING && cmd != CMD_INFO &&
        cmd != CMD_REMOTE && cmd != CMD_LOG && cmd != CMD_REBOOT && cmd != CMD_BOOT_STOCK && cmd != CMD_UPLOAD_SESSION) {
        reply(cmd, seq, -7, NULL, 0);
        return;
    }
    if (!ready && cmd != CMD_PING && cmd != CMD_INFO &&
        cmd != CMD_REMOTE && cmd != CMD_LOG && cmd != CMD_REBOOT && cmd != CMD_BOOT_STOCK && cmd != CMD_UPLOAD_SESSION) {
        reply(cmd, seq, -8, NULL, 0);
        return;
    }
    switch (cmd) {
    case CMD_REMOTE: {
        esp_err_t err = remote_configure(p, len);
        if (err != ESP_OK) { reply(cmd, seq, -5, NULL, 0); return; }
        remote_snapshot(txt, TXT_CAP); reply(cmd, seq, 0, txt, strlen(txt)); return;
    }
    case CMD_PING: reply(cmd, seq, 0, "HLP1 " HL_FW_VERSION, sizeof("HLP1 " HL_FW_VERSION) - 1); return;
    case CMD_INFO: {
        runtime_snapshot_t v;
        runtime_snapshot(&v);
        const bool preview = preview_ready();
        if (preview) v.ready = true;
        slideshow_snapshot_t slide;
        slideshow_snapshot(&slide);
        const esp_partition_t *run = esp_ota_get_running_partition();
        char age[32] = "null";
        if (v.cache_valid) snprintf(age, sizeof(age), "%lld",
            (long long)(esp_timer_get_time() / 1000 - v.cache_updated_ms));
        int l = snprintf(txt, TXT_CAP,
            "{\"fw\":\"%s\",\"part\":\"%s\",\"battery\":%d,\"bat_present\":%s,\"tf\":%s,"
            "\"total_kb\":%llu,\"free_kb\":%llu,\"n\":%d,\"cur\":%d,\"name\":\"%s\",\"strip\":%s,\"ready\":%s,"
            "\"upload_no_refresh\":true,\"usb_preview_ready\":%s,\"uptime_ms\":%llu,\"reset_reason\":%d,"
            "\"state\":\"%s\",\"upload_session_supported\":true,\"upload_session_active\":%s,"
            "\"storage_cache_valid\":%s,\"storage_cache_age_ms\":%s,"
            "\"heap_free\":%u,\"heap_minimum\":%u,\"heap_largest\":%u,"
            "\"slideshow_behavior_version\":2,\"slideshow_status\":\"%s\",\"remote_sleep_managed\":%s,"
            "\"slideshow_supported\":true,\"slideshow_enabled\":%s,"
            "\"slideshow_interval_min\":%lu,\"slideshow_state\":\"%s\","
            "\"tap_wake_supported\":true,\"tap_wake\":%s,"
            "\"indexed_order_supported\":true,\"label_lookup_supported\":true,"
            "\"slideshow_selection_supported\":true,\"slideshow_selected_count\":%d,"
            "\"slideshow_selection_custom\":%s,\"slideshow_selection_fault\":%s}",
            HL_FW_VERSION, run ? run->label : "?", v.battery, v.bat_present ? "true" : "false", tf ? "true" : "false",
            (unsigned long long)v.total_kb, (unsigned long long)v.free_kb, v.n, v.cur, v.name,
            v.strip ? "true" : "false", ready ? "true" : "false",
            preview ? "true" : "false",
            (unsigned long long)(esp_timer_get_time() / 1000), (int)esp_reset_reason(),
            runtime_state_name(&v, !preview && tf_card_has_fault()), v.session ? "true" : "false",
            v.cache_valid ? "true" : "false", age,
            (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
            slideshow_status(), remote_managed() ? "true" : "false",
            slide.enabled ? "true" : "false", (unsigned long)slide.interval_min, slide.state,
            slide.tap_wake ? "true" : "false", v.slideshow_n,
            v.slideshow_custom ? "true" : "false", v.slideshow_fault ? "true" : "false");
        reply(cmd, seq, 0, txt, l);
        return;
    }
    case CMD_UPLOAD_SESSION: {
        if (len != 1 || p[0] > 2) { reply(cmd, seq, -5, NULL, 0); return; }
        bool ok;
        if (p[0] == 0) ok = runtime_session_end();
        else if (p[0] == 1) ok = ready && !tf_card_has_fault() && gallery_upload_session_begin();
        else ok = runtime_session_keepalive(esp_timer_get_time() / 1000);
        reply(cmd, seq, ok ? 0 : p[0] == 2 ? -5 : -9, NULL, 0);
        return;
    }
    case CMD_LIST: txt[0] = 0; gallery_list(list_cb, txt); reply(cmd, seq, 0, txt, strlen(txt)); return;
    case CMD_UP_BEGIN: {
        if (!tf) { reply(cmd, seq, -6, NULL, 0); return; }
        if (len < 10) { reply(cmd, seq, -5, NULL, 0); return; }
        uint8_t kind = p[0]; uint32_t size = get32(p + 1), crc = get32(p + 5);
        char final[sizeof(s_up_final)];
        if (kind == 0) {
            norm_name(name, sizeof(name), p + 9, len - 9);
            if (!safe_name(name) || size != SCREEN_FRAME_BYTES) { reply(cmd, seq, -5, NULL, 0); return; }
            snprintf(final, sizeof(final), GALLERY_DIR "/%s", name);
        } else if (kind == 1) {
            const esp_partition_t *update = esp_ota_get_next_update_partition(NULL);
            uint32_t limit = update ? update->size : 0;
            if (size == 0 || size > limit) { reply(cmd, seq, -5, NULL, 0); return; }
            strcpy(final, FW_UPDATE_PATH);
        } else if (kind == 2) {          /* picker name label for image name[] */
            norm_name(name, sizeof(name), p + 9, len - 9);
            if (!safe_name(name) || size < 9 || size > 4096) { reply(cmd, seq, -5, NULL, 0); return; }
            gallery_label_path(final, sizeof(final), name);
        } else { reply(cmd, seq, -5, NULL, 0); return; }
        if (!gallery_upload_file_begin()) { reply(cmd, seq, -9, NULL, 0); return; }
        sd_lock();
        if (s_up) {
            fclose(s_up); s_up = NULL;
            unlink(up_tmp());
        }
        s_up_kind = kind; s_up_size = size; s_up_crc = crc;
        strcpy(s_up_final, final);
        mkdir(GALLERY_LABEL_DIR, 0777);
        mkdir(GALLERY_DIR, 0777); mkdir("/sdcard/update", 0777);
        s_up = fopen(up_tmp(), "wb");
        sd_unlock();
        s_up_off = 0; s_up_run = 0;
        if (!s_up) runtime_file_end();
        reply(cmd, seq, s_up ? 0 : -7, NULL, 0);
        return;
    }
    case CMD_UP_DATA: {
        if (!s_up || len < 4) { reply(cmd, seq, -5, NULL, 0); return; }
        uint32_t off = get32(p), n = len - 4;
        if (off <= s_up_off && n == s_up_off - off) { runtime_file_touch(esp_timer_get_time() / 1000); reply(cmd, seq, 0, NULL, 0); return; }   /* duplicate (lost ACK) */
        if (off != s_up_off || n > s_up_size - s_up_off) { reply(cmd, seq, -5, &s_up_off, 4); return; }
        sd_lock();
        size_t w = fwrite(p + 4, 1, n, s_up);
        sd_unlock();
        if (w != n) {
            sd_lock(); fclose(s_up); s_up = NULL; unlink(up_tmp()); sd_unlock();
            runtime_file_end();
            reply(cmd, seq, -7, NULL, 0); return;
        }
        runtime_file_touch(esp_timer_get_time() / 1000);
        s_up_run = proto_crc32(s_up_run, p + 4, n);
        s_up_off += n;
        reply(cmd, seq, 0, NULL, 0);
        return;
    }
    case CMD_UP_END: {
        if (!s_up || len) { reply(cmd, seq, -5, NULL, 0); return; }
        sd_lock();
        int flush_err = fflush(s_up);
        int sync_err = fsync(fileno(s_up));
        int close_err = fclose(s_up); s_up = NULL;
        const char *tmp = up_tmp();
        int32_t st = (s_up_off == s_up_size && s_up_run == s_up_crc) ? 0 : -2;
        if (flush_err || sync_err || close_err) st = -7;
        if (st == 0 && !file_store_replace(tmp, s_up_final)) st = -7;
        else unlink(tmp);
        sd_unlock();
        if (st == 0 && s_up_kind == 0) gallery_rescan(false);
        runtime_invalidate_space();
        runtime_file_end();
        commit_reply(cmd, seq, p, len, st);
        return;
    }
    case CMD_DELETE: case CMD_SHOW:
        norm_name(name, sizeof(name), p, len);
        if (!safe_name(name)) { reply(cmd, seq, -5, NULL, 0); return; }
        if (cmd == CMD_SHOW) { reply(cmd, seq, gallery_show_name(name) == ESP_OK ? 0 : -4, NULL, 0); return; }
        snprintf(txt, TXT_CAP, GALLERY_DIR "/%s", name);
        sd_lock(); int r = unlink(txt);
        if (r == 0) { gallery_label_path(txt, TXT_CAP, name); unlink(txt); }
        sd_unlock();
        if (r == 0) { runtime_invalidate_space(); gallery_rescan(true); }
        reply(cmd, seq, r == 0 ? 0 : -4, NULL, 0);
        return;
    case CMD_NAV: gallery_nav(len ? (int8_t)p[0] : 1); reply(cmd, seq, 0, NULL, 0); return;
    case CMD_LOG: { size_t n = logbuf_read(txt, PROTO_MAX_PAYLOAD - 8); reply(cmd, seq, 0, txt, n); return; }
    case CMD_STRIP: gallery_set_strip(len && p[0]); reply(cmd, seq, 0, NULL, 0); return;
    case CMD_SLIDESHOW: {
        if ((len != 5 && len != 6) || p[0] > 1 ||
            !slideshow_interval_valid(get32(p + 1)) || (len == 6 && p[5] > 1)) {
            reply(cmd, seq, -5, NULL, 0); return;
        }
        if (!tf) { reply(cmd, seq, -6, NULL, 0); return; }
        sd_lock();
        esp_err_t err = len == 6
            ? slideshow_set_options(p[0] != 0, get32(p + 1), p[5] != 0)
            : slideshow_set(p[0] != 0, get32(p + 1));
        sd_unlock();
        reply(cmd, seq, err == ESP_OK ? 0 : err == ESP_ERR_NO_MEM ? -10 : -7, NULL, 0);
        return;
    }
    case CMD_SET_TIME: {
        if (len < 7) { reply(cmd, seq, -5, NULL, 0); return; }
        pcf8563_time_t t = { .year = p[0] | p[1] << 8, .month = p[2], .day = p[3], .hour = p[4], .minute = p[5], .second = p[6] };
        reply(cmd, seq, pcf8563_set_time(&t) == ESP_OK ? 0 : -7, NULL, 0);
        return;
    }
    case CMD_LABELS: {   /* "<card name>\t<display name>\n" for images that have a label */
        if (len) {
            /* Check one upload candidate without truncating a large LABELS reply.
             * Consume input before reusing the packet for response text. */
            if (len >= sizeof(name)) { reply(cmd, seq, -5, NULL, 0); return; }
            memcpy(name, p, len);
            name[len] = 0;
            if (!safe_name(name) || strlen(name) != len || len < 5 || strcasecmp(name + len - 4, ".bin")) {
                reply(cmd, seq, -5, NULL, 0); return;
            }
        }
        txt[0] = 0;
        if (len) labels_cb(name, txt);
        else gallery_list(labels_cb, txt);
        reply(cmd, seq, 0, txt, strlen(txt));
        return;
    }
    case CMD_SLIDESHOW_SELECTION: {
        if (!tf) { reply(cmd, seq, -6, NULL, 0); return; }
        if (len != 10) { reply(cmd, seq, -5, NULL, 0); return; }
        uint16_t start = p[0] | (uint16_t)p[1] << 8;
        uint64_t token = get32(p + 2) | (uint64_t)get32(p + 6) << 32;
        size_t used = 0;
        esp_err_t err = gallery_selection_read(start, token, (uint8_t *)txt, TXT_CAP, &used);
        reply(cmd, seq, err == ESP_OK ? 0 : err == ESP_ERR_INVALID_STATE ? -9 : -5,
              txt, err == ESP_OK ? used : 0);
        return;
    }
    case CMD_SET_SLIDESHOW_SELECTION: {
        if (!tf) { reply(cmd, seq, -6, NULL, 0); return; }
        if (len < 10) { reply(cmd, seq, -5, NULL, 0); return; }
        uint16_t total = p[8] | (uint16_t)p[9] << 8;
        if (total > GALLERY_MAX || len != 10 + (total + 7u) / 8) {
            reply(cmd, seq, -5, NULL, 0); return;
        }
        uint64_t token = get32(p) | (uint64_t)get32(p + 4) << 32;
        esp_err_t err = gallery_selection_save(token, total, p + 10, len - 10);
        reply(cmd, seq, err == ESP_OK ? 0 : err == ESP_ERR_INVALID_STATE ? -9 :
              err == ESP_ERR_INVALID_ARG ? -5 : -7, NULL, 0);
        return;
    }
    case CMD_SET_ORDER_INDEX: {
        if (!tf) { reply(cmd, seq, -6, NULL, 0); return; }
        if (len < 12) { reply(cmd, seq, -5, NULL, 0); return; }
        uint64_t token = get32(p) | (uint64_t)get32(p + 4) << 32;
        uint16_t total = p[8] | (uint16_t)p[9] << 8;
        esp_err_t err = gallery_order_save(token, total, p + 10, len - 10);
        if (err == ESP_OK) {
            runtime_invalidate_space();
            gallery_rescan(true);
        }
        commit_reply(cmd, seq, p, len, err == ESP_OK ? 0 : err == ESP_ERR_INVALID_STATE ? -9 :
                     err == ESP_ERR_INVALID_ARG ? -5 : -7);
        return;
    }
    case CMD_SET_ORDER: {
        if (!tf) { reply(cmd, seq, -6, NULL, 0); return; }
        /* validate every name before touching the card */
        size_t i = 0;
        while (i < len) {
            size_t j = i;
            while (j < len && p[j] != '\n') j++;
            if (j > i) {
                if (j - i >= GALLERY_NAME_MAX) { reply(cmd, seq, -5, NULL, 0); return; }
                memcpy(name, p + i, j - i); name[j - i] = 0;
                size_t l = strlen(name);
                if (l != j - i || !safe_name(name) || l < 5 || strcasecmp(name + l - 4, ".bin")) { reply(cmd, seq, -5, NULL, 0); return; }
            }
            i = j + 1;
        }
        int32_t st = 0;
        sd_lock();
        if (len == 0) {
            if (!file_store_recover(GALLERY_INDEX) ||
                (unlink(GALLERY_INDEX) != 0 && errno != ENOENT)) st = -7;
        } else {
            mkdir(GALLERY_DIR, 0777);
            FILE *f = fopen(GALLERY_DIR "/.index.tmp", "wb");
            if (!f) st = -7;
            else {
                if (fwrite(p, 1, len, f) != len) st = -7;
                if (p[len - 1] != '\n' && fputc('\n', f) == EOF) st = -7;
                int fe = fflush(f), se = fsync(fileno(f)), ce = fclose(f);
                if (fe || se || ce) st = -7;
                if (st == 0 && !file_store_replace(GALLERY_DIR "/.index.tmp", GALLERY_INDEX)) st = -7;
                else unlink(GALLERY_DIR "/.index.tmp");
            }
        }
        sd_unlock();
        if (st == 0) gallery_rescan(true);
        reply(cmd, seq, st, NULL, 0);
        return;
    }
    case CMD_REBOOT: reply(cmd, seq, 0, NULL, 0); vTaskDelay(pdMS_TO_TICKS(200)); esp_restart();
    default: reply(cmd, seq, -3, NULL, 0);
    }
}

/* Admission precedes TF probing: nothing waits for a screen-owned SPI lock.
 * The protocol remains single-request; normal filesystem calls retain their
 * existing atomic commit behavior. Maintenance never owns gallery state. */
static bool storage_command(uint8_t cmd)
{
    return cmd == CMD_LIST || cmd == CMD_LABELS || cmd == CMD_UP_BEGIN ||
           cmd == CMD_UP_DATA || cmd == CMD_UP_END || cmd == CMD_SHOW ||
           cmd == CMD_DELETE || cmd == CMD_SET_ORDER || cmd == CMD_SET_ORDER_INDEX || cmd == CMD_SLIDESHOW ||
           cmd == CMD_SLIDESHOW_SELECTION || cmd == CMD_SET_SLIDESHOW_SELECTION;
}
static void expire_upload(void)
{
    int64_t now_ms = esp_timer_get_time() / 1000;
    if (s_preview.deadline_ms && now_ms >= s_preview.deadline_ms) (void)preview_close(false);
    if (!runtime_expire(now_ms)) return;
    /* file_upload keeps display and maintenance out until cleanup completes. */
    sd_lock();
    if (s_up) { fclose(s_up); s_up = NULL; unlink(up_tmp()); }
    sd_unlock();
    runtime_invalidate_space();
    runtime_file_end();
}
static void handle_admitted(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len)
{
    expire_upload();
    if (s_commit.until_ms && cmd == s_commit.cmd && seq == s_commit.seq && len == s_commit.len &&
        esp_timer_get_time() / 1000 < s_commit.until_ms &&
        proto_crc32(0, p, len) == s_commit.payload_crc) {
        s_commit.until_ms = esp_timer_get_time() / 1000 + UPLOAD_LEASE_MS;
        reply(cmd, seq, s_commit.status, NULL, 0);
        return;
    }
    s_commit.until_ms = 0;
    runtime_snapshot_t v;
    runtime_snapshot(&v);
    bool visual = cmd == CMD_SHOW || cmd == CMD_NAV || cmd == CMD_STRIP ||
                  cmd == CMD_DELETE || cmd == CMD_SET_ORDER || cmd == CMD_SET_ORDER_INDEX || cmd == CMD_SLIDESHOW ||
                  cmd == CMD_SET_SLIDESHOW_SELECTION;
    if ((visual && (v.session || v.file_upload || v.display || v.storage || runtime_remote_operation_pending())) ||
        ((cmd == CMD_REBOOT || cmd == CMD_BOOT_STOCK) && (v.file_upload || s_preview.deadline_ms))) {
        reply(cmd, seq, -9, NULL, 0); return;
    }
    bool storage = gallery_is_ready() && storage_command(cmd);
    if (storage && !runtime_storage_begin(false)) { reply(cmd, seq, -9, NULL, 0); return; }
    if (storage && ((cmd == CMD_UP_BEGIN && !s_up) || cmd == CMD_SHOW ||
                    cmd == CMD_DELETE || cmd == CMD_SET_ORDER || cmd == CMD_SET_ORDER_INDEX ||
                    cmd == CMD_SET_SLIDESHOW_SELECTION)) {
        sd_lock(); (void)tf_card_check(); sd_unlock();
    }
    dispatch(cmd, seq, p, len);
    if (storage) runtime_storage_end();
}

static void handle(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len)
{
    if (!runtime_command_begin()) { reply(cmd, seq, -9, NULL, 0); return; }
    handle_admitted(cmd, seq, p, len);
    runtime_command_end();
}

static void proto_task(void *a)
{
    (void)a;
    static const uint8_t magic[4] = { 'H', 'L', 'P', '1' };
    for (;;) {
        /* hunt for sync */
        int m = 0;
        while (m < 4) {
            expire_upload();
            uint8_t c;
            if (usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(250)) != 1) continue;
            m = (c == magic[m]) ? m + 1 : (c == magic[0]);
        }
        uint8_t *h = s_packet;
        if (!read_exact(h + 4, 8, pdMS_TO_TICKS(500))) continue;
        uint32_t len = get32(h + 8);
        if (len > PROTO_MAX_PAYLOAD) { reply(h[4], h[5], -5, NULL, 0); continue; }
        if (!read_exact(h + 12, len + 4, pdMS_TO_TICKS(1000))) continue;
        if (proto_crc32(0, h + 4, 8 + len) != get32(h + 12 + len)) { reply(h[4], h[5], -2, NULL, 0); continue; }
        handle(h[4], h[5], h + 12, len);
    }
}

esp_err_t proto_start(void)
{
    /* Streaming reader drains continuously; remote heap must also fit BLE. */
    usb_serial_jtag_driver_config_t cfg = { .rx_buffer_size = 1024, .tx_buffer_size = 512 };
    esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK) return err;
    if (xTaskCreate(proto_task, "proto", 6144, NULL, 3, NULL) != pdPASS) {
        usb_serial_jtag_driver_uninstall();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
