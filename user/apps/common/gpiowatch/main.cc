// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Waits on the edges and the levels of two pins it drives itself, through the GPIO class. On most
// chips a pin set as an output hears itself, so no wire is needed. Where it does not, the pin is an
// output for as long as it takes to set its level, then an input that keeps it (GPIOWATCH_THROUGH_INPUT),
// or an input its own pull moves (GPIOWATCH_BY_PULL).

#include <kickos/driver/gpio.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdio.h>

namespace
{
    constexpr uint32_t BIT_A = 1u << 0;
    constexpr uint32_t BIT_B = 1u << 1;
    constexpr uint32_t WAKE_MS = 200;
    constexpr uint32_t QUIET_MS = 20;

    struct kos_gpio g_pins;
    uint32_t g_a = 0; // each pin's bit in the handle's masks
    uint32_t g_b = 0;
    kos_cap_t g_note = KOS_CAP_NONE;
    int g_steps = 0;
    bool g_ok = true;

    void check(char const* what, int got, int want)
    {
        g_steps++;
        if (got == want)
        {
            printf("[gpiowatch] %d %s\n", g_steps, what);
            return;
        }
        printf("[gpiowatch] ERROR: %d %s: got %d, want %d\n", g_steps, what, got, want);
        g_ok = false;
    }

    void go(uint32_t mask, bool level)
    {
#ifdef GPIOWATCH_THROUGH_INPUT
        // One pin at a time: the emulator loses the edge of a pin that is an output while another moves.
        while (mask != 0u)
        {
            uint32_t const pin = mask & (~mask + 1u);
            mask = mask & ~pin;
            struct kos_gpio_mode mode = {};
            mode.direction = KOS_GPIO_OUTPUT;
            mode.level = static_cast<uint8_t>(level);
            int rc = kos_gpio_config(&g_pins, pin, &mode);
            mode.direction = KOS_GPIO_INPUT;
            if (rc == 0)
            {
                rc = kos_gpio_config(&g_pins, pin, &mode);
            }
            if (rc != 0)
            {
                check("a pin moves", rc, 0);
            }
        }
#elif defined(GPIOWATCH_BY_PULL)
        struct kos_gpio_mode mode = {};
        mode.direction = KOS_GPIO_INPUT;
        mode.pull = KOS_GPIO_IS(KOS_GPIO_PULL_DOWN);
        uint32_t want = 0u;
        if (level)
        {
            mode.pull = KOS_GPIO_IS(KOS_GPIO_PULL_UP);
            want = mask;
        }
        int const rc = kos_gpio_config(&g_pins, mask, &mode);
        if (rc != 0)
        {
            check("a pin moves", rc, 0);
        }
        // A pull takes a few microseconds to move the pad.
        kos_monotonic_t const limit = kos_after(kos_monotonic_now(), kos_ms(QUIET_MS));
        while ((kos_gpio_read(&g_pins) & mask) != want)
        {
            if (kos_monotonic_now().ns > limit.ns)
            {
                check("a pin follows its pull", 0, 1);
                break;
            }
        }
#else
        if (level)
        {
            kos_gpio_set(&g_pins, mask);
        }
        else
        {
            kos_gpio_clear(&g_pins, mask);
        }
#endif
    }

    // The bits the pins raised within `ms`, the wait handing both lines back first; 0 for none.
    int heard(uint32_t ms)
    {
        uint32_t bits = 0;
        kos_monotonic_t const until = kos_after(kos_monotonic_now(), kos_ms(ms));
        int const rc = kos_notify_wait(g_note, BIT_A | BIT_B, until, &bits);
        if (rc == -KOS_ETIMEDOUT)
        {
            return 0;
        }
        if (rc != 0)
        {
            return rc;
        }
        return static_cast<int>(bits);
    }

    void edges()
    {
        check("a rise wakes", (go(g_a, true), heard(WAKE_MS)), BIT_A);
        check("once", heard(QUIET_MS), 0);
        check("a fall does not", (go(g_a, false), heard(QUIET_MS)), 0);
        go(g_a, true);
        check("a rise again", heard(WAKE_MS), BIT_A);
        go(g_a, false);
        go(g_a, true);
        go(g_a, false);
        go(g_a, true);
        check("two rises before the ack come as one", heard(WAKE_MS), BIT_A);
        check("and no more", heard(QUIET_MS), 0);

        check("the trigger is now the fall", kos_pin_trigger_set(GPIOWATCH_A, KOS_PIN_TRIGGER_FALL), 0);
        check("a fall wakes", (go(g_a, false), heard(WAKE_MS)), BIT_A);
        check("a rise does not", (go(g_a, true), heard(QUIET_MS)), 0);
        int const both = kos_pin_trigger_set(GPIOWATCH_A, KOS_PIN_TRIGGER_BOTH);
        if (both == -KOS_ENOTSUP)
        {
            printf("[gpiowatch] this chip does not hear both edges\n");
            return;
        }
        check("the trigger is now both", both, 0);
        check("a fall wakes", (go(g_a, false), heard(WAKE_MS)), BIT_A);
        check("a rise wakes", (go(g_a, true), heard(WAKE_MS)), BIT_A);
    }

    void level(uint32_t trigger, bool active, char const* name)
    {
        check("no trigger while the pin is placed", kos_pin_trigger_set(GPIOWATCH_A, KOS_PIN_TRIGGER_NONE), 0);
        go(g_a, not active);
        int const rc = kos_pin_trigger_set(GPIOWATCH_A, trigger);
        if (rc == -KOS_ENOTSUP)
        {
            printf("[gpiowatch] this chip does not hear %s\n", name);
            return;
        }
        check(name, rc, 0);
        check("the other level is quiet", heard(QUIET_MS), 0);
        check("the level wakes", (go(g_a, active), heard(WAKE_MS)), BIT_A);
        check("and again for as long as it stands", heard(WAKE_MS), BIT_A);
        check("it left before the ack", (go(g_a, not active), heard(QUIET_MS)), 0);
    }

    void both_pins(kos_cap_t line, kos_cap_t note)
    {
        check("no trigger while the pins are placed", kos_pin_trigger_set(GPIOWATCH_A, KOS_PIN_TRIGGER_NONE), 0);
        go(g_a | g_b, false);
        check("the first pin rises", kos_pin_trigger_set(GPIOWATCH_A, KOS_PIN_TRIGGER_RISE), 0);
        check("the second pin rises", kos_gpio_watch(&g_pins, GPIOWATCH_B, KOS_PIN_TRIGGER_RISE, line, note), 0);
        check("neither moved", heard(QUIET_MS), 0);
        check("the second alone", (go(g_b, true), heard(WAKE_MS)), BIT_B);
        go(g_b, false);
        check("nothing while it falls", heard(QUIET_MS), 0);
        go(g_a | g_b, true);
        int bits = heard(WAKE_MS);
        if (bits > 0 and bits != static_cast<int>(BIT_A | BIT_B))
        {
            bits |= heard(WAKE_MS);
        }
        check("both at once", bits, BIT_A | BIT_B);
        check("each once", heard(QUIET_MS), 0);
    }
}

int main(int, char**)
{
    kos_pin_t const pins[] = {GPIOWATCH_A, GPIOWATCH_B};
    struct kos_gpio_mode mode = {};
    mode.direction = KOS_GPIO_OUTPUT;
    check("the pins open", kos_gpio_open_pins(&g_pins, pins, 2, &mode), 0);
    g_a = kos_gpio_bit(&g_pins, GPIOWATCH_A);
    g_b = kos_gpio_bit(&g_pins, GPIOWATCH_B);
    go(g_a | g_b, false);

    kos_cap_t note_b = KOS_CAP_NONE;
    if (kos_notify_create(&g_note) != 0 or kos_notify_badge(g_note, 1u, &note_b) != 0)
    {
        printf("[gpiowatch] ERROR: no notification\n");
        return 1;
    }
    kos_cap_t const line_a = kos_grant_irq("a").cap;
    kos_cap_t const line_b = kos_grant_irq("b").cap;
    check("a pin with no trigger", kos_gpio_watch(&g_pins, GPIOWATCH_A, 7u, line_a, g_note),
          -KOS_EINVAL);
    check("is watched and quiet", (go(g_a, true), heard(QUIET_MS)), 0);
    go(g_a, false);
    check("until it has one", kos_pin_trigger_set(GPIOWATCH_A, KOS_PIN_TRIGGER_RISE), 0);
    check("a pin of nobody's", kos_pin_trigger_set(GPIOWATCH_OTHER, KOS_PIN_TRIGGER_RISE), -KOS_EACCES);
    check("a line watched already",
          kos_gpio_watch(&g_pins, GPIOWATCH_A, KOS_PIN_TRIGGER_FALL, line_a, g_note), -KOS_EBUSY);

    edges();
    level(KOS_PIN_TRIGGER_HIGH, true, "the high level");
    level(KOS_PIN_TRIGGER_LOW, false, "the low level");
    both_pins(line_b, note_b);

    check("the pins close", kos_gpio_close(&g_pins), 0);
    if (not g_ok)
    {
        printf("[gpiowatch] FAIL\n");
        return 1;
    }
    printf("[gpiowatch] PASS (%d steps)\n", g_steps);
    return 0;
}
