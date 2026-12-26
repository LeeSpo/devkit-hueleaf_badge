/* Compare the upload path with an explicit full rebuild on the same card. */
#undef GALLERY_SOURCE
#define GALLERY_SOURCE "../main/gallery.c"
#define GALLERY_NO_WORKER_HELPERS
#include "gallery_fixture.h"

static void commit_image(const char *name, bool expect_scan)
{
    int scans = directory_opens, stats = frame_stats;
    int indexes = index_opens, selections = selection_opens;
    sd_lock();
    gallery_image_committed(name);
    sd_unlock();
    assert(!gallery.force && !notifications && !shows);
    assert(directory_opens == scans + expect_scan);
    assert(index_opens == indexes + expect_scan);
    assert(selection_opens == selections + expect_scan);
    if (!expect_scan) assert(frame_stats == stats + 1);
}

static void check_rebuild(void)
{
    uint64_t token = selection_token();
    int cur = gallery.current, count = gallery.count;
    runtime_snapshot_t before, after;
    runtime_snapshot(&before);
    assert(gallery_rescan(false) == count);
    runtime_snapshot(&after);
    assert(gallery.current == cur && token == selection_token());
    assert(before.cur == after.cur && before.n == after.n && !strcmp(before.name, after.name));
    assert(before.slideshow_n == after.slideshow_n && before.slideshow_current == after.slideshow_current);
    assert(before.slideshow_fault == after.slideshow_fault && before.slideshow_custom == after.slideshow_custom);
}

static void batch_upload(void)
{
    static char images[GALLERY_MAX][GALLERY_NAME_MAX];
    assert(gallery_rescan(false) == 0);
    int scans = directory_opens, stats = frame_stats;
    for (int i = 0; i < GALLERY_MAX; i++) {
        /* A permutation exercises inserts at the front, middle and end. */
        snprintf(images[i], sizeof(images[i]), "%03d.bin", (i * 137) % GALLERY_MAX);
        card_names[card_count++] = images[i];
        commit_image(images[i], false);
        assert(gallery.count == card_count && gallery.current == -1);
    }
    assert(directory_opens == scans && frame_stats == stats + GALLERY_MAX);
    for (int i = 0; i < GALLERY_MAX; i++) {
        char expected[16];
        snprintf(expected, sizeof(expected), "%03d.bin", i);
        assert(!strcmp(gallery.names[i], expected) && s_selected[i]);
    }
    check_rebuild();

    /* At capacity FAT enumeration determines which entries are visible. */
    card_names[card_count++] = "extra.bin";
    commit_image("extra.bin", true);
    assert(gallery.count == GALLERY_MAX);
    check_rebuild();
}

static void custom_order(void)
{
    card_names[0] = "m.bin"; card_names[1] = "z.bin"; card_names[2] = "b.bin";
    card_count = 3;
    index_text = "z.bin\r\nz.bin\nb.bin\n";
    selection_text = "HLSEL1\nm.bin\nz.bin\n";
    int stats = frame_stats;
    assert(gallery_rescan(false) == 3 && frame_stats == stats + 3);
    gallery.current = 2;
    uint64_t old = selection_token();
    card_names[card_count++] = "a.bin";
    commit_image("a.bin", false);
    assert(gallery.current == 3 && !strcmp(gallery.names[3], "m.bin"));
    assert(!strcmp(gallery.names[0], "z.bin") && !strcmp(gallery.names[1], "b.bin"));
    assert(!strcmp(gallery.names[2], "a.bin"));
    assert(s_selected[0] && !s_selected[1] && !s_selected[2] && s_selected[3]);
    uint8_t page[128];
    size_t used;
    assert(gallery_selection_read(0, old, page, sizeof(page), &used) == ESP_ERR_INVALID_STATE);
    check_rebuild();
    old = selection_token();
    commit_image("m.bin", false);
    assert(old == selection_token() && gallery.current == 3);
    card_names[0] = "M.bin";
    commit_image("M.bin", true);
    check_rebuild();

    selection_text = "HLSEL1\n";
    gallery_rescan(false);
    card_names[card_count++] = "c.bin";
    commit_image("c.bin", false);
    assert(gallery_auto_target_locked(0) == -1);
    check_rebuild();
}

static void recovery(void)
{
    card_count = 1; card_names[0] = "m.bin";
    index_text = "x.bin\nm.bin\n";
    selection_text = "HLSEL1\ny.bin\n";
    gallery_rescan(false);
    card_names[card_count++] = "x.bin";
    commit_image("x.bin", true);
    assert(!strcmp(gallery.names[0], "x.bin"));
    card_names[card_count++] = "y.bin";
    commit_image("y.bin", true);
    assert(s_selected[2]);
    check_rebuild();

    selection_text = "broken";
    gallery_rescan(false);
    card_names[card_count++] = "z.bin";
    commit_image("z.bin", true);
    assert(s_selection_fault && gallery_auto_target_locked(0) == -1);

    index_text = selection_text = NULL;
    directory_error_at = 1;
    assert(gallery_rescan(false) == 1);
    directory_error_at = -1;
    card_names[card_count++] = "a.bin";
    commit_image("a.bin", true);
    assert(gallery.count == 5 && !s_selection_fault);
    commit_image("missing.bin", true);
    assert(gallery.count == 5);
    check_rebuild();
}

int main(void)
{
    assert(gallery_prepare() == ESP_OK);
    assert(gallery_start_task() == ESP_OK);
    batch_upload();
    custom_order();
    recovery();
    puts("OK gallery catalog: 300 inserts without directory scans, ordering, selection and recovery");
}
