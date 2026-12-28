// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Each chip's half of the pin interrupts (kickos/arch/pin_irq.h), on a model of the chip's registers
// written from its manual. The first level here does what kernel/irq/irq_pin.cc does.

#include PIN_CASES

#include <map>

#ifndef MODEL_VARIANTS
#define MODEL_VARIANTS 1
#endif

// 0 in the case of a chip that detects one edge of a pin, never both.
#ifndef PIN_BOTH_EDGES
#define PIN_BOTH_EDGES 1
#endif

namespace
{
    struct Line
    {
        uint32_t trigger;
        bool armed; // its holder waits for the next event
        int events;
    };
    std::map<uint32_t, Line> g_lines; // by channel

    bool offered(uint32_t trigger)
    {
        return ((KICKOS_PIN_TRIGGERS >> trigger) & 1u) != 0u;
    }

    void set(Pin const& p, uint32_t trigger)
    {
        arch_pin_irq_set(p.pin, p.channel, trigger);
        g_lines[p.channel] = {trigger, false, 0};
    }

    void ack(Pin const& p)
    {
        Line& line = g_lines[p.channel];
        if (line.trigger > KOS_PIN_TRIGGER_BOTH)
        {
            arch_pin_irq_clear(p.channel, line.trigger);
        }
        arch_pin_irq_open(p.channel, line.trigger);
        line.armed = true;
    }

    // The first level, entered for as long as controller line `parent` stands: how often.
    int run(int parent)
    {
        int entries = 0;
        while (model_line(parent))
        {
            entries++;
            if (entries > 4)
            {
                ADD_FAILURE() << "controller line " << parent << " never drops";
                break;
            }
            uint32_t first = 0u;
            uint32_t fired = arch_pin_irq_fired(parent, &first);
            while (fired != 0u)
            {
                uint32_t const channel = first + static_cast<uint32_t>(__builtin_ctz(fired));
                fired = fired & (fired - 1u);
                EXPECT_EQ(g_lines.count(channel), 1u) << "channel " << channel << " is nobody's";
                Line& line = g_lines[channel];
                if (not line.armed)
                {
                    arch_pin_irq_close(channel, line.trigger);
                }
                else if (arch_pin_irq_take(channel, line.trigger))
                {
                    line.armed = false;
                    line.events++;
                }
            }
        }
        return entries;
    }

    // Both edges, or the rise where the chip detects one alone.
    uint32_t widest_edge()
    {
        if (PIN_BOTH_EDGES)
        {
            return KOS_PIN_TRIGGER_BOTH;
        }
        return KOS_PIN_TRIGGER_RISE;
    }

    // One event of a pin set to widest_edge(): the edge that brings it to `to`, or a rise.
    void widest_event(Pin const& p, bool to)
    {
        if (not PIN_BOTH_EDGES)
        {
            model_drive(p, false);
            to = true;
        }
        model_drive(p, to);
    }

    void expect_events(Pin const& p, int want, char const* what)
    {
        (void)run(p.parent);
        EXPECT_EQ(g_lines[p.channel].events, want) << what;
        g_lines[p.channel].events = 0;
    }

    class PinIrq : public ::testing::TestWithParam<uint32_t>
    {
      protected:
        void SetUp() override
        {
            restart();
        }

        void TearDown() override
        {
            model_untouched();
        }

        void restart()
        {
            model_reset(GetParam());
            g_lines.clear();
        }
    };
}

INSTANTIATE_TEST_SUITE_P(model, PinIrq, ::testing::Range(0u, static_cast<uint32_t>(MODEL_VARIANTS)));

TEST_P(PinIrq, each_pin_arrives_on_its_controller_line)
{
    for (Pin const& p : {ONE, TWO, FAR})
    {
        EXPECT_EQ(arch_pin_irq_parent(p.channel), p.parent) << p.pin;
    }
}

TEST_P(PinIrq, each_edge_trigger_fires_on_its_edges_alone)
{
    for (Pin const& p : {ONE, TWO, FAR})
    {
        for (uint32_t const trigger : {KOS_PIN_TRIGGER_RISE, KOS_PIN_TRIGGER_FALL, KOS_PIN_TRIGGER_BOTH})
        {
            if (trigger == KOS_PIN_TRIGGER_BOTH and not PIN_BOTH_EDGES)
            {
                EXPECT_FALSE(offered(trigger));
                continue;
            }
            ASSERT_TRUE(offered(trigger));
            restart();
            set(p, trigger);
            ack(p);
            expect_events(p, 0, "before an edge");
            for (bool const to : {true, false})
            {
                uint32_t edge = KOS_PIN_TRIGGER_FALL;
                if (to)
                {
                    edge = KOS_PIN_TRIGGER_RISE;
                }
                int want = 0;
                if ((trigger & edge) != 0u)
                {
                    want = 1;
                }
                model_drive(p, to);
                expect_events(p, want, "one edge");
                ack(p);
                expect_events(p, 0, "an edge delivered, or not its own");
            }
        }
    }
}

TEST_P(PinIrq, a_level_fires_as_long_as_it_stands_and_only_when_opened)
{
    for (uint32_t const trigger : {KOS_PIN_TRIGGER_HIGH, KOS_PIN_TRIGGER_LOW})
    {
        if (not offered(trigger))
        {
            continue;
        }
        bool const active = trigger == KOS_PIN_TRIGGER_HIGH;
        restart();
        model_drive(ONE, not active);
        set(ONE, trigger);
        ack(ONE);
        expect_events(ONE, 0, "the other level");
        model_drive(ONE, active);
        EXPECT_EQ(run(ONE.parent), 1) << "a level that stands interrupts a closed channel";
        expect_events(ONE, 1, "the level");
        ack(ONE);
        expect_events(ONE, 1, "the level that still stands");
        model_drive(ONE, not active);
        ack(ONE);
        expect_events(ONE, 0, "a level that left while closed");
    }
}

// An edge that comes while the channel is closed is found by the next open, whether the first level had
// the time to run in between or not.
TEST_P(PinIrq, an_edge_while_closed_waits_for_the_open)
{
    for (bool const runs : {true, false})
    {
        SCOPED_TRACE(runs);
        auto const pass = [runs]
        {
            if (runs)
            {
                EXPECT_LE(run(ONE.parent), 1) << "more than the first edge interrupts a closed channel";
            }
        };
        restart();
        set(ONE, KOS_PIN_TRIGGER_RISE);
        model_drive(ONE, true);
        pass();
        EXPECT_EQ(g_lines[ONE.channel].events, 0) << "set and not opened yet";
        ack(ONE);
        expect_events(ONE, 1, "the edge of before the first open");

        for (int round = 0; round < 2; round++)
        {
            model_drive(ONE, false);
            model_drive(ONE, true);
            pass();
            model_drive(ONE, false);
            model_drive(ONE, true);
            EXPECT_TRUE(not runs or not model_line(ONE.parent)) << "the second edge interrupts too";
            EXPECT_EQ(g_lines[ONE.channel].events, 0) << "closed by the first level";
            ack(ONE);
            expect_events(ONE, 1, "two edges, as one");
        }
        ack(ONE);
        expect_events(ONE, 0, "delivered twice");
    }
}

// What a closed channel did to keep one edge does not make it deaf once that edge is dropped.
TEST_P(PinIrq, an_edge_after_a_discard_waits_for_the_open)
{
    set(ONE, KOS_PIN_TRIGGER_RISE);
    ack(ONE);
    model_drive(ONE, true);
    expect_events(ONE, 1, "the first edge");
    model_drive(ONE, false);
    model_drive(ONE, true);
    (void)run(ONE.parent);
    arch_pin_irq_clear(ONE.channel, KOS_PIN_TRIGGER_RISE);
    model_drive(ONE, false);
    model_drive(ONE, true);
    expect_events(ONE, 0, "closed still");
    ack(ONE);
    expect_events(ONE, 1, "the edge after the discard");

    arch_pin_irq_clear(ONE.channel, KOS_PIN_TRIGGER_RISE);
    ack(ONE);
    arch_pin_irq_clear(ONE.channel, KOS_PIN_TRIGGER_RISE);
    model_drive(ONE, false);
    model_drive(ONE, true);
    expect_events(ONE, 1, "a discard closed an open channel");
}

// Another core may drop an edge between the first level's look and its lock. The channel it then closes
// has nothing latched, and must hear the next edge.
TEST_P(PinIrq, a_close_that_comes_after_its_edge_was_dropped_loses_no_later_edge)
{
    for (bool const discards : {true, false})
    {
        SCOPED_TRACE(discards);
        restart();
        set(ONE, KOS_PIN_TRIGGER_RISE);
        ack(ONE);
        model_drive(ONE, true);
        expect_events(ONE, 1, "the first edge");
        model_drive(ONE, false);
        model_drive(ONE, true);
        if (discards)
        {
            arch_pin_irq_clear(ONE.channel, KOS_PIN_TRIGGER_RISE);
        }
        else
        {
            set(ONE, KOS_PIN_TRIGGER_RISE);
        }
        arch_pin_irq_close(ONE.channel, KOS_PIN_TRIGGER_RISE);
        model_drive(ONE, false);
        model_drive(ONE, true);
        expect_events(ONE, 0, "closed still");
        ack(ONE);
        expect_events(ONE, 1, "the edge after the late close");
    }
}

#ifdef PIN_OWN_LINE
TEST_P(PinIrq, two_channels_do_not_disturb_each_other)
{
    set(ONE, KOS_PIN_TRIGGER_RISE);
    set(TWO, widest_edge());
    ack(ONE);
    ack(TWO);
    widest_event(TWO, true);
    expect_events(ONE, 0, "the other's edge");
    model_drive(ONE, true);
    expect_events(ONE, 1, "the first");
    set(ONE, KOS_PIN_TRIGGER_FALL);
    expect_events(TWO, 1, "the second");
}
#else
// The other pin's interrupt stands on through all that is done to the first.
TEST_P(PinIrq, two_pins_of_one_line_do_not_disturb_each_other)
{
    ASSERT_EQ(ONE.parent, TWO.parent);
    set(ONE, KOS_PIN_TRIGGER_RISE);
    set(TWO, widest_edge());
    ack(ONE);
    ack(TWO);
    model_drive(ONE, true);
    widest_event(TWO, true);
    EXPECT_EQ(run(ONE.parent), 1) << "one look finds both";
    expect_events(ONE, 1, "the first");
    expect_events(TWO, 1, "the second");

    ack(TWO);
    model_drive(ONE, false);
    model_drive(ONE, true);
    expect_events(TWO, 0, "the first's edge");
    widest_event(TWO, false);
    expect_events(TWO, 1, "the second, over the first's edge");
    EXPECT_EQ(g_lines[ONE.channel].events, 0) << "the first is closed still";
    ack(ONE);
    expect_events(ONE, 1, "the first's edge, over the second's open");

    ack(TWO);
    widest_event(TWO, true);
    set(ONE, KOS_PIN_TRIGGER_FALL);
    arch_pin_irq_clear(ONE.channel, KOS_PIN_TRIGGER_FALL);
    arch_pin_irq_close(ONE.channel, KOS_PIN_TRIGGER_FALL);
    expect_events(TWO, 1, "the second's, over the first's new trigger");
}
#endif

TEST_P(PinIrq, a_new_trigger_or_a_clear_drops_what_was_latched)
{
    set(ONE, KOS_PIN_TRIGGER_RISE);
    model_drive(ONE, true);
    (void)run(ONE.parent);
    set(ONE, KOS_PIN_TRIGGER_FALL);
    ack(ONE);
    expect_events(ONE, 0, "the old trigger's edge");
    set(ONE, KOS_PIN_TRIGGER_FALL);
    model_drive(ONE, false);
    arch_pin_irq_clear(ONE.channel, KOS_PIN_TRIGGER_FALL);
    ack(ONE);
    expect_events(ONE, 0, "a cleared edge");
}

TEST_P(PinIrq, no_trigger_raises_nothing)
{
    set(ONE, widest_edge());
    ack(ONE);
    set(ONE, KOS_PIN_TRIGGER_NONE);
    for (bool const to : {true, false, true})
    {
        model_drive(ONE, to);
        EXPECT_FALSE(model_line(ONE.parent)) << "a pin with no trigger";
    }
}

TEST_P(PinIrq, a_take_finds_nothing_once_the_interrupt_is_gone)
{
    set(ONE, KOS_PIN_TRIGGER_RISE);
    ack(ONE);
    model_drive(ONE, true);
    ASSERT_TRUE(model_line(ONE.parent));
    arch_pin_irq_clear(ONE.channel, KOS_PIN_TRIGGER_RISE);
#ifndef PIN_OWN_LINE
    EXPECT_FALSE(arch_pin_irq_take(ONE.channel, KOS_PIN_TRIGGER_RISE));
#endif
    model_drive(ONE, false);
    model_drive(ONE, true);
    EXPECT_TRUE(arch_pin_irq_take(ONE.channel, KOS_PIN_TRIGGER_RISE));
    EXPECT_FALSE(arch_pin_irq_take(ONE.channel, KOS_PIN_TRIGGER_RISE)) << "closed";
}
