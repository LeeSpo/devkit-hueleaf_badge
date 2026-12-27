/* Exercise the public API with each production module compiled separately.
 * Cardless startup does not touch the host filesystem. */
#include <stdio.h>
#include "gallery.h"
#define GALLERY_REAL_FRAME
#include "gallery_hardware.h"

int main(void)
{
    assert(gallery_prepare() == ESP_OK);
    gallery_boot_init(false);
    int current, count;
    char name[GALLERY_NAME_MAX];
    bool strip;
    gallery_get_state(&current, &count, name, sizeof(name), &strip);
    assert(current == -1 && count == 0 && !name[0] && strip);
    assert(!gallery_picker_open());

    uint8_t page[32];
    size_t used;
    assert(gallery_selection_read(0, 0, page, sizeof(page), &used) == ESP_OK);
    assert(used == 15 && page[8] == 0 && page[9] == 0);
    assert(gallery_show_message_no_tf() == ESP_OK);
    assert(shows == 1 && mono_calls == 1 && !saved_display_valid);
    puts("OK linked gallery: cardless startup, empty inventory and message");
    return 0;
}
