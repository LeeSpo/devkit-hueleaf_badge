/* Exercise the actual gallery detector/decoder with asymmetric card pixels and
 * the real compact-frame drawing code, without touching a device or SD card. */
#define GALLERY_SOURCE "../main/gallery.c"
#define GALLERY_REAL_FRAME
#define GALLERY_NO_WORKER_HELPERS
#include "gallery_fixture.h"

static uint8_t image[SCREEN_FRAME_BYTES];
static void assert_mono_pixels(void)
{
    assert(last_mono_bitmap == gallery_frame);
    for (int x = 0; x < SCREEN_WIDTH; x++) for (int y = 0; y < SCREEN_HEIGHT; y++) {
        bool black = (x == 479 && y == 0) || (x == 0 && y == 719) || (x == 13 && y == 5);
        size_t pixel = (size_t)x * SCREEN_HEIGHT + y;
        assert(!!(gallery_frame[pixel / 8] & (0x80 >> (pixel & 7))) == !black);
    }
}

int main(void)
{
    assert(gallery_prepare() == ESP_OK);
    card_names[0] = "one.bin"; card_count = 1;
    frame_data = image; gallery.strip = false;
    memset(image, 0x11, sizeof(image));
    image[0] = 0x01;
    image[sizeof(image) - 1] = 0x10;
    image[(479 - 13) * 360 + 2] = 0x10;
    bool refreshed = false;
    assert(gallery_render_index(0, 1, "one.bin", &refreshed) == ESP_OK && refreshed);
    assert(mono_calls == 1 && shows == 1 && s_view.magic == VIEW_MAGIC);
    assert_mono_pixels();
    assert(gallery_render_index(0, 1, "one.bin", &refreshed) == ESP_OK && !refreshed);
    assert(mono_calls == 1 && shows == 1);

    /* A changed black/white file uses the same compact entrance, while even
     * one coloured pixel anywhere in the file must select the OTP stream. */
    image[0] = 0x11;
    assert(gallery_render_index(0, 1, "one.bin", NULL) == ESP_OK && mono_calls == 2);
    assert(gallery_frame[(479 * SCREEN_HEIGHT) / 8] & 0x80);
    image[0] = 0x01;
    image[sizeof(image) - 1] = 0x12;
    assert(gallery_render_index(0, 1, "one.bin", NULL) == ESP_OK && mono_calls == 2 && shows == 3);
    image[sizeof(image) - 1] = 0x10;
    assert(gallery_render_index(0, 1, "one.bin", NULL) == ESP_OK && mono_calls == 3);
    assert_mono_pixels();

    mono_enabled = false; s_view.magic = 0;
    assert(gallery_render_index(0, 1, "one.bin", NULL) == ESP_OK && mono_calls == 3 && shows == 5);
    mono_enabled = true; s_view.magic = 0;
    assert(gallery_render_index(0, 1, "one.bin", NULL) == ESP_OK && mono_calls == 4);

    /* Status strip is composed AFTER decoding; the rest of the image remains
     * correct and coloured source pixels are never hidden from detection. */
    gallery.strip = true;
    assert(gallery_render_index(0, 1, "one.bin", NULL) == ESP_OK && mono_calls == 5);
    assert(!(gallery_frame[(479 * SCREEN_HEIGHT) / 8] & 0x80));
    assert(!(gallery_frame[(13 * SCREEN_HEIGHT + 5) / 8] & (0x80 >> 5)));
    assert(!(gallery_frame[(SCREEN_HEIGHT - FRAME_STRIP_H) / 8] &
             (0x80 >> ((SCREEN_HEIGHT - FRAME_STRIP_H) & 7)))); /* strip separator */
    image[sizeof(image) - 1] = 0x16; /* coloured pixel under the strip */
    assert(gallery_render_index(0, 1, "one.bin", NULL) == ESP_OK && mono_calls == 5);
    image[sizeof(image) - 1] = 0x10;
    gallery.strip = false;

    display_result = ESP_FAIL;
    assert(gallery_render_index(0, 1, "one.bin", &refreshed) == ESP_FAIL && !refreshed && s_view.magic == 0);
    assert(mono_calls == 6);
    display_result = ESP_OK;
    assert(gallery_render_index(0, 1, "one.bin", &refreshed) == ESP_OK && refreshed && mono_calls == 7);
    assert_mono_pixels();
    frame_size--;
    assert(gallery_render_index(0, 1, "one.bin", &refreshed) == ESP_FAIL && !refreshed);
    assert(mono_calls == 7 && s_view.magic == 0);
    runtime_snapshot_t snapshot; runtime_snapshot(&snapshot); assert(!snapshot.display);
    puts("OK black/white gallery: exact image decoding, colour/disabled OTP, strip, unchanged file and failure retry");
    return 0;
}
