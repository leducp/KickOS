// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/arch/arch.h>

#include <kickos/arch/clk_q32.h>
#include <kickos/arch/host.h>
#include <kickos/console_tx.h>
#include <kickos/instance_local.h>
#include <kickos/sys/atomic.h>

#include <fatal_status.ld.h>

#include <kickos/chip_limits.h>

#include "chip_layout.h"
#include "ram_arena.h"
#include "irq.h"
#include "sim_fs_base.h"
#include "sim_mpu.h"

#include <new>

#include <ucontext.h>
#include <signal.h>
#include <stdio.h>
#include <errno.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>

#include <kickos/sys/abi.h> // KOS_SYS_WINDOW_GET, kos_window
#include <kickos/sys/errno.h>

#include <kickos/trace/record.h>
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
#include <kickos/rtt.h>
#endif

static_assert(KICKOS_TRACE_ARCH == kickos::trace::ARCH_SIM,
              "KICKOS_TRACE_ARCH does not match ArchId::ARCH_SIM for sim");

namespace kickos
{
    void kprintf(char const* fmt, ...) __attribute__((format(printf, 1, 2)));
    void kpanic(char const* msg) __attribute__((noreturn));
}
extern "C" void kpanic_enter(void);
extern "C" void kfault_terminate(void);
extern "C" void kickos_terminal_outcome_apply(void);
extern "C" void (*kickos_image_thread_return)(void);

// The running thread's kernel stack block, which entry.S moves a program's call onto.
extern "C" uintptr_t kickos_sim_kstack_base;
extern "C" uintptr_t kickos_sim_kstack_top;
uintptr_t kickos_sim_kstack_base = 0;
uintptr_t kickos_sim_kstack_top = 0;
extern "C" void kickos_sim_enter_user(void (*entry)(void*), void* arg, uintptr_t top,
                                      void (*back)(void)) __attribute__((noreturn));

namespace
{
    using kickos::Atomic;
    using kickos::Order;

    // --- Internal context layout over the opaque arch_context storage ----------
    struct SimContext
    {
        ucontext_t uc;
        void (*entry)(void*);
        void* arg;
        Atomic<int, Order::RELAXED> raised; // >0 while mid-syscall (read from signal-driven switch)
        bool privileged;
        // What it runs the kernel on, uc's stack: its kernel stack block, idle's own stack.
        uintptr_t kstack_base;
        uintptr_t kstack_top;
        // An unprivileged thread's own stack top, thread pointer and the exit its entry returns to.
        uintptr_t user_top;
        uintptr_t thread_pointer;
        void (*user_return)(void);
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
        uint16_t tid; // owning thread's trace id (arch_trace_stamp_id)
#endif
    };
    static_assert(sizeof(SimContext) <= ARCH_CONTEXT_SIZE,
                  "SimContext exceeds ARCH_CONTEXT_SIZE; grow arch/sim context.h");

    inline SimContext* sc(struct arch_context* c)
    {
        return reinterpret_cast<SimContext*>(c->opaque);
    }

    // The PC's C library keeps its own per-thread state at the FS base, and a program its thread's.
    uintptr_t g_host_thread_pointer = 0;
    bool g_fs_base_instructions = false;

    inline void thread_pointer_set(uintptr_t tp)
    {
        kickos::sim::fs_base_set(g_fs_base_instructions, tp);
    }

    // First in every signal handler and in every call a program makes: the simulator runs under the
    // PC's thread pointer, and what it interrupted resumes under its own.
    class HostSide
    {
    public:
        HostSide()
            : was_(kickos::sim::fs_base_get(g_fs_base_instructions))
        {
            if (was_ != g_host_thread_pointer)
            {
                thread_pointer_set(g_host_thread_pointer);
            }
        }
        ~HostSide()
        {
            if (was_ != g_host_thread_pointer)
            {
                thread_pointer_set(was_);
            }
        }
        HostSide(HostSide const&) = delete;
        HostSide& operator=(HostSide const&) = delete;

    private:
        uintptr_t was_;
    };

    // getcontext() is returns-twice, so values live across it in the function that calls
    // it are -Wclobbered: fatal above -O0, and it fires or not depending on instrumentation
    // (plain -Os is clean, -Os plus UBSan is not). noinline is load-bearing: it keeps the
    // call out of arch_context_init, whose stack parameters are live across it.
    __attribute__((noinline)) void context_capture(ucontext_t* uc)
    {
        getcontext(uc);
    }

    // The loopback UARTs' lines, and the time their transmit FIFO takes to empty (uart_sim.cc, LOAD_NS).
    constexpr int UART_LINE[] = {kickos::sim::irq::UART1_IRQ, kickos::sim::irq::UART2_IRQ};
    constexpr size_t UART_COUNT = sizeof(UART_LINE) / sizeof(UART_LINE[0]);
    constexpr long UART_LOAD_NS = 1000000;

    // Longest line held before it is emitted unterminated. A cap, not a limit on output:
    // a longer line is simply split across two writes.
    enum { SIM_OUT_LINE_MAX = 240 };

    struct SimInstance
    {
        // --- running-context tracking + deferred-switch state ---
        SimContext* current = nullptr;
        Atomic<sig_atomic_t, Order::RELAXED> isr_depth = 0;

        // --- signal set covering all "interrupt" sources (crit-section mask) ---
        sigset_t irq_signals;

        // --- tickless one-shot timer ---
        timer_t timer;
        bool timer_created = false;

        // --- MPU: page-granular user-RAM arena governed by the emulation ---
        long pagesize = 0;
        unsigned char* arena = nullptr;
        size_t arena_size = 0;
        kickos::RamArena arena_state;
        // SIM_PVREG_SPAN bytes outside the arena. Null: the host refused the mapping, so no
        // DEV window is encodable and the privileged-write seam declines.
        unsigned char* pvreg = nullptr;

        // The running thread's resting region set, so the syscall raise lowers back
        // to exactly it: its task's regions and its own stack, valid only while
        // that thread runs.
        struct arch_mpu_region const* applied = nullptr;
        size_t applied_n = 0;
        struct arch_mpu_slot const* applied_stack = nullptr;
        // False only while the arena stands at `applied`.
        bool arena_open = true;

        // --- emulated device IRQ hand-off (async-signal to ISR) ---
        // Bit L set: line L is raised and unmasked, for the SIGUSR1 sent with it to deliver.
        Atomic<sig_atomic_t, Order::RELAXED> irq_raised = 0;
        // Bit L set: line L masked, a raise latches in irq_pending. Every line starts masked.
        Atomic<sig_atomic_t, Order::RELAXED> irq_masked = static_cast<sig_atomic_t>(0xFFFFFFFFu);
        // Bit L set: a raise landed on line L while masked, one deep, redelivered at unmask.
        Atomic<sig_atomic_t, Order::RELAXED> irq_pending = 0;

        // --- the loopback UARTs: each one's interrupt comes one load after its driver starts one ---
        timer_t uart_timer[UART_COUNT] = {};

        // --- emulated buffered-console TX-empty interrupt source ---
        // tx_enabled is the peripheral-level enable, tx_asserted the level line. tx_budget is a
        // synthetic per-delivery slot budget: without it the ring would drain in one shot and
        // never fill or wrap. It bites only inside the drain ISR.
        Atomic<sig_atomic_t, Order::RELAXED> tx_enabled = 0;
        Atomic<sig_atomic_t, Order::RELAXED> tx_asserted = 0;
        Atomic<sig_atomic_t, Order::RELAXED> in_tx_isr = 0;
        int tx_budget = 0;

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
        // The physically-outgoing tid is armed before each swap; whichever context resumes
        // consumes it and emits the SWITCH record.
        Atomic<sig_atomic_t, Order::RELAXED> switch_pending = 0;
        uint16_t switch_from = 0xFFFF;
#endif

        // Beside other boards, whose processes share this standard output, a line is held here and
        // emitted in one write or it comes out shredded.
        char out_line[SIM_OUT_LINE_MAX];
        unsigned out_len = 0;
    };

    // All-constant init keeps this in BSS. Signal handlers read it, so the selector must
    // stay async-signal-safe.
    kickos::InstanceLocal<SimInstance> g_sim;
    SimInstance& sim()
    {
        return g_sim.get();
    }

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    // `from_tid` is the context being swapped AWAY from (the physically-outgoing side).
    void trace_switch_arm(uint16_t from_tid)
    {
        sim().switch_from = from_tid;
        sim().switch_pending = 1;
    }
    // Owed after every context resume, a new thread's first run included.
    void trace_emit_switch_in()
    {
        if (sim().switch_pending == 0)
        {
            return;
        }
        sim().switch_pending = 0;
        uint16_t from = sim().switch_from;
        uint16_t to = static_cast<uint16_t>(kickos::trace::TRACE_NO_THREAD);
        if (sim().current != nullptr)
        {
            to = sim().current->tid;
        }
        kickos_trace_switch_done(from, to);
    }
#endif

    // --- Fake write-PV-only register block (arch_periph_reg_write's sim backend) ---
    // Everywhere but in a task's own loads and stores its address is the chip file's, SIM_PVREG_BASE: in
    // the grants, in the kernel and in this file's seams. The host maps it where it likes,
    // and kos_window_get answers a task that address, as on a board that translates.
    // Every host page size in practice (4/16/64 KiB) divides it, so mprotect can describe it.
    constexpr size_t SIM_PVREG_WINDOW = 0x10000u;
    // An allowlist entry sits OUTSIDE the first window with host pages still behind it, so a
    // store there is refused by the kernel's containment check, never faulted on. The third
    // window is the console's registers: a published console's task alone may hold it, which
    // leaves the first two to every other task. The two after it are the loopback UARTs'.
    constexpr size_t SIM_PVREG_CONSOLE = 2u * SIM_PVREG_WINDOW;
    constexpr size_t SIM_PVREG_SPAN = 5u * SIM_PVREG_WINDOW;
    constexpr uintptr_t SIM_PVREG_BASE = KICKOS_LAYOUT_CONSOLE_BASE - SIM_PVREG_CONSOLE;
    static_assert(SIM_PVREG_BASE + SIM_PVREG_SPAN == KICKOS_LAYOUT_UART2_BASE + KICKOS_LAYOUT_UART2_SIZE,
                  "the chip file places its devices in the block");

    struct SimPrivWriteReg
    {
        uintptr_t offset; // from the block's base
        uint32_t mask;    // the only bits this entry may set
    };

    // Withholds whole bytes at both ends of the word: widening the column shows up as a store
    // that lands.
    constexpr uint32_t PVREG_MASKED_GRANT = 0x0000C3FFu;
    // Written through the seam only by a holder of a window wider than SIM_PVREG_WINDOW,
    // which this backend never admits.
    constexpr uint32_t PVREG_BEYOND_GRANT = 0x00000001u;

    constexpr SimPrivWriteReg SIM_PRIV_WRITE_REGS[] = {
        { 0x010u, PVREG_MASKED_GRANT },
        { SIM_PVREG_WINDOW, PVREG_BEYOND_GRANT },
    };

    // An entry outside the mapping would fault inside the privileged store and end the system.
    static_assert(SIM_PRIV_WRITE_REGS[0].offset + sizeof(uint32_t) <= SIM_PVREG_SPAN
                      and SIM_PRIV_WRITE_REGS[1].offset + sizeof(uint32_t) <= SIM_PVREG_SPAN,
                  "a sim allowlist entry lies outside the mapped fake register block");
    static_assert(SIM_PRIV_WRITE_REGS[1].offset >= SIM_PVREG_WINDOW,
                  "the containment entry must sit beyond the grantable window");

    void arena_lower_to_applied();

    // The stack the running context takes its signals on: a program's thread changes to its kernel
    // stack block, and the kernel, on it already, stays where it is. The host refuses the change
    // while the caller runs on the stack in force, so this runs once a swap has landed, with the
    // IRQ signals still blocked.
    void kstack_seat()
    {
        SimContext const* const c = sim().current;
        kickos_sim_kstack_base = c->kstack_base;
        kickos_sim_kstack_top = c->kstack_top;
        stack_t ss{};
        ss.ss_sp = reinterpret_cast<void*>(c->kstack_base);
        ss.ss_size = c->kstack_top - c->kstack_base;
        if (sigaltstack(&ss, nullptr) != 0)
        {
            kickos::kpanic("sim: the host refused a signal stack");
        }
    }

    // Once the incoming thread's memory is in force, or its slice pays for the host calls. Masked.
    void switch_landed()
    {
        auto const at = reinterpret_cast<uintptr_t>(sim().current) - offsetof(struct arch_context, opaque);
        kickos_switch_landed(reinterpret_cast<struct arch_context const*>(at));
    }

    // makecontext takes ints, so the context pointer travels as two.
    void trampoline(unsigned hi, unsigned lo)
    {
        uintptr_t p = (static_cast<uintptr_t>(hi) << 32) | static_cast<uintptr_t>(lo);
        SimContext* c = reinterpret_cast<SimContext*>(p);
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
        // A new thread's first run resumes here, not after a swapcontext.
        trace_emit_switch_in();
#endif
        kstack_seat();
        // arch_context_init blocked the IRQ signals; this is the matching unblock, and
        // it must precede the arena transition below, whose arch_irq_restore is exact
        // and would otherwise re-block them for this thread's whole life.
        sigprocmask(SIG_UNBLOCK, &sim().irq_signals, nullptr);
        // arch_mpu_apply at the starting switch left the arena raised: lower to this thread's
        // resting posture here, masked so no ISR reprograms the arena mid-way.
        {
            arch_irq_state_t s = arch_irq_save();
            arena_lower_to_applied();
            switch_landed();
            arch_irq_restore(s);
        }
        if (c->privileged)
        {
            c->entry(c->arg);
            kickos_thread_return();
        }
        thread_pointer_set(c->thread_pointer);
        kickos_sim_enter_user(c->entry, c->arg, c->user_top, c->user_return);
    }

    // Whole arena accessible, for kernel code.
    void arena_raise_all()
    {
        if (sim().pvreg != nullptr)
        {
            mprotect(sim().pvreg, SIM_PVREG_SPAN, PROT_READ | PROT_WRITE);
        }
        if (sim().arena != nullptr)
        {
            mprotect(sim().arena, sim().arena_size, PROT_READ | PROT_WRITE);
            sim().arena_open = true;
        }
    }
    // Fail closed: a hostile grant must never mprotect host memory or de-execute code.
    bool arena_region_valid(uintptr_t base, size_t size)
    {
        uintptr_t const astart = reinterpret_cast<uintptr_t>(sim().arena);
        size_t const pg = static_cast<size_t>(sim().pagesize);
        if (size == 0 or size > sim().arena_size)
        {
            return false;
        }
        if (base < astart or base - astart > sim().arena_size - size)
        {
            return false;
        }
        return (base - astart) % pg == 0 and size % pg == 0;
    }
    // One window of the fake register block exactly, never a sub-range nor two at once: the
    // allowlist entry at SIM_PVREG_WINDOW is refused by containment only while no wider window
    // is grantable.
    bool pvreg_window(uintptr_t base, size_t size)
    {
        if (sim().pvreg == nullptr or sim().pagesize <= 0
            or SIM_PVREG_WINDOW % static_cast<size_t>(sim().pagesize) != 0)
        {
            return false;
        }
        return base >= SIM_PVREG_BASE and base - SIM_PVREG_BASE < SIM_PVREG_SPAN
               and (base - SIM_PVREG_BASE) % SIM_PVREG_WINDOW == 0 and size == SIM_PVREG_WINDOW;
    }
    // Where the host has the region (base, size): the arena's own address, or its window's mapping.
    uintptr_t host_address(uintptr_t base, size_t size)
    {
        if (not pvreg_window(base, size))
        {
            return base;
        }
        return reinterpret_cast<uintptr_t>(sim().pvreg) + (base - SIM_PVREG_BASE);
    }
    bool region_enforced(uintptr_t base, size_t size)
    {
        return arena_region_valid(base, size) or pvreg_window(base, size);
    }
    // Never transiently unmaps a granted region: idle runs on its own arena-resident
    // stack, which would fault on the next push. PROT_NONE only the gaps, then set each region.
    void arena_lower_to_applied()
    {
        if (sim().arena == nullptr)
        {
            return;
        }
        uintptr_t const astart = reinterpret_cast<uintptr_t>(sim().arena);
        uintptr_t const aend = astart + sim().arena_size;

        struct SortedRegion
        {
            uintptr_t base;
            size_t size;
        };
        // In slot order: the stack, then the task's.
        struct arch_mpu_region held[ARCH_MPU_ENCODED_SLOTS] = {};
        size_t n = 0;
        if (sim().applied_stack != nullptr)
        {
            held[0] = {sim().applied_stack->base, sim().applied_stack->size,
                       ARCH_MPU_R | ARCH_MPU_W};
            n = 1;
        }
        for (size_t i = 0; i < sim().applied_n and n < ARCH_MPU_ENCODED_SLOTS; i++)
        {
            held[n] = sim().applied[i];
            n++;
        }
        SortedRegion sorted[ARCH_MPU_ENCODED_SLOTS];
        size_t m = 0;
        for (size_t i = 0; i < n; i++)
        {
            uintptr_t const b = held[i].base;
            size_t const s = held[i].size;
            if (not arena_region_valid(b, s))
            {
                continue;
            }
            size_t j = m;
            while (j > 0 and sorted[j - 1].base > b)
            {
                sorted[j] = sorted[j - 1];
                j--;
            }
            sorted[j].base = b;
            sorted[j].size = s;
            m++;
        }
        uintptr_t cursor = astart;
        for (size_t i = 0; i < m; i++)
        {
            if (sorted[i].base > cursor)
            {
                mprotect(reinterpret_cast<void*>(cursor), sorted[i].base - cursor, PROT_NONE);
            }
            uintptr_t const rend = sorted[i].base + sorted[i].size;
            if (rend > cursor)
            {
                cursor = rend;
            }
        }
        if (cursor < aend)
        {
            mprotect(reinterpret_cast<void*>(cursor), aend - cursor, PROT_NONE);
        }
        // The block holds no stack, so it closes whole before the windows held reopen.
        if (sim().pvreg != nullptr)
        {
            int prot = PROT_NONE;
            if (sim().current != nullptr and sim().current->privileged)
            {
                prot = PROT_READ | PROT_WRITE;
            }
            mprotect(sim().pvreg, SIM_PVREG_SPAN, prot);
        }
        kickos::sim::protect_in_slot_order(
            held, n, region_enforced,
            [](uintptr_t base, size_t size, int prot) {
                mprotect(reinterpret_cast<void*>(host_address(base, size)), size, prot);
            });
        sim().arena_open = false;
    }

    // A context mid-syscall keeps whole-arena access across a blocking switch back into it.
    void guard_apply_current()
    {
        if (sim().arena != nullptr and sim().current != nullptr
            and sim().current->raised > 0)
        {
            arena_raise_all();
        }
    }

    // isr_frame_leave performs, at depth 0, any context switch deferred during the ISR.
    void isr_frame_enter()
    {
        sim().isr_depth = sim().isr_depth + 1;
    }
    void isr_frame_leave(SimContext* interrupted)
    {
        sim().isr_depth = sim().isr_depth - 1;
        if (sim().isr_depth != 0)
        {
            return;
        }
        if (sim().current != interrupted)
        {
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
            // Several wakes in one ISR collapse to this one swap, so one SWITCH record.
            trace_switch_arm(interrupted->tid);
#endif
            swapcontext(&interrupted->uc, &sim().current->uc);
            kstack_seat();
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
            trace_emit_switch_in();
#endif
        }
        // A context preempted in user code resumes here, under whatever a switch-in during the
        // ISR raised: lower, the IRQ signals still blocked by the handler.
        if (sim().arena_open and sim().current != nullptr and sim().current->raised == 0)
        {
            arena_lower_to_applied();
        }
        // Also where nothing was swapped: an ISR that switched away and back booked a landing.
        if (sim().current != nullptr)
        {
            switch_landed();
        }
    }

    // --- Buffered console TX backend (console_tx.h) ----------------------------
    enum
    {
        TX_LINE = kickos::sim::irq::CONSOLE_TX,
        TX_BUDGET = 8 // bytes drained per ISR delivery
    };

    int sim_tx_slot_free()
    {
        // The synchronous paths must never stall.
        if (sim().in_tx_isr == 0)
        {
            return 1;
        }
        if (sim().tx_budget > 0)
        {
            return 1;
        }
        return 0;
    }

    // This board's number among the several of one run, below 0 for a lone one, whose output takes
    // no tag. Settled before arch_init.
    int g_board = -1;

    // A scheduling signal (no SA_RESTART) can interrupt the write. False where the host refused it.
    bool wire(char const* bytes, size_t n)
    {
        size_t off = 0;
        while (off < n)
        {
            ssize_t const w = write(1, bytes + off, n - off);
            if (w < 0 and errno == EINTR)
            {
                continue;
            }
            if (w <= 0)
            {
                return false;
            }
            off += static_cast<size_t>(w);
        }
        return true;
    }

    // One write keeps a line intact against the other boards. Async-signal-safe: the tag is formed
    // by hand, not by printf.
    void sim_line_flush()
    {
        SimInstance& s = sim();
        if (s.out_len == 0)
        {
            return;
        }
        char digits[12];
        unsigned count = 0;
        unsigned left = static_cast<unsigned>(g_board);
        while (count == 0 or left != 0)
        {
            digits[count++] = static_cast<char>('0' + left % 10u);
            left = left / 10u;
        }
        char buf[sizeof(digits) + 3 + SIM_OUT_LINE_MAX];
        unsigned n = 0;
        buf[n++] = '[';
        while (count != 0)
        {
            buf[n++] = digits[--count];
        }
        buf[n++] = ']';
        buf[n++] = ' ';
        for (unsigned i = 0; i < s.out_len; i++)
        {
            buf[n++] = s.out_line[i];
        }
        // Cleared before the write: a fault inside it must not leave the line for the shutdown
        // flush to emit twice.
        s.out_len = 0;
        (void)wire(buf, n);
    }

    void sim_line_put(char c)
    {
        SimInstance& s = sim();
        s.out_line[s.out_len] = c;
        s.out_len++;
        if (c == '\n' or s.out_len == SIM_OUT_LINE_MAX)
        {
            sim_line_flush();
        }
    }

    // What the board sends: as it comes on a lone board, by tagged lines beside others. A tail with
    // no newline is written by arch_shutdown, which panic and fault reach.
    bool sim_send(char const* bytes, size_t n)
    {
        if (g_board < 0)
        {
            return wire(bytes, n);
        }
        for (size_t i = 0; i < n; i++)
        {
            sim_line_put(bytes[i]);
        }
        return true;
    }

    void sim_tx_push(uint8_t b)
    {
        if (sim().in_tx_isr != 0 and sim().tx_budget > 0)
        {
            sim().tx_budget--;
        }
        char const c = static_cast<char>(b);
        (void)sim_send(&c, 1);
    }

    void sim_tx_irq_enable()
    {
        // Entered under IrqLock with SIGUSR1 blocked: the drain runs in ISR context once the
        // lock releases, never inline in the producer.
        sim().tx_enabled = 1;
        sim().tx_asserted = 1;
        raise(SIGUSR1);
    }

    void sim_tx_irq_disable()
    {
        sim().tx_enabled = 0;
        sim().tx_asserted = 0;
    }

    console_tx_backend const g_sim_tx_backend = {
        sim_tx_slot_free, sim_tx_push, sim_tx_irq_enable, sim_tx_irq_disable,
        &kickos_console_tx_storage};

    // Re-asserts the level line while the IRQ stays enabled; console_tx_isr's irq_disable at an
    // empty ring ends the chain.
    void console_tx_service()
    {
        sim().tx_budget = TX_BUDGET;
        sim().in_tx_isr = 1;
        kickos_isr_irq(TX_LINE);
        sim().in_tx_isr = 0;
        if (sim().tx_enabled != 0)
        {
            sim().tx_asserted = 1;
            raise(SIGUSR1); // pends while SIGUSR1 is blocked in the handler, redelivered on return
        }
    }

    void on_sigalrm(int, siginfo_t*, void*)
    {
        HostSide const host;
        SimContext* interrupted = sim().current;
        isr_frame_enter();
        kickos_isr_timer();
        isr_frame_leave(interrupted);
    }

    void uart_load(int line)
    {
        for (size_t i = 0; i < UART_COUNT; i++)
        {
            if (UART_LINE[i] == line)
            {
                struct itimerspec one_load = {};
                one_load.it_value.tv_nsec = UART_LOAD_NS;
                timer_settime(sim().uart_timer[i], 0, &one_load, nullptr);
            }
        }
    }

    void on_sigusr1(int, siginfo_t* si, void*)
    {
        HostSide const host;
        SimContext* interrupted = sim().current;
        isr_frame_enter();
        if (si->si_code == SI_TIMER)
        {
            (void)arch_irq_inject(si->si_value.sival_int);
        }
        // The emulated TX-empty line shares this signal.
        if (sim().tx_asserted != 0)
        {
            sim().tx_asserted = 0;
            console_tx_service();
        }
        unsigned const raised = static_cast<unsigned>(static_cast<sig_atomic_t>(sim().irq_raised));
        sim().irq_raised = 0;
        for (int line = 0; line < KICKOS_MAX_IRQ; line++)
        {
            if ((raised & (1u << line)) != 0u)
            {
                kickos_isr_irq(line);
            }
        }
        isr_frame_leave(interrupted);
    }

    // The seam is handed the ucontext alone, so the siginfo facts travel here: written just
    // before kickos_fault_kill_thread, read only inside it.
    struct SimFaultInfo
    {
        uintptr_t addr;
        int code;
        bool addr_valid;
        // si_code's meaning is per signal: SEGV_MAPERR and FPE_INTDIV are both 1.
        char const* code_name;
    };
    kickos::InstanceLocal<SimFaultInfo> g_sim_fault = {};

    SimFaultInfo& sim_fault()
    {
        return g_sim_fault.get();
    }

    // Neither return of a fault handler resumes what faulted, so each takes the PC's thread pointer
    // for good.
    void on_sigsegv(int, siginfo_t* si, void* ucontext)
    {
        thread_pointer_set(g_host_thread_pointer);
        uintptr_t addr = reinterpret_cast<uintptr_t>(si->si_addr);
        // Before isr_frame_enter: arch_fault_is_user_thread reads isr_depth to tell a fault in
        // an ISR body from one in the thread it interrupted.
        sim_fault() = {addr, si->si_code, true, "si_code"};
        if (kickos_fault_kill_thread(ucontext))
        {
            return; // sigreturn resumes at kickos_thread_fault_exit
        }
        kickos_fault_report_begin();
        // The console routing must see arch_in_isr() to take the synchronous writer, or the fault
        // line sits in the buffered ring and is lost when this handler exits.
        isr_frame_enter();
        // A garbage context traps on an instruction fetch at 0 and reads like a null store in the
        // shared banner. SI_KERNEL with pc == 0 is the tell, which si_addr alone cannot show.
        uintptr_t pc = 0;
        if (ucontext != nullptr)
        {
            pc = static_cast<uintptr_t>(
                static_cast<ucontext_t*>(ucontext)->uc_mcontext.gregs[REG_RIP]);
        }
        kpanic_enter();
        ::kickos::kprintf("\n[sim] SIGSEGV si_code=%d si_addr=%p pc=%p\n", si->si_code,
                          reinterpret_cast<void*>(addr), reinterpret_cast<void*>(pc));
        // Read and write are not portably distinguishable here; reported as a write.
        kickos_isr_fault(addr, 1);
        // Returning would re-execute the faulting store: halt.
        arch_shutdown(2);
    }

    // Host x86 `ud2` from __builtin_trap. kpanic_enter forces the synchronous writer, so the dump
    // survives an armed console ring.
    void on_sigill(int, siginfo_t* si, void* ucontext)
    {
        thread_pointer_set(g_host_thread_pointer);
        // si_addr is the faulting PC here, not a data address.
        sim_fault() = {0, si->si_code, false, "si_code"};
        if (kickos_fault_kill_thread(ucontext))
        {
            return;
        }
        kickos_fault_report_begin();
        isr_frame_enter();
        kpanic_enter();
        ::kickos::kprintf("\n=== SIM FAULT (illegal instruction) at %p ===\n", si->si_addr);
        kfault_terminate();
    }

    // Host x86 #DE: an integer divide by zero, or a quotient that overflows.
    void on_sigfpe(int, siginfo_t* si, void* ucontext)
    {
        thread_pointer_set(g_host_thread_pointer);
        sim_fault() = {0, si->si_code, false, "SIGFPE si_code"};
        if (kickos_fault_kill_thread(ucontext))
        {
            return;
        }
        kickos_fault_report_begin();
        isr_frame_enter();
        kpanic_enter();
        ::kickos::kprintf("\n=== SIM FAULT (integer divide, si_code=%d) at %p ===\n", si->si_code,
                          si->si_addr);
        kfault_terminate();
    }

    // Only async-signal-safe calls.
    void on_sigterm(int, siginfo_t*, void*)
    {
        thread_pointer_set(g_host_thread_pointer);
        static char const msg[] = "\n[KickOS] halted.\n";
        (void)sim_send(msg, sizeof(msg) - 1);
        _exit(0);
    }

}

// ===========================================================================
extern "C"
{

// Board `index` of a run of several. Before arch_init.
void arch_sim_board(int index)
{
    g_board = index;
}

void arch_init(void)
{
    g_fs_base_instructions = kickos::sim::fs_base_instructions();
    g_host_thread_pointer = kickos::sim::fs_base_get(g_fs_base_instructions);
    sim().pagesize = sysconf(_SC_PAGESIZE);

    // The user-RAM arena the MPU emulation governs. It must fit the whole thread pool at once
    // on top of the domain-data allocs and the probe page.
    sim().arena_size = KICKOS_LAYOUT_ARENA_SIZE;
    sim().arena = static_cast<unsigned char*>(
        mmap(nullptr, sim().arena_size, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (sim().arena == MAP_FAILED)
    {
        sim().arena = nullptr;
        sim().arena_size = 0;
    }
    sim().arena_state = kickos::RamArena{};
    sim().applied_n = 0;

    // The fake register block lies outside the arena: it must not be reachable as a RAM grant.
    // Kept if already mapped: a second arch_init must not drop the block every live DEV grant refers to.
    if (sim().pvreg == nullptr)
    {
        void* const pv = mmap(nullptr, SIM_PVREG_SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (pv != MAP_FAILED)
        {
            sim().pvreg = static_cast<unsigned char*>(pv);
        }
    }

    sigemptyset(&sim().irq_signals);
    sigaddset(&sim().irq_signals, SIGALRM);
    sigaddset(&sim().irq_signals, SIGUSR1);

    struct sigaction sa{};
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sa.sa_mask = sim().irq_signals;

    sa.sa_sigaction = on_sigalrm;
    sigaction(SIGALRM, &sa, nullptr);
    sa.sa_sigaction = on_sigusr1;
    sigaction(SIGUSR1, &sa, nullptr);

    struct sigaction fa{};
    fa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    // A deferred switch out of the fault handler would abandon its report.
    fa.sa_mask = sim().irq_signals;
    fa.sa_sigaction = on_sigsegv;
    sigaction(SIGSEGV, &fa, nullptr);
    fa.sa_sigaction = on_sigill;
    sigaction(SIGILL, &fa, nullptr);
    fa.sa_sigaction = on_sigfpe;
    sigaction(SIGFPE, &fa, nullptr);

    struct sigaction ta{};
    ta.sa_flags = SA_SIGINFO | SA_ONSTACK;
    ta.sa_sigaction = on_sigterm;
    sigaction(SIGINT, &ta, nullptr);
    sigaction(SIGTERM, &ta, nullptr);

    struct sigevent sev{};
    sev.sigev_signo = SIGALRM;
    sev.sigev_notify = SIGEV_SIGNAL;
    bool created = timer_create(CLOCK_MONOTONIC, &sev, &sim().timer) == 0;
    sev.sigev_signo = SIGUSR1;
    for (size_t i = 0; i < UART_COUNT; i++)
    {
        sev.sigev_value.sival_int = UART_LINE[i];
        created = timer_create(CLOCK_MONOTONIC, &sev, &sim().uart_timer[i]) == 0 and created;
    }
    sim().timer_created = created;
}

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
void arch_trace_stamp_id(struct arch_context* ctx, uint16_t id)
{
    sc(ctx)->tid = id;
}
#endif

// The one backend that does not switch stacks (arch.h): KICKOS_PANIC_STACK_SIZE is 0, a reporter
// running on a kernel stack block of 64 KiB.
void kickos_panic_stack_enter(char const* msg, char const* file, unsigned line, uintptr_t top)
{
    (void)top;
    kickos_panic_report(msg, file, line);
}

// The blink fallback would spin forever: the sim must exit so CTest sees the status.
void kfault_terminate(void)
{
    arch_console_flush_sync();
    kickos_terminal_outcome_apply();
    arch_shutdown(KICKOS_FATAL_STATUS);
}

void arch_shutdown(int status)
{
    // Masked to _exit: arch_shutdown holds no lock, so a timer ISR could swap away from root
    // mid-drain and strand the ring, or emit records after the closing SESSION's snapshot.
    (void)arch_irq_save();
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    // Before the console drain: report_counters prints through the buffered ring.
    kickos_trace_final_session();
    kickos_trace_report_counters();
#endif
    // Anything still enqueued is stranded by _exit. Safe because the drain ISR cannot run masked.
    console_tx_flush_sync();
    sim_line_flush();
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    // Path is $KICKOS_TRACE_FILE or a default in the CWD, each of several boards adding its number.
    char const* path = getenv("KICKOS_TRACE_FILE");
    if (path == nullptr)
    {
        path = "kicktrace.bin";
    }
    char own[4096];
    if (g_board >= 0)
    {
        int const n = snprintf(own, sizeof(own), "%s.%d", path, g_board);
        if (n < 0 or static_cast<size_t>(n) >= sizeof(own))
        {
            fputs("[KickOS] KICKOS_TRACE_FILE is too long a path\n", stderr);
            _exit(1);
        }
        path = own;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0)
    {
        char buf[512];
        while (true)
        {
            size_t got = kickos_rtt_ch1_drain(buf, sizeof(buf));
            if (got == 0)
            {
                break;
            }
            size_t off = 0;
            while (off < got)
            {
                ssize_t w = write(fd, buf + off, got - off);
                if (w <= 0)
                {
                    break;
                }
                off += static_cast<size_t>(w);
            }
        }
        close(fd);
    }
#endif
    _exit(status);
}

bool arch_console_write_sync(char const* buf, size_t n)
{
    return sim_send(buf, n);
}

console_tx_backend const* arch_console_tx_backend(int* irq_line)
{
    *irq_line = TX_LINE;
    return &g_sim_tx_backend;
}

// --- Context / switching ---------------------------------------------------
void arch_context_init(struct arch_context* ctx,
                       void (*entry)(void*), void* arg,
                       void* stack_base, size_t stack_size,
                       int privileged)
{
    SimContext* c = sc(ctx);
    // Not memset: SimContext holds atomics.
    new (static_cast<void*>(c)) SimContext{};
    c->privileged = privileged != 0;
    c->kstack_base = reinterpret_cast<uintptr_t>(stack_base);
    c->kstack_top = c->kstack_base + stack_size;
    if (privileged == 0)
    {
        c->user_top = c->kstack_top;
        c->user_return = kickos_image_thread_return;
        c->kstack_top = ctx->kernel_sp;
        c->kstack_base = c->kstack_top - KICKOS_KERNEL_STACK_SIZE;
    }
    context_capture(&c->uc);
    // Not the creating thread's mask, which may be inside a critical section.
    sigemptyset(&c->uc.uc_sigmask);
    // The IRQ signals stay blocked until the trampoline unblocks them, which is the first point
    // at which this thread runs on its own kernel stack.
    //
    // glibc's swapcontext installs the TARGET's sigmask before it loads the target's rsp, and
    // arch_switch publishes sim().current before the swap. With an empty mask here, a SIGALRM
    // in that gap runs on the OUTGOING thread's stack while sim().current already names this
    // one, so isr_frame_leave saves the outgoing frame into THIS context and destroys the
    // makecontext entry.
    sigaddset(&c->uc.uc_sigmask, SIGALRM);
    sigaddset(&c->uc.uc_sigmask, SIGUSR1);
    c->uc.uc_stack.ss_sp = reinterpret_cast<void*>(c->kstack_base);
    c->uc.uc_stack.ss_size = c->kstack_top - c->kstack_base;
    c->uc.uc_link = nullptr;
    c->entry = entry;
    c->arg = arg;

    uintptr_t p = reinterpret_cast<uintptr_t>(c);
    unsigned hi = static_cast<unsigned>(p >> 32);
    unsigned lo = static_cast<unsigned>(p & 0xffffffffu);
    makecontext(&c->uc, reinterpret_cast<void (*)()>(trampoline), 2, hi, lo);
}

void arch_context_tls(struct arch_context* ctx, uintptr_t tp)
{
    sc(ctx)->thread_pointer = tp;
    // The pointer's own address, which the psABI asks for. Then what the PC's libthread_db, which
    // gdb finds a thread_local through, reads as the thread's module table: one of generation 0,
    // older than the process, for which it measures from the thread pointer.
    uintptr_t* const at = reinterpret_cast<uintptr_t*>(tp);
    at[0] = tp;
    at[1] = tp + 2u * sizeof(uintptr_t);
    at[2] = 0;
    at[3] = 0;
}

// On the thread's kernel stack block, whose frames the thread never returns to.
void arch_ctx_redirect(struct arch_context* ctx, void (*entry)(void* arg), void*, size_t)
{
    SimContext* c = sc(ctx);
    void* const block = reinterpret_cast<void*>(ctx->kernel_sp - KICKOS_KERNEL_STACK_SIZE);
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    // The trace id is stamped once at thread_create and arch_context_init clears it.
    uint16_t const tid = c->tid;
#endif
    arch_context_init(ctx, entry, nullptr, block, KICKOS_KERNEL_STACK_SIZE, 1);
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    c->tid = tid;
#endif
    // Raise: switch-in programs the thread's resting grant, so the stub would SIGSEGV on its
    // first read of kernel state. The count holds the arena up across the teardown's blocking
    // points and is never unwound, the stub never returning. Not the running context: its
    // switch-in raises, so do not call arena_raise_all() here.
    c->raised = c->raised + 1;
}

void arch_switch(struct arch_context* from, struct arch_context* to)
{
    SimContext* t = sc(to);
    if (sim().isr_depth > 0)
    {
        // The swap waits for interrupt exit.
        sim().current = t;
        guard_apply_current();
        return;
    }
    SimContext* f = sc(from);
    sim().current = t;
    guard_apply_current();
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    trace_switch_arm(f->tid);
#endif
    swapcontext(&f->uc, &t->uc);
    kstack_seat();
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    trace_emit_switch_in();
#endif
    switch_landed();
}

void arch_start(struct arch_context* boot, struct arch_context* first)
{
    SimContext* b = sc(boot);
    SimContext* f = sc(first);
    new (static_cast<void*>(b)) SimContext{};
    getcontext(&b->uc);
    sim().current = f;
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    // The first switch has no outgoing thread.
    trace_switch_arm(static_cast<uint16_t>(kickos::trace::TRACE_NO_THREAD));
#endif
    swapcontext(&b->uc, &f->uc);
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    trace_emit_switch_in();
#endif
}

// --- Critical section -------------------------------------------------------
arch_irq_state_t arch_irq_save(void)
{
    sigset_t prev;
    sigprocmask(SIG_BLOCK, &sim().irq_signals, &prev);
    arch_irq_state_t s = 0;
    if (not sigismember(&prev, SIGALRM))
    {
        s |= 1;
    }
    if (not sigismember(&prev, SIGUSR1))
    {
        s |= 2;
    }
    return s;
}

void arch_irq_restore(arch_irq_state_t state)
{
    sigset_t unblock;
    sigemptyset(&unblock);
    if (state & 1)
    {
        sigaddset(&unblock, SIGALRM);
    }
    if (state & 2)
    {
        sigaddset(&unblock, SIGUSR1);
    }
    if (state)
    {
        sigprocmask(SIG_UNBLOCK, &unblock, nullptr);
    }
}

int arch_in_isr(void)
{
    return sim().isr_depth > 0;
}

// --- Tickless clock + timer -------------------------------------------------
uint64_t arch_clock_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * kickos::KICKOS_NS_PER_SEC +
           static_cast<uint64_t>(ts.tv_nsec);
}

// Microseconds as a u32, wrapping at ~71 min.
uint32_t arch_trace_now(void)
{
    return static_cast<uint32_t>(arch_clock_now() / 1000ull);
}

uint64_t arch_cpu_clock_hz(void)
{
    return 0;
}

void arch_timer_arm(uint64_t deadline_ns)
{
    if (not sim().timer_created)
    {
        return;
    }
    struct itimerspec its{};
    its.it_value.tv_sec = static_cast<time_t>(deadline_ns / kickos::KICKOS_NS_PER_SEC);
    its.it_value.tv_nsec = static_cast<long>(deadline_ns % kickos::KICKOS_NS_PER_SEC);
    timer_settime(sim().timer, TIMER_ABSTIME, &its, nullptr);
}

void arch_timer_disarm(void)
{
    if (not sim().timer_created)
    {
        return;
    }
    struct itimerspec its{}; // all-zero disarms
    timer_settime(sim().timer, 0, &its, nullptr);
}

// --- MPU: mprotect over the user-RAM arena ---------------------------------
// Runs at switch-in for the INCOMING thread while still executing on the OUTGOING thread's
// stack, arch_switch not having swapped yet. THIS MUST NOT LOWER TO THE INCOMING RESTING
// POSTURE: that would PROT_NONE an outgoing idle's arena-resident stack and fault the
// swap itself. It RECORDS the incoming set and RAISES the arena, and the incoming
// thread's resting posture is applied at its return-to-user boundary: the
// syscall return, the ISR return, or the trampoline for a fresh thread. Both pointers are
// into the kernel's records, stable while the thread runs.
void arch_mpu_apply(struct arch_mpu_region const* regions, size_t n,
                    struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    (void)image;
    if (sim().arena == nullptr)
    {
        return;
    }
    sim().applied = regions;
    sim().applied_n = n;
    sim().applied_stack = stack;
    arena_raise_all();
}

// mprotect takes the addresses themselves, so there is nothing to pre-encode: the image
// records only which regions the arena can enforce.
uint32_t arch_mpu_encode(struct arch_mpu_region const* regions, size_t n,
                         struct arch_mpu_encoded* out)
{
    if (n > ARCH_MPU_TASK_SLOTS)
    {
        n = ARCH_MPU_TASK_SLOTS;
    }
    uint32_t seated = 0;
    for (size_t i = 0; i < n; i++)
    {
        if (region_enforced(regions[i].base, regions[i].size))
        {
            seated |= static_cast<uint32_t>(1) << i;
        }
    }
    out->seated = seated;
    return seated;
}

void arch_mpu_encode_stack(uintptr_t base, size_t size, struct arch_mpu_slot* out)
{
    out->base = base;
    out->size = 0;
    if (region_enforced(base, size))
    {
        out->size = size;
    }
}

// Empty: arch_mpu_apply above already programs mprotect as it records. The symbol must still
// resolve, arch.h requiring a definition of it from every backend.
void kickos_arch_mpu_commit(void) {}

// Nothing is deferred on this backend, so the set is already live when apply returns.
void arch_mpu_apply_now(struct arch_mpu_region const* regions, size_t n,
                        struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    arch_mpu_apply(regions, n, image, stack);
}

// --- Fault isolation --------------------------------------------------------
// arch_syscall raises the WHOLE arena for the duration of dispatch and tracks it per-context in
// SimContext::raised, so `raised == 0` at fault time carries what CONTROL.nPRIV carries on ARM:
// user code, not kernel code the thread merely called. isr_depth covers a fault inside an ISR.
//
// The resume context is the ucontext the HOST kernel wrote, on the thread's kernel stack block, so
// it is complete by construction and no stack-bounds test applies. A thread's own stack has no guard
// page: an overflow runs over its own libc state and thread_locals, and faults past its region.
bool arch_fault_is_user_thread(void* frame)
{
    if (frame == nullptr)
    {
        return false;
    }
    if (sim().isr_depth != 0)
    {
        return false;
    }
    if (sim().current == nullptr or sim().current->raised != 0)
    {
        return false;
    }
    return true;
}

void arch_fault_redirect_to_exit(void* frame)
{
    ucontext_t* const uc = static_cast<ucontext_t*>(frame);
    uintptr_t const pc = static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
    SimFaultInfo const& f = sim_fault();
    kickos_fault_record(f.code_name, static_cast<uint32_t>(f.code), pc, f.addr,
                        static_cast<int>(f.addr_valid));
    // The stub is kernel code reaching outside the resting grant: raise as arch_syscall does,
    // never unwound, the stub never returning.
    if (sim().current != nullptr)
    {
        sim().current->raised = sim().current->raised + 1;
        arena_raise_all();
    }
    uc->uc_mcontext.gregs[REG_RIP] =
        static_cast<greg_t>(reinterpret_cast<uintptr_t>(&kickos_thread_fault_exit));
    // System V AMD64 wants rsp+8 16-byte aligned at the callee's first instruction, and this jump
    // skips the call that pushes the return address, so the slot is reserved and filled with one
    // that cannot be taken.
    uintptr_t const sp = kickos_fault_stack_top() - 8;
    *reinterpret_cast<uintptr_t*>(sp) = 0;
    uc->uc_mcontext.gregs[REG_RSP] = static_cast<greg_t>(sp);
}

size_t arch_mpu_min_region(void)
{
    return static_cast<size_t>(sim().pagesize);
}

// mprotect governs only the arena and the fake register block, so the admitted windows are
// that block's; everything else fails closed.
bool arch_mpu_region_encodable(uintptr_t base, size_t size)
{
    return pvreg_window(base, size);
}

// The third window of the fake register block. Zero before arch_init maps one.
//
// MUST STAY IN THIS TU, with arch_periph_reg_write below: sim.cc is the first member of
// kickos_arch_sim and always extracted, which is why arch/sim/sources.cmake drops both fallbacks.
void arch_console_reclaim_window(uintptr_t* base, size_t* size)
{
    *base = 0;
    *size = 0;
    if (sim().pvreg != nullptr)
    {
        *base = SIM_PVREG_BASE + SIM_PVREG_CONSOLE;
        *size = SIM_PVREG_WINDOW;
    }
}

// The syscall layer has checked possession of the block and containment of `[base + offset,
// +4)`; this decides allowlist membership and the entry's mask. The value is never trimmed.
int arch_periph_reg_write(uintptr_t base, uintptr_t offset, uint32_t value)
{
    if (sim().pvreg == nullptr)
    {
        return -KOS_ENOTSUP;
    }
    if (base != SIM_PVREG_BASE)
    {
        return -KOS_EPERM;
    }
    for (SimPrivWriteReg const& e : SIM_PRIV_WRITE_REGS)
    {
        if (e.offset == offset)
        {
            if ((value & ~e.mask) != 0)
            {
                return -KOS_EPERM;
            }
            *reinterpret_cast<volatile uint32_t*>(sim().pvreg + offset) = value;
            return 0;
        }
    }
    return -KOS_EPERM;
}

int arch_mpu_region_pow2(void)
{
    return 0;
}

int arch_bitband_present(void)
{
    return 0;
}

uintptr_t arch_ram_base(void)
{
    return reinterpret_cast<uintptr_t>(sim().arena);
}

size_t arch_ram_size(void)
{
    return sim().arena_size;
}

void* arch_ram_alloc(size_t size)
{
    if (sim().arena == nullptr or size == 0)
    {
        return nullptr;
    }
    size_t const rsz = arch_ram_region_size(size);
    size_t const ralign = arch_ram_region_align(size);
    return kickos::ram_arena_alloc(sim().arena_state, reinterpret_cast<uintptr_t>(sim().arena),
                                   sim().arena_size, rsz, ralign);
}

void* arch_ram_carve(size_t size, size_t align)
{
    if (sim().arena == nullptr)
    {
        return nullptr;
    }
    return kickos::ram_arena_carve(sim().arena_state, reinterpret_cast<uintptr_t>(sim().arena),
                                   sim().arena_size, size, align);
}

// arch_domain_static_regions (kernel/domain/domain.cc) returns 0 here: start.cc states the app
// code and data windows empty, the app being host-process memory outside the arena.

// GNU ld default-script symbols bounding the host image. Arrays, to dodge -Warray-compare.
extern "C" unsigned char __executable_start[];
extern "C" unsigned char _end[];

// A string literal or thread name the app hands the kernel lives in the host image, not the
// arena, so no region can name it: admit a range wholly inside the image and clear of the arena.
// The image also holds the kernel's own statics, which this cannot separate from app rodata.
bool arch_user_text_readable(uintptr_t ptr, size_t len)
{
    if (len == 0)
    {
        return true;
    }
    uintptr_t const end = ptr + len;
    if (end < ptr)
    {
        return false; // wrap
    }
    uintptr_t const istart = reinterpret_cast<uintptr_t>(__executable_start);
    uintptr_t const iend = reinterpret_cast<uintptr_t>(_end);
    if (iend <= istart or ptr < istart or end > iend)
    {
        return false;
    }
    uintptr_t const astart = reinterpret_cast<uintptr_t>(sim().arena);
    uintptr_t const aend = astart + sim().arena_size;
    bool const hits_arena = (sim().arena != nullptr and ptr < aend and end > astart);
    return not hits_arena;
}

// The read hook's rule. An unprivileged out-pointer aimed at kernel state is admitted with no
// backstop: the sim enforces only the arena cross-domain boundary.
bool arch_user_data_writable(uintptr_t ptr, size_t len)
{
    return arch_user_text_readable(ptr, len);
}

// --- Syscall trap -----------------------------------------------------------
// arch_syscall and arch_syscall64 of entry.S, which moved the call onto the thread's kernel stack
// block. No ARCH_HAS_IPC_FASTPATH: a caller's continuation is a host return address on that block,
// not a saved register frame a reply could land in.
uint64_t kickos_sim_syscall64(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                              uintptr_t a4)
{
    HostSide const host;
    SimContext* self = nullptr;
    if (sim().arena != nullptr and sim().current != nullptr)
    {
        self = sim().current;
        self->raised = self->raised + 1;
        arena_raise_all();
    }
    uint64_t r = syscall_dispatch(nr, a0, a1, a2, a3, a4);
    // The kernel wrote the window it granted, by the chip file's address.
    if (nr == KOS_SYS_WINDOW_GET and r == 0u)
    {
        auto const w = reinterpret_cast<struct kos_window*>(a1);
        w->address = reinterpret_cast<void*>(host_address(reinterpret_cast<uintptr_t>(w->address), w->size));
    }
    if (self != nullptr)
    {
        // Masked: a switch landing between the count and the lowering would resume this
        // context in user code mid-way through a stale region walk.
        arch_irq_state_t s = arch_irq_save();
        self->raised = self->raised - 1;
        if (self->raised == 0)
        {
            arena_lower_to_applied();
        }
        arch_irq_restore(s);
    }
    return r;
}

uintptr_t kickos_sim_syscall(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                             uintptr_t a4)
{
    return static_cast<uintptr_t>(kickos_sim_syscall64(nr, a0, a1, a2, a3, a4));
}

// --- What a program asks of the PC (<kickos/arch/host.h>) --------------------
uint64_t kickos_sim_host_clock(void)
{
    HostSide const host;
    return arch_clock_now();
}

void kickos_sim_host_write(void const* bytes, size_t n)
{
    HostSide const host;
    // The caller's own reads, under its own rights: a byte it may not read is its fault, as in the
    // loop that feeds a board's UART. write(2) would answer an error, and the line below is masked.
    unsigned char const volatile* const at = static_cast<unsigned char const volatile*>(bytes);
    size_t const page = static_cast<size_t>(sim().pagesize);
    for (size_t i = 0; i < n; i += page - (reinterpret_cast<uintptr_t>(at + i) % page))
    {
        (void)at[i];
    }
    if (g_board < 0)
    {
        (void)wire(static_cast<char const*>(bytes), n);
        return;
    }
    // The kernel's console fills the same line.
    arch_irq_state_t const s = arch_irq_save();
    (void)sim_send(static_cast<char const*>(bytes), n);
    arch_irq_restore(s);
}

void kickos_sim_host_uart_load(int line)
{
    HostSide const host;
    uart_load(line);
}

// --- Interrupt controller (mask / unmask / raise) --------------------------
// Width of the irq_masked bitset: a line at or above it is never maskable.
enum
{
    SIM_IRQ_LINES = 32
};
static_assert(SIM_IRQ_LINES == KICKOS_MAX_IRQ, "the sim's line count is its chip file's");

// Self-bracketed: a bare read-modify-write preempted mid-update would write back a stale mask
// and re-enable a mid-service line.
void arch_irq_mask(int line)
{
    if (line < 0 or line >= SIM_IRQ_LINES)
    {
        return;
    }
    arch_irq_state_t s = arch_irq_save();
    sim().irq_masked = sim().irq_masked | static_cast<sig_atomic_t>(1u << line);
    arch_irq_restore(s);
}

void arch_irq_unmask(int line)
{
    if (line < 0 or line >= SIM_IRQ_LINES)
    {
        return;
    }
    arch_irq_state_t s = arch_irq_save();
    sim().irq_masked = sim().irq_masked & static_cast<sig_atomic_t>(~(1u << line));
    // The raise pends under this bracket and lands at its release, in ISR context.
    if (static_cast<unsigned>(sim().irq_pending) & (1u << line))
    {
        sim().irq_pending = sim().irq_pending & static_cast<sig_atomic_t>(~(1u << line));
        sim().irq_raised = sim().irq_raised | static_cast<sig_atomic_t>(1u << line);
        raise(SIGUSR1);
    }
    arch_irq_restore(s);
}

void arch_irq_clear_pending(int line)
{
    if (line < 0 or line >= SIM_IRQ_LINES)
    {
        return;
    }
    arch_irq_state_t s = arch_irq_save();
    sim().irq_pending = sim().irq_pending & static_cast<sig_atomic_t>(~(1u << line));
    arch_irq_restore(s);
}

bool arch_irq_inject(int irq)
{
    if (irq < 0 or irq >= SIM_IRQ_LINES)
    {
        return false;
    }
    arch_irq_state_t s = arch_irq_save();
    // A masked line latches the one-deep pending bit; an unmasked one delivers when this
    // bracket releases.
    if ((static_cast<unsigned>(sim().irq_masked) & (1u << irq)) != 0u)
    {
        sim().irq_pending = sim().irq_pending | static_cast<sig_atomic_t>(1u << irq);
    }
    else
    {
        sim().irq_raised = sim().irq_raised | static_cast<sig_atomic_t>(1u << irq);
        raise(SIGUSR1);
    }
    arch_irq_restore(s);
    return true;
}

// --- Idle -------------------------------------------------------------------
void arch_idle_wait(void)
{
    sigset_t empty;
    sigemptyset(&empty);
    sigsuspend(&empty); // atomically unblock + wait for a signal
}
}
