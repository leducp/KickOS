// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A chip with six pin interrupt channels behind one controller line, for the kernel's half of the
// pin interrupts. A closed channel keeps its edges, as the seam asks (kickos/arch/pin_irq.h), in
// silence or, where g_keeps_by_interrupting, by raising the controller line until it is closed again.

#ifndef KICKOS_TESTS_UNIT_IRQPIN_PIN_MODEL_H
#define KICKOS_TESTS_UNIT_IRQPIN_PIN_MODEL_H

#include <stdint.h>

namespace pinmodel
{
    constexpr int PARENT = 7;
    constexpr uint32_t CHANNELS = 6;

    struct Channel
    {
        uint32_t pin;
        uint32_t trigger;
        bool level;
        bool latched;
        bool open;
        bool kept; // closed again since the edge it has latched
    };
    extern Channel g_channel[CHANNELS];

    extern bool g_keeps_by_interrupting;
    extern bool g_closed; // to this AMP node

    void reset();
    // The pin channel `channel` is pointed at goes to `level`.
    void drive(uint32_t channel, bool level);
    // Whether the controller line stands.
    bool raised();
    // Run once, between irq_pin_isr's look at the flags and its first channel.
    extern void (*g_after_fired)();
}

#endif
