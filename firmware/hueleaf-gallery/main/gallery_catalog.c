#include "gallery_internal.h"
#include "screen_driver.h"
#include "esp_log.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* The prefix follows index.txt. The tail is sorted by strcmp. A partial
 * scan, including unresolved index entries, cannot predict insertion order. */
static int s_listed;
static bool s_complete;

static int cmp_name(const void *a, const void *b) { return strcmp(a, b); }

static bool image_name(const char *name)
{
    size_t len = strlen(name);
    return len >= 5 && len < GALLERY_NAME_MAX && name[0] != '.' &&
           !strcasecmp(name + len - 4, ".bin");
}

static bool frame_size_valid(const char *name)
{
    char path[GALLERY_NAME_MAX + 16];
    struct stat st;
    snprintf(path, sizeof(path), GALLERY_DIR "/%s", name);
    return stat(path, &st) == 0 && st.st_size == SCREEN_FRAME_BYTES;
}

static int find_name(const char *name, int limit)
{
    for (int i = limit - 1; i >= 0; i--)
        if (!strcmp(gallery.names[i], name)) return i;
    return -1;
}

int gallery_find_locked(const char *name)
{
    return find_name(name, gallery.count);
}

static bool read_index(void)
{
    FILE *ix = fopen(GALLERY_INDEX, "r");
    if (!ix) return errno == ENOENT;

    bool complete = true;
    char line[GALLERY_NAME_MAX + 8];
    while (gallery.count < GALLERY_MAX && fgets(line, sizeof(line), ix)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!image_name(line) || gallery_find_locked(line) >= 0) continue;
        if (frame_size_valid(line)) strcpy(gallery.names[gallery.count++], line);
        else complete = false;  /* A later upload may fill this exact slot. */
    }
    if (ferror(ix)) complete = false;
    if (fclose(ix) != 0) complete = false;
    return complete;
}

static bool read_directory(void)
{
    DIR *dir = opendir(GALLERY_DIR);
    if (!dir) return false;
    bool complete = true;
    while (gallery.count < GALLERY_MAX) {
        errno = 0;
        struct dirent *e = readdir(dir);
        if (!e) {
            if (errno) complete = false;
            break;
        }
        /* Indexed files already passed the size check. */
        if (!image_name(e->d_name) || find_name(e->d_name, s_listed) >= 0) continue;
        if (frame_size_valid(e->d_name)) strcpy(gallery.names[gallery.count++], e->d_name);
        else complete = false;
    }
    if (closedir(dir) != 0) complete = false;
    if (gallery.count > s_listed)
        qsort(gallery.names[s_listed], gallery.count - s_listed, GALLERY_NAME_MAX, cmp_name);
    return complete;
}

/* Caller holds SD then state, including on fallback from a committed upload. */
static void scan_locked(void)
{
    char keep[GALLERY_NAME_MAX] = "";
    if (gallery.current >= 0 && gallery.current < gallery.count)
        strcpy(keep, gallery.names[gallery.current]);
    mkdir(GALLERY_DIR, 0777);
    gallery.count = 0;
    s_complete = read_index();
    s_listed = gallery.count;
    if (!read_directory()) s_complete = false;

    int found = keep[0] ? gallery_find_locked(keep) : -1;
    if (found >= 0) gallery.current = found;
    else if (gallery.current >= gallery.count) gallery.current = gallery.count - 1;
    gallery_selection_load_locked();
}

int gallery_rescan(bool redraw)
{
    sd_lock();
    gallery_lock();
    scan_locked();
    int n = gallery.count;
    if (redraw) gallery.force = true;
    gallery_unlock();
    sd_unlock();
    ESP_LOGI("gallery", "scan: %d images", n);
    if (redraw) gallery_kick();
    return n;
}

static bool update_locked(const char *name)
{
    if (!s_complete || !gallery_selection_complete_locked() || gallery.count >= GALLERY_MAX)
        return false;
    if (!image_name(name) || !frame_size_valid(name)) return false;

    bool overwrite = false;
    int pos = gallery.count;
    for (int i = 0; i < gallery.count; i++) {
        /* FAT may replace an existing file under a different spelling.
         * Let the directory determine its actual name and selection. */
        int cmp = strcmp(gallery.names[i], name);
        if (!cmp) overwrite = true;
        else if (!strcasecmp(gallery.names[i], name)) return false;
        if (i >= s_listed && pos == gallery.count && cmp > 0)
            pos = i;
    }
    /* An exact replacement changes pixels only. The renderer checks their
     * fingerprint on the next show, even when the name is unchanged. */
    if (overwrite) return true;
    gallery_selection_insert_locked(pos);
    if (pos < gallery.count)
        memmove(gallery.names + pos + 1, gallery.names + pos,
                (gallery.count - pos) * sizeof(*gallery.names));
    strcpy(gallery.names[pos], name);
    gallery.count++;
    if (gallery.current >= pos) gallery.current++;
    return true;
}

void gallery_image_committed(const char *name)
{
    gallery_lock();
    if (!update_locked(name)) scan_locked();
    gallery_unlock();
}

void gallery_list(void (*cb)(const char *, void *), void *ctx)
{
    /* All callers take SD before state; callbacks may recursively take SD. */
    sd_lock();
    gallery_lock();
    for (int i = 0; i < gallery.count; i++) cb(gallery.names[i], ctx);
    gallery_unlock();
    sd_unlock();
}
