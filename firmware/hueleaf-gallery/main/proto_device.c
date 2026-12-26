#include "proto_internal.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gallery.h"
#include "runtime_state.h"
#include "slideshow.h"
#include "remote.h"
#include "logbuf.h"
#include "pcf8563.h"
#include "tf_card.h"
#include "version.h"
#include <stdio.h>
#include <string.h>

void proto_device_command(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len, char *txt)
{
    switch (cmd) {
    case CMD_REMOTE: {
        esp_err_t err = remote_configure(p, len);
        if (err != ESP_OK) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        remote_snapshot(txt, TXT_CAP); proto_reply(cmd, seq, 0, txt, strlen(txt)); return;
    }
    case CMD_PING: proto_reply(cmd, seq, 0, "HLP1 " HL_FW_VERSION, sizeof("HLP1 " HL_FW_VERSION) - 1); return;
    case CMD_INFO: {
        const bool ready = gallery_is_ready();
        const bool tf = tf_card_is_mounted();
        runtime_snapshot_t v;
        runtime_snapshot(&v);
        const bool preview = proto_preview_ready();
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
        proto_reply(cmd, seq, 0, txt, l);
        return;
    }
    case CMD_LOG: { size_t n = logbuf_read(txt, PROTO_MAX_PAYLOAD - 8); proto_reply(cmd, seq, 0, txt, n); return; }
    case CMD_SET_TIME: {
        if (len < 7) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        pcf8563_time_t t = { .year = p[0] | p[1] << 8, .month = p[2], .day = p[3], .hour = p[4], .minute = p[5], .second = p[6] };
        proto_reply(cmd, seq, pcf8563_set_time(&t) == ESP_OK ? 0 : -7, NULL, 0);
        return;
    }
    case CMD_REBOOT: proto_reply(cmd, seq, 0, NULL, 0); vTaskDelay(pdMS_TO_TICKS(200)); esp_restart();
    default: proto_reply(cmd, seq, -3, NULL, 0);
    }
}
