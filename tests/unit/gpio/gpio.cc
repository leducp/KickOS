// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The GPIO class on one chip, whose registers and words cases/<chip>.h states. The port's window is
// a host buffer, and kos_pinmux_set records the buffer each time it is called. Where the port says
// which way a pin goes, a model of its registers also keeps what each pin drives, and every change of
// it: the other chips do an open in one kernel call, whose order tests/unit/padword holds.

#include GPIO_CASES

#include <board_devices.h>
#include <gpio_tables.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

#include <array>
#include <vector>

namespace
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;

    constexpr uint32_t WINDOW_BYTES = 0x1000u;
    using Bytes = std::array<uint8_t, WINDOW_BYTES>;

    alignas(64) Bytes g_port;

    struct Muxed
    {
        kos_pin_t pin;
        uint32_t word;
        Bytes port; // as the call found it
    };
    std::vector<Muxed> g_muxed;
    kos_pin_t g_refused = NO_PIN;

    // What the two pins of the case do, from the registers the port's own words are written to.
    struct Pins
    {
        bool live = false;
        uint32_t latch = 0u;
        uint32_t direction = 0u;
        uint32_t drain = 0u;
        std::string trace; // of the first pin: z floats, r a released open drain, 0 and 1

        void note()
        {
            char now = 'z';
            if ((direction & CASE.bits[0]) != 0u)
            {
                now = '0';
                if ((latch & CASE.bits[0]) != 0u)
                {
                    now = '1';
                    if ((drain & CASE.bits[0]) != 0u)
                    {
                        now = 'r';
                    }
                }
            }
            if (trace.empty() or trace.back() != now)
            {
                trace.push_back(now);
            }
        }
    };
    Pins g_pins;

    // A write the model takes, and whether it did.
    bool model_write(uint32_t at, uint32_t value)
    {
        ModelRegs const& r = CASE.regs;
        if (r.masked and at < r.direction)
        {
            uint32_t const reached = (at >> 2) & g_pins.direction;
            g_pins.latch = (g_pins.latch & ~reached) | (value & reached);
        }
        else if (at == r.out)
        {
            g_pins.latch = value;
        }
        else if (at == r.set)
        {
            g_pins.latch |= value;
        }
        else if (at == r.clear)
        {
            g_pins.latch &= ~value;
        }
        else if (at == r.direction)
        {
            g_pins.direction = value;
        }
        else if (at == r.output)
        {
            g_pins.direction |= value;
        }
        else if (at == r.input)
        {
            g_pins.direction &= ~value;
        }
        else
        {
            return false;
        }
        g_pins.note();
        return true;
    }

    uint32_t model_read(uint32_t at)
    {
        if (at == CASE.regs.direction)
        {
            return g_pins.direction;
        }
        if (CASE.regs.masked)
        {
            return g_pins.latch & (at >> 2);
        }
        return g_pins.latch;
    }

    Bytes image(std::initializer_list<Reg> regs)
    {
        Bytes b{};
        for (Reg const& r : regs)
        {
            memcpy(&b[r.at], &r.value, CASE.width);
        }
        return b;
    }

    // The registers that are not `want`'s, as text.
    std::string differs(Bytes const& got, Bytes const& want)
    {
        std::string text;
        for (uint32_t at = 0u; at < WINDOW_BYTES; at += CASE.width)
        {
            uint32_t g = 0u;
            uint32_t w = 0u;
            memcpy(&g, &got[at], CASE.width);
            memcpy(&w, &want[at], CASE.width);
            if (g != w)
            {
                char line[64];
                snprintf(line, sizeof(line), "[0x%x] is 0x%x, not 0x%x; ", at, g, w);
                text += line;
            }
        }
        return text;
    }

    class Gpio : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_port = {};
            g_muxed.clear();
            g_refused = NO_PIN;
            g_pins = {};
            kickos::test::g_window = {0u, reinterpret_cast<uintptr_t>(g_port.data()), WINDOW_BYTES,
                                      KOS_WINDOW_DEVICE, CASE.window};
        }

        void open()
        {
            ASSERT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, nullptr), 0);
            g_muxed.clear();
            g_port = {};
        }

        // The changes of the first pin while `mode` opens it, found as `latch`, `driving` and `drained`.
        std::string opened(bool latch, bool driving, bool drained, struct kos_gpio_mode const* mode)
        {
            g_pins = {};
            g_pins.live = true;
            if (latch)
            {
                g_pins.latch = CASE.bits[0];
            }
            if (driving)
            {
                g_pins.direction = CASE.bits[0];
            }
            if (drained)
            {
                g_pins.drain = CASE.bits[0];
            }
            g_pins.note();
            g_ = {};
            EXPECT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 1u, mode), 0);
            return g_pins.trace;
        }

        struct kos_gpio g_ = {};
    };

    struct kos_gpio_mode mode_of(uint8_t direction, uint8_t level, uint8_t pull, uint8_t open_drain)
    {
        struct kos_gpio_mode mode = {};
        mode.direction = direction;
        mode.level = level;
        mode.pull = pull;
        mode.open_drain = open_drain;
        return mode;
    }

    uint32_t const ALL = CASE.bits[0] | CASE.bits[1];
}

extern "C" int kos_pinmux_set(kos_pin_t pin, uint32_t word)
{
    g_muxed.push_back({pin, word, g_port});
    if (pin == g_refused)
    {
        return -KOS_EACCES;
    }
    if (g_pins.live and pin == CASE.pins[0])
    {
        g_pins.drain &= ~CASE.bits[0];
        if ((word & CASE.drain) != 0u)
        {
            g_pins.drain |= CASE.bits[0];
        }
        g_pins.note();
    }
    return 0;
}

namespace
{
    // The calls a watch makes, in order, and what each answers.
    struct Call
    {
        char call;
        uint32_t a;
        uint32_t b;

        bool operator==(Call const& o) const
        {
            return call == o.call and a == o.a and b == o.b;
        }
    };
    std::vector<Call> g_calls;
    int g_watch_rc = 0;
    int g_trigger_rc = 0;
}

// The copy the watch attaches, badged with the event's bit.
constexpr kos_cap_t MINTED = 77u;

extern "C" int kos_notify_badge(kos_cap_t source, uint32_t bit, kos_cap_t* out)
{
    g_calls.push_back({'b', source, bit});
    *out = MINTED;
    return 0;
}

extern "C" int kos_handle_close(kos_cap_t cap)
{
    g_calls.push_back({'x', cap, 0u});
    return 0;
}

extern "C" int kos_watch(enum kos_watch_kind kind, uint32_t events, uintptr_t source, kos_cap_t notify_cap,
                         kos_cap_t* out_watch)
{
    EXPECT_EQ(kind, KOS_WATCH_IRQ);
    EXPECT_EQ(events, KOS_IRQ_FIRED);
    EXPECT_EQ(out_watch, nullptr);
    g_calls.push_back({'w', static_cast<uint32_t>(source), notify_cap});
    return g_watch_rc;
}

extern "C" int kos_pin_trigger_set(kos_pin_t pin, uint32_t trigger)
{
    g_calls.push_back({'t', pin, trigger});
    return g_trigger_rc;
}

extern "C" int kos_irq_ack(kos_cap_t line)
{
    g_calls.push_back({'a', line, 0u});
    return -KOS_EPERM;
}

extern "C" void gpio_test_write(uintptr_t at, uint32_t value, uint32_t width)
{
    uint32_t const offset = static_cast<uint32_t>(at - reinterpret_cast<uintptr_t>(g_port.data()));
    ASSERT_LE(offset + width, WINDOW_BYTES);
    ASSERT_EQ(width, CASE.width);
    if (g_pins.live)
    {
        EXPECT_TRUE(model_write(offset, value)) << std::hex << offset;
        return;
    }
    memcpy(&g_port[offset], &value, width);
}

extern "C" uint32_t gpio_test_read(uintptr_t at, uint32_t width)
{
    uint32_t const offset = static_cast<uint32_t>(at - reinterpret_cast<uintptr_t>(g_port.data()));
    uint32_t value = 0u;
    EXPECT_LE(offset + width, WINDOW_BYTES);
    if (g_pins.live)
    {
        return model_read(offset);
    }
    memcpy(&value, &g_port[offset], width);
    return value;
}

TEST_F(Gpio, each_hot_call_makes_the_accesses_its_registers_ask_for)
{
    open();
    g_port = image(CASE.set.before);
    kos_gpio_set(&g_, CASE.bits[0]);
    EXPECT_EQ(differs(g_port, image(CASE.set.after)), "") << "set";

    g_port = image(CASE.clear.before);
    kos_gpio_clear(&g_, CASE.bits[0]);
    EXPECT_EQ(differs(g_port, image(CASE.clear.after)), "") << "clear";

    g_port = image(CASE.toggle.before);
    kos_gpio_toggle(&g_, ALL);
    EXPECT_EQ(differs(g_port, image(CASE.toggle.after)), "") << "toggle";

    g_port = image(CASE.write.before);
    kos_gpio_write(&g_, ALL, ~CASE.bits[0]);
    EXPECT_EQ(differs(g_port, image(CASE.write.after)), "") << "write";

    g_port = image(CASE.levels);
    EXPECT_EQ(kos_gpio_read(&g_), CASE.read);
    EXPECT_EQ(differs(g_port, image(CASE.levels)), "") << "read";
    EXPECT_TRUE(g_muxed.empty()) << "a hot call asked the kernel";
}

TEST_F(Gpio, a_hot_call_never_reaches_a_pin_the_handle_has_not)
{
    ASSERT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 1u, nullptr), 0);
    EXPECT_EQ(g_.mask, CASE.bits[0]);
    g_port = image(CASE.set.before);
    kos_gpio_set(&g_, UINT32_MAX);
    EXPECT_EQ(differs(g_port, image(CASE.set.after)), "") << "set";
    g_port = image(CASE.clear.before);
    kos_gpio_clear(&g_, UINT32_MAX);
    EXPECT_EQ(differs(g_port, image(CASE.clear.after)), "") << "clear";
    g_port = {};
    memset(g_port.data(), 0xFF, g_port.size());
    EXPECT_EQ(kos_gpio_read(&g_), CASE.bits[0]);
    EXPECT_EQ(kos_gpio_bit(&g_, CASE.pins[0]), CASE.bits[0]);
    EXPECT_EQ(kos_gpio_bit(&g_, CASE.pins[1]), 0u);
}

TEST_F(Gpio, the_open_makes_each_pin_an_input_of_the_pad_the_chip_starts_from)
{
    g_port = image(CASE.input.before);
    ASSERT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, nullptr), 0);
    EXPECT_EQ(g_.mask, ALL);
#if not KICKOS_GPIO_WORD_DRIVES
    // One pin after another, the lower first: a register that takes a pin's bit alone holds the last.
    Bytes const found = g_port;
    g_port = image(CASE.input.before);
    kos_gpio_port_input(g_.regs, g_.bank, ALL & (~ALL + 1u));
    kos_gpio_port_input(g_.regs, g_.bank, ALL & (ALL - 1u));
    EXPECT_EQ(differs(found, g_port), "");
#endif
    ASSERT_EQ(g_muxed.size(), 2u);
    for (Muxed const& m : g_muxed)
    {
        EXPECT_EQ(m.word, CASE.input_word);
    }
    EXPECT_NE(g_muxed[0].pin, g_muxed[1].pin);
}

#if KICKOS_GPIO_WORD_DRIVES
TEST_F(Gpio, one_word_a_pin_carries_the_direction_and_the_level)
{
    for (uint8_t level : {0u, 1u})
    {
        SCOPED_TRACE(int(level));
        uint32_t want = CASE.output_low_word;
        if (level == 1u)
        {
            want = CASE.output_word;
        }
        g_muxed.clear();
        struct kos_gpio_mode const mode = mode_of(KOS_GPIO_OUTPUT, level, 0u, 0u);
        ASSERT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, &mode), 0);
        ASSERT_EQ(kos_gpio_config(&g_, CASE.bits[0], &mode), 0);
        ASSERT_EQ(g_muxed.size(), 3u) << "one call for each pin of the open, and one for the config";
        for (Muxed const& m : g_muxed)
        {
            EXPECT_EQ(m.word, want);
        }
        EXPECT_EQ(g_muxed[2].pin, CASE.pins[0]);
    }
    EXPECT_EQ(differs(g_port, Bytes{}), "") << "a register of the port was written beside the kernel";
}
#else
TEST_F(Gpio, the_direction_is_the_port_s_and_the_word_the_pad_s)
{
    struct kos_gpio_mode const mode = mode_of(KOS_GPIO_OUTPUT, 1u, 0u, 0u);
    ASSERT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, &mode), 0);
    ASSERT_EQ(g_muxed.size(), 2u);
    EXPECT_EQ(g_muxed[0].word, CASE.output_word);
    g_port = image(CASE.output.before);
    kos_gpio_port_output(g_.regs, g_.bank, ALL);
    EXPECT_EQ(differs(g_port, image(CASE.output.after)), "");
    g_port = image(CASE.input.before);
    kos_gpio_port_input(g_.regs, g_.bank, ALL);
    EXPECT_EQ(differs(g_port, image(CASE.input.after)), "");
}

TEST_F(Gpio, an_output_goes_straight_to_its_level)
{
    struct kos_gpio_mode const high = mode_of(KOS_GPIO_OUTPUT, 1u, 0u, 0u);
    struct kos_gpio_mode const low = mode_of(KOS_GPIO_OUTPUT, 0u, 0u, 0u);
    EXPECT_EQ(opened(false, false, false, &low), "z0") << "from reset";
    if (CASE.regs.masked)
    {
        EXPECT_EQ(opened(false, false, false, &high), "z01") << "the PL061 takes no level from an input";
    }
    else
    {
        EXPECT_EQ(opened(false, false, false, &high), "z1") << "from reset";
        EXPECT_EQ(opened(true, false, false, &low), "z0") << "over a latch an earlier holder left";
    }
    EXPECT_EQ(opened(true, true, false, &high), "1") << "a chip select opened again stays released";
    EXPECT_EQ(opened(false, true, false, &low), "0");
    EXPECT_EQ(opened(false, true, false, &high), "01") << "one left low is low until the level is written";
    EXPECT_EQ(opened(true, true, false, nullptr).back(), 'z') << "and an input lets go";
}

TEST_F(Gpio, an_open_drain_line_is_never_driven_high)
{
    if (CASE.drain == 0u)
    {
        return;
    }
    struct kos_gpio_mode const released = mode_of(KOS_GPIO_OUTPUT, 1u, 0u, KOS_GPIO_IS(1));
    struct kos_gpio_mode const low = mode_of(KOS_GPIO_OUTPUT, 0u, 0u, 0u);
    EXPECT_EQ(opened(false, false, false, &released), "zr");
    EXPECT_EQ(opened(true, true, true, &released), "r");
    EXPECT_EQ(opened(false, true, false, &released), "0r") << "from a pushed 0";
    EXPECT_EQ(opened(true, true, true, nullptr), "rz") << "a drain an earlier holder left";
    EXPECT_EQ(opened(true, true, true, &low), "r0");
    EXPECT_EQ(g_muxed.back().word & CASE.drain, 0u) << "the pad ends as asked";
    g_pins.trace.clear();
    ASSERT_EQ(kos_gpio_config(&g_, CASE.bits[0], &released), 0);
    EXPECT_EQ(g_pins.trace, "0r") << "a config takes the same care";
}

TEST_F(Gpio, a_config_the_kernel_refuses_writes_no_register)
{
    open();
    g_refused = CASE.pins[0];
    g_port = image(CASE.input.before);
    struct kos_gpio_mode const input = {};
    EXPECT_EQ(kos_gpio_config(&g_, CASE.bits[0], &input), -KOS_EACCES);
    EXPECT_EQ(differs(g_port, image(CASE.input.before)), "");
}
#endif

TEST_F(Gpio, a_refused_pin_stops_a_config_between_two_pins)
{
    struct kos_gpio_mode const high = mode_of(KOS_GPIO_OUTPUT, 1u, 0u, 0u);
    struct kos_gpio_mode const low = mode_of(KOS_GPIO_OUTPUT, 0u, 0u, 0u);
    uint32_t const lower = ALL & (~ALL + 1u);
    uint32_t const upper = ALL & (ALL - 1u);
    g_pins.live = CASE.regs.direction != NO_REG;
    ASSERT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, &high), 0);
    g_muxed.clear();
    g_refused = CASE.pins[0];
    if (CASE.bits[1] == upper)
    {
        g_refused = CASE.pins[1];
    }
    EXPECT_EQ(kos_gpio_config(&g_, ALL, &low), -KOS_EACCES);
    ASSERT_GE(g_muxed.size(), 2u);
    EXPECT_EQ(g_muxed.back().pin, g_refused) << "and no pin after it is asked for";
    Muxed const& last_of_lower = g_muxed[g_muxed.size() - 2u];
    EXPECT_NE(last_of_lower.pin, g_refused);
    EXPECT_EQ(last_of_lower.word, CASE.output_low_word) << "the pin before it has its whole mode";
    if (g_pins.live)
    {
        EXPECT_EQ(g_pins.latch & ALL, upper) << "the lower at 0 and the refused one as it was";
        EXPECT_EQ(g_pins.direction & ALL, lower | upper);
    }
}

TEST_F(Gpio, a_setting_goes_in_the_word_or_is_refused_with_nothing_changed)
{
    struct Ask
    {
        char const* what;
        struct kos_gpio_mode mode;
        uint32_t word;
    };
    Ask const asks[] = {
        {"pull up", mode_of(KOS_GPIO_INPUT, 0u, KOS_GPIO_IS(KOS_GPIO_PULL_UP), 0u), CASE.pulled_up},
        {"pull up of an output", mode_of(KOS_GPIO_OUTPUT, 1u, KOS_GPIO_IS(KOS_GPIO_PULL_UP), 0u), CASE.pulled_output},
        {"open drain", mode_of(KOS_GPIO_OUTPUT, 1u, 0u, KOS_GPIO_IS(1)), CASE.drained},
    };
    open();
    for (Ask const& ask : asks)
    {
        SCOPED_TRACE(ask.what);
        g_muxed.clear();
        g_port = {};
        int32_t const rc = kos_gpio_config(&g_, CASE.bits[0], &ask.mode);
        if (ask.word == WORD_NONE)
        {
            EXPECT_EQ(rc, -KOS_ENOTSUP);
            EXPECT_TRUE(g_muxed.empty());
            EXPECT_EQ(differs(g_port, Bytes{}), "");
            struct kos_gpio other = {};
            EXPECT_EQ(kos_gpio_open_pins(&other, CASE.pins, 2u, &ask.mode), -KOS_ENOTSUP) << "an open too";
            EXPECT_EQ(other.regs, 0u);
            EXPECT_TRUE(g_muxed.empty());
            continue;
        }
        EXPECT_EQ(rc, 0);
        ASSERT_EQ(g_muxed.size(), 1u);
        EXPECT_EQ(g_muxed[0].pin, CASE.pins[0]);
        EXPECT_EQ(g_muxed[0].word, ask.word);
    }
}

TEST_F(Gpio, a_malformed_mode_or_mask_is_einval)
{
    open();
    struct kos_gpio_mode const good = {};
    EXPECT_EQ(kos_gpio_config(&g_, 0u, &good), -KOS_EINVAL);
    EXPECT_EQ(kos_gpio_config(&g_, ~ALL, &good), -KOS_EINVAL);
    EXPECT_EQ(kos_gpio_config(&g_, ALL, nullptr), -KOS_EINVAL);
    struct kos_gpio_mode mode = {};
    mode.direction = 2u;
    EXPECT_EQ(kos_gpio_config(&g_, ALL, &mode), -KOS_EINVAL);
    mode = {};
    mode.level = 2u;
    EXPECT_EQ(kos_gpio_config(&g_, ALL, &mode), -KOS_EINVAL);
    mode = {};
    mode.pull = KOS_GPIO_IS(KOS_GPIO_PULL_UP_22K + 1);
    EXPECT_EQ(kos_gpio_config(&g_, ALL, &mode), -KOS_EINVAL);
    EXPECT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, &mode), -KOS_EINVAL);
    ASSERT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, nullptr), 0);
    g_muxed.clear();
    struct kos_gpio closed = {};
    EXPECT_EQ(kos_gpio_config(&closed, ALL, &good), -KOS_EBADF);
    EXPECT_TRUE(g_muxed.empty());
}

TEST_F(Gpio, the_offer_is_what_every_pin_of_the_handle_can_do)
{
    open();
    struct kos_gpio_offer got = {};
    ASSERT_EQ(kos_gpio_caps(&g_, &got), 0);
    EXPECT_EQ(got.pulls, CASE.offer.pulls);
    EXPECT_EQ(got.flags, CASE.offer.flags);
    struct kos_gpio closed = {};
    EXPECT_EQ(kos_gpio_caps(&closed, &got), -KOS_EBADF);
}

TEST_F(Gpio, a_pin_with_no_output_refuses_to_be_one)
{
    if (CASE.input_only == NO_PIN)
    {
        return;
    }
    ASSERT_EQ(kos_gpio_open_window(&g_, 0u, &CASE.input_only, 1u, nullptr), 0);
    struct kos_gpio_offer got = {};
    ASSERT_EQ(kos_gpio_caps(&g_, &got), 0);
    EXPECT_EQ(got.flags & KOS_GPIO_CAN_OUTPUT, 0);
    struct kos_gpio_mode mode = {};
    mode.direction = KOS_GPIO_OUTPUT;
    g_muxed.clear();
    g_port = {};
    EXPECT_EQ(kos_gpio_config(&g_, UINT32_MAX, &mode), -KOS_ENOTSUP);
    EXPECT_TRUE(g_muxed.empty());
    EXPECT_EQ(differs(g_port, Bytes{}), "");
}

TEST_F(Gpio, pins_one_access_cannot_reach_together_are_einval)
{
    kos_pin_t const apart[] = {CASE.pins[0], CASE.elsewhere};
    g_.mask = 1u;
    EXPECT_EQ(kos_gpio_open_pins(&g_, apart, 2u, nullptr), -KOS_EINVAL);
    EXPECT_EQ(g_.mask, 0u) << "a closed handle";
    EXPECT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 0u, nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_gpio_open_pins(&g_, CASE.pins, KOS_GPIO_PINS_MAX + 1u, nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_gpio_open_pins(&g_, nullptr, 1u, nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_gpio_open_pins(nullptr, CASE.pins, 1u, nullptr), -KOS_EINVAL);
    EXPECT_TRUE(g_muxed.empty());
}

TEST_F(Gpio, an_open_needs_the_grant_of_the_port)
{
    kickos::test::g_window.granted = "/raw/other";
    EXPECT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, nullptr), -KOS_EACCES);
    EXPECT_EQ(g_.mask, 0u);
    EXPECT_EQ(kos_gpio_open_window(&g_, 7u, CASE.pins, 2u, nullptr), -KOS_EBADF);
    EXPECT_TRUE(g_muxed.empty());
    EXPECT_EQ(kos_gpio_open_window(&g_, 0u, CASE.pins, 2u, nullptr), 0) << "a thread handed the window";
    EXPECT_EQ(g_.regs, reinterpret_cast<uintptr_t>(g_port.data()));
}

TEST_F(Gpio, a_pin_the_kernel_refuses_stops_the_open_untouched_and_lets_the_others_go)
{
    // The pins are opened by bit, the lower first.
    kos_pin_t first = CASE.pins[0];
    kos_pin_t last = CASE.pins[1];
    if (first > last)
    {
        std::swap(first, last);
    }
    g_refused = last;
    memset(g_port.data(), 0, g_port.size());
    EXPECT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, nullptr), -KOS_EACCES);
    EXPECT_EQ(g_.regs, 0u);
    ASSERT_EQ(g_muxed.size(), 3u);
    EXPECT_EQ(g_muxed[1].pin, last);
    EXPECT_EQ(g_muxed[2].pin, first);
    EXPECT_EQ(g_muxed[2].word, CASE.release_word);

    // A refused pin is another task's: the window reaches its direction and must leave it.
    if (CASE.input.before.size() != 0u)
    {
        g_port = image(CASE.input.before);
        g_refused = first;
        EXPECT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, nullptr), -KOS_EACCES);
        EXPECT_EQ(differs(g_port, image(CASE.input.before)), "");
    }
}

TEST_F(Gpio, a_close_lets_every_pin_go_and_closes_the_handle)
{
    open();
    g_port = image(CASE.input.before);
    EXPECT_EQ(kos_gpio_close(&g_), 0);
    EXPECT_EQ(differs(g_port, image(CASE.input.after)), "");
    ASSERT_EQ(g_muxed.size(), 2u);
    EXPECT_EQ(g_muxed[0].word, CASE.release_word);
    EXPECT_EQ(g_muxed[1].word, CASE.release_word);
    EXPECT_EQ(g_.regs, 0u);
    EXPECT_EQ(g_.mask, 0u);
    EXPECT_EQ(kos_gpio_close(&g_), 0) << "again";
    EXPECT_EQ(g_muxed.size(), 2u);
    EXPECT_EQ(kos_gpio_close(nullptr), -KOS_EINVAL);
}

TEST_F(Gpio, an_open_by_name_takes_the_pins_of_the_board_device)
{
    EXPECT_EQ(kos_gpio_open(&g_, "/dev/gpio99", nullptr), -KOS_ENOENT);
    EXPECT_EQ(kos_gpio_open(&g_, "/dev/uart0", nullptr), -KOS_ENOENT) << "a device of another class";
    EXPECT_EQ(kos_gpio_open(&g_, nullptr, nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_gpio_open(nullptr, "/dev/gpio0", nullptr), -KOS_EINVAL);
    for (uint32_t i = 0u; i < board::device_count; i++)
    {
        board::device const& row = board::devices[i];
        if (strncmp(row.name, "/dev/gpio", 9) != 0)
        {
            continue;
        }
        SCOPED_TRACE(row.name);
        kickos::test::g_window.granted = "/raw/other";
        EXPECT_EQ(kos_gpio_open(&g_, row.name, nullptr), -KOS_EACCES);
        kickos::test::g_window.granted = row.device;
        g_muxed.clear();
        ASSERT_EQ(kos_gpio_open(&g_, row.name, nullptr), 0);
        ASSERT_EQ(g_muxed.size(), row.pin_count);
        for (uint32_t k = 0u; k < row.pin_count; k++)
        {
            EXPECT_NE(kos_gpio_bit(&g_, row.pins[k].pin), 0u);
        }
        EXPECT_EQ(kos_gpio_close(&g_), 0);
    }
}

TEST_F(Gpio, a_watch_binds_the_line_then_sets_the_trigger)
{
    constexpr kos_cap_t LINE = 9;
    constexpr kos_cap_t NOTE = 12;
    constexpr struct kos_event EVENT = {NOTE, 1u << 5};
    kos_pin_t const pin = CASE.pins[1];
    ASSERT_EQ(kos_gpio_open_pins(&g_, CASE.pins, 2u, nullptr), 0);
    g_calls.clear();
    EXPECT_EQ(kos_gpio_watch(&g_, pin, KOS_PIN_TRIGGER_BOTH, LINE, EVENT), 0);
    EXPECT_EQ(g_calls, (std::vector<Call>{{'b', NOTE, 5u}, {'w', LINE, MINTED}, {'x', MINTED, 0u}, {'t', pin, KOS_PIN_TRIGGER_BOTH}}));

    g_calls.clear();
    g_watch_rc = -KOS_EBUSY;
    EXPECT_EQ(kos_gpio_watch(&g_, pin, KOS_PIN_TRIGGER_BOTH, LINE, EVENT), -KOS_EBUSY);
    EXPECT_EQ(g_calls, (std::vector<Call>{{'b', NOTE, 5u}, {'w', LINE, MINTED}, {'x', MINTED, 0u}})) << "a line watched already keeps its trigger";
    g_watch_rc = 0;
    g_trigger_rc = -KOS_ENOTSUP;
    EXPECT_EQ(kos_gpio_watch(&g_, pin, KOS_PIN_TRIGGER_HIGH, LINE, EVENT), -KOS_ENOTSUP);
    g_trigger_rc = 0;

    g_calls.clear();
    EXPECT_EQ(kos_gpio_watch_ack(LINE), -KOS_EPERM);
    EXPECT_EQ(g_calls, (std::vector<Call>{{'a', LINE, 0u}}));

    g_calls.clear();
    EXPECT_EQ(kos_gpio_watch(&g_, CASE.elsewhere, KOS_PIN_TRIGGER_RISE, LINE, EVENT), -KOS_EINVAL);
    EXPECT_EQ(kos_gpio_watch(nullptr, pin, KOS_PIN_TRIGGER_RISE, LINE, EVENT), -KOS_EINVAL);
    for (struct kos_event const wrong : {kos_event{}, kos_event{NOTE, 0u}, kos_event{NOTE, 3u}})
    {
        EXPECT_EQ(kos_gpio_watch(&g_, pin, KOS_PIN_TRIGGER_RISE, LINE, wrong), -KOS_EINVAL) << "not one bit";
    }
    EXPECT_TRUE(g_calls.empty());
    EXPECT_EQ(kos_gpio_close(&g_), 0);
#ifdef KICKOS_PIN_INTERRUPTS
    EXPECT_EQ(g_calls.size(), 2u) << "a close silences each pin";
    for (Call const& c : g_calls)
    {
        EXPECT_EQ(c.call, 't');
        EXPECT_EQ(c.b, KOS_PIN_TRIGGER_NONE);
    }
#endif
    EXPECT_EQ(kos_gpio_watch(&g_, pin, KOS_PIN_TRIGGER_RISE, LINE, EVENT), -KOS_EBADF) << "closed";
}
