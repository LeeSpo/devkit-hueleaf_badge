#pragma once
/* Black/white UI canvas: logical columns and rows in ascending order,
 * MSB first, with 1 for white. */
#include <stdint.h>
#include "screen_driver.h"
#include "msg_bitmap.h"
#define FRAME_UI_BYTES SCREEN_MONO_BYTES
static inline void frame_set(uint8_t *f, int x, int y, uint8_t ink)
{
    if ((unsigned)x >= SCREEN_WIDTH || (unsigned)y >= SCREEN_HEIGHT) return;
    size_t pixel = (size_t)x * SCREEN_HEIGHT + y;
    uint8_t mask = 0x80 >> (pixel & 7);
    if (ink == SCREEN_COLOR_BLACK) f[pixel >> 3] &= ~mask;
    else f[pixel >> 3] |= mask;
}
void frame_fill(uint8_t *f, uint8_t ink);
void frame_rect(uint8_t *f, int x, int y, int w, int h, uint8_t ink);
/* ASCII subset 0-9 A-Z % / : - . space; 5x7 font, scaled. Returns end x. */
int frame_text(uint8_t *f, int x, int y, const char *s, int scale, uint8_t ink);
int frame_text_width(const char *s, int scale);
void frame_bitmap_centered(uint8_t *f, const msg_bitmap_t *bm, int cy, uint8_t ink);
void frame_bits(uint8_t *f, int x0, int y0, int w, int h, const uint8_t *bits, uint8_t ink);
#define FRAME_STRIP_H 28
