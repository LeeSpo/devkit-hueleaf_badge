#pragma once
/* Board and RTOS doubles shared by white-box tests and the linked gallery. */
#include <assert.h>
#include <setjmp.h>
#include <string.h>
#include "host_string.h"
#include "axp2101.h"
#include "esp_timer.h"
#include "frame.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "pcf8563.h"
#include "remote.h"
#include "slideshow.h"
#include "tap.h"

static int saved_index;
static char saved_name[64];
static bool saved_display_valid, nvs_commit_failure;
static uint64_t saved_display_hash;
static int32_t saved_display_cur, saved_display_count;
static uint8_t saved_display_strip;
static char saved_display_name[64];
static bool mono_enabled = true;
static uint8_t last_card_byte;
static const uint8_t *last_mono_bitmap;
static int mono_calls;
static bool tap_on;
static int remote_completions;
static bool remote_success;
static int activity_count, frame_ok, frame_failed;
static bool slide_due = true;
void slideshow_activity(void) { activity_count++; }
bool slideshow_due(void) { return slide_due; }
void slideshow_frame_done(bool success) { if (success) frame_ok++; else frame_failed++; }

static int alloc_calls, fail_alloc, deletes, notifications, waits, shows, display_result, task_result = pdPASS;
static int permit_wakes, nvs_commits;
static jmp_buf escape;
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) { ++alloc_calls; return fail_alloc == alloc_calls ? NULL : (void *)(uintptr_t)alloc_calls; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { ++alloc_calls; return fail_alloc == alloc_calls ? NULL : (void *)(uintptr_t)alloc_calls; }
void vSemaphoreDelete(SemaphoreHandle_t h) { assert(h); ++deletes; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t h, TickType_t t) { assert(h); (void)t; return pdTRUE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t h) { assert(h); return pdTRUE; }
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t h, TickType_t t) { return xSemaphoreTake(h,t); }
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t h) { return xSemaphoreGive(h); }
BaseType_t xTaskCreate(void (*fn)(void *), const char *n, unsigned stack, void *arg, unsigned pri, TaskHandle_t *out) { (void)fn;(void)n;(void)stack;(void)arg;(void)pri; if (task_result == pdPASS) *out=(void *)1; return task_result; }
void xTaskNotifyGive(TaskHandle_t t) { assert(t); ++notifications; }
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t timeout) { assert(clear == pdTRUE); assert(timeout == portMAX_DELAY); ++waits; if (permit_wakes>0) { --permit_wakes; return 1; } longjmp(escape,1); }
TickType_t xTaskGetTickCount(void) { return 0; }
int64_t esp_timer_get_time(void) { return 0; }
void vTaskDelay(TickType_t t) { (void)t; }
esp_err_t nvs_open(const char *n, int m, nvs_handle_t *h) { (void)n;(void)m;*h=1; return m == NVS_READWRITE || saved_name[0] || saved_display_valid ? ESP_OK : ESP_ERR_NOT_FOUND; }
esp_err_t nvs_get_i32(nvs_handle_t h,const char *k,int32_t *v) {
    (void)h;
    if (!strcmp(k, "dcur") && saved_display_valid) { *v=saved_display_cur; return ESP_OK; }
    if (!strcmp(k, "dcount") && saved_display_valid) { *v=saved_display_count; return ESP_OK; }
    if (!strcmp(k, "curi")) { *v=saved_index; return ESP_OK; }
    return ESP_ERR_NOT_FOUND;
}
esp_err_t nvs_get_u64(nvs_handle_t h,const char *k,uint64_t *v) {
    (void)h;
    if (!strcmp(k, "dhash") && saved_display_valid) { *v=saved_display_hash; return ESP_OK; }
    return ESP_ERR_NOT_FOUND;
}
esp_err_t nvs_get_u8(nvs_handle_t h,const char *k,uint8_t *v) {
    (void)h;
    if (!strcmp(k, "dvalid")) { *v=saved_display_valid; return ESP_OK; }
    if (!strcmp(k, "dstrip") && saved_display_valid) { *v=saved_display_strip; return ESP_OK; }
    return ESP_ERR_NOT_FOUND;
}
esp_err_t nvs_get_str(nvs_handle_t h,const char *k,char *v,size_t *n) {
    (void)h;
    if (!strcmp(k, "dname") && saved_display_valid) { host_strlcpy(v,saved_display_name,*n); return ESP_OK; }
    if (!strcmp(k, "cur") && saved_name[0]) { host_strlcpy(v,saved_name,*n); return ESP_OK; }
    return ESP_ERR_NOT_FOUND;
}
esp_err_t nvs_set_i32(nvs_handle_t h,const char *k,int32_t v) {
    (void)h;
    if (!strcmp(k, "dcur")) saved_display_cur=v;
    else if (!strcmp(k, "dcount")) saved_display_count=v;
    return ESP_OK;
}
esp_err_t nvs_set_u64(nvs_handle_t h,const char *k,uint64_t v) {
    (void)h;
    if (!strcmp(k, "dhash")) saved_display_hash=v;
    return ESP_OK;
}
esp_err_t nvs_set_u8(nvs_handle_t h,const char *k,uint8_t v) {
    (void)h;
    if (!strcmp(k, "dvalid")) saved_display_valid=v != 0;
    else if (!strcmp(k, "dstrip")) saved_display_strip=v;
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h,const char *k,const char *v) {
    (void)h;
    if (!strcmp(k, "dname")) host_strlcpy(saved_display_name,v,sizeof(saved_display_name));
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; nvs_commits++; return nvs_commit_failure ? ESP_FAIL : ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t screen_driver_init(void) { return ESP_OK; }
bool screen_driver_mono_fast_enabled(void) { return mono_enabled; }
void remote_render_done(bool success) { remote_completions++; remote_success = success; }
esp_err_t screen_driver_show_mono_bitmap(const uint8_t *bitmap, size_t len)
{
    assert(bitmap && len == SCREEN_MONO_BYTES);
    last_mono_bitmap=bitmap; mono_calls++; shows++; return display_result;
}
esp_err_t screen_driver_show_card_stream(screen_frame_read_cb_t read_cb, void *context)
{
    uint8_t bytes[2048]; size_t offset=0;
    while (offset < SCREEN_FRAME_BYTES) {
        size_t cap=SCREEN_FRAME_BYTES-offset, received=0;
        if (cap>sizeof(bytes)) cap=sizeof(bytes);
        assert(read_cb(context,bytes,cap,&received)==ESP_OK && received==cap);
        if (!offset) last_card_byte=bytes[0];
        offset+=received;
    }
    shows++; return display_result;
}
bool tap_enabled(void) { return tap_on; }
void screen_driver_mono_stash_lost(void) {}
#ifndef GALLERY_REAL_FRAME
void frame_fill(uint8_t *f,uint8_t ink) { memset(f,ink,FRAME_UI_BYTES); }
void frame_rect(uint8_t *f,int x,int y,int w,int h,uint8_t ink) { (void)f;(void)x;(void)y;(void)w;(void)h;(void)ink; }
int frame_text(uint8_t *f,int x,int y,const char *s,int scale,uint8_t ink) { (void)f;(void)y;(void)s;(void)scale;(void)ink; return x; }
int frame_text_width(const char *s,int scale) { (void)s;(void)scale; return 0; }
void frame_bitmap_centered(uint8_t *f,const msg_bitmap_t *b,int y,uint8_t ink) { (void)f;(void)b;(void)y;(void)ink; }
void frame_bits(uint8_t *f,int x,int y,int w,int h,const uint8_t *b,uint8_t ink) { (void)f;(void)x;(void)y;(void)w;(void)h;(void)b;(void)ink; }
#endif
esp_err_t axp2101_gauge_status(bool *e,bool *p,int *s) { (void)e;(void)p;(void)s; return ESP_FAIL; }
esp_err_t pcf8563_get_time(pcf8563_time_t *t) { (void)t; return ESP_FAIL; }
