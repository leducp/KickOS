// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// /dev/spi0 through the SPI class, over a DW_apb_ssi whose transmit shifter feeds its receive one: CTRLR0
// bit 11, "Shift Register Loop" (CV1800B/CV1801B preliminary datasheet, 12.3.7). The class has no such
// setting, so main sets the bit in the word the engine loads for a device, system/driver/dw_ssi's
// kos_spi_device.prog[0].
//
// The bytes come back in a buffer of their own, so an echo shows that they were received.

#include <kickos/apps/given.h>
#include <kickos/chip_limits.h> // KICKOS_PIN_*
#include <kickos/driver/gpio.h>
#include <kickos/driver/spi.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace
{
    constexpr char BUS[] = "/dev/spi0";
    constexpr uint32_t SHIFT_REGISTER_LOOP = 1u << 11;
    constexpr uint32_t FIFO_DEPTH = 8u;
    constexpr uint32_t LONGEST = KOS_SPI_SERVED_LEN_MAX; // of the steps that also hold on a served bus
    constexpr uint32_t LONG = 4096u;
    constexpr uint32_t WORKING_HZ = 1000000u;
    constexpr uint8_t MODE_3 = KOS_BUS_MODE_CPOL | KOS_BUS_MODE_CPHA;

    struct kos_spi_bus g_bus;
    int g_steps = 0;
    int g_fails = 0;

    void step(char const* what, int got, int want)
    {
        g_steps++;
        if (got == want)
        {
            printf("[ssiloop] %d PASS %s\n", g_steps, what);
            return;
        }
        printf("[ssiloop] %d FAIL %s: got %d, want %d\n", g_steps, what, got, want);
        g_fails++;
    }

    struct kos_spi_device_config config_of(uint32_t hz, uint8_t mode)
    {
        struct kos_spi_device_config cfg = {};
        cfg.hz = hz;
        cfg.mode = mode;
        cfg.cs = 0u;
        return cfg;
    }

    kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_after(kos_monotonic_now(), kos_ms(ms));
    }

    // The rate, or the refusal.
    int32_t open_looped(struct kos_spi_device* d, struct kos_spi_device_config const& cfg)
    {
        int32_t const rc = kos_spi_device_open(d, &g_bus, &cfg);
        if (rc != 0)
        {
            return rc;
        }
        d->prog[0] |= SHIFT_REGISTER_LOOP;
        return static_cast<int32_t>(d->hz);
    }

    int32_t refusal(struct kos_spi_device_config const& cfg)
    {
        struct kos_spi_device d;
        return kos_spi_device_open(&d, &g_bus, &cfg);
    }

    void pattern(uint8_t* bytes, uint32_t count, uint32_t seed)
    {
        for (uint32_t i = 0u; i < count; i++)
        {
            bytes[i] = static_cast<uint8_t>(seed + i * 37u);
        }
    }

    // 1 where the transfer of `sent` gave every byte back, 0 where it did not, or the refusal. A null `sent`
    // sends zeros.
    int32_t echoes(struct kos_spi_device* d, uint8_t const* sent, uint32_t len, kos_monotonic_t until = KOS_NEVER)
    {
        static uint8_t got[LONG];
        memset(got, 0xA5, len);
        int32_t const rc = kos_spi_transfer(d, sent, got, len, until);
        if (rc != 0)
        {
            return rc;
        }
        for (uint32_t i = 0u; i < len; i++)
        {
            uint8_t want = 0u;
            if (sent != nullptr)
            {
                want = sent[i];
            }
            if (got[i] != want)
            {
                return 0;
            }
        }
        return 1;
    }

    int32_t echoes_whole(struct kos_spi_device* d, uint32_t len, uint32_t seed, kos_monotonic_t until = KOS_NEVER)
    {
        static uint8_t sent[LONG];
        pattern(sent, len, seed);
        return echoes(d, sent, len, until);
    }

    // GP0 and GP1 as inputs, whose power-up functions drive them.
    int32_t far_ends_let_go()
    {
        static struct kos_gpio g;
        kos_pin_t const pins[] = {KICKOS_PIN_IIC0_SCL, KICKOS_PIN_IIC0_SDA};
        struct kos_gpio_mode mode = {};
        mode.direction = KOS_GPIO_INPUT;
        mode.pull = KOS_GPIO_IS(KOS_GPIO_PULL_UP);
        return kos_gpio_open_pins(&g, pins, 2u, &mode);
    }

    // With the loop open the input is what its pin rests at, the same level for a whole transfer. The output
    // pin is let go first, for a board with `spiloop`'s wire on: no step needs it after.
    void input_of_its_own()
    {
        static struct kos_gpio output;
        kos_pin_t const pin = KICKOS_PIN_SD1_CMD;
        struct kos_gpio_mode mode = {};
        mode.direction = KOS_GPIO_INPUT;
        mode.pull = KOS_GPIO_IS(KOS_GPIO_PULL_UP);
        struct kos_spi_device d;
        struct kos_spi_device_config const cfg = config_of(WORKING_HZ, 0u);
        int32_t rc = kos_gpio_open_pins(&output, &pin, 1u, &mode);
        if (rc == 0)
        {
            rc = kos_spi_device_open(&d, &g_bus, &cfg);
        }
        uint8_t buf[2u * FIFO_DEPTH];
        pattern(buf, sizeof(buf), 0x11u);
        if (rc == 0)
        {
            rc = kos_spi_transfer(&d, buf, buf, sizeof(buf), KOS_NEVER);
        }
        bool level = rc == 0 and (buf[0] == 0x00u or buf[0] == 0xFFu);
        for (uint8_t const byte : buf)
        {
            level = level and byte == buf[0];
        }
        printf("[ssiloop]   with the loop open the first byte reads 0x%02x\n", static_cast<unsigned>(buf[0]));
        step("without the loop a transfer reads its input pin, not its own bytes", static_cast<int>(level), 1);
    }

    void modes()
    {
        char const* const names[] = {"mode 0 echoes", "mode 1 echoes", "mode 2 echoes", "mode 3 echoes"};
        uint8_t const bits[] = {0u, KOS_BUS_MODE_CPHA, KOS_BUS_MODE_CPOL, MODE_3};
        for (uint32_t m = 0u; m < 4u; m++)
        {
            struct kos_spi_device d;
            int32_t rc = open_looped(&d, config_of(WORKING_HZ, bits[m]));
            if (rc > 0)
            {
                rc = echoes_whole(&d, 2u * FIFO_DEPTH, m);
            }
            step(names[m], rc, 1);
        }
    }

    // The bytes sent have bits past the frame, which must read back clear.
    void frame_sizes()
    {
        int32_t rc = 1;
        for (uint8_t bits = 4u; bits <= 8u and rc == 1; bits++)
        {
            struct kos_spi_device d;
            struct kos_spi_device_config cfg = config_of(WORKING_HZ, 0u);
            cfg.word_bits = bits;
            rc = open_looped(&d, cfg);
            if (rc < 0)
            {
                break;
            }
            uint8_t buf[2u * FIFO_DEPTH + 1u];
            uint8_t want[sizeof(buf)];
            pattern(buf, sizeof(buf), 0xF0u);
            for (uint32_t i = 0u; i < sizeof(buf); i++)
            {
                want[i] = static_cast<uint8_t>(buf[i] & ((1u << bits) - 1u));
            }
            int32_t const moved = kos_spi_transfer(&d, buf, buf, sizeof(buf), KOS_NEVER);
            rc = static_cast<int32_t>(moved == 0 and memcmp(buf, want, sizeof(buf)) == 0);
        }
        step("frames of 4 to 8 bits read back the bits they have", rc, 1);
    }

    void lengths(struct kos_spi_device* d)
    {
        int32_t rc = 1;
        uint32_t len = 1u;
        while (len <= LONGEST and rc == 1)
        {
            rc = echoes_whole(d, len, len);
            len++;
        }
        if (rc != 1)
        {
            printf("[ssiloop]   it stopped at %u bytes\n", static_cast<unsigned>(len - 1u));
        }
        step("every length from 1 byte to the longest, past the FIFO", rc, 1);
    }

    void directions(struct kos_spi_device* d)
    {
        step("a read alone, zeros going out", echoes(d, nullptr, 3u * FIFO_DEPTH), 1);
        uint8_t sent[3u * FIFO_DEPTH];
        pattern(sent, sizeof(sent), 0x9Fu);
        step("a write alone", kos_spi_transfer(d, sent, nullptr, sizeof(sent), KOS_NEVER), 0);
        step("more bytes than a served bus takes, with no deadline", echoes_whole(d, LONG, 0x20u), 1);
    }

    // What GPIO4 drives the board's chip select to: a port reads its outputs back.
    bool selected()
    {
        struct kos_gpio cs = {};
        cs.regs = reinterpret_cast<uintptr_t>(kickos::apps::device("/raw/gpio4").address);
        cs.mask = 1u << (KICKOS_PIN_SD1_D3 % KICKOS_CHIP_PORT_PINS);
        return kos_gpio_read(&cs) == 0u;
    }

    void transaction(struct kos_spi_device* d)
    {
        bool const before = selected();
        int32_t rc = kos_spi_begin(d, in_ms(100));
        bool held = rc == 0 and not before and selected();
        if (rc == 0)
        {
            int32_t const command = echoes_whole(d, 3u, 0x9Fu);
            held = held and selected();
            int32_t const data = echoes_whole(d, LONGEST, 0x40u);
            held = held and selected();
            rc = kos_spi_end(d);
            if (rc == 0)
            {
                rc = static_cast<int32_t>(command == 1 and data == 1);
            }
        }
        step("a transaction of two transfers echoes", rc, 1);
        step("its chip select is held to the end, and then released", static_cast<int>(held and not selected()), 1);
    }

    // At the slowest rate the longest transfer takes more than half a second.
    void deadlines(struct kos_spi_device* d)
    {
        constexpr int64_t DEADLINE_MS = 20;
        struct kos_spi_device slow;
        int32_t rc = open_looped(&slow, config_of(2861u, 0u));
        int64_t const from = kos_monotonic_now().ns;
        if (rc > 0)
        {
            rc = kos_spi_begin(&slow, in_ms(DEADLINE_MS));
        }
        int32_t ended = rc;
        bool held = true;
        int64_t took = 0;
        if (rc == 0)
        {
            rc = echoes_whole(&slow, LONGEST, 0x71u);
            held = selected();
            took = (kos_monotonic_now().ns - from) / 1000;
            ended = kos_spi_end(&slow);
        }
        printf("[ssiloop]   it returned after %d us, for a deadline of %d us\n", static_cast<int>(took),
               static_cast<int>(DEADLINE_MS * 1000));
        step("a transfer running at the deadline of its transaction stops", rc, -KOS_ETIMEDOUT);
        step("within 5 ms of it",
             static_cast<int>(took >= DEADLINE_MS * 1000 and took < (DEADLINE_MS + 5) * 1000), 1);
        step("the chip select is released there", static_cast<int>(not held), 1);
        step("the end answers that the deadline passed", ended, -KOS_ETIMEDOUT);
        step("a transfer stops at a deadline of its own", echoes_whole(&slow, LONGEST, 0x72u, in_ms(DEADLINE_MS)),
             -KOS_ETIMEDOUT);

        rc = kos_spi_begin(d, in_ms(2));
        if (rc == 0)
        {
            kos_sleep_for(kos_ms(3));
            rc = echoes_whole(d, 4u, 0u);
            ended = kos_spi_end(d);
            if (rc == -KOS_ETIMEDOUT)
            {
                rc = ended;
            }
        }
        step("a transaction past its deadline clocks nothing more", rc, -KOS_ETIMEDOUT);
        step("and the next transfer echoes", echoes_whole(d, LONGEST, 0x51u), 1);
    }

    // The clock may only be slower than the rate reported: one that is not what the chip states is caught
    // here. Under 1 MHz the thread keeps the FIFO fed, so the time is the wire's.
    void rates()
    {
        struct Rate
        {
            uint32_t hz;
            uint32_t bytes;
        };
        Rate const asked[] = {{2861u, 16u},       {100000u, LONGEST},   {WORKING_HZ, LONGEST},
                              {10000000u, LONGEST}, {25000000u, LONGEST}, {UINT32_MAX, LONGEST}};
        for (Rate const& r : asked)
        {
            struct kos_spi_device d;
            int32_t const rate = open_looped(&d, config_of(r.hz, 0u));
            if (rate <= 0)
            {
                step("a rate the divider reaches", rate, 1);
                continue;
            }
            int64_t const from = kos_monotonic_now().ns;
            int32_t const rc = echoes_whole(&d, r.bytes, r.hz);
            int64_t const took_us = (kos_monotonic_now().ns - from) / 1000;
            int64_t const least_us = static_cast<int64_t>(r.bytes) * 8 * 1000000 / rate;
            printf("[ssiloop]   %u bytes at %d Hz: %d us, %d us at least\n", static_cast<unsigned>(r.bytes),
                   static_cast<int>(rate), static_cast<int>(took_us), static_cast<int>(least_us));
            bool in_time = took_us >= least_us;
            if (r.hz < WORKING_HZ)
            {
                in_time = in_time and took_us <= least_us * 3 / 2 + 1000;
            }
            step("its bytes come back in the time its rate allows", static_cast<int>(rc == 1 and in_time), 1);
        }
    }

    void two_devices()
    {
        struct kos_spi_device slow;
        struct kos_spi_device fast;
        struct kos_spi_device_config other = config_of(4000000u, MODE_3);
        other.cs = KOS_SPI_CS_NONE;
        int32_t rc = open_looped(&slow, config_of(WORKING_HZ, 0u));
        if (rc > 0)
        {
            rc = open_looped(&fast, other);
        }
        if (rc > 0)
        {
            rc = 1;
        }
        for (uint32_t i = 0u; i < 8u and rc == 1; i++)
        {
            rc = echoes_whole(&slow, FIFO_DEPTH + i, i);
            if (rc == 1)
            {
                rc = echoes_whole(&fast, FIFO_DEPTH + 3u * i, 0x80u + i);
            }
        }
        step("two devices of other modes and rates, in turn", rc, 1);
    }

    int32_t rate_for(uint32_t hz)
    {
        struct kos_spi_device d;
        return open_looped(&d, config_of(hz, 0u));
    }

    void refusals()
    {
        struct kos_spi_device_config cfg = config_of(WORKING_HZ, 0u);
        cfg.word_bits = 9u;
        step("a frame of 9 bits is refused", refusal(cfg), -KOS_ENOTSUP);
        cfg.word_bits = 3u;
        step("a frame of 3 bits is refused", refusal(cfg), -KOS_ENOTSUP);
        step("a rate under the slowest is refused", refusal(config_of(2000u, 0u)), -KOS_ENOTSUP);
        step("a rate past the fastest runs at the fastest", rate_for(100000000u), 46875000);
        step("the least significant bit first is refused", refusal(config_of(WORKING_HZ, KOS_BUS_MODE_LSB_FIRST)),
             -KOS_ENOTSUP);
        cfg = config_of(WORKING_HZ, 0u);
        cfg.cs = 1u;
        uint8_t cs = 0u;
        step("a name the board does not wire is refused", kos_spi_cs_find(&g_bus, "SD1_D2", &cs), -KOS_ENOENT);
        step("a chip select the board does not wire is refused", refusal(cfg), -KOS_ENOTSUP);
    }

    void closes_and_opens(struct kos_spi_device* d)
    {
        step("the bus closes", kos_spi_bus_close(&g_bus), 0);
        step("a transfer on the closed bus is refused", echoes_whole(d, 4u, 0u), -KOS_EBADF);
        step("the bus opens again", kos_spi_bus_open(&g_bus, BUS, nullptr), 0);
        int32_t rc = open_looped(d, config_of(WORKING_HZ, 0u));
        if (rc > 0)
        {
            rc = echoes_whole(d, LONGEST, 0x33u);
        }
        step("and echoes", rc, 1);
        step("the bus closes for good", kos_spi_bus_close(&g_bus), 0);
    }

    int run()
    {
        step("GP0 and GP1 are inputs", far_ends_let_go(), 0);
        if (g_fails != 0)
        {
            return g_fails;
        }
        step("the bus opens", kos_spi_bus_open(&g_bus, BUS, nullptr), 0);
        if (g_fails != 0)
        {
            return g_fails;
        }
        uint8_t cs = KOS_SPI_CS_NONE;
        int32_t const found = kos_spi_cs_find(&g_bus, "SD1_D3", &cs);
        step("the board's name of the chip select gives its number", static_cast<int>(found == 0 and cs == 0u), 1);
        input_of_its_own();
        modes();
        struct kos_spi_device d;
        int32_t const rate = open_looped(&d, config_of(WORKING_HZ, 0u));
        step("a device opens at 1 MHz or just under", static_cast<int>(rate > 990000 and rate <= 1000000), 1);
        frame_sizes();
        lengths(&d);
        directions(&d);
        transaction(&d);
        deadlines(&d);
        rates();
        two_devices();
        refusals();
        closes_and_opens(&d);
        return g_fails;
    }
}

int main(int, char**)
{
    if (run() != 0)
    {
        printf("[ssiloop] FAIL (%d of %d steps)\n", g_fails, g_steps);
        return 1;
    }
    printf("[ssiloop] PASS (%d steps)\n", g_steps);
    return 0;
}
