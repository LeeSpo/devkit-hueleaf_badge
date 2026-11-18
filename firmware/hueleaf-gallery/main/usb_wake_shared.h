#pragma once
#include <stdbool.h>
#include <stdint.h>

#define USB_WATCH_MAGIC 0x55534231u
#define USB_WATCH_PERIOD_US 500000u
#define USB_WATCH_ADDRESS 0x34
#define USB_WATCH_STATUS_REG 0x00
#define USB_WATCH_VBUS_GOOD (1u << 5)
/* AXP2101 INTSTS2 is write-one-to-clear. Leave acknowledgment to the HP
 * button driver's startup drain so the waking press is never dispatched. */
#define PMIC_WATCH_INTSTS2 0x49
#define PMIC_WATCH_PWRON_SHORT (1u << 3)
#define PMIC_WATCH_POWER_KEY 3u
#define USB_WATCH_INSERTED 1u
#define USB_WATCH_FAULT 2u

typedef struct {
    uint32_t present, errors, event;
} usb_watch_t;

/* Shared by the LP program and host regression tests. An event stays latched
 * until the HP CPU stops the watcher, including insertion just before sleep. */
static inline void usb_watch_sample(volatile usb_watch_t *s, bool vbus_ok, uint8_t status,
                                    bool irq_ok, uint8_t irq)
{
    if (s->event) return;
    if (vbus_ok) {
        bool present = (status & USB_WATCH_VBUS_GOOD) != 0;
        if (present && !s->present) s->event = USB_WATCH_INSERTED;
        s->present = present;
    }
    /* A deliberate local wake takes precedence over a coincident USB probe. */
    if (irq_ok && (irq & PMIC_WATCH_PWRON_SHORT)) s->event = PMIC_WATCH_POWER_KEY;
    if (vbus_ok && irq_ok) s->errors = 0;
    else if (!s->event && ++s->errors >= 3) s->event = USB_WATCH_FAULT;
}
