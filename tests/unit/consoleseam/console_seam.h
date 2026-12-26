// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The mock console transport: a counted interrupt mask with a gap hook, a mock TX edge, and
// a drain ISR that runs ONLY while the mask is open. A producer that never opens the mask can
// therefore never be drained, which is what makes the masked-push metric separate a
// bit-banged transmission from a ring enqueue.
//
// And what kernel/init/console.cc and console_tx.cc leave undefined over that transport. The
// ownership state, the writer count and the held store are the REAL ones, so the handover
// protocol runs as it ships; the knobs below are what the rest answers.

#ifndef KICKOS_TESTS_UNIT_CONSOLESEAM_CONSOLE_SEAM_H
#define KICKOS_TESTS_UNIT_CONSOLESEAM_CONSOLE_SEAM_H

#include <stddef.h>
#include <stdint.h>

#include <string>

namespace kickos
{
    struct Thread;
}

namespace ringleaves
{
    // What arch_in_isr answers (ring_leaves.cc).
    extern bool g_in_isr;
}

namespace consoleseam
{
    // Bytes the mock TX edge accepted, in wire order, over every transport.
    std::string const& wire();

    // Of those, the ones pushed after note_commit(): a byte here landed on a UART a
    // userspace driver already owns.
    uint32_t pushes_after_commit();

    // The largest number of bytes pushed inside ONE contiguous masked span. With IRQs off,
    // every push costs a byte time at the line rate.
    uint32_t max_masked_pushes();
    // Forgets the spans so far, the reclaim's own lines included.
    void reset_masked_pushes();

    // Times the mask fell to zero while a producer was running (the drain windows).
    uint32_t gap_count();

    // Attach the mock to a ring of `ring_size` bytes and clear every counter. A negative
    // `irq_line` is a backend with no TX interrupt: no drain ISR, its producers drain it.
    void reset(uint32_t ring_size, int irq_line = 3);

    // The block the ring sits at the start of, STORAGE_SIZE bytes.
    constexpr uint32_t STORAGE_SIZE = 4096u;
    char* storage();

    // Nonzero from the mock's slot_free(). Zero models a wedged TX channel.
    void set_slot_free(int free);

    // Bytes the mock TX edge will take inside ONE drain window, 0 for unlimited. Scoped to the
    // drain ISR, so the prime, flush and synchronous paths are never stalled by it.
    void set_gap_budget(uint32_t bytes);

    // Whether the drain ISR may run in a mask gap. False models a handler the NVIC can no
    // longer reach, which is what irq_detach plus the line mask leaves behind.
    void set_isr_runs_in_gap(bool runs);

    // The mock peripheral's TX-interrupt enable, as the last irq_enable/irq_disable left
    // it. An enqueue that runs after console_tx_deinit turns it back on, latching a pend
    // on a line the NVIC has already masked.
    bool tx_irq_enabled();

    // Run `fn` once, in the `ordinal`th mask gap counted since reset().
    void run_in_gap(uint32_t ordinal, void (*fn)(void));

    // Run `fn` once, at the next mask entry, before it masks.
    void run_at_mask(void (*fn)(void));

    // What the mock's TX-interrupt enable reads from now on, as a device reprogrammed under the
    // ring leaves it.
    void set_tx_irq_enabled(bool on);

    // Whether that seated function ran.
    bool seat_fired();

    // Run `fn` once, right after the `ordinal`th byte arch_console_write_sync pushes, counted
    // since reset(): a fault taken in the polled writer.
    void run_in_sync_write(uint32_t ordinal, void (*fn)(void));

    // arch_console_write_sync calls since reset().
    uint32_t sync_calls();

    // Called at the instant USER_OWNED is flipped.
    void note_commit();

    // A console driver create's console sequence in its two halves: the lock-held one, which
    // also takes the drain ISR off its line, and the tail, run once no counted writer is left.
    void publish_begin();
    void publish_end();

    // cap_console_deliver calls, each one a record handed on for a receiver to take.
    extern uint32_t g_deliveries;
    // What sched::current() answers: the thread a record is printed by.
    extern kickos::Thread* g_current;
    // What dev_window_free answers for the console's reclaim window.
    extern bool g_window_free;
    // What task_serves_console answers.
    extern bool g_serves_console;
    // What task_declares_console answers.
    extern bool g_declares_console;
    // arch_console_reclaim calls, and console_wake calls.
    extern uint32_t g_reclaims;
    extern uint32_t g_wakes;
    // Run once by the next arch_console_flush_sync, the first step of a reclaim: what another
    // core does while this one reclaims.
    extern void (*g_flush_hook)(void);
    // Run once by the next console_room_wait, which then answers that room came; with none it
    // answers -KOS_ECANCELED.
    extern void (*g_room_hook)(void);
}

#endif
