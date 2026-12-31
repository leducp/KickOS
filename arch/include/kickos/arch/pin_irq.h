// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The seam to a chip's pin interrupts, for a chip whose chip file states `pin_interrupts`. A channel
// is what detects the edges and levels of one pin at a time: the pin's own, or one several pins share
// (KICKOS_PIN_CHANNEL). kernel/irq/irq_pin.cc is the only caller. It holds IrqLock around every call
// but arch_pin_irq_parent and arch_pin_irq_fired, so a backend reads and writes shared registers
// without a guard of its own.
//
// A channel is open or closed. Closed, it wakes nobody, and an edge it detects is kept for the next
// open. That is what loses no edge: the first-level handler closes a channel, clears it, then
// tells the holder, and the holder's acknowledge opens it again. A chip that detects no edge while
// its interrupt is masked leaves a closed channel unmasked: the first edge then interrupts once more, the
// kernel closes the channel again, and the backend keeps the edge and masks.

#ifndef KICKOS_ARCH_PIN_IRQ_H
#define KICKOS_ARCH_PIN_IRQ_H

#include <kickos/sys/abi.h> // enum kos_pin_trigger

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // The line of the interrupt controller that channel `channel` arrives on. The kernel takes it at
    // the first claim behind it and keeps it unmasked for good. -KOS_EPERM, which refuses the claim, where
    // this AMP node does not reach the registers of the pin's port.
    int arch_pin_irq_parent(uint32_t channel);

    // Among the channels behind line `parent`, those whose interrupt stands, a closed one that keeps its
    // edge by interrupting included: bit n of the result is channel *first + n. ISR context. A few
    // register reads, whatever the pins.
    uint32_t arch_pin_irq_fired(int parent, uint32_t* first);

    // Closes channel `channel`, points it at pin `pin` and sets what it detects, `trigger` being one of
    // KICKOS_PIN_TRIGGERS, or none. What it had latched is dropped.
    void arch_pin_irq_set(uint32_t pin, uint32_t channel, uint32_t trigger);

    // Opens a channel, set to `trigger`. One with an edge latched interrupts at once.
    void arch_pin_irq_open(uint32_t channel, uint32_t trigger);

    // Closes a channel, set to `trigger`, or KOS_PIN_TRIGGER_NONE where it was set to nothing. One that is
    // closed already and interrupts keeps its edge and interrupts no more until it is opened. One whose
    // edge was dropped since the first level's look, by another core, goes on detecting.
    void arch_pin_irq_close(uint32_t channel, uint32_t trigger);

    // Drops what a channel, set to `trigger`, has latched. It stays open or closed, and detects on. A level
    // that stands is latched again.
    void arch_pin_irq_clear(uint32_t channel, uint32_t trigger);

    // Closes channel `channel`, open and set to `trigger`, then clears it: false, with nothing done,
    // where its interrupt no longer stands. ISR context.
    bool arch_pin_irq_take(uint32_t channel, uint32_t trigger);

#ifdef __cplusplus
}
#endif

#endif
