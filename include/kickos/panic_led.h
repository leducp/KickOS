// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_PANIC_LED_H
#define KICKOS_PANIC_LED_H

#include <stdint.h>

#define KICKOS_LED_NONE 0u
#define KICKOS_LED_HIGH 1u // lit by a high level
#define KICKOS_LED_LOW 2u
#define KICKOS_LED_ADDRESSABLE 3u

struct kickos_led
{
    uintptr_t port_base; // the registers of its pin's port
    uint8_t port;        // the port's number, 0 on a chip of one port
    uint8_t bit;
    uint8_t lit; // KICKOS_LED_*
};

// The LED the image's composition gives its kernel for the terminal panic.
#ifdef __cplusplus
extern "C" struct kickos_led const kickos_panic_led;

namespace kickos
{
    // Whether the pin of a level LED is high for `on`.
    inline bool led_pin_high(struct kickos_led const* led, int on)
    {
        return (on != 0) == (led->lit == KICKOS_LED_HIGH);
    }
}
#else
extern struct kickos_led const kickos_panic_led;
#endif

#endif
