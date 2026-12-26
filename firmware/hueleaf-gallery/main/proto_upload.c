#include "proto_internal.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "file_store.h"
#include "fw_update.h"
#include "gallery.h"
#include "runtime_state.h"
#include "screen_driver.h"
#include "tf_card.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* upload state */
static FILE *s_up;
static uint32_t s_up_size, s_up_crc, s_up_off, s_up_run;
static uint8_t s_up_kind;
static char s_up_final[96];
#define UP_TMP_IMG GALLERY_DIR "/.upload.tmp"
#define UP_TMP_FW  "/sdcard/update/.upload.tmp"
#define UP_TMP_LBL GALLERY_LABEL_DIR "/.upload.tmp"
static const char *up_tmp(void) { return s_up_kind == 1 ? UP_TMP_FW : s_up_kind == 2 ? UP_TMP_LBL : UP_TMP_IMG; }

bool proto_upload_active(void) { return s_up != NULL; }

void proto_upload_expire(int64_t now_ms)
{
    if (!runtime_expire(now_ms)) return;
    /* file_upload keeps display and maintenance out until cleanup completes. */
    sd_lock();
    if (s_up) { fclose(s_up); s_up = NULL; unlink(up_tmp()); }
    sd_unlock();
    runtime_invalidate_space();
    runtime_file_end();
}

void proto_upload_command(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len)
{
    char name[GALLERY_NAME_MAX];
    switch (cmd) {
    case CMD_UPLOAD_SESSION: {
        if (len != 1 || p[0] > 2) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        bool ok;
        if (p[0] == 0) ok = runtime_session_end();
        else if (p[0] == 1) ok = gallery_is_ready() && !tf_card_has_fault() && gallery_upload_session_begin();
        else ok = runtime_session_keepalive(esp_timer_get_time() / 1000);
        proto_reply(cmd, seq, ok ? 0 : p[0] == 2 ? -5 : -9, NULL, 0);
        return;
    }
    case CMD_UP_BEGIN: {
        if (!tf_card_is_mounted()) { proto_reply(cmd, seq, -6, NULL, 0); return; }
        if (len < 10) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        uint8_t kind = p[0]; uint32_t size = get32(p + 1), crc = get32(p + 5);
        char final[sizeof(s_up_final)];
        if (kind == 0) {
            proto_norm_name(name, sizeof(name), p + 9, len - 9);
            if (!proto_safe_name(name) || size != SCREEN_FRAME_BYTES) { proto_reply(cmd, seq, -5, NULL, 0); return; }
            snprintf(final, sizeof(final), GALLERY_DIR "/%s", name);
        } else if (kind == 1) {
            const esp_partition_t *update = esp_ota_get_next_update_partition(NULL);
            uint32_t limit = update ? update->size : 0;
            if (size == 0 || size > limit) { proto_reply(cmd, seq, -5, NULL, 0); return; }
            strcpy(final, FW_UPDATE_PATH);
        } else if (kind == 2) {          /* picker name label for image name[] */
            proto_norm_name(name, sizeof(name), p + 9, len - 9);
            if (!proto_safe_name(name) || size < 9 || size > 4096) { proto_reply(cmd, seq, -5, NULL, 0); return; }
            gallery_label_path(final, sizeof(final), name);
        } else { proto_reply(cmd, seq, -5, NULL, 0); return; }
        if (!gallery_upload_file_begin()) { proto_reply(cmd, seq, -9, NULL, 0); return; }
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
        proto_reply(cmd, seq, s_up ? 0 : -7, NULL, 0);
        return;
    }
    case CMD_UP_DATA: {
        if (!s_up || len < 4) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        uint32_t off = get32(p), n = len - 4;
        if (off <= s_up_off && n == s_up_off - off) {
            runtime_file_touch(esp_timer_get_time() / 1000);
            proto_reply(cmd, seq, 0, NULL, 0);
            return;  /* duplicate (lost ACK) */
        }
        if (off != s_up_off || n > s_up_size - s_up_off) { proto_reply(cmd, seq, -5, &s_up_off, 4); return; }
        sd_lock();
        size_t w = fwrite(p + 4, 1, n, s_up);
        sd_unlock();
        if (w != n) {
            sd_lock(); fclose(s_up); s_up = NULL; unlink(up_tmp()); sd_unlock();
            runtime_file_end();
            proto_reply(cmd, seq, -7, NULL, 0); return;
        }
        runtime_file_touch(esp_timer_get_time() / 1000);
        s_up_run = proto_crc32(s_up_run, p + 4, n);
        s_up_off += n;
        proto_reply(cmd, seq, 0, NULL, 0);
        return;
    }
    case CMD_UP_END: {
        if (!s_up || len) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        sd_lock();
        int flush_err = fflush(s_up);
        int sync_err = fsync(fileno(s_up));
        int close_err = fclose(s_up); s_up = NULL;
        const char *tmp = up_tmp();
        int32_t st = (s_up_off == s_up_size && s_up_run == s_up_crc) ? 0 : -2;
        if (flush_err || sync_err || close_err) st = -7;
        if (st != 0) unlink(tmp);
        else if (!file_store_replace(tmp, s_up_final)) st = -7;
        else if (s_up_kind == 0) {
            const char *name_on_card = s_up_final + strlen(GALLERY_DIR "/");
            gallery_image_committed(name_on_card);
        }
        sd_unlock();
        runtime_invalidate_space();
        runtime_file_end();
        proto_commit_reply(cmd, seq, p, len, st);
        return;
    }
    default: proto_reply(cmd, seq, -3, NULL, 0);
    }
}
