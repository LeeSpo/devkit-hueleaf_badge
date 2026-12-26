#include "gallery_internal.h"
#include "gallery_layout.h"
#include "runtime_state.h"
#include "slideshow.h"
#include "screen_driver.h"
#include "file_store.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static bool s_selected[GALLERY_MAX], s_selection_custom, s_selection_fault;
/* A deleted name may reappear on upload and restore a saved selection. */
static bool s_selection_missing;
#define SELECTION_HEADER "HLSEL1\n"
#define SELECTION_TMP GALLERY_DIR "/.slideshow.tmp"
/* Lost USB replies may retry a committed save using its old snapshot token. */
static struct {
    uint64_t before, after;
    uint16_t total;
    uint8_t bits[GALLERY_SELECTION_BYTES];
} s_selection_commit;

void gallery_selection_publish_locked(void)
{
    int selected = 0;
    for (int i = 0; i < gallery.count; i++) selected += s_selected[i];
    bool current = gallery.current >= 0 && gallery.current < gallery.count && s_selected[gallery.current];
    runtime_publish_slideshow(selected, current, s_selection_custom, s_selection_fault);
}

/* Caller owns SD and state locks. Absence means legacy all-images mode;
 * a header-only file is an explicit empty list. Corruption fails closed. */
void gallery_selection_load_locked(void)
{
    memset(s_selected, 0, sizeof(s_selected));
    s_selection_missing = s_selection_custom = s_selection_fault = false;
    if (!file_store_recover(GALLERY_SELECTION_PATH)) { s_selection_fault = true; return; }
    FILE *f = fopen(GALLERY_SELECTION_PATH, "rb");
    if (!f) {
        if (errno == ENOENT) {
            for (int i = 0; i < gallery.count; i++) s_selected[i] = true;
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
        int found = gallery_find_locked(line);
        if (found >= 0) s_selected[found] = true;
        else s_selection_missing = true;
        len = 0;
    }
    if (len || ferror(f)) good = false;
    if (fclose(f) != 0) good = false;
    s_selection_fault = !good;
    if (!good) memset(s_selected, 0, sizeof(s_selected));
}

bool gallery_selection_complete_locked(void)
{
    return !s_selection_fault && !s_selection_missing;
}

/* Called before the catalog insertion. A custom list excludes new names,
 * including when it is explicitly empty. Unknown membership needs a reload. */
void gallery_selection_insert_locked(int pos)
{
    if (pos < gallery.count)
        memmove(s_selected + pos + 1, s_selected + pos, (gallery.count - pos) * sizeof(*s_selected));
    s_selected[pos] = !s_selection_custom;
}

/* The token identifies names, order, selection and fault state, not transient
 * display position. All pages and the compact save must refer to that snapshot. */
static uint64_t selection_token(void)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (int i = 0; i < gallery.count; i++) {
        for (const unsigned char *p = (const unsigned char *)gallery.names[i]; ; p++) {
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
    gallery_lock();
    uint64_t current = selection_token();
    if ((token && token != current) || start > gallery.count) {
        gallery_unlock();
        if (labels) sd_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(current >> (8 * i));
    out[8] = (uint8_t)gallery.count; out[9] = (uint8_t)(gallery.count >> 8);
    out[10] = (uint8_t)start; out[11] = (uint8_t)(start >> 8);
    out[14] = s_selection_custom | (s_selection_fault << 1);
    size_t off = 15;
    int count = 0;
    for (int i = start; i < gallery.count && count < 64; i++, count++) {
        size_t n = strlen(gallery.names[i]);
        uint8_t text[255];
        size_t label_len = labels ? label_read(gallery.names[i], text) : 0;
        if (off + 2 + n + (labels ? 1 + label_len : 0) > cap) break;
        out[off++] = s_selected[i]; out[off++] = (uint8_t)n;
        memcpy(out + off, gallery.names[i], n); off += n;
        if (labels) {
            out[off++] = (uint8_t)label_len;
            memcpy(out + off, text, label_len); off += label_len;
        }
    }
    out[12] = (uint8_t)count; out[13] = (uint8_t)(count >> 8);
    *len = off;
    bool stalled = labels && start < gallery.count && !count;
    gallery_unlock();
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
    gallery_lock();
    esp_err_t err = ESP_OK;
    uint64_t current = selection_token();
    if (total > GALLERY_MAX || len != (total + 7u) / 8 ||
        (total % 8 && (bits[len - 1] >> (total % 8)))) err = ESP_ERR_INVALID_ARG;
    else if (token != current || total != gallery.count) {
        bool retry = token == s_selection_commit.before && current == s_selection_commit.after &&
                     total == s_selection_commit.total && !memcmp(bits, s_selection_commit.bits, len);
        gallery_unlock(); sd_unlock();
        return retry ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    if (err != ESP_OK) { gallery_unlock(); sd_unlock(); return err; }
    FILE *f = fopen(SELECTION_TMP, "wb");
    bool good = f != NULL;
    if (f) {
        good = fputs(SELECTION_HEADER, f) >= 0;
        for (int i = 0; good && i < gallery.count; i++)
            if (bits[i / 8] & (1u << (i % 8)))
                good = fprintf(f, "%s\n", gallery.names[i]) >= 0;
        if (fflush(f) != 0) good = false;
        if (fsync(fileno(f)) != 0) good = false;
        if (fclose(f) != 0) good = false;
        if (good) good = file_store_replace(SELECTION_TMP, GALLERY_SELECTION_PATH);
    }
    if (good) {
        for (int i = 0; i < gallery.count; i++) s_selected[i] = (bits[i / 8] & (1u << (i % 8))) != 0;
        s_selection_custom = true; s_selection_missing = s_selection_fault = false;
        s_selection_commit.before = token; s_selection_commit.after = selection_token();
        s_selection_commit.total = total;
        memcpy(s_selection_commit.bits, bits, len);
    } else unlink(SELECTION_TMP);
    gallery_unlock();
    sd_unlock();
    if (good) { runtime_invalidate_space(); slideshow_activity(); }
    return good ? ESP_OK : ESP_FAIL;
}

/* Stream names directly to the temporary index. The complete text can be
 * larger than the USB packet and the protocol worker's stack combined. */
esp_err_t gallery_order_save(uint64_t token, uint16_t total, const uint8_t *indices, size_t len)
{
    if (!total || total > GALLERY_MAX || !len || len % 2 || len > total * 2u)
        return ESP_ERR_INVALID_ARG;
    uint8_t seen[GALLERY_SELECTION_BYTES] = {0};
    for (size_t i = 0; i < len; i += 2) {
        unsigned id = indices[i] | (indices[i + 1] << 8);
        if (id >= total || (seen[id / 8] & (1u << (id % 8)))) return ESP_ERR_INVALID_ARG;
        seen[id / 8] |= 1u << (id % 8);
    }

    sd_lock();
    gallery_lock();
    if (total != gallery.count || token != selection_token()) {
        gallery_unlock();
        sd_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    const char *tmp = GALLERY_DIR "/.index.tmp";
    FILE *f = fopen(tmp, "wb");
    bool good = f != NULL;
    if (f) {
        for (size_t i = 0; good && i < len; i += 2) {
            unsigned id = indices[i] | (indices[i + 1] << 8);
            good = fprintf(f, "%s\n", gallery.names[id]) >= 0;
        }
        if (fflush(f) != 0) good = false;
        if (fsync(fileno(f)) != 0) good = false;
        if (fclose(f) != 0) good = false;
        if (good) good = file_store_replace(tmp, GALLERY_INDEX);
        if (!good) unlink(tmp);
    }
    gallery_unlock();
    sd_unlock();
    return good ? ESP_OK : ESP_FAIL;
}

/* Caller holds state lock. Scan the complete gallery order, wrapping once. */
int gallery_auto_target_locked(int previous)
{
    if (s_selection_fault) return -1;
    for (int step = 1; step <= gallery.count; step++) {
        int i = (previous + step) % gallery.count;
        if (s_selected[i]) return i;
    }
    return -1;
}
