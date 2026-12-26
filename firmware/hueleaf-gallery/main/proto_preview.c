#include "proto_internal.h"
#include "esp_timer.h"
#include "gallery.h"
#include "runtime_state.h"
#include "screen_driver.h"
#include <string.h>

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

bool proto_preview_ready(void)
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
    bool ready = proto_preview_ready();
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

bool proto_preview_active(void) { return s_preview.deadline_ms != 0; }

void proto_preview_expire(int64_t now_ms)
{
    if (s_preview.deadline_ms && now_ms >= s_preview.deadline_ms) (void)preview_close(false);
}

int32_t proto_preview_command(uint8_t cmd, const uint8_t *p, uint32_t len)
{
    switch (cmd) {
    case CMD_PREVIEW_BEGIN: return preview_begin(p, len);
    case CMD_PREVIEW_DATA: return preview_data(p, len);
    case CMD_PREVIEW_END: return preview_end(p, len);
    default: return -3;
    }
}
