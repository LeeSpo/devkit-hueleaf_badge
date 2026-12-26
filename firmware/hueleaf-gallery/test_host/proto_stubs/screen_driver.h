#include "platform.h"
esp_err_t screen_driver_frame_begin(void);
esp_err_t screen_driver_frame_write(const uint8_t *data, size_t len);
esp_err_t screen_driver_frame_end(bool refresh);
