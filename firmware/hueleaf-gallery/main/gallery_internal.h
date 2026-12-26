#pragma once

#include <stdint.h>
#include "gallery.h"
#include "freertos/FreeRTOS.h"

/* One catalog shared by the worker, physical inputs, USB and BLE. Take SD
 * before the state lock whenever both are needed. Unlock publishes a snapshot.
 * Startup runs exclusively until the worker starts.
 * Do not retain pointers into names across unlocks. */
typedef struct {
    char names[GALLERY_MAX][GALLERY_NAME_MAX];
    int count, current;
    bool strip;
    int pending;                     /* accumulated navigation delta */
    char request[GALLERY_NAME_MAX];  /* explicit show(name) */
    bool force, rendering;
} gallery_state_t;

extern gallery_state_t gallery;
void gallery_lock(void);
void gallery_unlock(void);
void gallery_kick(void);
int gallery_find_locked(const char *name);

void gallery_selection_publish_locked(void);
void gallery_selection_load_locked(void);
bool gallery_selection_complete_locked(void);
void gallery_selection_insert_locked(int pos);
int gallery_auto_target_locked(int previous);

void gallery_load_position(void);
void gallery_save_position(void);
uint64_t gallery_fingerprint(uint64_t hash, const void *data, size_t len);
bool gallery_display_matches(const char *name);
const char *gallery_refresh_reason(const char *name, uint64_t content);
void gallery_forget_view(void);
void gallery_view_saved(int cur, int count, const char *name, uint64_t content);

/* The picker and photo renderer share the same canvas, owned by the worker
 * after startup. No second frame allocation. */
extern uint8_t gallery_frame[];
esp_err_t gallery_render_index(int i, int n, const char *name, bool *refreshed);
esp_err_t gallery_show_empty(void);
TickType_t gallery_picker_step(void);
void gallery_picker_close_locked(void);
