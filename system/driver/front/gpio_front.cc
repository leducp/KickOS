// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The GPIO class <kickos/driver/gpio.h> but for its hot calls: one body for every chip, over the
// chip's <gpio_tables.h> and <kickos/driver/gpio_port.h>. A new chip states the first in its chip
// file and writes the second.

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/gpio.h>
#include <kickos/driver/window.h>

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <board_devices.h>
#include <gpio_tables.h>

#include <stdint.h>

namespace
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;

    constexpr char CLASS_PREFIX[] = "/dev/gpio";
    constexpr uint32_t PORT_COUNT = sizeof(board::gpio_ports) / sizeof(board::gpio_ports[0]);

    // The group of pins one register reaches, which every pin of a handle is in.
    uint32_t group_of(kos_pin_t pin)
    {
        return pin / board::GPIO_PORT_PINS * board::GPIO_PORT_PINS
               + pin % board::GPIO_PORT_PINS / board::GPIO_GROUP_PINS * board::GPIO_GROUP_PINS;
    }

    // Puts `pins` in the closed handle `g`. 0, or -KOS_EINVAL.
    int32_t gather(struct kos_gpio* g, kos_pin_t const* pins, uint32_t count)
    {
        if (pins == nullptr or count == 0u or count > KOS_GPIO_PINS_MAX)
        {
            return -KOS_EINVAL;
        }
        uint32_t const first = group_of(pins[0]);
        uint32_t mask = 0u;
        for (uint32_t i = 0u; i < count; i++)
        {
            if (pins[i] >= board::GPIO_PIN_COUNT or group_of(pins[i]) != first)
            {
                return -KOS_EINVAL;
            }
            mask |= 1u << (pins[i] - first);
        }
        g->mask = mask;
        g->first = first;
        g->bank = first % board::GPIO_PORT_PINS / board::GPIO_GROUP_PINS;
        return 0;
    }

    board::device_pin const* pin_in(board::device_pin const* rows, uint32_t count, kos_pin_t pin)
    {
        for (uint32_t i = 0u; i < count; i++)
        {
            if (rows[i].pin == pin)
            {
                return &rows[i];
            }
        }
        return nullptr;
    }

    // The settings the board file states for `pin` as a GPIO: in the row the handle was opened by, or
    // in the first that has the pin as a GPIO.
    uint32_t board_pad(struct kos_gpio const* g, kos_pin_t pin)
    {
        board::device const* const own = static_cast<board::device const*>(g->board);
        for (uint32_t i = 0u; i < board::device_count; i++)
        {
            board::device const* const row = &board::devices[i];
            if (own != nullptr and row != own)
            {
                continue;
            }
            board::device_pin const* found = pin_in(row->chip_selects, row->chip_select_count, pin);
            if (kickos::driver::board_text_starts(row->name, CLASS_PREFIX))
            {
                found = pin_in(row->pins, row->pin_count, pin);
            }
            if (found != nullptr)
            {
                return found->select;
            }
        }
        return board::GPIO_PAD_DEFAULT;
    }

    struct kos_gpio_offer const& offer_of(kos_pin_t pin)
    {
        return board::gpio_pads[board::gpio_pad_kind(pin)];
    }

    struct Setting
    {
        board::gpio_setting name;
        uint8_t stated;   // as struct kos_gpio_mode has it
        uint32_t offered; // bit n: the pad takes value n
    };

    // Replaces in `pad` the bits of a stated setting. -KOS_ENOTSUP for a value the pad does not take
    // in the direction whose pad bits are `taken`.
    int32_t apply(uint32_t* pad, Setting const& s, uint32_t taken)
    {
        if (s.stated == KOS_GPIO_BOARD)
        {
            return 0;
        }
        uint32_t const value = s.stated - 1u;
        uint32_t field = 0u;
        uint32_t bits = 0u;
        for (board::gpio_bits const& row : board::gpio_settings)
        {
            if (row.setting != s.name)
            {
                continue;
            }
            field |= row.bits;
            if (row.value == value)
            {
                bits = row.bits;
            }
        }
        if (value > 15u or (s.offered & (1u << value)) == 0u or (bits & ~taken) != 0u)
        {
            return -KOS_ENOTSUP;
        }
        *pad = (*pad & ~field) | bits;
        return 0;
    }

    // The word that makes `pin` what `mode` says, or a refusal.
    int32_t word_of(struct kos_gpio const* g, kos_pin_t pin, struct kos_gpio_mode const& mode,
                    uint32_t* word)
    {
        struct kos_gpio_offer const& offer = offer_of(pin);
        board::gpio_direction way = board::gpio_input;
        if (mode.direction == KOS_GPIO_OUTPUT)
        {
            way = board::gpio_output;
            if ((offer.flags & KOS_GPIO_CAN_OUTPUT) == 0u)
            {
                return -KOS_ENOTSUP;
            }
        }
        uint32_t drains = 1u;
        if ((offer.flags & KOS_GPIO_CAN_OPEN_DRAIN) != 0u)
        {
            drains = 3u;
        }
        Setting const settings[] = {
            {board::SET_PULL, mode.pull, offer.pulls},
            {board::SET_OPEN_DRAIN, mode.open_drain, drains},
        };
        uint32_t pad = board_pad(g, pin);
        for (Setting const& s : settings)
        {
            int32_t const rc = apply(&pad, s, way.pad);
            if (rc != 0)
            {
                return rc;
            }
        }
        *word = way.word | (pad & way.pad);
#if KICKOS_GPIO_WORD_DRIVES
        if (mode.direction == KOS_GPIO_OUTPUT)
        {
            *word |= board::gpio_levels[mode.level];
        }
#endif
        return 0;
    }

    bool mode_known(struct kos_gpio_mode const& mode)
    {
        return mode.direction <= KOS_GPIO_OUTPUT and mode.level <= 1u
               and mode.pull <= KOS_GPIO_IS(KOS_GPIO_PULL_UP_22K) and mode.open_drain <= KOS_GPIO_IS(1);
    }

#if KICKOS_GPIO_WORD_DRIVES
    // The kernel sets the pin's pad, level and direction in one call, in the order that shows no other
    // level.
    int32_t set_up_pin(struct kos_gpio const* g, uint32_t bit, struct kos_gpio_mode const& mode)
    {
        uint32_t word = 0u;
        int32_t const rc = word_of(g, g->first + bit, mode, &word);
        if (rc != 0)
        {
            return rc;
        }
        return kos_pinmux_set(g->first + bit, word);
    }
#else
    void drive(struct kos_gpio const* g, uint32_t mask, uint8_t level)
    {
        if (level != 0u)
        {
            kos_gpio_port_set(g->regs, g->bank, mask);
        }
        else
        {
            kos_gpio_port_clear(g->regs, g->bank, mask);
        }
    }

    // The bits of an open drain, or 0 on a chip whose pads have none.
    constexpr uint32_t drain_bits()
    {
        for (board::gpio_bits const& row : board::gpio_settings)
        {
            if (row.setting == board::SET_OPEN_DRAIN and row.value != 0u)
            {
                return row.bits;
            }
        }
        return 0u;
    }

    // The kernel sets the pad, and the port's own registers the level and the direction. None of them
    // is written before the kernel admits the pin: the window reaches pins the task does not hold.
    int32_t set_up_pin(struct kos_gpio const* g, uint32_t bit, struct kos_gpio_mode const& mode)
    {
        uint32_t const pin = 1u << bit;
        bool const output = mode.direction == KOS_GPIO_OUTPUT;
        uint32_t word = 0u;
        int32_t rc = word_of(g, g->first + bit, mode, &word);
        if (rc != 0)
        {
            return rc;
        }
        // A pin that drives a 1 and is to stop is open drain until it has, so that one whose drain the
        // new pad drops is never pushed against a peer that holds the line low.
        uint32_t first = word;
        if ((not output or mode.level == 0u) and (kos_gpio_port_high(g->regs, g->bank, pin) & pin) != 0u
            and (offer_of(g->first + bit).flags & KOS_GPIO_CAN_OPEN_DRAIN) != 0u)
        {
            first |= drain_bits();
        }
        rc = kos_pinmux_set(g->first + bit, first);
        if (rc != 0)
        {
            return rc;
        }
        if (output)
        {
            drive(g, pin, mode.level);
            kos_gpio_port_output(g->regs, g->bank, pin);
            // Again: the PL061 drops a level written while the pin is an input.
            drive(g, pin, mode.level);
        }
        else
        {
            kos_gpio_port_input(g->regs, g->bank, pin);
        }
        if (first != word)
        {
            rc = kos_pinmux_set(g->first + bit, word);
        }
        return rc;
    }
#endif

    // Sets up the pins of `mask` one after another, each whole before the next, and adds each to `done`.
    // Stops at the first refusal.
    int32_t set_up(struct kos_gpio const* g, uint32_t mask, struct kos_gpio_mode const& mode, uint32_t* done)
    {
        for (uint32_t bit = 0u; bit < 32u; bit++)
        {
            if ((mask & (1u << bit)) == 0u)
            {
                continue;
            }
            int32_t const rc = set_up_pin(g, bit, mode);
            if (rc != 0)
            {
                return rc;
            }
            *done |= 1u << bit;
        }
        return 0;
    }

    // Whether every pin of `mask` can be what `mode` says: 0, -KOS_EINVAL or -KOS_ENOTSUP.
    int32_t check(struct kos_gpio const* g, uint32_t mask, struct kos_gpio_mode const& mode)
    {
        if (not mode_known(mode))
        {
            return -KOS_EINVAL;
        }
        for (uint32_t bit = 0u; bit < 32u; bit++)
        {
            uint32_t word = 0u;
            if ((mask & (1u << bit)) != 0u and word_of(g, g->first + bit, mode, &word) != 0)
            {
                return -KOS_ENOTSUP;
            }
        }
        return 0;
    }

    // Lets the pins of `mask` go. The first refusal, all of them tried.
    int32_t release(struct kos_gpio const* g, uint32_t mask)
    {
        int32_t first = 0;
#if not KICKOS_GPIO_WORD_DRIVES
        if (mask != 0u)
        {
            kos_gpio_port_input(g->regs, g->bank, mask);
        }
#endif
        for (uint32_t bit = 0u; bit < 32u; bit++)
        {
            if ((mask & (1u << bit)) == 0u)
            {
                continue;
            }
#ifdef KICKOS_PIN_INTERRUPTS
            (void)kos_pin_trigger_set(g->first + bit, KOS_PIN_TRIGGER_NONE); // refused where no line is bound
#endif
            int32_t const rc = kos_pinmux_set(g->first + bit, board::GPIO_RELEASE);
            if (rc != 0 and first == 0)
            {
                first = rc;
            }
        }
        return first;
    }

    // Makes the gathered pins what `mode` says, through the window at `regs`.
    int32_t open_at(struct kos_gpio* g, uintptr_t regs, struct kos_gpio_mode const* mode)
    {
        struct kos_gpio_mode const input = {};
        if (mode == nullptr)
        {
            mode = &input;
        }
        uint32_t done = 0u;
        g->regs = regs;
        int32_t rc = check(g, g->mask, *mode);
        if (rc == 0)
        {
            rc = set_up(g, g->mask, *mode, &done);
        }
        if (rc != 0)
        {
            (void)release(g, done); // the refusal that stopped the open is the one to report
            *g = {};
        }
        return rc;
    }

    // open_at through the calling thread's grant of the port's device.
    int32_t open_granted(struct kos_gpio* g, struct kos_gpio_mode const* mode)
    {
        uint32_t const port = g->first / board::GPIO_PORT_PINS;
        char const* path = nullptr;
        if (port < PORT_COUNT)
        {
            path = board::gpio_ports[port];
        }
        if (path == nullptr)
        {
            *g = {};
            return -KOS_EINVAL;
        }
        struct kos_window window;
        if (kos_find_device(path, &window) != 0)
        {
            *g = {};
            return -KOS_EACCES;
        }
        return open_at(g, reinterpret_cast<uintptr_t>(window.address), mode);
    }
}

extern "C"
{

int32_t kos_gpio_open(struct kos_gpio* g, char const* name, struct kos_gpio_mode const* mode)
{
    if (g == nullptr)
    {
        return -KOS_EINVAL;
    }
    *g = {};
    if (name == nullptr)
    {
        return -KOS_EINVAL;
    }
    board::device const* row = nullptr;
    if (kickos::driver::board_text_starts(name, CLASS_PREFIX))
    {
        row = kickos::driver::board_device_named(board::devices, board::device_count, name);
    }
    if (row == nullptr)
    {
        return -KOS_ENOENT;
    }
    // The compose tool put the row's pins on one port, all in one group.
    g->first = group_of(row->pins[0].pin);
    g->bank = g->first % board::GPIO_PORT_PINS / board::GPIO_GROUP_PINS;
    for (uint32_t i = 0u; i < row->pin_count; i++)
    {
        g->mask |= 1u << (row->pins[i].pin - g->first);
    }
    g->board = row;
    return open_granted(g, mode);
}

int32_t kos_gpio_open_pins(struct kos_gpio* g, kos_pin_t const* pins, uint32_t count,
                           struct kos_gpio_mode const* mode)
{
    if (g == nullptr)
    {
        return -KOS_EINVAL;
    }
    *g = {};
    int32_t const rc = gather(g, pins, count);
    if (rc != 0)
    {
        return rc;
    }
    return open_granted(g, mode);
}

int32_t kos_gpio_open_window(struct kos_gpio* g, uint32_t window, kos_pin_t const* pins, uint32_t count,
                             struct kos_gpio_mode const* mode)
{
    if (g == nullptr)
    {
        return -KOS_EINVAL;
    }
    *g = {};
    int32_t const rc = gather(g, pins, count);
    if (rc != 0)
    {
        return rc;
    }
    uintptr_t const regs = kos_device_window_regs(window);
    if (regs == 0u)
    {
        *g = {};
        return -KOS_EBADF;
    }
    return open_at(g, regs, mode);
}

int32_t kos_gpio_watch(struct kos_gpio const* g, kos_pin_t pin, uint32_t trigger, kos_cap_t line,
                       struct kos_event event)
{
    if (g == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (g->regs == 0u)
    {
        return -KOS_EBADF;
    }
    if (kos_gpio_bit(g, pin) == 0u or __builtin_popcount(event.bits) != 1)
    {
        return -KOS_EINVAL;
    }
    kos_cap_t bit = KOS_CAP_NONE;
    int rc = kos_notify_badge(event.notification, static_cast<uint32_t>(__builtin_ctz(event.bits)), &bit);
    if (rc != 0)
    {
        return rc;
    }
    rc = kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, line, bit, nullptr);
    (void)kos_handle_close(bit); // the watch holds its own reference
    if (rc != 0)
    {
        return rc;
    }
    return kos_pin_trigger_set(pin, trigger);
}

int32_t kos_gpio_watch_ack(kos_cap_t line)
{
    return kos_irq_ack(line);
}

int32_t kos_gpio_config(struct kos_gpio* g, uint32_t mask, struct kos_gpio_mode const* mode)
{
    if (g == nullptr or mode == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (g->regs == 0u)
    {
        return -KOS_EBADF;
    }
    if ((mask & g->mask) == 0u)
    {
        return -KOS_EINVAL;
    }
    mask &= g->mask;
    int32_t const bad = check(g, mask, *mode);
    if (bad != 0)
    {
        return bad;
    }
    uint32_t done = 0u;
    return set_up(g, mask, *mode, &done);
}

int32_t kos_gpio_caps(struct kos_gpio const* g, struct kos_gpio_offer* out)
{
    if (g == nullptr or out == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (g->regs == 0u)
    {
        return -KOS_EBADF;
    }
    struct kos_gpio_offer all = {0xFFFFu, 0xFFFFu};
    for (uint32_t bit = 0u; bit < 32u; bit++)
    {
        if ((g->mask & (1u << bit)) == 0u)
        {
            continue;
        }
        struct kos_gpio_offer const& one = offer_of(g->first + bit);
        all.pulls &= one.pulls;
        all.flags &= one.flags;
    }
#if KOS_GPIO_PORT_SET_IS_ATOMIC
    all.flags |= KOS_GPIO_SET_IS_ATOMIC;
#endif
#if KOS_GPIO_PORT_TOGGLE_IS_ATOMIC
    all.flags |= KOS_GPIO_TOGGLE_IS_ATOMIC;
#endif
    *out = all;
    return 0;
}

int32_t kos_gpio_close(struct kos_gpio* g)
{
    if (g == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (g->regs == 0u)
    {
        return 0;
    }
    int32_t const rc = release(g, g->mask);
    *g = {};
    return rc;
}
}
