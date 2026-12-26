#include "proto_internal.h"
#include "file_store.h"
#include "gallery.h"
#include "runtime_state.h"
#include "slideshow.h"
#include "tf_card.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

bool proto_safe_name(const char *n)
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
void proto_norm_name(char *dst, size_t cap, const uint8_t *src, size_t len)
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

static void list_cb(const char *name, void *ctx)
{
    char *out = ctx; size_t l = strlen(out);
    if (l + strlen(name) + 2 < PROTO_MAX_PAYLOAD - 8) { strcat(out, name); strcat(out, "\n"); }
}

void proto_gallery_command(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len, char *txt)
{
    char name[GALLERY_NAME_MAX];
    const bool tf = tf_card_is_mounted();
    switch (cmd) {
    case CMD_LIST: txt[0] = 0; gallery_list(list_cb, txt); proto_reply(cmd, seq, 0, txt, strlen(txt)); return;
    case CMD_DELETE: case CMD_SHOW:
        proto_norm_name(name, sizeof(name), p, len);
        if (!proto_safe_name(name)) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        if (cmd == CMD_SHOW) { proto_reply(cmd, seq, gallery_show_name(name) == ESP_OK ? 0 : -4, NULL, 0); return; }
        snprintf(txt, TXT_CAP, GALLERY_DIR "/%s", name);
        sd_lock(); int r = unlink(txt);
        if (r == 0) { gallery_label_path(txt, TXT_CAP, name); unlink(txt); }
        sd_unlock();
        if (r == 0) { runtime_invalidate_space(); gallery_rescan(true); }
        proto_reply(cmd, seq, r == 0 ? 0 : -4, NULL, 0);
        return;
    case CMD_NAV: gallery_nav(len ? (int8_t)p[0] : 1); proto_reply(cmd, seq, 0, NULL, 0); return;
    case CMD_STRIP: gallery_set_strip(len && p[0]); proto_reply(cmd, seq, 0, NULL, 0); return;
    case CMD_SLIDESHOW: {
        if ((len != 5 && len != 6) || p[0] > 1 ||
            !slideshow_interval_valid(get32(p + 1)) || (len == 6 && p[5] > 1)) {
            proto_reply(cmd, seq, -5, NULL, 0); return;
        }
        if (!tf) { proto_reply(cmd, seq, -6, NULL, 0); return; }
        sd_lock();
        esp_err_t err = len == 6
            ? slideshow_set_options(p[0] != 0, get32(p + 1), p[5] != 0)
            : slideshow_set(p[0] != 0, get32(p + 1));
        sd_unlock();
        proto_reply(cmd, seq, err == ESP_OK ? 0 : err == ESP_ERR_NO_MEM ? -10 : -7, NULL, 0);
        return;
    }
    case CMD_LABELS: {   /* "<card name>\t<display name>\n" for images that have a label */
        if (len) {
            /* Check one upload candidate without truncating a large LABELS reply.
             * Consume input before reusing the packet for response text. */
            if (len >= sizeof(name)) { proto_reply(cmd, seq, -5, NULL, 0); return; }
            memcpy(name, p, len);
            name[len] = 0;
            if (!proto_safe_name(name) || strlen(name) != len || len < 5 || strcasecmp(name + len - 4, ".bin")) {
                proto_reply(cmd, seq, -5, NULL, 0); return;
            }
        }
        txt[0] = 0;
        if (len) labels_cb(name, txt);
        else gallery_list(labels_cb, txt);
        proto_reply(cmd, seq, 0, txt, strlen(txt));
        return;
    }
    case CMD_SLIDESHOW_SELECTION: {
        if (!tf) { proto_reply(cmd, seq, -6, NULL, 0); return; }
        if (len != 10) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        uint16_t start = p[0] | (uint16_t)p[1] << 8;
        uint64_t token = get32(p + 2) | (uint64_t)get32(p + 6) << 32;
        size_t used = 0;
        esp_err_t err = gallery_selection_read(start, token, (uint8_t *)txt, TXT_CAP, &used);
        proto_reply(cmd, seq, err == ESP_OK ? 0 : err == ESP_ERR_INVALID_STATE ? -9 : -5,
              txt, err == ESP_OK ? used : 0);
        return;
    }
    case CMD_SET_SLIDESHOW_SELECTION: {
        if (!tf) { proto_reply(cmd, seq, -6, NULL, 0); return; }
        if (len < 10) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        uint16_t total = p[8] | (uint16_t)p[9] << 8;
        if (total > GALLERY_MAX || len != 10 + (total + 7u) / 8) {
            proto_reply(cmd, seq, -5, NULL, 0); return;
        }
        uint64_t token = get32(p) | (uint64_t)get32(p + 4) << 32;
        esp_err_t err = gallery_selection_save(token, total, p + 10, len - 10);
        proto_reply(cmd, seq, err == ESP_OK ? 0 : err == ESP_ERR_INVALID_STATE ? -9 :
              err == ESP_ERR_INVALID_ARG ? -5 : -7, NULL, 0);
        return;
    }
    case CMD_SET_ORDER_INDEX: {
        if (!tf) { proto_reply(cmd, seq, -6, NULL, 0); return; }
        if (len < 12) { proto_reply(cmd, seq, -5, NULL, 0); return; }
        uint64_t token = get32(p) | (uint64_t)get32(p + 4) << 32;
        uint16_t total = p[8] | (uint16_t)p[9] << 8;
        esp_err_t err = gallery_order_save(token, total, p + 10, len - 10);
        if (err == ESP_OK) {
            runtime_invalidate_space();
            gallery_rescan(true);
        }
        proto_commit_reply(cmd, seq, p, len, err == ESP_OK ? 0 : err == ESP_ERR_INVALID_STATE ? -9 :
                     err == ESP_ERR_INVALID_ARG ? -5 : -7);
        return;
    }
    case CMD_SET_ORDER: {
        if (!tf) { proto_reply(cmd, seq, -6, NULL, 0); return; }
        /* validate every name before touching the card */
        size_t i = 0;
        while (i < len) {
            size_t j = i;
            while (j < len && p[j] != '\n') j++;
            if (j > i) {
                if (j - i >= GALLERY_NAME_MAX) { proto_reply(cmd, seq, -5, NULL, 0); return; }
                memcpy(name, p + i, j - i); name[j - i] = 0;
                size_t l = strlen(name);
                if (l != j - i || !proto_safe_name(name) || l < 5 || strcasecmp(name + l - 4, ".bin")) { proto_reply(cmd, seq, -5, NULL, 0); return; }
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
        proto_reply(cmd, seq, st, NULL, 0);
        return;
    }
    default: proto_reply(cmd, seq, -3, NULL, 0);
    }
}
