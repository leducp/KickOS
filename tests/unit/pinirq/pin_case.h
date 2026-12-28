// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What cases/<chip>.h gives tests/unit/pinirq/pinirq.cc: three pins, and the chip's registers as
// its manual has them.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_PIN_CASE_H
#define KICKOS_TESTS_UNIT_PINIRQ_PIN_CASE_H

#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>
#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>

#include <irq.h>

#include <gtest/gtest.h>

#include <stdint.h>

struct Pin
{
    uint32_t pin;
    uint32_t channel;
    int parent; // the controller line its interrupts arrive on
};

// The latch every one of these chips has a form of, for the models to share.
struct Detector
{
    bool level = false;
    bool latched = false;

    // The pin goes to `to`, the detector being set to `trigger`.
    void drive(bool to, uint32_t trigger)
    {
        uint32_t edge = KOS_PIN_TRIGGER_FALL;
        if (to)
        {
            edge = KOS_PIN_TRIGGER_RISE;
        }
        if (to != level and trigger <= KOS_PIN_TRIGGER_BOTH and (trigger & edge) != 0u)
        {
            latched = true;
        }
        level = to;
    }

    bool stands(uint32_t trigger) const
    {
        return (trigger == KOS_PIN_TRIGGER_HIGH and level) or (trigger == KOS_PIN_TRIGGER_LOW and not level);
    }
};

// Defined by the case: the pin `p` goes to `level`; whether its controller line stands, asked by the
// core that then takes it; the chip back at reset, every register the backend may not touch holding
// what model_untouched checks. A case whose part has more than one posture, or whose manual can be
// read in more than one way, defines MODEL_VARIANTS, and every test runs on each. PIN_BOTH_EDGES is 0
// where the chip has no trigger on both edges.
void model_drive(Pin const& p, bool level);
bool model_line(int parent);
void model_reset(uint32_t variant);
void model_untouched();

// Two on one controller line, and one on another where the chip has another.
extern Pin const ONE;
extern Pin const TWO;
extern Pin const FAR;

#endif
