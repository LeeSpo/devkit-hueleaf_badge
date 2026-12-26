#include "proto_internal.h"
#include "driver/usb_serial_jtag.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gallery.h"
#include "runtime_state.h"
#include "tf_card.h"
#include <string.h>

static uint8_t s_packet[12 + PROTO_MAX_PAYLOAD + 4];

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

void proto_reply(uint8_t cmd, uint8_t seq, int32_t status, const void *data, size_t len)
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

/* One host request at a time. Only replay an immediate retry of the same
 * commit, before storage admission: an order change can start a refresh. */
static struct {
    uint8_t cmd, seq;
    uint32_t len, payload_crc;
    int32_t status;
    int64_t until_ms;
} s_commit;

void proto_commit_reply(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len, int32_t status)
{
    s_commit.cmd = cmd;
    s_commit.seq = seq;
    s_commit.len = len;
    s_commit.payload_crc = proto_crc32(0, p, len);
    s_commit.status = status;
    s_commit.until_ms = esp_timer_get_time() / 1000 + UPLOAD_LEASE_MS;
    proto_reply(cmd, seq, status, NULL, 0);
}

static void dispatch(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len)
{
    char *txt = (char *)s_packet + 16;
    /* Cardless commands must work even when the gallery is unavailable. */
    switch (cmd) {
    case CMD_PREVIEW_BEGIN: case CMD_PREVIEW_DATA: case CMD_PREVIEW_END:
        proto_reply(cmd, seq, proto_preview_command(cmd, p, len), NULL, 0);
        return;
    case CMD_UPLOAD_SESSION:
        proto_upload_command(cmd, seq, p, len);
        return;
    case CMD_REMOTE: case CMD_PING: case CMD_INFO: case CMD_LOG:
    case CMD_REBOOT: case CMD_BOOT_STOCK:
        proto_device_command(cmd, seq, p, len, txt);
        return;
    }
    if (!gallery_is_ready()) { proto_reply(cmd, seq, -8, NULL, 0); return; }
    if (tf_card_has_fault()) { proto_reply(cmd, seq, -7, NULL, 0); return; }
    switch (cmd) {
    case CMD_UP_BEGIN: case CMD_UP_DATA: case CMD_UP_END:
        proto_upload_command(cmd, seq, p, len);
        return;
    case CMD_SET_TIME:
        proto_device_command(cmd, seq, p, len, txt);
        return;
    default:
        proto_gallery_command(cmd, seq, p, len, txt);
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
    proto_preview_expire(now_ms);
    proto_upload_expire(now_ms);
}

static void handle_admitted(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len)
{
    expire_upload();
    if (s_commit.until_ms && cmd == s_commit.cmd && seq == s_commit.seq && len == s_commit.len &&
        esp_timer_get_time() / 1000 < s_commit.until_ms &&
        proto_crc32(0, p, len) == s_commit.payload_crc) {
        s_commit.until_ms = esp_timer_get_time() / 1000 + UPLOAD_LEASE_MS;
        proto_reply(cmd, seq, s_commit.status, NULL, 0);
        return;
    }
    s_commit.until_ms = 0;
    runtime_snapshot_t v;
    runtime_snapshot(&v);
    bool visual = cmd == CMD_SHOW || cmd == CMD_NAV || cmd == CMD_STRIP ||
                  cmd == CMD_DELETE || cmd == CMD_SET_ORDER || cmd == CMD_SET_ORDER_INDEX || cmd == CMD_SLIDESHOW ||
                  cmd == CMD_SET_SLIDESHOW_SELECTION;
    if ((visual && (v.session || v.file_upload || v.display || v.storage || runtime_remote_operation_pending())) ||
        ((cmd == CMD_REBOOT || cmd == CMD_BOOT_STOCK) && (v.file_upload || proto_preview_active()))) {
        proto_reply(cmd, seq, -9, NULL, 0); return;
    }
    bool storage = gallery_is_ready() && storage_command(cmd);
    if (storage && !runtime_storage_begin(false)) { proto_reply(cmd, seq, -9, NULL, 0); return; }
    if (storage && ((cmd == CMD_UP_BEGIN && !proto_upload_active()) || cmd == CMD_SHOW ||
                    cmd == CMD_DELETE || cmd == CMD_SET_ORDER || cmd == CMD_SET_ORDER_INDEX ||
                    cmd == CMD_SET_SLIDESHOW_SELECTION)) {
        sd_lock(); (void)tf_card_check(); sd_unlock();
    }
    dispatch(cmd, seq, p, len);
    if (storage) runtime_storage_end();
}

static void handle(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len)
{
    if (!runtime_command_begin()) { proto_reply(cmd, seq, -9, NULL, 0); return; }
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
        if (len > PROTO_MAX_PAYLOAD) { proto_reply(h[4], h[5], -5, NULL, 0); continue; }
        if (!read_exact(h + 12, len + 4, pdMS_TO_TICKS(1000))) continue;
        if (proto_crc32(0, h + 4, 8 + len) != get32(h + 12 + len)) { proto_reply(h[4], h[5], -2, NULL, 0); continue; }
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
