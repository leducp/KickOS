// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the amp window and the forced fastpath leave undefined at an own-image node's posture.
// The doorbell only records: the arm is the peer, and plays its side by hand.

#include "amp_hold_seam.h"

#include <stdarg.h>
#include <stdio.h>

#include <kickos/arch/arch.h>
#include <kickos/console_tx.h>
#include <kickos/kernel.h>
#include <kickos/stdout_port.h>

namespace kickos
{
    namespace amphold
    {
        uint32_t g_raises = 0;
        uint32_t g_raise_mask = 0;
        uint32_t g_frame_results = 0;
        void (*g_after_snapshot)() = nullptr;
        uint32_t g_snapshot_hooks = 0;
        std::string g_printed;
        std::string g_kprinted;
        uint32_t g_offers = 0;
        uint32_t g_offers_again = 0;
        bool g_console_full = false;
    }

    void kprintf(char const* fmt, ...)
    {
        char line[128];
        va_list args;
        va_start(args, fmt);
        (void)vsnprintf(line, sizeof(line), fmt, args);
        va_end(args);
        amphold::g_kprinted.append(line);
    }

    int kconsole_isr_record(char const* buf, size_t n, bool again)
    {
        amphold::g_offers++;
        if (again)
        {
            amphold::g_offers_again++;
        }
        if (amphold::g_console_full)
        {
            return 0;
        }
        amphold::g_printed.append(buf, n);
        return static_cast<int>(n);
    }

    void amp_hold_after_snapshot()
    {
        amphold::g_snapshot_hooks++;
        if (amphold::g_after_snapshot != nullptr)
        {
            amphold::g_after_snapshot();
        }
    }
}

extern "C"
{
    // The composition's `stdout: /amp/3`, the port the peer serves.
    unsigned char const kickos_stdout_port = 3u;

    void arch_ipi_send(uint32_t cores)
    {
        kickos::amphold::g_raises++;
        kickos::amphold::g_raise_mask |= cores;
    }

    uint32_t console_tx_line_needed(char const*, size_t n, int)
    {
        return static_cast<uint32_t>(n);
    }

    // One thread of execution: the pairing this orders has no second side here.
    void arch_ipi_fence(void)
    {
    }

    void arch_ctx_set_syscall_result(struct arch_context*, uint32_t)
    {
        kickos::amphold::g_frame_results++;
    }
}
