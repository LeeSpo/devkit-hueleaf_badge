#ifndef TF_CARD_H
#define TF_CARD_H

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

#define TF_CARD_MOUNT_POINT "/sdcard"

/* A media or write fault is latched; restart before replacing or retrying a card.
 * Initial mount failures without a mounted card may be retried. */
esp_err_t tf_card_mount(void);
/* Caller has frozen other users and owns the gallery SD lock. */
esp_err_t tf_card_unmount(void);
/* Checks media status under the SPI lock; do not call during an open write. */
esp_err_t tf_card_check(void);
bool tf_card_is_mounted(void);
bool tf_card_has_fault(void);
esp_err_t tf_card_write_text(const char *path, const char *text, bool append);
esp_err_t tf_card_begin_write(const char *path, bool append);
esp_err_t tf_card_write_raw(const void *data, size_t len);
esp_err_t tf_card_print(const char *text);
esp_err_t tf_card_end_write(void);

#endif /* TF_CARD_H */
