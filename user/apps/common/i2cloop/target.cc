// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A device on main's bus: the CV1800B's I2C1 as a slave, programmed over its device window. Registers:
// CV1800B/CV1801B preliminary datasheet, 12.1.7. How a slave runs: the RP2040 datasheet, RP-008371-DS-1,
// 4.3.10.1, for the same IP. The I2C class has no slave.

#include "loop.h"

#include <kickos/chip_limits.h> // KICKOS_PIN_*
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

namespace
{
    constexpr uintptr_t IC_CON = 0x00;
    constexpr uintptr_t IC_SAR = 0x08;
    constexpr uintptr_t IC_DATA_CMD = 0x10;
    constexpr uintptr_t IC_INTR_STAT = 0x2C;
    constexpr uintptr_t IC_INTR_MASK = 0x30;
    constexpr uintptr_t IC_RAW_INTR_STAT = 0x34;
    constexpr uintptr_t IC_RX_TL = 0x38;
    constexpr uintptr_t IC_CLR_INTR = 0x40;
    constexpr uintptr_t IC_CLR_RX_OVER = 0x48;
    constexpr uintptr_t IC_CLR_RD_REQ = 0x50;
    constexpr uintptr_t IC_CLR_TX_ABRT = 0x54;
    constexpr uintptr_t IC_CLR_STOP_DET = 0x60;
    constexpr uintptr_t IC_ENABLE = 0x6C;
    constexpr uintptr_t IC_RXFLR = 0x78;
    constexpr uintptr_t IC_SDA_HOLD = 0x7C;
    constexpr uintptr_t IC_SDA_SETUP = 0x94;
    constexpr uintptr_t IC_FS_SPKLEN = 0xA0;
    constexpr uint32_t FIFO_DEPTH = 64u;

    // Fast speed, for its spike filter; neither a master nor a disabled slave; a 7-bit address.
    constexpr uint32_t CON_SLAVE = 2u << 1;

    constexpr uint32_t INTR_RX_OVER = 1u << 1;
    constexpr uint32_t INTR_RX_FULL = 1u << 2;
    constexpr uint32_t INTR_RD_REQ = 1u << 5;
    constexpr uint32_t INTR_TX_ABRT = 1u << 6;
    constexpr uint32_t INTR_STOP_DET = 1u << 9;
    constexpr uint32_t SERVED = INTR_RX_OVER | INTR_RX_FULL | INTR_RD_REQ | INTR_TX_ABRT | INTR_STOP_DET;

    // At the controllers' 25 MHz: 80 ns, 320 ns and 280 ns.
    constexpr uint32_t SPKLEN = 2u;
    constexpr uint32_t SDA_HOLD = 8u;
    constexpr uint32_t SDA_SETUP = 8u;

    // Function 2, pulled up (platform/cv1800b/chip.yaml, pad).
    constexpr uint32_t PIN_WORD = 0x2014u;

    constexpr uint32_t NOTE_BIT = 1u << 0;

    // A source still raised after as many services never clears.
    constexpr uint32_t ROUNDS = 1000u;

    uintptr_t g_regs = 0;
    uint32_t g_window = 0;
    uint32_t g_op = loop::ARM;
    uint32_t g_supply = 0;
    uint32_t g_supplied = 0;
    uint8_t g_bytes[loop::LONGEST];
    bool g_read_seen = false;
    uint32_t g_stops = 0;
    loop::Report g_report;

    union Message
    {
        loop::Request request;
        loop::Report report;
    };
    Message g_message;

    volatile uint32_t& reg(uintptr_t offset)
    {
        return *reinterpret_cast<volatile uint32_t*>(g_regs + offset);
    }

    void clear(uintptr_t offset)
    {
        uint32_t const seen = reg(offset);
        (void)seen;
    }

    // Through the block's reset, which lets go of a line the last step left held.
    int32_t arm(uint32_t op)
    {
        g_op = op;
        g_supplied = 0u;
        g_read_seen = false;
        g_stops = 0u;
        g_report = {};
        int32_t rc = kos_periph_disable(g_window);
        if (rc == 0)
        {
            rc = kos_periph_enable(g_window);
        }
        if (rc != 0)
        {
            return rc;
        }
        reg(IC_INTR_MASK) = 0u;
        reg(IC_CON) = CON_SLAVE;
        reg(IC_SAR) = loop::ADDRESS;
        reg(IC_FS_SPKLEN) = SPKLEN;
        reg(IC_SDA_HOLD) = SDA_HOLD;
        reg(IC_SDA_SETUP) = SDA_SETUP;
        reg(IC_RX_TL) = FIFO_DEPTH / 4u - 1u;
        if (op == loop::ARM_REFUSE)
        {
            reg(IC_RX_TL) = 0u;
        }
        reg(IC_ENABLE) = 1u;
        clear(IC_CLR_INTR);
        reg(IC_INTR_MASK) = SERVED;
        return 0;
    }

    void hear()
    {
        for (uint32_t level = reg(IC_RXFLR); level != 0u; level--)
        {
            uint8_t const byte = static_cast<uint8_t>(reg(IC_DATA_CMD));
            if (g_report.heard < loop::LONGEST)
            {
                g_report.bytes[g_report.heard] = byte;
            }
            g_report.heard++;
        }
        // Disabled, it refuses the bytes that follow. IC_SLV_DATA_NACK_ONLY refuses none on this part.
        if (g_op == loop::ARM_REFUSE and g_report.heard != 0u)
        {
            reg(IC_ENABLE) = 0u;
        }
    }

    void answer_read()
    {
        if (not g_read_seen)
        {
            g_read_seen = true;
            g_report.stops_before_read = g_stops;
            if (g_op == loop::ARM_SLOW)
            {
                kos_sleep_for(kos_ms(loop::SLOW_MS));
            }
        }
        if (g_op == loop::ARM_MUTE)
        {
            reg(IC_INTR_MASK) = SERVED & ~INTR_RD_REQ;
            return;
        }
        // The FIFO takes nothing until an abort is cleared, and is empty here.
        clear(IC_CLR_TX_ABRT);
        if (g_supplied == g_supply)
        {
            reg(IC_DATA_CMD) = 0xFFu; // a probe's read
        }
        for (uint32_t i = 0u; i < FIFO_DEPTH and g_supplied < g_supply; i++)
        {
            reg(IC_DATA_CMD) = g_bytes[g_supplied];
            g_supplied++;
        }
        clear(IC_CLR_RD_REQ);
    }

    void serve_line()
    {
        for (uint32_t round = 0u; round < ROUNDS; round++)
        {
            uint32_t const raised = reg(IC_INTR_STAT);
            if (raised == 0u)
            {
                return;
            }
            hear();
            if ((raised & INTR_RX_OVER) != 0u)
            {
                clear(IC_CLR_RX_OVER);
                g_report.lost++;
            }
            if ((raised & INTR_STOP_DET) != 0u)
            {
                clear(IC_CLR_STOP_DET);
                g_stops++;
            }
            if ((raised & INTR_RD_REQ) != 0u)
            {
                answer_read();
            }
            else if ((raised & INTR_TX_ABRT) != 0u)
            {
                clear(IC_CLR_TX_ABRT);
            }
        }
        reg(IC_INTR_MASK) = 0u;
        g_report.rc = -KOS_EIO;
    }

    int32_t bring_up(kos_cap_t line, kos_cap_t* note)
    {
        kos_window_t const window = kos_grant_mmio("/raw/i2c1");
        g_regs = reinterpret_cast<uintptr_t>(kos_window_addr(window));
        g_window = kos_window_index(window);
        if (g_regs == 0u or line == KOS_CAP_NONE)
        {
            return -KOS_EACCES;
        }
        int32_t rc = kos_notify_create(note);
        if (rc == 0)
        {
            rc = kos_notify_bind(*note);
        }
        if (rc == 0)
        {
            rc = kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, line, *note, nullptr);
        }
        if (rc == 0)
        {
            rc = kos_pinmux_set(KICKOS_PIN_SD1_D3, PIN_WORD);
        }
        if (rc == 0)
        {
            rc = kos_pinmux_set(KICKOS_PIN_SD1_D0, PIN_WORD);
        }
        if (rc == 0)
        {
            rc = arm(loop::ARM);
        }
        return rc;
    }

    void handle(uint32_t length)
    {
        loop::Request const& asked = g_message.request;
        uint32_t const head = sizeof(asked) - sizeof(asked.bytes);
        if (length < head or asked.count > loop::LONGEST or length < head + asked.count)
        {
            g_report.rc = -KOS_EINVAL;
        }
        else if (asked.op == loop::REPORT)
        {
            serve_line();
        }
        else
        {
            g_supply = asked.count;
            for (uint32_t i = 0u; i < asked.count; i++)
            {
                g_bytes[i] = asked.bytes[i];
            }
            g_report.rc = arm(asked.op);
        }
    }
}

int main(int, char**)
{
    kos_cap_t note = KOS_CAP_NONE;
    int32_t const broken = bring_up(kos_grant_irq("irq").cap, &note);
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kos_grant_endpoint("/svc/target"), 0u, KOS_NEVER);
    while (true)
    {
        opts.notify = 0u;
        if (broken == 0)
        {
            opts.notify = NOTE_BIT;
        }
        opts.info.reply_to = KOS_REPLY_NONE;
        int32_t const length = kos_reply_recv(KOS_REPLY_NONE, &g_message, kos_call_lens_pack(0u, sizeof(g_message)), &opts);
        if (broken == 0)
        {
            serve_line();
        }
        if (length < 0 or opts.info.reply_to == KOS_REPLY_NONE)
        {
            continue;
        }
        if (broken == 0)
        {
            handle(static_cast<uint32_t>(length));
        }
        else
        {
            g_report.rc = broken;
        }
        g_message.report = g_report;
        (void)kos_reply(opts.info.reply_to, &g_message, sizeof(loop::Report));
    }
}
