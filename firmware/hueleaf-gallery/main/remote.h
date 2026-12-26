#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "remote_policy.h"
/* Called after board hold release, before board init. Validated RTC marker only. */
bool remote_boot_init(bool pending);
bool remote_light_boot(void);
esp_err_t remote_init(void);
/* Lightweight wait for BLE authentication, USB attachment or a physical key. */
esp_err_t remote_wait(void);
esp_err_t remote_start(void);
/* Leave cardless mode while holding runtime I/O admission, before gallery startup. */
void remote_cardless(bool waiting);
void remote_ready(void);
void remote_restore_deadline(void);
void remote_startup_failed(void);
void remote_activity(void);
void remote_local_activity(void);
bool remote_managed(void);
void remote_frame_done(void);
void remote_render_done(bool success);
void remote_snapshot(char *out, size_t cap);
esp_err_t remote_configure(const uint8_t *data, size_t len);
void remote_image(char *out, size_t cap);
