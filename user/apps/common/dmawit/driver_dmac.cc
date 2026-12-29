// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The CV1800B's DMA controller, killed with a copy under way: `arm` has channel 1 copy the first half of its
// DMA memory over the second, and start again by itself for ever. `look` reads its DMA memory alone. Both stop the channel
// before they ask for that memory. Registers and modes: CV1800B/CV1801B preliminary datasheet, 3.6. Its clock
// runs and its reset is released from the chip's own reset on (3.1, 3.2).

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

#include "report.h"

namespace
{
    constexpr uint32_t REG_CFG = 0x010u / 4u;
    constexpr uint32_t REG_CH_EN = 0x018u / 4u;
    constexpr uint32_t REG_CH1_SAR = 0x100u / 4u;
    constexpr uint32_t REG_CH1_DAR = 0x108u / 4u;
    constexpr uint32_t REG_CH1_BLOCK_TS = 0x110u / 4u;
    constexpr uint32_t REG_CH1_CTL = 0x118u / 4u;
    constexpr uint32_t REG_CH1_CFG = 0x120u / 4u;

    constexpr uint32_t CFG_DMAC_EN = 1u << 0;
    constexpr uint32_t CH1_EN = 1u << 0;
    constexpr uint32_t CH1_EN_WE = 1u << 8;
    constexpr uint32_t CTL_WORDS = (2u << 8) | (2u << 11); // both widths 32 bits
    constexpr uint32_t CFG_RELOAD = (1u << 0) | (1u << 2); // source and destination, block after block

    constexpr std::chrono::milliseconds SETTLE{100};
    constexpr uint32_t FIRST = 0x5AFE0001u;
    constexpr uint32_t SECOND = 0xC0DE0002u;

    bool stop(volatile uint32_t* r)
    {
        r[REG_CH_EN] = CH1_EN_WE;
        kos_monotonic_t const until = kos::after(SETTLE);
        while ((r[REG_CH_EN] & CH1_EN) != 0u)
        {
            if (kos_monotonic_now().ns >= until.ns)
            {
                return false;
            }
        }
        return true;
    }

    void address(volatile uint32_t* r, uint32_t reg, uint64_t at)
    {
        r[reg] = static_cast<uint32_t>(at);
        r[reg + 1u] = static_cast<uint32_t>(at >> 32);
    }

    void fill(volatile uint32_t* at, uint32_t words, uint32_t value)
    {
        for (uint32_t i = 0; i < words; i++)
        {
            at[i] = value;
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }

    // Whether the device brings `value` to every word of `data`.
    bool arrives(volatile uint32_t const* data, uint32_t words, uint32_t value)
    {
        kos_monotonic_t const until = kos::after(SETTLE);
        while (kos_monotonic_now().ns < until.ns)
        {
            uint32_t same = 0;
            while (same < words and data[same] == value)
            {
                same++;
            }
            if (same == words)
            {
                return true;
            }
        }
        return false;
    }

    int run(dmawit::Report* report, bool arm)
    {
        kos_window w = {};
        int rc = kos_window_get(dmawit::DEVICE_PLACE, &w);
        if (rc != 0)
        {
            return rc;
        }
        volatile uint32_t* const r = reinterpret_cast<volatile uint32_t*>(w.base);
        report->late = r[REG_CH_EN] & CH1_EN;
        if (not stop(r))
        {
            return -KOS_EIO;
        }

        kos_dma_block block = {};
        rc = kos_dma_get(dmawit::DEVICE_PLACE, 2u * sizeof(uint32_t), &block);
        if (rc != 0)
        {
            return rc;
        }
        report->device = block.device;
        report->size = block.size;
        for (size_t i = 0; i < block.size / sizeof(uint32_t); i++)
        {
            if (static_cast<volatile uint32_t const*>(block.at)[i] != 0u)
            {
                report->dirty = report->dirty + 1u;
            }
        }
        if (not arm)
        {
            // For the next task to find cleared.
            for (size_t i = 0; i < block.size; i++)
            {
                static_cast<volatile uint8_t*>(block.at)[i] = 0xA5u;
            }
            return 0;
        }

        volatile uint32_t* const from = static_cast<volatile uint32_t*>(block.at);
        uint32_t const words = static_cast<uint32_t>(block.size / 2u / sizeof(uint32_t));
        volatile uint32_t const* const to = from + words;
        fill(from, words, FIRST);
        r[REG_CFG] = CFG_DMAC_EN;
        address(r, REG_CH1_SAR, block.device);
        address(r, REG_CH1_DAR, block.device + block.size / 2u);
        r[REG_CH1_BLOCK_TS] = words - 1u;
        r[REG_CH1_CTL] = CTL_WORDS;
        r[REG_CH1_CTL + 1u] = 0u;
        r[REG_CH1_CFG] = CFG_RELOAD;
        r[REG_CH1_CFG + 1u] = 0u; // memory to memory
        report->asked_ns = kos_monotonic_now().ns;
        r[REG_CH_EN] = CH1_EN_WE | CH1_EN;
        if (not arrives(to, words, FIRST))
        {
            return -KOS_ETIMEDOUT;
        }
        // Through a cache, this task would write a value the device does not see, or read the one before.
        fill(from, words, SECOND);
        if (not arrives(to, words, SECOND))
        {
            return -KOS_EIO;
        }
        return 0;
    }
}

int main(int argc, char** argv)
{
    kos_window w = {};
    if (kos_window_get(dmawit::DEVICE_PLACE + 1u, &w) != 0)
    {
        return 2;
    }
    dmawit::Report* const report = dmawit::report_of(reinterpret_cast<void*>(w.base));
    report->rc = run(report, argc > 1 and argv[1][0] == 'a');
    dmawit::finish(report);
    while (true)
    {
        kos::sleep_for(std::chrono::seconds{60});
    }
}
