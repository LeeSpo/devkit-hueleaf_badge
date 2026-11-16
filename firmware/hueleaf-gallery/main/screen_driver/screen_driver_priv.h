/* Internal helpers shared between screen_driver.c and mono_fast.c.
 * Callers hold the display and board SPI locks. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "screen_driver.h"

esp_err_t sd_write_cmd(uint8_t cmd);
esp_err_t sd_write_data(const uint8_t *data, size_t len);
esp_err_t sd_write_data_byte(uint8_t data);
esp_err_t sd_wait_busy(void);
int sd_busy_level(void);          /* raw BUSY pin level (0 = busy) */

/* mono_fast.c */
esp_err_t mono_fast_show_locked(uint8_t *frame4bpp);
/* bitmap: logical column-major, MSB first, 1 white; previous: driver-owned
 * SCREEN_WIDTH*SCREEN_HEIGHT/8 bytes, retained until forget/drop_stash. */
esp_err_t mono_fast_show_bitmap_locked(const uint8_t *bitmap, uint8_t *previous);
/* Read-only comparison against a successfully displayed, owned mono baseline.
 * Returns false if a full redraw is required; otherwise region is the exact
 * logical dirty bounding box (zero width/height for an unchanged bitmap).
 * Requires the display lock; does not access SPI or alter cleanup counters. */
bool mono_fast_bitmap_region_locked(const uint8_t *bitmap, const uint8_t *previous,
                                     screen_mono_region_t *region);
/* true while the controller holds a RAM waveform / non-stock registers */
bool mono_fast_active(void);
void mono_fast_forget(void);
void mono_fast_drop_stash(void);  /* frame buffer reused: full clear next */      /* controller was reset / slept */

/* Reason of the last mono_fast_show_locked() failure (ASCII). */
const char *mono_fast_last_failure(void);
