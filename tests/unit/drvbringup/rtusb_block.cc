// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RT1062 USB console's block over a restart (system/driver/imxrt1062/rt1062usb/rt1062usb.cc),
// whose controller goes on running on the queue heads and descriptors of the driver that died until
// the new one resets it: they reach that reset as they were left, and are zero when the controller
// is handed them again.

// The driver's barriers, on a host whose assembler has no such instruction.
__asm(".macro dsb\n.endm");

#include "rt1062usb.cc"

#include "window_fake.h"

#include <gtest/gtest.h>

#include <map>

#include <string.h>

namespace
{
    constexpr uintptr_t REGS = 0x402E0000u;
    constexpr uint32_t PLACE = 1u;
    constexpr uint8_t LEFT = 0xA5u;
    // The queue heads, the descriptors and the packet buffers.
    constexpr size_t MASTERED = offsetof(Block, stage);

    alignas(BLOCK_SIZE) unsigned char g_raw[BLOCK_SIZE];
    std::map<uintptr_t, uint32_t> g_regs;
    uint32_t g_resets = 0;
    // Bytes that no longer held what the dead driver left, at the reset.
    size_t g_touched_at_reset = 0;
    uint32_t g_handed = 0;
    // Bytes not zero when the controller was given the list.
    size_t g_stale_at_handover = 0;

    size_t bytes_other_than(uint8_t value)
    {
        size_t n = 0;
        for (size_t i = 0; i < MASTERED; i++)
        {
            if (g_raw[i] != value)
            {
                n++;
            }
        }
        return n;
    }
}

uint32_t mmio_read(uintptr_t addr, uint32_t)
{
    return g_regs[addr - REGS];
}

void mmio_write(uintptr_t addr, uint32_t, uint32_t value)
{
    uintptr_t const at = addr - REGS;
    if (at == reg::USBCMD and (value & reg::USBCMD_RST) != 0u)
    {
        g_resets++;
        g_touched_at_reset = bytes_other_than(LEFT);
        // The controller's own last writes, landed by the time it is reset.
        memset(g_raw, LEFT, MASTERED);
        g_regs.clear();
        return;
    }
    if (at == reg::ENDPTLISTADDR)
    {
        g_handed++;
        g_stale_at_handover = bytes_other_than(0u);
    }
    if (at == reg::ENDPTFLUSH)
    {
        return; // done at once
    }
    g_regs[at] = value;
}

extern "C"
{
    int kos_periph_enable(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        return 0;
    }

    int kos_notify(kos_cap_t)
    {
        return 0;
    }

    int kos_notify_bind(kos_cap_t)
    {
        return 0;
    }

    int kos_notify_wait(uint32_t, kos_monotonic_t, uint32_t*)
    {
        return -KOS_EBADF;
    }

    int kos_irq_ack(kos_cap_t)
    {
        return 0;
    }

    int kos_reply_recv(kos_reply_t, void*, uintptr_t, struct kos_reply_recv_opts*)
    {
        return -KOS_EBADF;
    }
}

size_t kickos::banner_identity(char* out, size_t)
{
    out[0] = 'k';
    return 1u;
}

TEST(RtUsbBlock, a_restart_zeroes_the_descriptors_once_the_controller_is_reset_and_not_before)
{
    memset(g_raw, LEFT, sizeof(g_raw));
    struct kos_driver_instance instance = {};
    instance.window = PLACE;
    ASSERT_EQ(block_init(g_raw, &instance), 0);
    Block* const blk = reinterpret_cast<Block*>(g_raw);
    EXPECT_EQ(blk->stage, static_cast<uint32_t>(STAGE_NONE));
    EXPECT_EQ(blk->stalls, 0u);
    EXPECT_EQ(blk->probe_id, 0u);

    RtUsb dev;
    dev.blk = blk;
    dev.window = blk->window;
    dev.regs = REGS;
    usb::Cdc<RtUsb> cdc(dev, &blk->sh);
    ASSERT_EQ(cdc.bring_up(), 0);
    EXPECT_EQ(g_resets, 1u);
    EXPECT_EQ(g_touched_at_reset, 0u) << "bytes written under a running controller";
    EXPECT_EQ(g_handed, 1u);
    EXPECT_EQ(g_stale_at_handover, 0u) << "bytes the last driver left in the list";
}
