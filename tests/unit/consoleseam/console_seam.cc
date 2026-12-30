// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "console_seam.h"

#include <kickos/arch/arch.h>
#include <kickos/console_tx.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>


namespace
{
    int g_mask_depth = 0;
    uint32_t g_cur_masked = 0;
    uint32_t g_max_masked = 0;
    uint32_t g_gaps = 0;
    uint32_t g_seat_gap = 0;
    uint32_t g_pushes_after_commit = 0;
    int g_slot_free = 1;
    uint32_t g_gap_budget = 0;
    uint32_t g_gap_left = 0;
    bool g_in_isr = false;
    bool g_committed = false;
    bool g_isr_runs = true;
    bool g_tx_irq_on = false;
    bool g_in_gap = false;
    bool g_seat_fired = false;
    void (*g_seat_fn)(void) = nullptr;
    void (*g_mask_fn)(void) = nullptr;
    uint32_t g_sync_pushes = 0;
    uint32_t g_sync_seat = 0;
    void (*g_sync_fn)(void) = nullptr;
    uint32_t g_sync_calls = 0;
    std::string g_wire;
    char g_storage[consoleseam::STORAGE_SIZE];

    int mock_slot_free(void)
    {
        if (g_in_isr and g_gap_budget != 0 and g_gap_left == 0)
        {
            return 0;
        }
        return g_slot_free;
    }

    void mock_push(uint8_t b)
    {
        if (g_in_isr and g_gap_left != 0)
        {
            g_gap_left--;
        }
        if (g_mask_depth > 0)
        {
            g_cur_masked++;
            if (g_cur_masked > g_max_masked)
            {
                g_max_masked = g_cur_masked;
            }
        }
        if (g_committed)
        {
            g_pushes_after_commit++;
        }
        g_wire.push_back(static_cast<char>(b));
    }

    void mock_irq_enable(void)
    {
        g_tx_irq_on = true;
    }

    void mock_irq_disable(void)
    {
        g_tx_irq_on = false;
    }

    console_tx_backend const g_backend = {mock_slot_free, mock_push, mock_irq_enable,
                                          mock_irq_disable, nullptr};

    // The mask just fell to zero: this is where a real TX-empty ISR would land.
    void on_gap(void)
    {
        if (g_in_gap)
        {
            return; // a function seated here masks again; it must not recurse into the drain
        }
        g_in_gap = true;
        g_gaps++;
        void (*seated)(void) = nullptr;
        if (g_seat_fn != nullptr and g_gaps == g_seat_gap)
        {
            seated = g_seat_fn;
            g_seat_fn = nullptr;
            g_seat_fired = true;
        }
        if (g_isr_runs and g_tx_irq_on)
        {
            g_gap_left = g_gap_budget;
            g_in_isr = true;
            console_tx_isr();
            g_in_isr = false;
        }
        if (seated != nullptr)
        {
            seated();
        }
        g_in_gap = false;
    }
}

namespace consoleseam
{
    uint32_t g_deliveries = 0;
    kickos::Thread* g_current = nullptr;
    bool g_window_free = true;
    bool g_serves_console = false;
    bool g_declares_console = false;
    uint32_t g_reclaims = 0;
    uint32_t g_wakes = 0;
    void (*g_flush_hook)(void) = nullptr;
    void (*g_room_hook)(void) = nullptr;

    std::string const& wire()
    {
        return g_wire;
    }

    uint32_t pushes_after_commit()
    {
        return g_pushes_after_commit;
    }

    uint32_t max_masked_pushes()
    {
        return g_max_masked;
    }

    void reset_masked_pushes()
    {
        g_max_masked = 0;
    }

    uint32_t gap_count()
    {
        return g_gaps;
    }

    void reset(uint32_t ring_size, int irq_line)
    {
        g_mask_depth = 0;
        g_cur_masked = 0;
        g_max_masked = 0;
        g_gaps = 0;
        g_seat_gap = 0;
        g_pushes_after_commit = 0;
        g_slot_free = 1;
        g_gap_budget = 0;
        g_gap_left = 0;
        g_in_isr = false;
        g_committed = false;
        g_isr_runs = (irq_line >= 0);
        g_tx_irq_on = false;
        g_in_gap = false;
        g_seat_fired = false;
        g_seat_fn = nullptr;
        g_mask_fn = nullptr;
        g_sync_pushes = 0;
        g_sync_seat = 0;
        g_sync_fn = nullptr;
        g_sync_calls = 0;
        g_wire.clear();
        console_tx_init(&g_backend, g_storage, ring_size, irq_line);
    }

    char* storage()
    {
        return g_storage;
    }

    void set_slot_free(int free)
    {
        g_slot_free = free;
    }

    void set_gap_budget(uint32_t bytes)
    {
        g_gap_budget = bytes;
    }

    void set_isr_runs_in_gap(bool runs)
    {
        g_isr_runs = runs;
    }

    bool tx_irq_enabled()
    {
        return g_tx_irq_on;
    }

    void run_in_gap(uint32_t ordinal, void (*fn)(void))
    {
        g_seat_gap = ordinal;
        g_seat_fn = fn;
        g_seat_fired = false;
    }

    bool seat_fired()
    {
        return g_seat_fired;
    }

    void run_at_mask(void (*fn)(void))
    {
        g_mask_fn = fn;
    }

    void set_tx_irq_enabled(bool on)
    {
        g_tx_irq_on = on;
    }

    void note_commit()
    {
        g_committed = true;
    }

    void publish_begin()
    {
        kickos::IrqLock lock;
        console_handover_begin();
        g_isr_runs = false;
    }

    void publish_end()
    {
        console_owner_set_user();
        g_committed = true;
    }

    void run_in_sync_write(uint32_t ordinal, void (*fn)(void))
    {
        g_sync_seat = ordinal;
        g_sync_fn = fn;
    }

    uint32_t sync_calls()
    {
        return g_sync_calls;
    }
}

extern "C"
{
    arch_irq_state_t arch_irq_save(void)
    {
        void (*const fn)(void) = g_mask_fn;
        g_mask_fn = nullptr;
        if (fn != nullptr)
        {
            fn();
        }
        arch_irq_state_t const prior = static_cast<arch_irq_state_t>(g_mask_depth);
        g_mask_depth++;
        return prior;
    }

    void arch_irq_restore(arch_irq_state_t state)
    {
        g_mask_depth = static_cast<int>(state);
        if (g_mask_depth == 0)
        {
            g_cur_masked = 0;
            on_gap();
        }
    }

    // Counted against the masked-push metric whenever the caller holds the mask.
    bool arch_console_write_sync(char const* buf, size_t n)
    {
        g_sync_calls++;
        for (size_t i = 0; i < n; i++)
        {
            mock_push(static_cast<uint8_t>(buf[i]));
            g_sync_pushes++;
            if (g_sync_fn != nullptr and g_sync_pushes == g_sync_seat)
            {
                void (*const fn)(void) = g_sync_fn;
                g_sync_fn = nullptr;
                fn();
            }
        }
        return true;
    }

    void arch_console_flush_sync(void)
    {
        void (*const hook)(void) = consoleseam::g_flush_hook;
        consoleseam::g_flush_hook = nullptr;
        if (hook != nullptr)
        {
            hook();
        }
    }

    void arch_console_reclaim(void)
    {
        consoleseam::g_reclaims = consoleseam::g_reclaims + 1;
    }
}

namespace kickos
{
    bool dev_window_free(uintptr_t, size_t)
    {
        return consoleseam::g_window_free;
    }

    bool task_console_ending(Task const*)
    {
        return false;
    }

    bool task_serves_console(Task const*)
    {
        return consoleseam::g_serves_console;
    }

    bool task_declares_console(Task const*)
    {
        return consoleseam::g_declares_console;
    }

    // No ring to wait on: the write ends.
    int console_room_wait(uint32_t, uint64_t)
    {
        void (*const hook)(void) = consoleseam::g_room_hook;
        consoleseam::g_room_hook = nullptr;
        if (hook == nullptr)
        {
            return -KOS_ECANCELED;
        }
        hook();
        return 0;
    }

    void console_wake(Held, Thread*)
    {
        consoleseam::g_wakes = consoleseam::g_wakes + 1;
    }

    // No receiver is ever parked here: what a record leaves behind is what the held store says.
    void cap_console_deliver(Held)
    {
        consoleseam::g_deliveries = consoleseam::g_deliveries + 1;
    }

    bool cap_check_authority(Thread* t, uint32_t need) { return t->task != nullptr and (t->task->authority & need) == need; }

    namespace sched
    {
        Thread* current()
        {
            return consoleseam::g_current;
        }
    }
}
