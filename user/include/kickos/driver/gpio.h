// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The GPIO driver class: the contract every chip's GPIO follows. It must keep compiling as C.
//
// A handle is a group of pins that one register access reaches: pins of one port. A program opens
// as many as it wants, over one port or several, and the class keeps no state outside them.
//
// Opening and configuring a pin asks the kernel, which checks that the task holds the pin.
// Setting, clearing and reading it then go straight to the port's registers, through the window the
// composition grants the task: kos_gpio_set and the four calls beside it are inline and make no
// system call.
//
// A pin has one holder, but a window covers a whole port at best, and every pin of the chip on some:
// what else its holder can drive is the chip's, docs/reference/gpio.md, and the composition states
// it with `accepts: [coarse_gate]`.
//
// An interrupt on a pin is not part of this class.

#ifndef KICKOS_DRIVER_GPIO_H
#define KICKOS_DRIVER_GPIO_H

#include <kickos/chip_limits.h> // KICKOS_CHIP_GPIO
#include <kickos/sys/abi.h>     // kos_pin_t

#include <stdint.h>

#if KICKOS_CHIP_GPIO
#include <kickos/driver/gpio_port.h> // this chip's registers
#endif

#ifdef __cplusplus
extern "C"
{
#endif

    // A closed handle is all zero. A handle is used by the thread that opened it. On a chip whose
    // unit protects regions the window belongs to that thread and another one faults; on one that
    // translates, as the i.MX 8M Plus, the whole task reaches it.
    //
    // A pin belongs in one handle at a time, and nothing checks it. A second open sets the pin up
    // again as that open says, whatever the first handle made of it, and closing either lets the pin
    // go for both.
    struct kos_gpio
    {
        uintptr_t regs;    // where the opening thread reaches the group's registers
        uint32_t mask;     // the group's pins, a bit each, as the hot calls take them
        kos_pin_t first;   // the pin bit 0 stands for
        uint32_t bank;     // which of its window's registers the group is in
        void const* board; // engine-private: the board device row, null for a handle opened by pins
    };

    enum
    {
        KOS_GPIO_PINS_MAX = 32 // the most pins one handle takes
    };

    enum kos_gpio_direction
    {
        KOS_GPIO_INPUT = 0,
        KOS_GPIO_OUTPUT = 1
    };

    // A pad's pull. The two last are for a pad with several pull-ups.
    enum kos_gpio_pull
    {
        KOS_GPIO_PULL_NONE = 0,
        KOS_GPIO_PULL_UP = 1,
        KOS_GPIO_PULL_DOWN = 2,
        KOS_GPIO_PULL_KEEPER = 3, // holds the pad at its last level
        KOS_GPIO_PULL_UP_47K = 4,
        KOS_GPIO_PULL_UP_22K = 5
    };

    // A setting of a struct kos_gpio_mode: KOS_GPIO_BOARD leaves it as the board file states it for
    // the pin, or as the chip's default where the board file states nothing. KOS_GPIO_IS states it:
    // KOS_GPIO_IS(KOS_GPIO_PULL_UP), KOS_GPIO_IS(1) for an open drain and KOS_GPIO_IS(0) for none. The
    // drive, the slew and the speed of a pad are the board file's alone.
#define KOS_GPIO_BOARD 0u
#define KOS_GPIO_IS(value) ((uint8_t)((value) + 1))

    // All zero is an input whose pad is the board file's.
    struct kos_gpio_mode
    {
        uint8_t direction;  // enum kos_gpio_direction
        uint8_t level;      // the level an output starts at, 0 or 1, which an input ignores
        uint8_t pull;       // a setting, of an enum kos_gpio_pull
        uint8_t open_drain; // a setting
    };

    enum kos_gpio_flag
    {
        KOS_GPIO_CAN_OUTPUT = 1 << 0,
        KOS_GPIO_CAN_OPEN_DRAIN = 1 << 1,
        // Set, clear and write cannot disturb the port's other pins, whoever drives them meanwhile.
        // Without it they are a read and a write of the whole port, so whoever else drives a pin of it
        // between the two is undone.
        KOS_GPIO_SET_IS_ATOMIC = 1 << 2,
        // Toggle is one write. Without it, a read and then a write.
        KOS_GPIO_TOGGLE_IS_ATOMIC = 1 << 3
    };

    // What every pin of a handle can do. Bit n of `pulls` is the enum kos_gpio_pull n.
    struct kos_gpio_offer
    {
        uint16_t pulls;
        uint16_t flags; // enum kos_gpio_flag
    };

    // Open the board device `name`, "/dev/gpio0", and make its pins what `mode` says; null is an input
    // with the pull and the open drain the board file states. Returns 0 or a negative kos_errno. `*g`
    // is written on every return and is a closed handle on a failure.
    //
    // The caller is its task's entry thread, which the window is granted to (kos_grant_mmio).
    //
    // From reset to the open a pin is what the chip leaves it: an input, pulled down on the RP2040 and
    // the RP2350, pulled up on the SAM3X8E, weakly held on the i.MX RT1062, floating on the others. A
    // line that must idle at a level from power-on needs a resistor on the board. An output goes from
    // there to its level and never shows the other one, so a chip select opened at 1 selects nothing.
    // An output that already drives its level, as after a restart, keeps driving it through the open.
    // The pins of a handle are set up one after another, lowest bit first. The exceptions, each while
    // its own pin is set up:
    //   - the PL061 takes a level only from a pin that is an output, so there one opened at 1 shows 0;
    //   - on the XMC4800 an output that changes level floats between the two, whatever its board row
    //     says of a pull, with interrupts masked;
    //   - on a chip whose direction is a register of the port, which is every one but the STM32F411, the
    //     XMC4800, the SAM3X8E and both RPs, an output an earlier holder left at the other level drives
    //     its old 0, or lets go of its old 1, until the open writes the new one. That is a system call
    //     and a few accesses later, or as long as another thread runs in between.
    // An input has its pull from the open on, so `pull:` on its board row covers it from there, but over
    // an output left at 0: on the same chips that one drives its 0 until it is made an input.
    //
    // Errors:
    //   -KOS_EINVAL   a null pointer but `mode`, or a mode with a value its field does not have.
    //   -KOS_ENOENT   no GPIO device of the board carries that name.
    //   -KOS_EACCES   the thread holds no grant of the port's device, or its task not one of the pins.
    //   -KOS_ENOTSUP  as kos_gpio_config.
    //   Any other refusal of kos_pinmux_set comes back as the kernel answered it.
    // On a failure the pins already opened are let go.
    int32_t kos_gpio_open(struct kos_gpio* g, char const* name, struct kos_gpio_mode const* mode);

    // kos_gpio_open for `count` pins named by number, KICKOS_PIN_* of <kickos/chip_limits.h>: those a
    // composition lists under `pins`, or a driver's own, such as a chip select. A pin that a board
    // device states takes its settings from there. Also -KOS_EINVAL for no pin, more than
    // KOS_GPIO_PINS_MAX, a number that names none, or pins one access cannot reach together.
    int32_t kos_gpio_open_pins(struct kos_gpio* g, kos_pin_t const* pins, uint32_t count,
                               struct kos_gpio_mode const* mode);

    // kos_gpio_open_pins for a thread handed its window by its spawn. `window` is the place of the
    // port's window in the calling thread's spawn list, as kos_window_get takes it: -KOS_EBADF for a
    // place that holds no device window. That it is the window of these pins' port is not checked:
    // another one's registers would be written as this port's.
    int32_t kos_gpio_open_window(struct kos_gpio* g, uint32_t window, kos_pin_t const* pins,
                                 uint32_t count, struct kos_gpio_mode const* mode);

    // Change the pins of `mask`, or all the handle's for UINT32_MAX, with the same care as an open.
    //
    // On most chips the direction is a read and a write of the port's register, in an open, here and in
    // a close: do all three on the pins of one port from one thread at a time.
    //
    // Errors:
    //   -KOS_EINVAL   a null pointer, a mask with no pin of the handle, or a mode with a value its
    //                 field does not have.
    //   -KOS_EBADF    a closed handle.
    //   -KOS_ENOTSUP  a setting one of the pads does not have, in that direction, or an output on a
    //                 pin that has none. Nothing was changed.
    //   -KOS_EACCES   the task no longer holds a pin, lent by a task since dead. The pins below it in
    //                 the mask are what `mode` says; it and those above it are as they were.
    //                 Where the lender dies during the call itself, its pin may be left open drain.
    int32_t kos_gpio_config(struct kos_gpio* g, uint32_t mask, struct kos_gpio_mode const* mode);

    // What every pin of the handle can do. 0, -KOS_EINVAL for a null pointer, or -KOS_EBADF for a closed
    // handle.
    int32_t kos_gpio_caps(struct kos_gpio const* g, struct kos_gpio_offer* out);

    // Let the pins go: each stops driving and its pad returns to the chip's released state. Returns 0,
    // -KOS_EINVAL for a null `g`, or the kernel's refusal for a pin that did not go back. The handle
    // is closed on every return. The task still holds the pins and the window. Closing a closed
    // handle is 0.
    int32_t kos_gpio_close(struct kos_gpio* g);

    // Have pin `pin` of the handle raise `line` on `trigger`, an enum kos_pin_trigger, into the
    // notification capability `notify`, which carries the one bit it raises (kos_notify_badge). `line`
    // is the pin's own line, `kos_grant_irq("sync").cap` for one the composition binds as
    // `lines: { sync: /pin/PTC3 }`. The caller waits with kos_notify_wait and hands the line back with
    // kos_gpio_watch_ack. That `line` is this pin's is not checked: another's would be waited on.
    //
    // An edge after a success is never lost, and several before an ack come as one. A level that still
    // stands at the ack comes again. The pin may be an output: whether its own edges are seen is in
    // docs/reference/gpio.md, by chip.
    //
    // A line is watched once. kos_pin_trigger_set changes the trigger of a watched pin, and
    // KOS_PIN_TRIGGER_NONE silences it, as closing its handle does.
    //
    // Errors: -KOS_EINVAL for a null pointer or a pin that is not the handle's, -KOS_EBADF for a closed
    // handle, then those of kos_watch, then those of kos_pin_trigger_set. After one of the last the line is watched
    // and silent: kos_pin_trigger_set can still give the pin a trigger it has.
    int32_t kos_gpio_watch(struct kos_gpio const* g, kos_pin_t pin, uint32_t trigger, kos_cap_t line,
                           kos_cap_t notify);

    // Hand a watched line back once what raised it is dealt with, so that it can raise again. A wait
    // that covers the line's bit does it too, so the call is for a holder that works before it waits.
    // Returns as kos_irq_ack.
    int32_t kos_gpio_watch_ack(kos_cap_t line);

    // The bit of `pin` in the masks of this handle, or 0 where the handle has no such pin.
    static inline uint32_t kos_gpio_bit(struct kos_gpio const* g, kos_pin_t pin)
    {
        uint32_t const place = pin - g->first;
        if (place >= 32u)
        {
            return 0u;
        }
        return g->mask & ((uint32_t)1 << place);
    }

#if KICKOS_CHIP_GPIO
    // The hot calls. They check nothing: not that the handle is open, nor that the thread holds the
    // window, nor that a pin is an output. A bit of `mask` outside the handle is dropped in silence,
    // and UINT32_MAX is every pin of it. A thread without the window faults on a chip that protects
    // it. Setting or clearing an input changes nothing at its pin.
    //
    // On the i.MX 8M Plus and the RX72M set, clear and write are a read and a write of the whole port:
    // whoever else drives a pin of it between the two is undone (KOS_GPIO_SET_IS_ATOMIC).

    static inline void kos_gpio_set(struct kos_gpio const* g, uint32_t mask)
    {
        kos_gpio_port_set(g->regs, g->bank, mask & g->mask);
    }

    static inline void kos_gpio_clear(struct kos_gpio const* g, uint32_t mask)
    {
        kos_gpio_port_clear(g->regs, g->bank, mask & g->mask);
    }

    // Two accesses on a chip whose offer lacks KOS_GPIO_TOGGLE_IS_ATOMIC: an interrupt or another
    // thread that drives the pin between them is undone.
    static inline void kos_gpio_toggle(struct kos_gpio const* g, uint32_t mask)
    {
        kos_gpio_port_toggle(g->regs, g->bank, mask & g->mask);
    }

    // Drive each pin of `mask` to its bit of `value`. The pins may move one after another.
    static inline void kos_gpio_write(struct kos_gpio const* g, uint32_t mask, uint32_t value)
    {
        kos_gpio_port_write(g->regs, g->bank, mask & g->mask, value);
    }

    // The level at each of the handle's pins, outputs included. It is the pad's, so an open drain a
    // peer holds low reads 0.
    static inline uint32_t kos_gpio_read(struct kos_gpio const* g)
    {
        return kos_gpio_port_read(g->regs, g->bank, g->mask) & g->mask;
    }
#endif

#ifdef __cplusplus
}
#endif

#endif
