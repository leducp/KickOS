// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Unprivileged userspace tests with TAP output. Ordering checks use a semaphore-protected event
// log, not console order. The registration list stays in this file: its TAP_ADD redefinitions
// cut it into regions, which a small board builds as separate images.

#include "selftest.h"

#include <kickos/arch/arch.h> // arch_syscall
#include <kickos/arch/mpu_overlap.h>
#if defined(__aarch64__)
#include <kickos/arch/gic_ppi.h>
#endif
#include <kickos/chip_limits.h> // KICKOS_IRQ_FREE_BASE
#include <kickos/config/priorities.h> // KICKOS_PRIO_MIN
#include <kickos/sys/image.h>
#include <kickos/sys/task_enter.h>
#include <kickos/sys/trap.h>
#include <kickos/sys/emit.h> // kickos::kconsole_write_all, kickos::stdout_write
#include <kickos/sys/user_cas.h>

#if defined(KICKOS_SELFTEST_PERIPH_BASE)
#include <chip_layout.h>
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/reent.h>
#include <unistd.h>

using namespace selftest;

// How the MPU a spawn's regions are held to decides an overlap, or -1 where no region set is.
#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU and not KICKOS_HAVE_ASPACE
#define ST_MPU_OVERLAP ARCH_MPU_OVERLAP
#else
#define ST_MPU_OVERLAP (-1)
#endif

// st_trap_scratch(nr, sentinel, out): issues the generic syscall nr with its first argument zero
// and every scratch register that carries no result and no value of the thread's own holding the
// sentinel (armv6m r2, r3, r12; rxv3 R3, R4), then stores what each holds after the trap at out,
// in that order.
#if defined(__ARM_ARCH_6M__)
#define ST_TRAP_SCRATCH_REGS 3
extern "C" void st_trap_scratch(uint32_t nr, uint32_t sentinel, uint32_t* out);
__asm__(".syntax unified\n"
        ".pushsection .text.st_trap_scratch,\"ax\",%progbits\n"
        ".global st_trap_scratch\n"
        ".type st_trap_scratch, %function\n"
        ".thumb_func\n"
        "st_trap_scratch:\n"
        "    push {r2, r4, r5, lr}\n"
        "    mov r12, r1\n"
        "    mov r3, r1\n"
        "    mov r2, r1\n"
        "    movs r1, #0\n"
        "    adr r4, 1f\n"
        "    adds r4, #1\n"
        "    mov lr, r4\n"
        "    movs r4, #0\n"
        "    svc #0\n"
        "    .balign 4\n"
        "1:  mov r4, r2\n"
        "    ldr r2, [sp]\n"
        "    str r4, [r2]\n"
        "    str r3, [r2, #4]\n"
        "    mov r3, r12\n"
        "    str r3, [r2, #8]\n"
        "    pop {r2, r4, r5, pc}\n"
        ".size st_trap_scratch, . - st_trap_scratch\n"
        ".popsection\n"
        ".syntax divided\n");
#elif defined(__RXv3__)
#define ST_TRAP_SCRATCH_REGS 2
extern "C" void st_trap_scratch(uint32_t nr, uint32_t sentinel, uint32_t* out);
// The trap reads a3 and a4 at [R0+4] and [R0+8], as arch_syscall's caller lays them.
__asm__(".pushsection .text.st_trap_scratch,\"ax\",@progbits\n"
        ".global _st_trap_scratch\n"
        ".type _st_trap_scratch, @function\n"
        "_st_trap_scratch:\n"
        "    push.l r6\n"
        "    mov.l r3, r6\n"
        "    mov.l r2, r3\n"
        "    mov.l r2, r4\n"
        "    mov.l #0, r2\n"
        "    sub #12, r0\n"
        "    mov.l #0, 4[r0]\n"
        "    mov.l #0, 8[r0]\n"
        "    int #1\n"
        "    add #12, r0\n"
        "    mov.l r3, [r6]\n"
        "    mov.l r4, 4[r6]\n"
        "    pop r6\n"
        "    rts\n"
        ".size _st_trap_scratch, . - _st_trap_scratch\n"
        ".popsection\n");
#endif

namespace
{


    char g_log[128];
    int g_logn = 0;

    void log_reset()
    {
        g_logn = 0;
        g_log[0] = 0;
    }

    void log_put(char c)
    {
        kos_sem_wait(&g_lock, KOS_NEVER);
        if (g_logn < static_cast<int>(sizeof(g_log)) - 1)
        {
            g_log[g_logn++] = c;
            g_log[g_logn] = 0;
        }
        kos_sem_post(&g_lock);
    }

    bool log_eq(char const* s)
    {
        return strlen(s) == static_cast<size_t>(g_logn) and memcmp(g_log, s, g_logn) == 0;
    }

    int count(char c)
    {
        int n = 0;
        for (int i = 0; i < g_logn; i++)
        {
            if (g_log[i] == c)
            {
                n++;
            }
        }
        return n;
    }

    // Index of the k-th (1-based) occurrence of c, or a large sentinel so that a
    // "not found" makes any `<` ordering assertion fail.
    int nth(char c, int k)
    {
        int seen = 0;
        for (int i = 0; i < g_logn; i++)
        {
            if (g_log[i] == c)
            {
                seen++;
                if (seen == k)
                {
                    return i;
                }
            }
        }
        return 1 << 30;
    }


    // --- A staging window, and reading back whether it held --------------------
    // Several arms below are instruments only while one span is still running when another
    // event falls due, and nothing the kernel publishes says whether it was. The spinning
    // thread stamps both ends of its span; the party it holds off stamps its due instant from
    // a clock read taken BEFORE its sleep, since a thread kept off the CPU cannot read the
    // clock at its own wake.
    //
    // A due instant is computed, not observed: a window reported held by less than the
    // read-to-syscall gap is not proof that it held.
    //
    // Stamps are the low 32 bits of kos_monotonic_now(): every span here is tens of milliseconds
    // inside a 4.29 s wrap, so the unsigned differences are unambiguous. Zero is "not
    // stamped", which costs one clock value in 2^32.
    struct Window
    {
        Atomic<uint32_t, Order::RELAXED> open{0};
        Atomic<uint32_t, Order::RELAXED> close{0};
    };

    uint32_t stamp_now()
    {
        return static_cast<uint32_t>(kos_monotonic_now().ns);
    }

    // For a thread about to sleep: when it will be due, as it can state it.
    uint32_t stamp_due(uint64_t sleep_ns)
    {
        return static_cast<uint32_t>(static_cast<uint64_t>(kos_monotonic_now().ns) + sleep_ns);
    }

    // Earlier, over stamps whose true separation is far below the wrap.
    bool stamp_before(uint32_t a, uint32_t b)
    {
        return (a - b) >= 0x80000000u;
    }

    void window_reset(Window& w)
    {
        w.open = 0;
        w.close = 0;
    }

    void window_open(Window& w)
    {
        w.close = 0;
        w.open = stamp_now();
    }

    void window_close(Window& w)
    {
        w.close = stamp_now();
    }

    bool window_held(Window const& w, uint32_t at)
    {
        uint32_t const open = w.open.load();
        uint32_t const close = w.close.load();
        if (open == 0 or close == 0 or at == 0)
        {
            return false;
        }
        return (at - open) < (close - open);
    }

    // Whether `at` fell before the span closed, however early. For a party that only has to
    // be READY while the span runs: falling due before it opened still leaves it waiting.
    bool window_reached(Window const& w, uint32_t at)
    {
        uint32_t const open = w.open.load();
        uint32_t const close = w.close.load();
        if (open == 0 or close == 0 or at == 0)
        {
            return false;
        }
        return stamp_before(at, close);
    }

#define WINDOW_UNSTAMPED ": the span was never stamped end to end"
#define WINDOW_BEFORE ": due %u us BEFORE a %u us span"
#define WINDOW_AFTER ": due %u us AFTER a %u us span"
    // `what` names the precondition in the arm's own terms, never a bare "conditions not met".
    // tap::skip_vacuous and not tap::skip: the gate permits this category whatever the name
    // and expects none of it, where an ordinary skip must be declared per board.
    void skip_window_lost_at(char const* what, Window const& w, uint32_t at)
    {
        uint32_t const open = w.open.load();
        uint32_t const close = w.close.load();
        if (open == 0 or close == 0 or at == 0)
        {
            tap::skip_vacuous("%s" WINDOW_UNSTAMPED, what);
            return;
        }
        unsigned const span_us = static_cast<unsigned>((close - open) / 1000u);
        if (stamp_before(at, open))
        {
            tap::skip_vacuous("%s" WINDOW_BEFORE, what,
                              static_cast<unsigned>((open - at) / 1000u), span_us);
            return;
        }
        tap::skip_vacuous("%s" WINDOW_AFTER, what,
                          static_cast<unsigned>((at - close) / 1000u), span_us);
    }

    template <size_t N>
    void skip_window_lost(char const (&what)[N], Window const& w, uint32_t at)
    {
        constexpr size_t tail = tap::format_chars_max(WINDOW_BEFORE);
        static_assert(tap::format_chars_max(WINDOW_AFTER) <= tail
                      and tap::format_chars_max(WINDOW_UNSTAMPED) <= tail);
        static_assert(N - 1 + tail <= tap::REASON_CHARS_MAX,
                      "this precondition can overrun the TAP line: shorten it");
        skip_window_lost_at(what, w, at);
    }
#undef WINDOW_UNSTAMPED
#undef WINDOW_BEFORE
#undef WINDOW_AFTER

    // A red arm can leave units its workers posted after main stopped waiting for them.
    void done_drain()
    {
        while (kos_sem_wait(&g_done, KOS_POLL) == 0)
        {
        }
    }

    // A thread that waits several times shares one deadline across its waits.
    kos_monotonic_t deadline_in(uint32_t us)
    {
        return after_us(us);
    }

    // Staging gate: every worker of a test must exist before ANY of them runs. It MUST be
    // its own semaphore: gating on the event-log mutex hands the unit straight to the next
    // waiter and the workers ping-pong through log_put instead. stage_wait is the worker's
    // first statement; main posts once after the last spawn and each worker re-posts.
    kos_sem_t g_gate = KOS_SEM_INIT(0);
    void stage_release()
    {
        kos_sem_post(&g_gate);
    }
    void stage_wait()
    {
        kos_sem_wait(&g_gate, KOS_NEVER);
        kos_sem_post(&g_gate);
    }

    char arg_char(void* arg)
    {
        return static_cast<char>(reinterpret_cast<uintptr_t>(arg));
    }


    // A short count leaves the rest of s to the caller, and -KOS_EBUSY all of it to this thread's
    // stdout; any other refusal leaves nothing to send.
    void write_rest(char const* s, size_t n, int32_t took)
    {
        size_t sent = 0;
        if (took > 0)
        {
            sent = static_cast<size_t>(took);
        }
        else if (took == -KOS_EBUSY)
        {
            (void)kickos::stdout_write(s, n);
            return;
        }
        else
        {
            return;
        }
        if (sent < n)
        {
            kickos::kconsole_write_all(s + sent, n - sent);
        }
    }

    // A count the console legally answers for a line of n bytes shorter than one syscall
    // chunk: a published console refuses it, and a kernel-owned one takes it whole. A refusal is
    // checked against the endpoint, whose zero-length send is taken only where it serves.
    bool console_count_ok(int32_t took, size_t n)
    {
        if (took == -KOS_EBUSY)
        {
            return kos_send(KOS_CAP_STDOUT, "", 0, KOS_NEVER) >= 0;
        }
        return took == static_cast<int32_t>(n);
    }

#if defined(ST_TRAP_SCRATCH_REGS)
    // No register the dispatch was free to use comes back holding what it left there. Several
    // calls with every argument zero but the sentinel, since one dispatch may happen to leave 0.
    void t_trap_scratch()
    {
        constexpr uint32_t SENTINEL = 0x5C7A7C40u;
        constexpr uint32_t CALLS[] = {KOS_SYS_MONOTONIC_NOW, KOS_SYS_REALTIME_NOW,
                                      KOS_SYS_CPU_CLOCK_HZ,  KOS_SYS_PERIPH_CLOCK_HZ,
                                      KOS_SYS_MEM_COUNT,     KOS_SYS_TASK_CORES,
                                      KOS_SYS_WINDOW_GET,    KOS_SYS_YIELD};
        for (uint32_t nr : CALLS)
        {
            uint32_t got[ST_TRAP_SCRATCH_REGS];
            for (uint32_t i = 0; i < ST_TRAP_SCRATCH_REGS; i++)
            {
                got[i] = SENTINEL;
            }
            st_trap_scratch(nr, SENTINEL, got);
            for (uint32_t i = 0; i < ST_TRAP_SCRATCH_REGS; i++)
            {
                if (got[i] != 0u)
                {
                    tap::fail("syscall %u returned scratch register %u as 0x%x",
                              static_cast<unsigned>(nr), static_cast<unsigned>(i),
                              static_cast<unsigned>(got[i]));
                }
            }
        }
    }
#endif

    // --- SVC argument/return roundtrip -----------------------------------------
    // A published console refuses kos_kconsole_write, so this proves nothing about delivery.
    void t_svc()
    {
        char const* s = "# [svc] kconsole_write arg/return roundtrip (not a delivery check)\n";
        size_t const n = strlen(s);
        int32_t const took = KICKOS_KCONSOLE_MEASURED(ANSWER, s, n);
        TAP_CHECK(console_count_ok(took, n));
        write_rest(s, n, took);
        // A len-0 write is a legitimate 0 (sys.h).
        TAP_CHECK(KICKOS_KCONSOLE_MEASURED(ANSWER, s, 0) == 0);
        // The prefix must itself be a whole line or the TAP stream is malformed.
        char const* pfx = "# [svc] len-honoured prefix\nTRAILING-MUST-NOT-APPEAR";
        size_t const cut = strlen("# [svc] len-honoured prefix\n");
        int32_t const cut_took = KICKOS_KCONSOLE_MEASURED(ANSWER, pfx, cut);
        TAP_CHECK(console_count_ok(cut_took, cut));
        write_rest(pfx, cut, cut_took);

        // Index 0 is the stdout slot, in either posture. A zero-length send puts no byte on
        // the wire in both.
        int32_t const stdout_seated = kos_send(KOS_CAP_STDOUT, "", 0, after_us(STALL_TOLERANT_US));
        if (stdout_seated == -KOS_EBADF)
        {
            // Before a publish nothing is seated there, so a send fails cleanly rather than
            // resolving a stale object.
            TAP_CHECK(kos_send(KOS_CAP_STDOUT, "x", 1, after_us(STALL_TOLERANT_US)) == -KOS_EBADF);
        }
        else
        {
            // After one, a send-only endpoint: the zero-length signal completes only with a
            // live receiver, the one place the suite proves console output is ACKed.
            TAP_CHECK(stdout_seated == 0);
        }
    }

    // --- FIFO ordering ---------------------------------------------------------
    void fifo_worker(void* arg)
    {
        log_put(arg_char(arg));
    }
    void t_fifo()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 2);
        log_reset();
        kos::thread::Handle a;
        kos::thread::Handle b;
        ArmHold hold;
        TAP_HOLD(hold.thread(&a) and hold.thread(&b));
        a = kos::thread::create(fifo_worker, reinterpret_cast<void*>('A'), "fifoA", 10);
        b = kos::thread::create(fifo_worker, reinterpret_cast<void*>('B'), "fifoB", 10);
        TAP_CHECK(a.valid() and b.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(log_eq("AB"));
    }

    // --- Priority preempt on ready (thread-ctx sem post) -----------------------
    kos_sem_t g_go = KOS_SEM_INIT(0);
    void preempt_high(void*)
    {
        log_put('h');
        kos_sem_wait(&g_go, KOS_NEVER);
        log_put('H');
    }
    void preempt_low(void*)
    {
        log_put('l');
        kos_sem_post(&g_go);
        log_put('L');
    }
    void t_preempt()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 2);
        log_reset();
        kos::thread::Handle hi;
        kos::thread::Handle lo;
        ArmHold hold;
        TAP_HOLD(hold.thread(&hi) and hold.thread(&lo));
        TAP_CHECK(kos_sem_init(&g_go, 0) == 0);
        // Each create readies a thread above main, which runs before the create returns.
        hi = kos::thread::create(preempt_high, nullptr, "high", 20);
        log_put('r');
        lo = kos::thread::create(preempt_low, nullptr, "low", 8);
        TAP_CHECK(hi.valid() and lo.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(log_eq("hrlHL"));
    }

#if defined(__riscv)
    // --- tp across a switch ----------------------------------------------------------
    // A thread that parks with tp holding a word of its own choosing must not hand that word
    // to the thread resumed in its place, whether or not KICKOS_TLS gives tp a meaning.
    kos_sem_t g_tp_go = KOS_SEM_INIT(0);
    volatile uintptr_t g_tp_planted = 0;
    uintptr_t read_tp()
    {
        uintptr_t v;
        __asm volatile("mv %0, tp" : "=r"(v));
        return v;
    }
    void tp_scribbler(void*)
    {
        uintptr_t const own = read_tp();
        uintptr_t const junk = ~own;
        g_tp_planted = junk;
        __asm volatile("mv tp, %0" ::"r"(junk));
        (void)kos_sem_wait(&g_tp_go, KOS_NEVER);
        __asm volatile("mv tp, %0" ::"r"(own));
    }
    void t_tp_switched_in()
    {
        TAP_ASK(.workers = 1);
        g_tp_planted = 0;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        TAP_CHECK(kos_sem_init(&g_tp_go, 0) == 0);
        uintptr_t const before = read_tp();
        // Above main on main's core: it plants and parks before the create returns.
        w = irq_spawn(tp_scribbler, nullptr, "tpW", 20);
        uintptr_t const after = read_tp();
        TAP_CHECK(w.valid());
        TAP_CHECK(g_tp_planted != 0u);
        TAP_CHECK(after == before);
        kos_sem_post(&g_tp_go);
        TAP_CHECK(hold.joined());
    }
#endif

#if KICKOS_SELFTEST_U_TRAP_CSRS
    // --- The user trap CSRs across a switch ------------------------------------------
    // uie, utvec, uepc and ucause: user code writes them, so what one thread leaves there must
    // not reach the thread resumed in its place, which may be another task's.
    constexpr uint32_t UTRAP_MARK = 0xFFFFFFFFu;
    constexpr uint32_t UTVEC_EMPTY = 1u; // MODE is read-only
    volatile uint32_t g_utrap_planted = 0;
    constexpr uint32_t UTRAP_REGS = 4;
    // How many of the four hold a write.
    uint32_t utrap_marked()
    {
        uint32_t ie = 0;
        uint32_t tvec = 0;
        uint32_t epc = 0;
        uint32_t cause = 0;
        __asm volatile("csrr %0, 0x004\n csrr %1, 0x005\n csrr %2, 0x041\n csrr %3, 0x042"
                       : "=r"(ie), "=r"(tvec), "=r"(epc), "=r"(cause));
        uint32_t marked = 0;
        if (ie != 0u)
        {
            marked++;
        }
        if (tvec != UTVEC_EMPTY)
        {
            marked++;
        }
        if (epc != 0u)
        {
            marked++;
        }
        if (cause != 0u)
        {
            marked++;
        }
        return marked;
    }
    void utrap_planter(void*)
    {
        __asm volatile("csrw 0x004, %0\n csrw 0x005, %0\n csrw 0x041, %0\n csrw 0x042, %0"
                       ::"r"(UTRAP_MARK));
        if (utrap_marked() == UTRAP_REGS)
        {
            g_utrap_planted = 1;
        }
    }
    void t_utrap_cleared()
    {
        TAP_ASK(.workers = 1);
        g_utrap_planted = 0;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        // Above main: it plants and exits before the create returns.
        w = irq_spawn(utrap_planter, nullptr, "utrapW", 20);
        uint32_t const marked = utrap_marked();
        TAP_CHECK(w.valid());
        TAP_CHECK(g_utrap_planted != 0u);
        TAP_CHECK(marked == 0u);
        TAP_CHECK(hold.joined());
    }
#endif

    void t_periph_clock_hz()
    {
        // A place past every spawn list holds no device window on EVERY target.
        TAP_CHECK(kos_periph_clock_hz(0xDEADu) == 0u);
        TAP_CHECK(kos_periph_clock_hz(KICKOS_MAX_THREAD_WINDOWS) == 0u);
    }

    // kos_cpu_clock_set is gated on AUTH_PSTATE: the gate returns the sentinel 0 ("cannot
    // change") to a caller that does not hold it, with NO retune. Neither main nor its child
    // holding no authority holds it.
    uint64_t g_clkset_low = 1;
    uint64_t g_clkset_mid = 1;
    uint64_t g_clkset_max = 1;
    void clkset_unpriv_worker(void*) // UNPRIVILEGED
    {
        g_clkset_low = kos_cpu_clock_set(KOS_PSTATE_LOW);
        g_clkset_mid = kos_cpu_clock_set(KOS_PSTATE_MID);
        g_clkset_max = kos_cpu_clock_set(KOS_PSTATE_MAX);
    }
    void t_cpu_clock_set()
    {
        uint64_t const before = kos_cpu_clock_hz();
        // 0 is a backend with no silicon core clock (host sim, QEMU virt); a real core reports
        // a plausible rate.
        TAP_CHECK(before == 0u or before >= 1000000u);
        TAP_ASK(.workers = 1);
        kos_monotonic_t const t0 = kos_monotonic_now();
        g_clkset_low = 1;
        g_clkset_mid = 1;
        g_clkset_max = 1;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(clkset_unpriv_worker, nullptr, "clkset", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(kos_cpu_clock_set(KOS_PSTATE_LOW) == 0u);
        TAP_CHECK(g_clkset_low == 0u);
        TAP_CHECK(g_clkset_mid == 0u);
        TAP_CHECK(g_clkset_max == 0u);
        TAP_CHECK(kos_cpu_clock_hz() == before);
        TAP_CHECK(kos_monotonic_now().ns >= t0.ns);
    }

    // Every bit of a notification.
    constexpr uint32_t NOTE_ALL = 0xFFFFFFFFu;

    // No arm raises an unclaimed line: the raise needs a claim, and irqquiesce holds the
    // unclaimed line's computation.
    // A line with no hardware source. ISR delivery uses the binding passed as its argument,
    // not the interrupted task's capability table.
#if defined(KICKOS_IRQ_SOFT_ONLY_BASE)
    constexpr int IRQ_CTX_LINE = KICKOS_MAX_IRQ - 2;
#else
    constexpr int IRQ_CTX_LINE = KICKOS_IRQ_FREE_BASE + 10;
#endif
    // Attach `line` to a fresh notification and answer that notification's capability, the
    // unbadged bit-0 one: the line raises bit 0. KOS_CAP_NONE on any refusal, with nothing left
    // open.
    kos_cap_t notify_for_line(kos_cap_t line)
    {
        kos_cap_t note = KOS_CAP_NONE;
        if (kos_notify_create(&note) != 0)
        {
            return KOS_CAP_NONE;
        }
        if (kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, line, note, nullptr) != 0)
        {
            kos_handle_close(note);
            return KOS_CAP_NONE;
        }
        return note;
    }

    void irq_waiter(void*) // caps: line(WAIT)@0, note@1
    {
        kos_cap_t const note = handed(1);
        kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
        log_put('W');
    }
    int g_irq_raised = -99;
    void irq_raiser(void*) // caps: line(SIGNAL)@0
    {
        log_put('i');
        g_irq_raised = kos_irq_raise(handed(0));
        log_put('r');
    }
    void t_irq()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        log_reset();
        g_irq_raised = -99;
        kos_cap_t irq = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle w;
        kos::thread::Handle inj;
        ArmHold hold;
        TAP_HOLD(hold.cap(&irq) and hold.cap(&note) and hold.thread(&w) and hold.thread(&inj));
        TAP_ASK_LINE(&irq, .workers = 2, .notifies = 1, .irq_line = IRQ_CTX_LINE);
        // The line must signal SOMEWHERE before it can be armed: an unattached line is one
        // kos_irq_ack refuses, because opening it would drop every raise.
        note = notify_for_line(irq);
        TAP_CHECK(note != KOS_CAP_NONE);
        // Arm explicitly because the raise may precede the waiter's first wait.
        kos_irq_ack(irq);
        hand(irq, note);
        w = irq_spawn(irq_waiter, nullptr, "irqW", 15);
        inj = kos::thread::create(irq_raiser, nullptr, "irqI", 8);
        TAP_CHECK(w.valid() and inj.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_irq_raised == 0);
        TAP_CHECK(log_eq("iWr"));
    }

    // --- Round-robin preemption --------------------------------------------------
    constexpr uint64_t RR_GIVE_UP_NS = 5000000000ull;
    // Bumped by the spinner, sampled by the burner ACROSS its burn. Volatile: the burner
    // reads it twice with no intervening store of its own, and the spinner's whole body is
    // the increment.
    volatile uint64_t g_rr_spins = 0;
    volatile int g_rr_stop = 0;
    // What the burner saw the spinner do WHILE it burned.
    uint64_t g_rr_advanced = 0;

    // A stack sentinel per worker: the progress assertion cannot see a switch that resumes a
    // thread on the wrong stack, both threads still running.
    // Volatile and local so it lives on the stack, not in a callee-saved register.
    constexpr uint32_t RR_BURNER_SENTINEL = 0xB0570001u;
    constexpr uint32_t RR_SPINNER_SENTINEL = 0x5910572u;
    volatile int g_rr_stack_swap = 0;

    // No order of two logged characters is asserted: a slice's length is not established.
    void rr_burner(void*)
    {
        // Arrival, posted BEFORE the turnstile: the gate proves both workers were spawned,
        // not that both reached it.
        kos_sem_post(&g_done);
        stage_wait();
        volatile uint32_t me = RR_BURNER_SENTINEL;
        uint64_t const before = g_rr_spins;
        uint64_t const start = kos_monotonic_now().ns;
        // Until the spinner has advanced, not for a fixed span: a loaded host can hold the
        // spinner's core longer than any span. RR_GIVE_UP_NS only turns a spinner that never
        // runs, the defect, into a failure instead of a hang.
        while (g_rr_spins == before and kos_monotonic_now().ns - start < RR_GIVE_UP_NS)
        {
            if (me != RR_BURNER_SENTINEL)
            {
                g_rr_stack_swap = 1;
                break;
            }
        }
        g_rr_advanced = g_rr_spins - before;
        g_rr_stop = 1;
    }

    void rr_spinner(void*)
    {
        kos_sem_post(&g_done);
        stage_wait();
        volatile uint32_t me = RR_SPINNER_SENTINEL;
        while (g_rr_stop == 0)
        {
            g_rr_spins = g_rr_spins + 1;
            if (me != RR_SPINNER_SENTINEL)
            {
                g_rr_stack_swap = 1;
                break;
            }
        }
    }
    // The monotonic clock's step, never assumed fine.
    uint64_t clock_granule_ns()
    {
        uint64_t e0 = kos_monotonic_now().ns;
        uint64_t e1 = e0;
        while (e1 == e0) { e1 = kos_monotonic_now().ns; }
        uint64_t e2 = e1;
        while (e2 == e1) { e2 = kos_monotonic_now().ns; }
        return e2 - e1;
    }
    void t_rr()
    {
        TAP_ASK(.workers = 2);
        // The quantum must be resolvable by the monotonic clock or the slice cannot preempt
        // mid-burn.
        uint64_t const granule = clock_granule_ns();
        uint64_t quantum = 1000000ull; // 1 ms on a fine clock (the shipped case)
        if (quantum < granule * 4)
        {
            quantum = granule * 4; // coarse clock: keep the slice well above a granule
        }
        g_rr_spins = 0;
        g_rr_stop = 0;
        g_rr_advanced = 0;
        g_rr_stack_swap = 0;
        kos::thread::Handle a;
        kos::thread::Handle b;
        ArmHold hold;
        TAP_HOLD(hold.thread(&a) and hold.thread(&b));
        TAP_CHECK(kos_sem_init(&g_gate, 0) == 0);
        // Must stay UNPRIVILEGED: that is what exercises the region reload per slice.
        a = kos::thread::create(rr_burner, nullptr, "rrA", 10,
                                {.policy = KOS_POLICY_RR,
                                 .quantum = std::chrono::nanoseconds{quantum}});
        b = kos::thread::create(rr_spinner, nullptr, "rrB", 10,
                                {.policy = KOS_POLICY_RR,
                                 .quantum = std::chrono::nanoseconds{quantum}});
        TAP_CHECK(a.valid() and b.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        stage_release();
        TAP_CHECK(hold.joined());
        tap::diag("rr quantum %u ns, the other RR thread advanced %u during the burn",
                  static_cast<unsigned>(quantum), static_cast<unsigned>(g_rr_advanced));
        // Neither worker ever resumed holding the other's stack. FIRST, because a worker that
        // sees this abandons its loop: the burner then never burns and the progress check
        // below fails too, reporting a stack swap as "the other thread never ran".
        TAP_CHECK(g_rr_stack_swap == 0);
        // The other RR thread ran WHILE the burner burned. Sampled across the burn and not
        // at the end, so one that ran only before the burner started does not satisfy it.
        TAP_CHECK(g_rr_advanced > 0);
    }

    // --- The user compare-and-swap across a switch --------------------------------
    // Two RR threads of one priority on one core add to one word through kickos_user_cas. A
    // switch inside its window that resumes into a stale store overwrites the peer's adds, and
    // the word then falls short of the adds both threads saw succeed. Nothing here steers a
    // switch into the window: the failed compares show only that the threads interleaved.
    constexpr uint64_t UCAS_RUN_NS = 100000000ull;
    uint32_t g_ucas_word = 0;
    volatile uint64_t g_ucas_run_ns = 0;
    volatile uint32_t g_ucas_adds[2] = {0, 0};
    volatile uint32_t g_ucas_misses[2] = {0, 0};

    void ucas_adder(void* arg)
    {
        uintptr_t const me = reinterpret_cast<uintptr_t>(arg);
        kos_sem_post(&g_done);
        stage_wait();
        uint64_t const start = kos_monotonic_now().ns;
        uint32_t adds = 0;
        uint32_t misses = 0;
        uint32_t v = 0;
        uint32_t i = 0;
        while (true)
        {
            uint32_t const got = kickos_user_cas(&g_ucas_word, v, v + 1u);
            if (got == v)
            {
                adds = adds + 1u;
                v = v + 1u;
            }
            else
            {
                misses = misses + 1u;
                v = got;
            }
            i = i + 1u;
            // The clock rarely: a read is a kernel entry, and the switches must land in the CAS.
            if ((i & 1023u) == 0u and kos_monotonic_now().ns - start >= g_ucas_run_ns)
            {
                break;
            }
        }
        g_ucas_adds[me] = adds;
        g_ucas_misses[me] = misses;
    }
    void t_user_cas_switched_out()
    {
        TAP_ASK(.workers = 2);
        // One granule, not t_rr's four: as many switches as the clock allows, and the kernel
        // floors a slice at its timer's minimum delta.
        uint64_t const quantum = clock_granule_ns();
        uint64_t run = UCAS_RUN_NS;
        if (run < quantum * 64)
        {
            run = quantum * 64;
        }
        g_ucas_run_ns = run;
        g_ucas_word = 0;
        g_ucas_adds[0] = 0;
        g_ucas_adds[1] = 0;
        g_ucas_misses[0] = 0;
        g_ucas_misses[1] = 0;
        kos::thread::Handle a;
        kos::thread::Handle b;
        ArmHold hold;
        TAP_HOLD(hold.thread(&a) and hold.thread(&b));
        TAP_CHECK(kos_sem_init(&g_gate, 0) == 0);
        a = kos::thread::create(ucas_adder, reinterpret_cast<void*>(uintptr_t{0}), "ucasA", 10,
                                {.policy = KOS_POLICY_RR,
                                 .quantum = std::chrono::nanoseconds{quantum},
                                 .core_mask = TAP_PIN_CORE});
        b = kos::thread::create(ucas_adder, reinterpret_cast<void*>(uintptr_t{1}), "ucasB", 10,
                                {.policy = KOS_POLICY_RR,
                                 .quantum = std::chrono::nanoseconds{quantum},
                                 .core_mask = TAP_PIN_CORE});
        TAP_CHECK(a.valid() and b.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        stage_release();
        TAP_CHECK(hold.joined());
        uint32_t const adds = g_ucas_adds[0] + g_ucas_adds[1];
        tap::diag("user cas: quantum %u ns, adds %u + %u, failed compares %u + %u, word %u",
                  static_cast<unsigned>(quantum), static_cast<unsigned>(g_ucas_adds[0]),
                  static_cast<unsigned>(g_ucas_adds[1]), static_cast<unsigned>(g_ucas_misses[0]),
                  static_cast<unsigned>(g_ucas_misses[1]), static_cast<unsigned>(g_ucas_word));
        // The threads interleaved, so the word check had a peer to lose adds to.
        TAP_CHECK(g_ucas_misses[0] + g_ucas_misses[1] > 0);
        TAP_CHECK(g_ucas_word == adds);
    }

#if defined(__XTENSA__)
    // --- SCOMPARE1 across a switch -------------------------------------------------
    // One RR thread compares a word holding 0 against 1 while a peer of its priority on its
    // core compares another word holding 0 against 0, leaving SCOMPARE1 at 0. A resume between
    // the first thread's wsr.scompare1 and its S32C1I on anything but its own SCOMPARE1 stores
    // 2 into a word that never held 1.
    uint32_t g_sc1_w = 0;
    uint32_t g_sc1_z = 0;
    Atomic<uint32_t, Order::RELAXED> g_sc1_peer_loops{0};
    volatile uint32_t g_sc1_advanced = 0;
    volatile uint32_t g_sc1_answer = 0;

    // arg null: the thread comparing w against 1, else the peer.
    void sc1_compare(void* arg)
    {
        kos_sem_post(&g_done);
        stage_wait();
        uint64_t const start = kos_monotonic_now().ns;
        uint32_t const before = g_sc1_peer_loops.load();
        uint32_t i = 0;
        while (true)
        {
            if (arg != nullptr)
            {
                (void)kickos_user_cas(&g_sc1_z, 0u, 0u);
                g_sc1_peer_loops = g_sc1_peer_loops.load() + 1u;
            }
            else
            {
                uint32_t const got = kickos_user_cas(&g_sc1_w, 1u, 2u);
                if (got != 0u)
                {
                    g_sc1_answer = got;
                }
            }
            i = i + 1u;
            if ((i & 1023u) == 0u and kos_monotonic_now().ns - start >= g_ucas_run_ns)
            {
                break;
            }
        }
        if (arg == nullptr)
        {
            g_sc1_advanced = g_sc1_peer_loops.load() - before;
        }
    }
    void t_user_cas_scompare1()
    {
        TAP_ASK(.workers = 2);
        uint64_t const quantum = clock_granule_ns();
        uint64_t run = UCAS_RUN_NS;
        if (run < quantum * 64)
        {
            run = quantum * 64;
        }
        g_ucas_run_ns = run;
        g_sc1_w = 0;
        g_sc1_z = 0;
        g_sc1_peer_loops = 0;
        g_sc1_advanced = 0;
        g_sc1_answer = 0;
        kos::thread::Handle a;
        kos::thread::Handle b;
        ArmHold hold;
        TAP_HOLD(hold.thread(&a) and hold.thread(&b));
        TAP_CHECK(kos_sem_init(&g_gate, 0) == 0);
        a = kos::thread::create(sc1_compare, nullptr, "sc1W", 10,
                                {.policy = KOS_POLICY_RR,
                                 .quantum = std::chrono::nanoseconds{quantum},
                                 .core_mask = TAP_PIN_CORE});
        b = kos::thread::create(sc1_compare, &g_sc1_z, "sc1Z", 10,
                                {.policy = KOS_POLICY_RR,
                                 .quantum = std::chrono::nanoseconds{quantum},
                                 .core_mask = TAP_PIN_CORE});
        TAP_CHECK(a.valid() and b.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        stage_release();
        TAP_CHECK(hold.joined());
        tap::diag("scompare1: quantum %u ns, the peer looped %u during the compares, w %u, "
                  "last nonzero answer %u",
                  static_cast<unsigned>(quantum), static_cast<unsigned>(g_sc1_advanced),
                  static_cast<unsigned>(g_sc1_w), static_cast<unsigned>(g_sc1_answer));
        // The peer ran inside the compares, so a switch could land in the window.
        TAP_CHECK(g_sc1_advanced > 0);
        TAP_CHECK(g_sc1_w == 0);
    }

    // st_movsp_probe(bytes, block): after block() returns, MOVSP a1 down by bytes (a nonzero
    // multiple of 16), write each word's own address into the space, call block() again, MOVSP
    // back, and answer how many words changed. block() must block: a switch spills every window
    // but the running one, so both MOVSPs find this frame's caller in memory and raise the
    // alloca exception. The _via4 and _via12 forms reach it by call4 and call12, so the handler
    // reloads a caller window of each size. Assembly because the trap_redzone gate refuses a C
    // frame of unbounded dynamic size anywhere in the tree.
    extern "C" uint32_t st_movsp_probe(uint32_t bytes, void (*block)(void));
    extern "C" uint32_t st_movsp_probe_via4(uint32_t bytes, void (*block)(void));
    extern "C" uint32_t st_movsp_probe_via12(uint32_t bytes, void (*block)(void));
    __asm__(".pushsection .text.st_movsp_probe,\"ax\",@progbits\n"
            ".global st_movsp_probe\n"
            ".type st_movsp_probe, @function\n"
            ".align 4\n"
            "st_movsp_probe:\n"
            "    entry a1, 32\n"
            "    mov a4, a1\n"
            "    callx8 a3\n"
            "    sub a5, a1, a2\n"
            "    movsp a1, a5\n"
            "    mov a5, a1\n"
            "    srli a6, a2, 2\n"
            "1:  s32i a5, a5, 0\n"
            "    addi a5, a5, 4\n"
            "    addi a6, a6, -1\n"
            "    bnez a6, 1b\n"
            "    callx8 a3\n"
            "    movi a7, 0\n"
            "    mov a5, a1\n"
            "    srli a6, a2, 2\n"
            "2:  l32i a8, a5, 0\n"
            "    beq a8, a5, 3f\n"
            "    addi a7, a7, 1\n"
            "3:  addi a5, a5, 4\n"
            "    addi a6, a6, -1\n"
            "    bnez a6, 2b\n"
            "    movsp a1, a4\n"
            "    mov a2, a7\n"
            "    retw\n"
            ".size st_movsp_probe, . - st_movsp_probe\n"
            ".global st_movsp_probe_via4\n"
            ".type st_movsp_probe_via4, @function\n"
            ".align 4\n"
            "st_movsp_probe_via4:\n"
            "    entry a1, 32\n"
            "    mov a6, a2\n"
            "    mov a7, a3\n"
            "    call4 st_movsp_probe\n"
            "    mov a2, a6\n"
            "    retw\n"
            ".size st_movsp_probe_via4, . - st_movsp_probe_via4\n"
            ".global st_movsp_probe_via12\n"
            ".type st_movsp_probe_via12, @function\n"
            ".align 4\n"
            "st_movsp_probe_via12:\n"
            "    entry a1, 48\n"
            "    mov a14, a2\n"
            "    mov a15, a3\n"
            "    call12 st_movsp_probe\n"
            "    mov a2, a14\n"
            "    retw\n"
            ".size st_movsp_probe_via12, . - st_movsp_probe_via12\n"
            ".popsection\n");

    void st_movsp_block()
    {
        kos::sleep_for(std::chrono::milliseconds{1});
    }
    void t_alloca_after_block()
    {
        for (uint32_t bytes = 16; bytes <= 256; bytes = bytes * 4)
        {
            TAP_CHECK(st_movsp_probe_via4(bytes, st_movsp_block) == 0);
            TAP_CHECK(st_movsp_probe(bytes, st_movsp_block) == 0);
            TAP_CHECK(st_movsp_probe_via12(bytes, st_movsp_block) == 0);
        }
    }
#endif

    // --- Sleep ordering (tickless timer) ---------------------------------------
    // main spawns the 40 ms sleeper FIRST, so the two deadlines land in the intended order
    // only while the second spawn costs less than the 30 ms the requests differ by, and
    // nothing bounds a spawn. Each sleeper publishes the deadline it sleeps until. Both
    // outrank main on its one core, so each has parked or ended when main runs again: a clock
    // read then, short of the earlier deadline, says both were armed before either fell due.
    Atomic<uint32_t, Order::RELAXED> g_sleep_due_s{0};
    Atomic<uint32_t, Order::RELAXED> g_sleep_due_l{0};
    void sleeper(void* arg)
    {
        unsigned ms = static_cast<unsigned>(reinterpret_cast<uintptr_t>(arg));
        uint64_t const ns = static_cast<uint64_t>(ms) * 1000000ull;
        char c = 'L';
        if (ms < 20)
        {
            c = 'S';
        }
        kos_monotonic_t const until = kos_after(kos_monotonic_now(), kos_ns(ns));
        uint32_t const due = static_cast<uint32_t>(until.ns);
        if (c == 'S')
        {
            g_sleep_due_s = due;
        }
        else
        {
            g_sleep_due_l = due;
        }
        kos_sleep_until(until);
        log_put(c);
    }
    void t_sleep()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 2);
        log_reset();
        g_sleep_due_s = 0;
        g_sleep_due_l = 0;
        kos::thread::Handle l;
        kos::thread::Handle s;
        ArmHold hold;
        TAP_HOLD(hold.thread(&l) and hold.thread(&s));
        l = kos::thread::create(sleeper, reinterpret_cast<void*>(uintptr_t{40}), "sleepL", 10);
        s = kos::thread::create(sleeper, reinterpret_cast<void*>(uintptr_t{10}), "sleepS", 10);
        uint32_t const spawned = stamp_now();
        TAP_CHECK(l.valid() and s.valid());
        TAP_CHECK(hold.joined());
        uint32_t const due_s = g_sleep_due_s;
        uint32_t const due_l = g_sleep_due_l;
        if (due_s == 0 or due_l == 0)
        {
            tap::skip("a sleeper reached its wake without stamping the deadline it asked for");
            return;
        }
        if (not stamp_before(due_s, due_l))
        {
            TAP_SKIP_VACUOUS("the 10 ms sleeper asked %u us AFTER the 40 ms one, so its deadline "
                             "is not the earlier one and no wake order is owed",
                             static_cast<unsigned>((due_s - due_l) / 1000u));
            return;
        }
        if (not stamp_before(spawned, due_s))
        {
            TAP_SKIP_VACUOUS("main ran again %u us past the 10 ms sleeper's deadline, so that "
                             "sleep may have found it already passed",
                             static_cast<unsigned>((spawned - due_s) / 1000u));
            return;
        }
        TAP_CHECK(log_eq("SL"));
    }

    // --- Two equal-priority threads blocking on one semaphore ------------------
    // The blocker must detach from the ready list before parking on the wait queue (they
    // share one link node), or the second waiter is orphaned and never wakes.
    kos_sem_t g_multi = KOS_SEM_INIT(0);
    void multi_worker(void* arg)
    {
        kos_sem_wait(&g_multi, KOS_NEVER);
        log_put(arg_char(arg));
    }
    void t_multi()
    {
        TAP_ASK(.workers = 2);
        log_reset();
        kos::thread::Handle a;
        kos::thread::Handle b;
        ArmHold hold;
        TAP_HOLD(hold.thread(&a) and hold.thread(&b));
        TAP_CHECK(kos_sem_init(&g_multi, 0) == 0);
        a = irq_spawn(multi_worker, reinterpret_cast<void*>('A'), "multiA", TAP_PRIO_PARKS);
        b = irq_spawn(multi_worker, reinterpret_cast<void*>('B'), "multiB", TAP_PRIO_PARKS);
        TAP_CHECK(a.valid() and b.valid());
        kos_yield();
        kos_sem_post(&g_multi);
        kos_sem_post(&g_multi);
        TAP_CHECK(hold.joined());
        TAP_CHECK(count('A') == 1 and count('B') == 1);
    }

    // --- Tier-1 IRQ-as-event: unprivileged userspace driver --------------------
    // The ready handshake every tier-1 IRQ arm below shares; safe only because they are
    // strictly sequential and each initialises it.
    kos_sem_t g_irq_ready = KOS_SEM_INIT(0);
    void* g_mmio = nullptr; // fake device MMIO word
    constexpr uint32_t IRQDRV_DEV = 4u * sizeof(int);
    constexpr uint32_t IRQDRV_BLK = IRQDRV_DEV + 2u * sizeof(kos_sem_t);
    static_assert(IRQDRV_BLK <= SCRATCH_BLK);
    // Word 0 is the device, words 1..3 are what the driver saw, then its done and ready
    // semaphores.
    kos_sem_t* irqdrv_sem(void* blk, int i)
    {
        return reinterpret_cast<kos_sem_t*>(static_cast<char*>(blk) + IRQDRV_DEV) + i;
    }
    constexpr int IRQDRV_DONE = 0;
    constexpr int IRQDRV_READY = 1;
    constexpr int IRQ_LINE = KICKOS_IRQ_FREE_BASE + 1;
    // Above the floor others_parked() drops main to, so an absence check waits these drivers out.
    constexpr uint8_t IRQ_DRV_PRIO = KICKOS_PRIO_MIN + 1;

    void irq_driver(void* mmio) // caps: line(WAIT)@0, note@1
    {
        kos_cap_t const irq = handed(0);
        kos_cap_t const note = handed(1);
        volatile int* const dev = static_cast<volatile int*>(mmio);
        kos_sem_post(irqdrv_sem(mmio, IRQDRV_READY)); // about to park
        for (int i = 0; i < 3; i++)
        {
            kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
            dev[1 + i] = dev[0];
            kos_irq_ack(irq);
            kos_sem_post(irqdrv_sem(mmio, IRQDRV_DONE));
        }
    }
    // The device's part, played by a thread of main's task.
    kos_sem_t g_irqdev_inited = KOS_SEM_INIT(0);
    bool g_irqdev_ready = false;
    int g_irqdev_raised = 0;
    int g_irqdev_seen[3] = {};
    void irq_device(void* mmio) // caps: line(SIGNAL)@0
    {
        volatile int* const dev = static_cast<volatile int*>(mmio);
        for (int i = 0; i < 4; i++)
        {
            dev[i] = 0;
        }
        kos_sem_t* const done = irqdrv_sem(mmio, IRQDRV_DONE);
        kos_sem_t* const ready = irqdrv_sem(mmio, IRQDRV_READY);
        g_irqdev_ready = kos_sem_init(done, 0) == 0 and kos_sem_init(ready, 0) == 0;
        kos_sem_post(&g_irqdev_inited);
        if (not g_irqdev_ready or kos_sem_wait(ready, after_us(STALL_TOLERANT_US)) != 0)
        {
            return;
        }
        for (int i = 1; i <= 3; i++)
        {
            dev[0] = 0x100 + i;
            if (kos_irq_raise(handed(0)) != 0
                or kos_sem_wait(done, after_us(STALL_TOLERANT_US)) != 0)
            {
                return;
            }
            g_irqdev_raised = i;
        }
        for (int i = 0; i < 3; i++)
        {
            g_irqdev_seen[i] = dev[1 + i];
        }
    }
    void t_irqdrv()
    {
        g_mmio = scratch_block();
        TAP_CHECK(g_mmio != nullptr);
        TAP_CHECK(kos_sem_init(&g_irqdev_inited, 0) == 0);
        g_irqdev_ready = false;
        g_irqdev_raised = 0;
        for (int i = 0; i < 3; i++)
        {
            g_irqdev_seen[i] = 0;
        }
        kos_cap_t irq = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle drv;
        kos::thread::Handle devw;
        ArmHold hold;
        TAP_HOLD(hold.cap(&irq) and hold.cap(&note) and hold.thread(&drv) and hold.thread(&devw));
        TAP_ASK_LINE(&irq, .workers = 2, .notifies = 1, .irq_line = IRQ_LINE);
        note = notify_for_line(irq);
        TAP_CHECK(note != KOS_CAP_NONE);
        hand(irq, note);
        devw = irq_spawn(irq_device, g_mmio, "irqdev", 15);
        TAP_CHECK(devw.valid());
        TAP_CHECK(kos_sem_wait(&g_irqdev_inited, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(g_irqdev_ready);
        // A claim leaves the line MASKED and the ready handshake fires BEFORE the driver's
        // first wait, so arm the line here: otherwise a raise can land on a masked line
        // and the driver's first arm discards it.
        kos_irq_ack(irq);
#if KICKOS_KERNEL_CORES > 1
        uint32_t const drv_core = TAP_PIN_CORE;
#else
        uint32_t const drv_core = 0;
#endif
        drv = kos::thread::create(irq_driver, g_mmio, "irqdrv", 15, {.core_mask = drv_core});
        TAP_CHECK(drv.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_irqdev_raised == 3);
        TAP_CHECK(g_irqdev_seen[0] == 0x101 and g_irqdev_seen[1] == 0x102
                  and g_irqdev_seen[2] == 0x103);
    }

    // Test coalescing while the driver holds the line masked between wake and ack.
    // main controls the release with a semaphore, independent of core count.
    // Readiness and ack-release units alternate on g_irq_ready.
    int g_mask_serviced = 0;
    constexpr int MASK_LINE = KICKOS_IRQ_FREE_BASE + 0;

    void mask_driver(void*) // caps: line(WAIT)@0, note@1
    {
        kos_cap_t const irq = handed(0);
        kos_cap_t const note = handed(1);
        kos_sem_post(&g_irq_ready);
        for (int i = 0; i < 3; i++)
        {
            kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
            g_mask_serviced++;
            kos_sem_post(&g_done);  // phase A: serviced, line still MASKED, not yet acked
            kos_sem_wait(&g_irq_ready, KOS_NEVER); // main holds the masked window open
            kos_irq_ack(irq);
            kos_sem_post(&g_done);  // phase B: the line is ARMED again
        }
    }
    void t_irq_mask()
    {
        g_mask_serviced = 0;
        kos_cap_t irq = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle drv;
        ArmHold hold;
        TAP_HOLD(hold.cap(&irq) and hold.cap(&note) and hold.thread(&drv));
        TAP_ASK_LINE(&irq, .workers = 1, .notifies = 1, .irq_line = MASK_LINE);
        TAP_CHECK(kos_sem_init(&g_irq_ready, 0) == 0);
        note = notify_for_line(irq);
        TAP_CHECK(note != KOS_CAP_NONE);
        kos_irq_ack(irq); // arm the freshly-claimed (masked) line
        hand(irq, note);
        drv = irq_spawn(mask_driver, nullptr, "maskdrv", IRQ_DRV_PRIO);
        TAP_CHECK(drv.valid());
        // Driver is about to wait
        TAP_CHECK(kos_sem_wait(&g_irq_ready, after_us(STALL_TOLERANT_US)) == 0);

        TAP_CHECK(kos_irq_raise(irq) == 0);
        // Phase A: serviced once, stopped before its ack, so masked from here
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(kos_irq_raise(irq) == 0);
        TAP_CHECK(kos_irq_raise(irq) == 0);
        kos_sem_post(&g_irq_ready); // release the window; the driver acks
        // The latch half: a raise taken while the line was masked was kept and redelivered
        // at the ack. main raised nothing after the gate opened, so the second service can
        // only be a redelivery. Two posts: the ack's phase B, then that service's phase A.
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        bool const latched = (g_mask_serviced == 2);

        kos_sem_post(&g_irq_ready);
        // Phase B: acked and ARMED, so a raise below cannot beat the ack
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        bool one_deep = true;
#if KICKOS_KERNEL_CORES > 1
        // The one-deep half is not witnessed above one kernel core. Queueing rather than
        // coalescing shows up only as a service that must not happen, and a service that does
        // not happen raises no event to order a later read after. Gating the driver does not
        // help: a queued latch is consumed at the next gate release and is indistinguishable
        // there from the redelivery of a fresh raise. Checked on every one-core preset.
        tap::partial("one-deep coalescing is a service that must NOT happen");
#else
        TAP_CHECK(others_parked());
        one_deep = (g_mask_serviced == 2);
#endif
        // Liveness: a fresh raise reaches the re-armed line, and the driver's loop ends.
        TAP_CHECK(kos_irq_raise(irq) == 0);
        // phase A of the third service
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        bool const live = (g_mask_serviced == 3);
        kos_sem_post(&g_irq_ready);
        // Its last post, phase B, is banked by the time the join returns.
        TAP_CHECK(hold.joined());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);

        TAP_CHECK(latched);
        TAP_CHECK(one_deep);
        TAP_CHECK(live);
    }

    // --- An EDGE driver can retire a latch it knows is stale -------------------
    // The controller is a reserved block no grant reaches, so kos_irq_discard is a driver's
    // ONLY way to drop a pending it knows is stale: ONE service where coalescing gives two.
    int g_disc_serviced = 0;
    // The one arm that RETIRES a pending: its line must have no source that can re-assert
    // underneath the ICPR write. RP2040 IRQ15 is SIO_IRQ_PROC0, which re-asserts from the
    // core-local FIFO level with no enable bit, and the retired latch redelivers.
#if defined(KICKOS_IRQ_SOFT_ONLY_BASE)
    constexpr int DISCARD_LINE = KICKOS_MAX_IRQ - 1;
#else
    constexpr int DISCARD_LINE = KICKOS_IRQ_FREE_BASE + 9;
#endif

    static_assert(DISCARD_LINE < KICKOS_IRQ_FREE_BASE
                      or DISCARD_LINE > KICKOS_IRQ_FREE_BASE + 7,
                  "the discard line falls inside the selftest's eight-line IRQ block");
    static_assert(IRQ_CTX_LINE < KICKOS_IRQ_FREE_BASE
                      or IRQ_CTX_LINE > KICKOS_IRQ_FREE_BASE + 7,
                  "the irq-context line falls inside the selftest's eight-line IRQ block");
    static_assert(IRQ_CTX_LINE != DISCARD_LINE,
                  "the irq-context and discard arms would share a line");

    // Same held window as the mask arm: the driver stops between its wake and its discard
    // until main reopens the gate, so the raises main fires in between land on a line main
    // knows is masked. g_irq_ready carries both directions, strictly alternating.
    void discard_driver(void*) // caps: line(WAIT)@0, note@1
    {
        kos_cap_t const irq = handed(0);
        kos_cap_t const note = handed(1);
        kos_sem_post(&g_irq_ready);
        for (int i = 0; i < 2; i++)
        {
            kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
            g_disc_serviced++;
            kos_sem_post(&g_done);  // phase A: serviced, MASKED, nothing retired yet
            kos_sem_wait(&g_irq_ready, KOS_NEVER); // main holds the masked window open
            kos_irq_discard(irq);          // retire anything coalesced onto the masked line
            kos_irq_ack(irq);
            kos_sem_post(&g_done);  // phase B: the line is ARMED again
        }
    }
    void t_irq_discard()
    {
        // A bad cap is refused at the same chokepoint as wait/ack, before any controller
        // write.
        TAP_CHECK(kos_irq_discard(KOS_CAP_NONE) == -KOS_EBADF);
        g_disc_serviced = 0;
        kos_cap_t irq = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle drv;
        ArmHold hold;
        TAP_HOLD(hold.cap(&irq) and hold.cap(&note) and hold.thread(&drv));
        TAP_ASK_LINE(&irq, .workers = 1, .notifies = 1, .irq_line = DISCARD_LINE);
        TAP_CHECK(kos_sem_init(&g_irq_ready, 0) == 0);
        note = notify_for_line(irq);
        TAP_CHECK(note != KOS_CAP_NONE);
        kos_irq_ack(irq); // arm the freshly-claimed (masked) line
        hand(irq, note);
        drv = irq_spawn(discard_driver, nullptr, "discirq", IRQ_DRV_PRIO);
        TAP_CHECK(drv.valid());
        TAP_CHECK(kos_sem_wait(&g_irq_ready, after_us(STALL_TOLERANT_US)) == 0);

        TAP_CHECK(kos_irq_raise(irq) == 0);
        // Phase A: serviced once, stopped before its discard, so masked from here
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(kos_irq_raise(irq) == 0);
        TAP_CHECK(kos_irq_raise(irq) == 0);
        kos_sem_post(&g_irq_ready); // release the window; the driver discards, then acks
        // Phase B is load-bearing here, not bookkeeping: a raise from main that beat the
        // discard would be retired by it, and the driver would then wait on a line nothing
        // will raise again.
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        bool retired = true;
#if KICKOS_KERNEL_CORES > 1
        // The retirement half is not witnessed above one kernel core. That the discard
        // dropped the coalesced latch shows up only as a second service that must not happen,
        // and a service that does not happen raises no event to order a later read after.
        // Checked on every one-core preset.
        tap::partial("a retired latch is a service that must NOT happen");
#else
        TAP_CHECK(others_parked());
        retired = (g_disc_serviced == 1);
#endif
        // Liveness, and this half holds on every core count: the discard must retire the
        // latch without wedging the line.
        TAP_CHECK(kos_irq_raise(irq) == 0);
        // phase A of the second service
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        bool const live = (g_disc_serviced == 2);
        kos_sem_post(&g_irq_ready);
        // Its last post, phase B, is banked by the time the join returns.
        TAP_CHECK(hold.joined());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);

        TAP_CHECK(retired);
        TAP_CHECK(live);
    }

    // --- Auto-rearm: wait; service with no explicit ack ------------------------
    // A notify_wait re-arms every signaller CHAINED on the object whose bit it accepts, so a
    // driver that never acks still receives every subsequent IRQ. Driver MUST run above main.
    int g_autorearm_seen = 0;
    constexpr int AUTO_REARM_LINE = KICKOS_IRQ_FREE_BASE + 2;

    void autorearm_driver(void*) // caps: note@1
    {
        // No Irq cap at all: this driver cannot ack even if it wanted to, so the rearm under
        // test can only be the one the wait issues over the bindings CHAINED on the object.
        kos_cap_t const note = handed(0);
        kos_sem_post(&g_irq_ready);
        for (int i = 0; i < 3; i++)
        {
            // no ack: the next wait re-arms the chained line
            kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
            g_autorearm_seen++;
            kos_sem_post(&g_done);
        }
    }
    void t_irq_autorearm()
    {
        g_autorearm_seen = 0;
        kos_cap_t irq = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle drv;
        ArmHold hold;
        TAP_HOLD(hold.cap(&irq) and hold.cap(&note) and hold.thread(&drv));
        TAP_ASK_LINE(&irq, .workers = 1, .notifies = 1, .irq_line = AUTO_REARM_LINE);
        TAP_CHECK(kos_sem_init(&g_irq_ready, 0) == 0);
        note = notify_for_line(irq);
        TAP_CHECK(note != KOS_CAP_NONE);
        kos_irq_ack(irq); // arm the freshly-claimed (masked) line before raising it
        hand(note);
        drv = irq_spawn(autorearm_driver, nullptr, "autoirq", 15);
        TAP_CHECK(drv.valid());
        // main keeps the line until the arm is over: it raises it, and the driver holds no
        // capability naming it, so closing it would drop the last reference, unchain the
        // signaller and take the line away mid-arm.
        TAP_CHECK(kos_sem_wait(&g_irq_ready, after_us(STALL_TOLERANT_US)) == 0);
        for (int i = 0; i < 3; i++)
        {
            TAP_CHECK(kos_irq_raise(irq) == 0);
            TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        }
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_autorearm_seen == 3);
    }

    // --- No phantom wake in the ack;compute;wait shape -------------------------
    // After an explicit ack re-arms the line, exactly ONE raised event must yield exactly
    // ONE wait-return: the second wait BLOCKS. Setting needs_rearm in the ISR instead of on
    // wait-return unmasks early and phantom-posts. Every raise below must target an ARMED line,
    // and the mid-compute one must land between the ack and the next wait.
    int g_phantom_seen = 0;
    constexpr int PHANTOM_LINE = KICKOS_IRQ_FREE_BASE + 4;

    void phantom_driver(void*) // caps: line(WAIT)@0, note@1
    {
        kos_cap_t const irq = handed(0);
        kos_cap_t const note = handed(1);
        kos_sem_post(&g_irq_ready);
        kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
        kos_irq_ack(irq);
        kos_sem_post(&g_done); // acked; main raises the one mid-compute event
        kos_sem_wait(&g_irq_ready, KOS_NEVER); // main holds the compute until it has raised
        kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
        g_phantom_seen++;
        kos_sem_post(&g_done);
        // MUST block: only one event was raised, no phantom
        kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
        g_phantom_seen++;      // reached only on a phantom wake (the bug)
        kos_sem_post(&g_done);
    }
    void t_irq_phantom()
    {
        g_phantom_seen = 0;
        kos_cap_t irq = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle drv;
        ArmHold hold;
        TAP_HOLD(hold.cap(&irq) and hold.cap(&note) and hold.thread(&drv));
        TAP_ASK_LINE(&irq, .workers = 1, .notifies = 1, .irq_line = PHANTOM_LINE);
        TAP_CHECK(kos_sem_init(&g_irq_ready, 0) == 0);
        note = notify_for_line(irq);
        TAP_CHECK(note != KOS_CAP_NONE);
        kos_irq_ack(irq); // arm: every raise below must target an ARMED line
        hand(irq, note);
        drv = irq_spawn(phantom_driver, nullptr, "phantirq", IRQ_DRV_PRIO);
        TAP_CHECK(drv.valid());
        TAP_CHECK(kos_sem_wait(&g_irq_ready, after_us(STALL_TOLERANT_US)) == 0);

        TAP_CHECK(kos_irq_raise(irq) == 0);
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);

        TAP_CHECK(kos_irq_raise(irq) == 0); // the one mid-compute event, on the armed line
        kos_sem_post(&g_irq_ready);
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(g_phantom_seen == 1);

        TAP_CHECK(others_parked());
        TAP_CHECK(g_phantom_seen == 1);

        // Wait is live (blocked, not lost) and the line re-armed itself.
        TAP_CHECK(kos_irq_raise(irq) == 0);
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(g_phantom_seen == 2);
        TAP_CHECK(hold.joined());
    }

    // --- Timed semaphore wait ---------------------------------------------------
    constexpr uint32_t SEM_TIMEOUT_US = 2000;
    kos_sem_t g_st_sem = KOS_SEM_INIT(0);
    void sem_timed_poster(void*)
    {
        (void)kos_sem_post(&g_st_sem);
    }
    void t_sem_timed()
    {
        TAP_ASK(.workers = 1);
        kos_sem_t* const s = &g_st_sem;
        kos::thread::Handle p;
        ArmHold hold;
        TAP_HOLD(hold.thread(&p));
        TAP_CHECK(kos_sem_init(s, 0) == 0);
        TAP_CHECK(kos_sem_init(s, static_cast<uint32_t>(KOS_SEM_COUNT_MAX) + 1u) == -KOS_EINVAL);
        TAP_CHECK(kos_sem_wait(s, KOS_POLL) == -KOS_EAGAIN);
        kos_monotonic_t const t0 = kos_monotonic_now();
        int const rc = kos_sem_wait(s, after_us(SEM_TIMEOUT_US));
        uint64_t const waited_us = kos_between(t0, kos_monotonic_now()).ns / 1000u;
        TAP_CHECK(rc == -KOS_ETIMEDOUT);
        TAP_CHECK(waited_us >= SEM_TIMEOUT_US);
        TAP_CHECK(waited_us < STALL_TOLERANT_US);
        // A wait whose deadline passed before it parked leaves no waiters bit; one that parked and
        // expired leaves it set. Either way the post banks one unit.
        TAP_CHECK(s->word == KOS_WORD_WAITERS or s->word == 0u);
        TAP_CHECK(kos_sem_post(s) == 0);
        TAP_CHECK(s->word == 1u);
        TAP_CHECK(kos_sem_wait(s, KOS_POLL) == 0);
        TAP_CHECK(kos_sem_wait(s, KOS_POLL) == -KOS_EAGAIN);
        p = irq_spawn(sem_timed_poster, nullptr, "stpost", TAP_PRIO_AFTER);
        TAP_CHECK(p.valid());
        TAP_CHECK(kos_sem_wait(s, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(hold.joined());
        TAP_CHECK(kos_sem_wait(s, KOS_POLL) == -KOS_EAGAIN);
        // The count is bounded: a post at the ceiling with no waiter is refused, not banked.
        TAP_CHECK(kos_sem_init(s, static_cast<uint32_t>(KOS_SEM_COUNT_MAX)) == 0);
        TAP_CHECK(kos_sem_post(s) == -KOS_EOVERFLOW);
        TAP_CHECK(s->word == static_cast<uint32_t>(KOS_SEM_COUNT_MAX));
    }

    // --- PI mutex: basic lock/unlock + mutual exclusion (H1) -------------------
    // The kos_yield() inside the critical section is load-bearing: without serialization
    // the peer reads the stale value and updates are lost, so conservation is the only pass.
    constexpr int MTX_ITERS = 20;
    int g_mtx_shared = 0;
    // Each arm's words are statics: every thread of main's task can write them on every board,
    // where main's stack is private to main on a region board.
    kos_mutex_t* mtx_fresh(kos_mutex_t* m)
    {
        m->word = 0;
        return m;
    }
    kos_mutex_t* mtx_arg(void* arg)
    {
        return static_cast<kos_mutex_t*>(arg);
    }
    kos_mutex_t g_mb_m = KOS_MUTEX_INIT;
    void mtx_basic_worker(void* arg)
    {
        for (int i = 0; i < MTX_ITERS; i++)
        {
            kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
            int tmp = g_mtx_shared;
            kos_yield();
            g_mtx_shared = tmp + 1;
            kos_mutex_unlock(mtx_arg(arg));
        }
    }
    void t_mutex_basic()
    {
        TAP_ASK(.workers = 3);
        kos::thread::Handle a;
        kos::thread::Handle b;
        kos::thread::Handle c;
        ArmHold hold;
        TAP_HOLD(hold.thread(&a) and hold.thread(&b) and hold.thread(&c));
        kos_mutex_t* const m = mtx_fresh(&g_mb_m);
        g_mtx_shared = 0;
        a = kos::thread::create(mtx_basic_worker, m, "mbA", 10);
        b = kos::thread::create(mtx_basic_worker, m, "mbB", 10);
        c = kos::thread::create(mtx_basic_worker, m, "mbC", 10);
        TAP_CHECK(a.valid() and b.valid() and c.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_mtx_shared == 3 * MTX_ITERS);
        TAP_CHECK(m->word == 0);
    }

    // Hold times must allow a scheduling round trip (about 10-30 ms on ARMv6-M).
    // Use rendezvous for ordering assertions; time margins cannot guarantee order.
    uint64_t mtx_time_unit()
    {
        // A unit below a few granules is unmeasurable, so the granule is a lower bound.
        uint64_t g0 = kos_monotonic_now().ns;
        uint64_t g1 = g0;
        while (g1 == g0) { g1 = kos_monotonic_now().ns; }
        uint64_t g2 = g1;
        while (g2 == g1) { g2 = kos_monotonic_now().ns; }
        uint64_t granule = g2 - g1;

        // Per-sleep OVERHEAD above a small real sleep: the jitter a 1-unit gap must out-scale.
        constexpr uint32_t N = 8;
        constexpr uint64_t probe = 200000ull; // 200 us
        kos_monotonic_t const t0 = kos_monotonic_now();
        for (uint32_t i = 0; i < N; i++)
        {
            kos_sleep_for(kos_ns(probe));
        }
        uint64_t rt = kos_between(t0, kos_monotonic_now()).ns / N;
        uint64_t overhead = 0;
        if (rt > probe)
        {
            overhead = rt - probe;
        }

        uint64_t unit = overhead * 32;
        uint64_t const gfloor = granule * 4;
        if (unit < gfloor)
        {
            unit = gfloor;
        }
        if (unit < 1000000ull)
        {
            unit = 1000000ull; // 1 ms floor
        }
        if (unit > 30000000ull)
        {
            unit = 30000000ull; // 30 ms cap: glitch guard
        }
        return unit;
    }
    void mtx_spin(uint64_t ns)
    {
        uint64_t start = kos_monotonic_now().ns;
        while (kos_monotonic_now().ns - start < ns)
        {
        }
    }

    // Priority donation: low(8) holds the mutex, high(20) waits and boosts it,
    // and medium(12) must not preempt it. Semaphore posts reach the highest-priority
    // waiter, ordering low -> high -> medium. A peer(8) is ready behind low from the gate on, and
    // the boost ending does not put low behind it.
    uint64_t g_mtx_unit = 1000000ull;
    kos_sem_t g_pi_go = KOS_SEM_INIT(0);
    kos_mutex_t g_pi_m = KOS_MUTEX_INIT;
    void pi_low(void* arg)
    {
        stage_wait();
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        log_put('l');
        kos_sem_post(&g_pi_go);
        log_put('u');
        kos_mutex_unlock(mtx_arg(arg));
        log_put('z');        // reached only after med (12) has run -> proves revert
    }
    void pi_high(void* arg)
    {
        stage_wait();
        kos_sem_wait(&g_pi_go, KOS_NEVER);
        log_put('h');
        kos_sem_post(&g_pi_go);
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER); // low holds it -> block, boost low to 20
        log_put('H');
        kos_mutex_unlock(mtx_arg(arg));
    }
    void pi_med(void*)
    {
        stage_wait();
        kos_sem_wait(&g_pi_go, KOS_NEVER);
        log_put('m');
    }
    void pi_peer(void*)
    {
        stage_wait();
        log_put('p');
    }
    void t_mutex_pi()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 4);
        log_reset();
        kos::thread::Handle lo;
        kos::thread::Handle hi;
        kos::thread::Handle md;
        kos::thread::Handle pe;
        ArmHold hold;
        TAP_HOLD(hold.thread(&lo) and hold.thread(&hi) and hold.thread(&md) and hold.thread(&pe));
        kos_mutex_t* const m = mtx_fresh(&g_pi_m);
        TAP_CHECK(kos_sem_init(&g_gate, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_pi_go, 0) == 0);
        lo = kos::thread::create(pi_low, m, "piLo", 8);
        hi = kos::thread::create(pi_high, m, "piHi", 20);
        md = kos::thread::create(pi_med, nullptr, "piMd", 12);
        pe = kos::thread::create(pi_peer, nullptr, "piPe", 8);
        TAP_CHECK(lo.valid() and hi.valid() and md.valid() and pe.valid());
        stage_release();
        TAP_CHECK(hold.joined());
        TAP_CHECK(count('l') == 1 and count('u') == 1 and count('h') == 1
                  and count('H') == 1 and count('m') == 1 and count('z') == 1
                  and count('p') == 1);
        // High blocks only at the mutex; h before u proves it waited before unlock.
        TAP_CHECK(nth('h', 1) < nth('u', 1));
        TAP_CHECK(nth('u', 1) < nth('m', 1)); // BOOST: boosted low finished CS before med
        TAP_CHECK(nth('u', 1) < nth('H', 1)); // high acquired only after low released
        TAP_CHECK(nth('m', 1) < nth('z', 1)); // REVERT: low back at base, med ran first
        TAP_CHECK(nth('z', 1) < nth('p', 1)); // TURN KEPT: low still ahead of its equal
    }

    // --- Chained/nested boost across two mutexes (H5) ---------------------------
    // A(20) waits on M1 owned by B(10); B waits on M2 owned by C(5). The boost must
    // PROPAGATE two hops, raising C to A's priority. D is ready while C spins, so 'e' before
    // 'd' can only hold if the boost travelled B -> C. Two semaphores are needed, a post
    // being popped by the HIGHEST-priority waiter; and A must be released by C, since a
    // release from B would reach A while B still merely holds M1 and the arm would witness
    // two single-hop walks a one-hop kernel reproduces.
    // C <-> B: M2 is held, then M1 is held and B is about to block.
    kos_sem_t g_ch_up = KOS_SEM_INIT(0);
    // C -> A -> D: B is blocked on M2, then the chain has formed.
    kos_sem_t g_ch_on = KOS_SEM_INIT(0);
    kos_mutex_t g_ch_m1 = KOS_MUTEX_INIT;
    kos_mutex_t g_ch_m2 = KOS_MUTEX_INIT;
    void ch_c(void*)
    {
        stage_wait();
        kos_mutex_lock(&g_ch_m2, KOS_NEVER);
        log_put('c');
        kos_sem_post(&g_ch_up);   // M2 is held: B may take M1
        // B hands `up` back before blocking on M2, and B's block is what boosts us onto the
        // CPU, so getting past this wait means B is ALREADY a waiter on M2.
        kos_sem_wait(&g_ch_up, KOS_NEVER);
        kos_sem_post(&g_ch_on);          // only now may A block on M1
        mtx_spin(g_mtx_unit * 8); // A blocks on M1 inside this
        log_put('e');
        kos_mutex_unlock(&g_ch_m2);
        log_put('C');
    }
    void ch_b(void*)
    {
        kos_sem_wait(&g_ch_up, KOS_NEVER);
        kos_mutex_lock(&g_ch_m1, KOS_NEVER); // before A tries it
        log_put('b');
        kos_sem_post(&g_ch_up);
        // M2: C holds it -> block, boost C to 10, which resumes C's wait
        kos_mutex_lock(&g_ch_m2, KOS_NEVER);
        kos_mutex_unlock(&g_ch_m2);
        kos_mutex_unlock(&g_ch_m1);
    }
    void ch_a(void*)
    {
        kos_sem_wait(&g_ch_on, KOS_NEVER);
        kos_sem_post(&g_ch_on);
        // M1: B holds it AND waits on M2 -> boost B to 20, then C to 20
        kos_mutex_lock(&g_ch_m1, KOS_NEVER);
        kos_mutex_unlock(&g_ch_m1);
    }
    void ch_d(void*)
    {
        kos_sem_wait(&g_ch_on, KOS_NEVER);
        log_put('d');
    }
    void t_mutex_chain()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 4);
        log_reset();
        g_mtx_unit = mtx_time_unit();
        kos::thread::Handle c;
        kos::thread::Handle b;
        kos::thread::Handle a;
        kos::thread::Handle d;
        ArmHold hold;
        TAP_HOLD(hold.thread(&c) and hold.thread(&b) and hold.thread(&a) and hold.thread(&d));
        (void)mtx_fresh(&g_ch_m1);
        (void)mtx_fresh(&g_ch_m2);
        TAP_CHECK(kos_sem_init(&g_gate, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_ch_up, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_ch_on, 0) == 0);
        c = kos::thread::create(ch_c, nullptr, "chC", 5);
        b = kos::thread::create(ch_b, nullptr, "chB", 10);
        a = kos::thread::create(ch_a, nullptr, "chA", 20);
        d = kos::thread::create(ch_d, nullptr, "chD", 15);
        TAP_CHECK(c.valid() and b.valid() and a.valid() and d.valid());
        stage_release();
        TAP_CHECK(hold.joined());
        TAP_CHECK(count('c') == 1 and count('e') == 1 and count('d') == 1
                  and count('b') == 1 and count('C') == 1);
        TAP_CHECK(nth('b', 1) < nth('e', 1)); // chain formed (B took M1 before C released M2)
        TAP_CHECK(nth('e', 1) < nth('d', 1)); // chain boost: C ran above med across two hops
    }

    // --- Owner dies holding the mutex: waiter gets OWNER_DIED (H7) --------------
    // The owner must exit WHILE still holding, with the waiter already queued: that is what
    // makes its death hand the record over and the waiter's lock() return OWNER_DIED. An owner
    // that exits first leaves its id in the word, and the waiter's take is a steal instead.
    int g_od_result = -99;
    kos_mutex_t g_od_m = KOS_MUTEX_INIT;
    kos_sem_t g_od_holds = KOS_SEM_INIT(0);
    // Both threads on one core, the waiter above the owner: the post lets it run until it parks
    // on the owner's word, and the owner dies with it there.
    uint32_t g_od_at_death = 0;
    void od_owner(void* arg)
    {
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        kos_sem_post(&g_od_holds);
        g_od_at_death = __atomic_load_n(&mtx_arg(arg)->word, __ATOMIC_RELAXED);
        kos_exit(0);     // exits still owning: the death hands the word over
    }
    void od_waiter(void* arg)
    {
        kos_sem_wait(&g_od_holds, KOS_NEVER);
        g_od_result = kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        // -KOS_EOWNERDEAD is a HELD acquire: unlock it too, or the robust mutex is stranded.
        // A plain `>= 0` test would skip this, since owner-died is a NEGATIVE code.
        if (g_od_result == 0 or g_od_result == -KOS_EOWNERDEAD)
        {
            kos_mutex_unlock(mtx_arg(arg));
        }
    }
    void t_mutex_owner_died()
    {
        TAP_ASK(.workers = 2);
        g_od_result = -99;
        kos::thread::Handle ow;
        kos::thread::Handle wt;
        ArmHold hold;
        TAP_HOLD(hold.thread(&ow) and hold.thread(&wt));
        kos_mutex_t* const m = mtx_fresh(&g_od_m);
        TAP_CHECK(kos_sem_init(&g_od_holds, 0) == 0);
        wt = irq_spawn(od_waiter, m, "odWt", 12);
        ow = irq_spawn(od_owner, m, "odOwn", 8);
        TAP_CHECK(ow.valid() and wt.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK((g_od_at_death & KOS_WORD_WAITERS) != 0); // the waiter was parked on it
        TAP_CHECK(g_od_result == -KOS_EOWNERDEAD);
        TAP_CHECK(m->word == 0);
    }

    // --- Deadlock refused -KOS_EDEADLK (H6): self-lock + a two-mutex wait cycle -
    int g_cyc_rb = -99;
    kos_mutex_t g_cyc_m1 = KOS_MUTEX_INIT;
    kos_mutex_t g_cyc_m2 = KOS_MUTEX_INIT;
    kos_mutex_t g_dl_self = KOS_MUTEX_INIT;
    kos::Mutex g_dl_wrapped;
    kos_sem_t g_cyc_have1 = KOS_SEM_INIT(0);
    kos_sem_t g_cyc_have2 = KOS_SEM_INIT(0);
    kos_sem_t g_cyc_go_a = KOS_SEM_INIT(0);
    kos_sem_t g_cyc_go_b = KOS_SEM_INIT(0);
    void cyc_a(void*)
    {
        kos_mutex_lock(&g_cyc_m1, KOS_NEVER);
        kos_sem_post(&g_cyc_have1);
        kos_sem_wait(&g_cyc_go_a, KOS_NEVER);
        // M2: B holds -> block; later handed off (r==0)
        int r = kos_mutex_lock(&g_cyc_m2, KOS_NEVER);
        if (r == 0)
        {
            kos_mutex_unlock(&g_cyc_m2);
        }
        kos_mutex_unlock(&g_cyc_m1);
    }
    void cyc_b(void*)
    {
        kos_mutex_lock(&g_cyc_m2, KOS_NEVER);
        kos_sem_post(&g_cyc_have2);
        kos_sem_wait(&g_cyc_go_b, KOS_NEVER);
        // M1: closes the cycle -> refused
        g_cyc_rb = kos_mutex_lock(&g_cyc_m1, KOS_NEVER);
        if (g_cyc_rb == 0)
        {
            kos_mutex_unlock(&g_cyc_m1);
        }
        kos_mutex_unlock(&g_cyc_m2); // hands M2 to A
    }

    constexpr uint32_t MUTEX_EXPIRY_US = 2000;

    void t_mutex_deadlock()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 2);
        kos::thread::Handle a;
        kos::thread::Handle b;
        kos_mutex_t* const self = mtx_fresh(&g_dl_self);
        ArmHold hold;
        TAP_HOLD(hold.owned(self) and hold.thread(&a) and hold.thread(&b));
        // Self-deadlock: a recursive lock is refused (-KOS_EDEADLK), not parked, and leaves
        // the mutex holdable/releasable normally.
        TAP_CHECK(kos_mutex_lock(self, KOS_POLL) == 0);
        TAP_CHECK(kos_mutex_lock(self, KOS_NEVER) == -KOS_EDEADLK);
        TAP_CHECK(kos_mutex_lock(self, KOS_POLL) == -KOS_EDEADLK);
        TAP_CHECK(kos_mutex_unlock(self) == 0);
        // The same through the kernel's contended entry, which the word reached by a raw call.
        TAP_CHECK(kos_mutex_lock(self, KOS_POLL) == 0);
        TAP_CHECK(kickos_mutex_lock_entry(self, KOS_LIMIT_NONE,
                                          KOS_LIMIT_MONOTONIC) == -KOS_EDEADLK);
        TAP_CHECK(kos_mutex_unlock(self) == 0);
        TAP_CHECK(g_dl_wrapped.try_lock());
        TAP_CHECK(not g_dl_wrapped.try_lock());
        TAP_CHECK(kos_mutex_unlock(g_dl_wrapped.native()) == 0);

        // Cross-thread cycle: A owns M1 + waits M2; B owns M2 + tries M1 -> -KOS_EDEADLK.
        g_cyc_rb = -99;
        kos_mutex_t* const m1 = mtx_fresh(&g_cyc_m1);
        (void)mtx_fresh(&g_cyc_m2);
        TAP_CHECK(kos_sem_init(&g_cyc_have1, 0) == 0 and kos_sem_init(&g_cyc_have2, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_cyc_go_a, 0) == 0 and kos_sem_init(&g_cyc_go_b, 0) == 0);
        a = kos::thread::create(cyc_a, nullptr, "cycA", 10);
        b = kos::thread::create(cyc_b, nullptr, "cycB", 10);
        TAP_CHECK(a.valid() and b.valid());
        TAP_CHECK(kos_sem_wait(&g_cyc_have1, after_us(STALL_TOLERANT_US)) == 0); // A owns M1
        TAP_CHECK(kos_mutex_lock(m1, KOS_POLL) == -KOS_EBUSY);
        TAP_CHECK(kos_mutex_lock(m1, after_us(MUTEX_EXPIRY_US)) == -KOS_ETIMEDOUT);
        TAP_CHECK(kos_sem_wait(&g_cyc_have2, after_us(STALL_TOLERANT_US)) == 0); // B owns M2
        kos_sem_post(&g_cyc_go_a);   // A tries M2 -> blocks (B owns it)
        kos_sem_post(&g_cyc_go_b);   // B tries M1 -> would cycle -> -KOS_EDEADLK, not parked
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_cyc_rb == -KOS_EDEADLK);
        TAP_CHECK(m1->word == 0 and g_cyc_m2.word == 0);
    }

    // --- ArmHold releases every kind it holds -----------------------------------
    int g_ah_locked = -99;
    kos_mutex_t g_ah_m = KOS_MUTEX_INIT;
    // Never posted.
    kos_sem_t g_ah_gate = KOS_SEM_INIT(0);
    void ah_parked(void*)
    {
        kos_sem_wait(&g_ah_gate, KOS_NEVER);
    }
    void ah_locker(void* arg)
    {
        g_ah_locked = kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        if (g_ah_locked == 0)
        {
            kos_mutex_unlock(mtx_arg(arg));
        }
    }
    void ah_last(void*) {}
    // Its join times out, so the parked thread is slain.
    constexpr uint32_t AH_PARK_US = 20000;
    void t_arm_hold()
    {
        TAP_ASK(.workers = 2, .tasks = 1, .endpoints = 1, .notifies = 1);
        g_ah_locked = -99;
#if KICKOS_HAVE_ASPACE
        uint32_t frames0 = 0;
        uint32_t ranges0 = 0;
        TAP_CHECK(kos_mem_count(KOS_MEM_FRAMES_FREE, &frames0) == 0
                  and kos_mem_count(KOS_MEM_RANGES_FREE, &ranges0) == 0);
        kos_cap_t frame = KOS_CAP_NONE;
        kos_cap_t space = KOS_CAP_NONE;
        uintptr_t va = 0;
#endif
        kos_cap_t ep = KOS_CAP_NONE;
        kos_mutex_t* const m = mtx_fresh(&g_ah_m);
        kos_cap_t note = KOS_CAP_NONE;
        kos_task_t task = KOS_TASK_NONE;
        kos_task_t held_task = KOS_TASK_NONE;
        kos::thread::Handle parked;
        kos::thread::Handle locker;
        kos::thread::Handle last;
        {
            ArmHold hold;
            TAP_HOLD(hold.cap(&ep) and hold.owned(m) and hold.notify(&note)
                      and hold.task(&task) and hold.thread(&locker) and hold.thread(&last));
#if KICKOS_HAVE_ASPACE
            TAP_HOLD(hold.mapped(&frame, &space, &va));
            TAP_CHECK(kos_frame_create(ASPACE_GRANULE, &frame) == 0
                      and kos_aspace_self(&space) == 0);
            TAP_CHECK(kos_frame_map(frame, space, &va, 0) == 0);
#endif
            TAP_CHECK(kos_endpoint_create(&ep) == 0 and kos_sem_init(&g_ah_gate, 0) == 0);
            TAP_CHECK(kos_mutex_lock(m, KOS_NEVER) == 0);
            TAP_CHECK(kos_notify_create(&note) == 0);
            TAP_CHECK(PeerRun("hold").notify(note).start(&task) == 0);
            held_task = task;
            {
                ArmHold quick(AH_PARK_US);
                TAP_HOLD(quick.thread(&parked));
                parked = kos::thread::create(ah_parked, nullptr, "ahP", 10);
                TAP_CHECK(parked.valid());
            }
            TAP_CHECK(parked.join_for(std::chrono::microseconds{0}) != -KOS_ETIMEDOUT);
            locker = kos::thread::create(ah_locker, m, "ahK", 10);
            TAP_CHECK(locker.valid());
            // Below main, so it has run only if the hold joined it.
            last = irq_spawn(ah_last, nullptr, "ahL", TAP_PRIO_AFTER);
            TAP_CHECK(last.valid());
        }
        TAP_CHECK(ep == KOS_CAP_NONE and note == KOS_CAP_NONE);
        TAP_CHECK(task == KOS_TASK_NONE and kos_task_state(held_task, nullptr) == -KOS_EBADF);
        TAP_CHECK(g_ah_locked == 0);
        TAP_CHECK(last.join_for(std::chrono::microseconds{0}) == 0);
#if KICKOS_HAVE_ASPACE
        uint32_t frames1 = 0;
        uint32_t ranges1 = 0;
        TAP_CHECK(kos_mem_count(KOS_MEM_FRAMES_FREE, &frames1) == 0
                  and kos_mem_count(KOS_MEM_RANGES_FREE, &ranges1) == 0);
        TAP_CHECK(frame == KOS_CAP_NONE and space == KOS_CAP_NONE);
        TAP_CHECK(frames1 == frames0 and ranges1 == ranges0);
#endif
    }

    // B(6) holds M1 and M2 while D(12) waits on M2 and H(20) on M1. Handing M2 to D, B must keep
    // what H still lends it, or D runs before B gives M1 up. On one core, so that each post lets
    // its waiter run until it parks.
    kos_sem_t g_mh_go_d = KOS_SEM_INIT(0);
    kos_sem_t g_mh_go_h = KOS_SEM_INIT(0);
    kos_mutex_t g_mh_m1 = KOS_MUTEX_INIT;
    kos_mutex_t g_mh_m2 = KOS_MUTEX_INIT;
    void mh_b(void*)
    {
        kos_mutex_lock(&g_mh_m1, KOS_NEVER);
        kos_mutex_lock(&g_mh_m2, KOS_NEVER);
        log_put('b');
        kos_sem_post(&g_mh_go_d); // D parks on M2, boost B to 12
        kos_sem_post(&g_mh_go_h); // H parks on M1, boost B to 20
        kos_mutex_unlock(&g_mh_m2);
        log_put('x');
        kos_mutex_unlock(&g_mh_m1); // hand to H, B drops to base
    }
    void mh_h(void*)
    {
        kos_sem_wait(&g_mh_go_h, KOS_NEVER);
        log_put('h');
        kos_mutex_lock(&g_mh_m1, KOS_NEVER);
        log_put('H');
        kos_mutex_unlock(&g_mh_m1);
    }
    void mh_d(void*)
    {
        kos_sem_wait(&g_mh_go_d, KOS_NEVER);
        log_put('d');
        kos_mutex_lock(&g_mh_m2, KOS_NEVER);
        log_put('D');
        kos_mutex_unlock(&g_mh_m2);
    }
    void t_mutex_multi_held()
    {
        TAP_ASK(.workers = 3);
        log_reset();
        kos::thread::Handle b;
        kos::thread::Handle h;
        kos::thread::Handle d;
        ArmHold hold;
        TAP_HOLD(hold.thread(&b) and hold.thread(&h) and hold.thread(&d));
        (void)mtx_fresh(&g_mh_m1);
        (void)mtx_fresh(&g_mh_m2);
        TAP_CHECK(kos_sem_init(&g_mh_go_d, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_mh_go_h, 0) == 0);
        h = irq_spawn(mh_h, nullptr, "mhH", 20);
        d = irq_spawn(mh_d, nullptr, "mhD", 12);
        b = irq_spawn(mh_b, nullptr, "mhB", 6);
        TAP_CHECK(b.valid() and h.valid() and d.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(log_eq("bdhxHD"));
    }

    // --- unlock by a non-owner / of an unlocked mutex both refuse --------------
    // The owner check is reachable from an untrusted caller, so it must return an
    // error code here, never panic.
    int g_nonowner_rc = -99;
    int g_nonowner_entry_rc = -99;
    kos_mutex_t g_ue_m = KOS_MUTEX_INIT;
    void nonowner_unlock(void* arg)
    {
        g_nonowner_rc = kos_mutex_unlock(mtx_arg(arg));
        g_nonowner_entry_rc = static_cast<int>(arch_syscall(
            KOS_SYS_MUTEX_UNLOCK, reinterpret_cast<uintptr_t>(&mtx_arg(arg)->word), 0, 0, 0, 0));
    }
    void t_mutex_unlock_errors()
    {
        TAP_ASK(.workers = 1);
        kos::thread::Handle w;
        kos_mutex_t* const m = mtx_fresh(&g_ue_m);
        ArmHold hold;
        TAP_HOLD(hold.owned(m) and hold.thread(&w));
        TAP_CHECK(kos_mutex_unlock(m) == -KOS_EPERM); // unlocked: the caller holds nothing
        TAP_CHECK(kos_mutex_lock(m, KOS_NEVER) == 0);
        g_nonowner_rc = -99;
        g_nonowner_entry_rc = -99;
        w = kos::thread::create(nonowner_unlock, m, "nonown", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_nonowner_rc == -KOS_EPERM);
        TAP_CHECK(g_nonowner_entry_rc == -KOS_EPERM);
        TAP_CHECK(kos_mutex_unlock(m) == 0);
        // A misaligned word is refused by the kernel before it reads anything.
        uintptr_t const misaligned = reinterpret_cast<uintptr_t>(&m->word) + 2u;
        TAP_CHECK(static_cast<int>(arch_syscall(KOS_SYS_MUTEX_LOCK, misaligned, 0, 0, 0, 0))
                  == -KOS_EINVAL);
    }

    // --- Owner dies holding with NO waiter: the next lock reports it, once ------
    kos_mutex_t g_ods_m = KOS_MUTEX_INIT;
    void od_solo_owner(void* arg)
    {
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        kos_exit(0); // exits owning, no waiter: its id stays in the word for the next take
    }
    void t_mutex_owner_died_nowaiter()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 1);
        kos::thread::Handle ow;
        kos_mutex_t* const m = mtx_fresh(&g_ods_m);
        ArmHold hold;
        TAP_HOLD(hold.owned(m) and hold.thread(&ow));
        ow = kos::thread::create(od_solo_owner, m, "odSolo", 8);
        TAP_CHECK(ow.valid());
        TAP_CHECK(hold.joined()); // the owner acquired, then exited owning
        // A lock left on the dead owner would block forever; this one acquires, told of the
        // death, and the one after it is told nothing.
        TAP_CHECK(kos_mutex_lock(m, KOS_NEVER) == -KOS_EOWNERDEAD);
        TAP_CHECK(kos_mutex_unlock(m) == 0);
        TAP_CHECK(kos_mutex_lock(m, KOS_NEVER) == 0);
        TAP_CHECK(kos_mutex_unlock(m) == 0);
    }

    // --- A thread sets its own priority ----------------------------------------------------
    // S starts below P and raises itself above it, so readying P does not preempt S ('r'
    // first). S then lowers itself below P, which must hand P the CPU before the call returns
    // ('p' before 'l'), and stays ahead of Q, ready at the lower priority ('l' before 'q').
    constexpr uint8_t SP_LOW = 6;
    constexpr uint8_t SP_PEER = 8;
    constexpr uint8_t SP_HIGH = 10;
    kos_sem_t g_sp_go = KOS_SEM_INIT(0);
    int g_sp_raise = -99;
    int g_sp_lower = -99;
    void sp_self(void*)
    {
        stage_wait();
        g_sp_raise = kos_thread_set_priority(kos_thread_self(), SP_HIGH);
        kos_sem_post(&g_sp_go);
        log_put('r');
        g_sp_lower = kos_thread_set_priority(kos_thread_self(), SP_LOW);
        log_put('l');
    }
    void sp_peer(void*)
    {
        stage_wait();
        kos_sem_wait(&g_sp_go, KOS_NEVER);
        log_put('p');
    }
    void sp_equal(void*)
    {
        stage_wait();
        log_put('q');
    }
    void t_prio_self_raise_lower()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 3);
        log_reset();
        g_sp_raise = -99;
        g_sp_lower = -99;
        kos::thread::Handle sp;
        kos::thread::Handle pp;
        kos::thread::Handle qq;
        ArmHold hold;
        TAP_HOLD(hold.thread(&sp) and hold.thread(&pp) and hold.thread(&qq));
        TAP_CHECK(kos_sem_init(&g_gate, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_sp_go, 0) == 0);
        sp = kos::thread::create(sp_self, nullptr, "spSelf", SP_LOW);
        pp = kos::thread::create(sp_peer, nullptr, "spPeer", SP_PEER);
        qq = kos::thread::create(sp_equal, nullptr, "spEq", SP_LOW);
        TAP_CHECK(sp.valid() and pp.valid() and qq.valid());
        stage_release();
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_sp_raise == 0);
        TAP_CHECK(g_sp_lower == 0);
        TAP_CHECK(count('r') == 1 and count('p') == 1 and count('q') == 1 and count('l') == 1);
        TAP_CHECK(nth('r', 1) < nth('p', 1)); // RAISE: P readied below S stayed off the CPU
        TAP_CHECK(nth('p', 1) < nth('l', 1)); // LOWER: P ran before S's call returned
        TAP_CHECK(nth('l', 1) < nth('q', 1)); // AHEAD: its new equal did not
    }

    // L holds the mutex and H waits on it, boosting L to H's priority. L lowers its own base
    // while boosted: it keeps the boost, so M, readied before, stays off the CPU until L unlocks
    // ('u' before 'm'). Unlocked, L falls to the new base, below K as well as M ('k' before
    // 'z'); at its old base it would have run ahead of K.
    constexpr uint8_t PB_BASE = 4;
    constexpr uint8_t PB_K = 6;
    constexpr uint8_t PB_LOW = 8;
    constexpr uint8_t PB_MED = 12;
    constexpr uint8_t PB_HIGH = 20;
    kos_sem_t g_pb_go = KOS_SEM_INIT(0);
    int g_pb_set = -99;
    kos_mutex_t g_pb_m = KOS_MUTEX_INIT;
    void pb_low(void* arg)
    {
        stage_wait();
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        log_put('l');
        kos_sem_post(&g_pb_go);
        g_pb_set = kos_thread_set_priority(kos_thread_self(), PB_BASE);
        log_put('u');
        kos_mutex_unlock(mtx_arg(arg));
        log_put('z');
    }
    void pb_high(void* arg)
    {
        stage_wait();
        kos_sem_wait(&g_pb_go, KOS_NEVER);
        log_put('h');
        // M takes the first unit and K, still short of its own wait, the banked second.
        kos_sem_post(&g_pb_go);
        kos_sem_post(&g_pb_go);
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER); // L holds it -> block, boost L to 20
        log_put('H');
        kos_mutex_unlock(mtx_arg(arg));
    }
    void pb_waiter(void* arg)
    {
        stage_wait();
        kos_sem_wait(&g_pb_go, KOS_NEVER);
        log_put(arg_char(arg));
    }
    void t_prio_self_boosted()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 4);
        log_reset();
        g_pb_set = -99;
        kos::thread::Handle lo;
        kos::thread::Handle hi;
        kos::thread::Handle md;
        kos::thread::Handle kw;
        ArmHold hold;
        TAP_HOLD(hold.thread(&lo) and hold.thread(&hi) and hold.thread(&md) and hold.thread(&kw));
        kos_mutex_t* const m = mtx_fresh(&g_pb_m);
        TAP_CHECK(kos_sem_init(&g_gate, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_pb_go, 0) == 0);
        void* const med_tag = reinterpret_cast<void*>(static_cast<uintptr_t>('m'));
        void* const k_tag = reinterpret_cast<void*>(static_cast<uintptr_t>('k'));
        lo = kos::thread::create(pb_low, m, "pbLo", PB_LOW);
        hi = kos::thread::create(pb_high, m, "pbHi", PB_HIGH);
        md = kos::thread::create(pb_waiter, med_tag, "pbMd", PB_MED);
        kw = kos::thread::create(pb_waiter, k_tag, "pbK", PB_K);
        TAP_CHECK(lo.valid() and hi.valid() and md.valid() and kw.valid());
        stage_release();
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_pb_set == 0);
        TAP_CHECK(count('l') == 1 and count('h') == 1 and count('u') == 1 and count('H') == 1
                  and count('m') == 1 and count('k') == 1 and count('z') == 1);
        TAP_CHECK(nth('h', 1) < nth('u', 1)); // H waited on the mutex before the lowering
        TAP_CHECK(nth('u', 1) < nth('m', 1)); // BOOST KEPT: lowering the base left L at 20
        TAP_CHECK(nth('u', 1) < nth('H', 1));
        TAP_CHECK(nth('m', 1) < nth('z', 1));
        TAP_CHECK(nth('k', 1) < nth('z', 1)); // NEW BASE: L fell below K once unlocked
    }

    // --- Delegation destinations ---------------------------------------------------------
    // Signals from a NON-default index. Ignoring the placement puts the notification at
    // child_cap(0), the signal at child_cap(2) then finds nothing, and main's wait sees no bit.
    constexpr kos_cap_t CAPDEST_AT = KOS_SPAWN_DELEGATED_CAP0 + 2;
#if KICKOS_SELFTEST_PEER
    int capdest_peer()
    {
        return kos_notify(CAPDEST_AT);
    }
#endif

    void t_cap_dest()
    {
        TAP_ASK(.tasks = 1, .notifies = 1);
        kos_cap_t note = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.notify(&note) and hold.task(&t));
        TAP_CHECK(kos_notify_create(&note) == 0);
        kos_cap_grant const caps[] = {{note, KOS_CAP_SIGNAL}, {note, KOS_CAP_SIGNAL}};

        // Two grants naming one slot: the second install would overwrite the first and
        // leak its reference, so the list is refused whole.
        uint16_t const collide[] = {KOS_SPAWN_DELEGATED_CAP0, KOS_SPAWN_DELEGATED_CAP0};
        PeerRun twice("nop");
        twice.caps(caps, 2).p.cap_dest = collide;
        TAP_CHECK(twice.try_start("peer0", &t) == -KOS_EINVAL);

        // A destination past the new task's table. No table reaches KCAP_RESERVED_INDEX, so index
        // 65535 is out of range on every board.
        uint16_t const far_off[] = {KOS_SPAWN_DELEGATED_CAP0, 65535};
        PeerRun past("nop");
        past.caps(caps, 2).p.cap_dest = far_off;
        TAP_CHECK(past.try_start("peer0", &t) == -KOS_EINVAL);

        // A collision with a DEFAULTED entry counts too: entry 0 defaults to child_cap(0) and
        // entry 1 names it explicitly.
        uint16_t const vs_default[] = {0, KOS_SPAWN_DELEGATED_CAP0};
        PeerRun defaulted("nop");
        defaulted.caps(caps, 2).p.cap_dest = vs_default;
        TAP_CHECK(defaulted.try_start("peer0", &t) == -KOS_EINVAL);

        // The POSITIVE half: the notification at child_cap(2) with nothing at child_cap(0) or
        // child_cap(1).
        uint16_t const at3[] = {CAPDEST_AT};
        PeerRun placed("cdest");
        placed.notify(note).caps(caps, 1).p.cap_dest = at3;
        TAP_CHECK(placed.start(&t) == 0);
        uint32_t bits = 0;
        TAP_CHECK(kos_notify_wait(note, 1u, after_us(STALL_TOLERANT_US), &bits) == 0
                  and bits == 1u);
    }

    // --- kos_notify_wait answers on the notification it names ---------------------------------
    // A refusal reports no bit and takes none: the raise is still pending after both.
    void t_notify_wait_answers()
    {
        TAP_ASK(.notifies = 1);
        kos_cap_t note = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.notify(&note));
        uint32_t bits = NOTE_ALL;
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, KOS_POLL, &bits) == -KOS_EBADF and bits == 0u);
        TAP_CHECK(kos_notify_create(&note) == 0);
        TAP_CHECK(kos_notify(note) == 0 and kos_notify(note) == 0);
        bits = NOTE_ALL;
        TAP_CHECK(kos_notify_wait(note, 0u, KOS_POLL, &bits) == -KOS_EINVAL and bits == 0u);
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, KOS_POLL, &bits) == 0 and bits == 1u);
        bits = NOTE_ALL;
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, KOS_POLL, &bits) == -KOS_EAGAIN and bits == 0u);
        TAP_CHECK(kos_notify(note) == 0);
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, KOS_POLL, nullptr) == 0);
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, KOS_POLL, &bits) == -KOS_EAGAIN);
    }

    // --- Several threads wait on one notification ---------------------------------------
    // Every thread on one core and above main, so a raise lets the thread it wakes run until it
    // parks again before main goes on. Each appends its letter and the bits it got, or '!' and its
    // letter where its wait was refused.
    constexpr uint32_t NW_A = 1u << 0;
    constexpr uint32_t NW_B = 1u << 1;
    struct NwWaiter
    {
        char name;
        uint32_t mask;
        kos_monotonic_t until;
        int32_t rc;
    };
    char g_nw_log[32];
    uint32_t g_nw_n = 0;
    kos_cap_t g_nw_note = KOS_CAP_NONE;
    kos_cap_t g_nw_b = KOS_CAP_NONE;
    void nw_put(char first, char second)
    {
        if (g_nw_n + 2u < sizeof(g_nw_log))
        {
            g_nw_log[g_nw_n] = first;
            g_nw_log[g_nw_n + 1u] = second;
            g_nw_n = g_nw_n + 2u;
        }
    }
    void nw_waiter(void* arg)
    {
        NwWaiter* const w = static_cast<NwWaiter*>(arg);
        uint32_t bits = 0;
        while (true)
        {
            w->rc = kos_notify_wait(g_nw_note, w->mask, w->until, &bits);
            if (w->rc != 0)
            {
                nw_put('!', w->name);
                return;
            }
            nw_put(w->name, static_cast<char>('0' + bits));
        }
    }
    kos::thread::Handle nw_start(NwWaiter* w, uint8_t prio)
    {
        return irq_spawn(nw_waiter, w, "nwait", prio);
    }
    // What was appended since the last call.
    bool nw_logged(char const* want)
    {
        g_nw_log[g_nw_n] = '\0';
        bool const same = strlen(want) == g_nw_n and memcmp(g_nw_log, want, g_nw_n) == 0;
        if (not same)
        {
            tap::diag("waiters: got %s, wanted %s", g_nw_log, want);
        }
        g_nw_n = 0;
        return same;
    }
    bool nw_open()
    {
        g_nw_n = 0;
        return kos_notify_create(&g_nw_note) == 0
               and kos_notify_badge(g_nw_note, 1u, &g_nw_b) == 0;
    }

    void t_notify_waiters_order()
    {
        kos::thread::Handle h[3];
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_nw_note) and hold.cap(&g_nw_b) and hold.thread(&h[0])
                 and hold.thread(&h[1]) and hold.thread(&h[2]));
        TAP_ASK(.workers = 3, .notifies = 1);
        TAP_CHECK(nw_open());
        static NwWaiter x = {};
        static NwWaiter y = {};
        static NwWaiter top = {};
        x = {'x', NW_B, KOS_NEVER, 0};
        y = {'y', NW_B, KOS_NEVER, 0};
        top = {'T', NW_A, KOS_NEVER, 0};
        h[0] = nw_start(&x, 12);
        h[1] = nw_start(&y, 12);
        h[2] = nw_start(&top, 13);
        TAP_CHECK(h[0].valid() and h[1].valid() and h[2].valid());
        // Equals take turns, the first parked first, and the higher thread that does not wait for
        // the bit is left alone.
        TAP_CHECK(kos_notify(g_nw_b) == 0);
        TAP_CHECK(kos_notify(g_nw_b) == 0);
        TAP_CHECK(kos_notify(g_nw_b) == 0);
        TAP_CHECK(nw_logged("x2y2x2"));
        TAP_CHECK(kos_notify(g_nw_note) == 0);
        TAP_CHECK(nw_logged("T1"));
        // A poll finds nothing where others wait, and takes no turn: the next raise is y's.
        uint32_t bits = NOTE_ALL;
        TAP_CHECK(kos_notify_wait(g_nw_note, NOTE_ALL, KOS_POLL, &bits) == -KOS_EAGAIN);
        TAP_CHECK(bits == 0u and nw_logged(""));
        TAP_CHECK(kos_notify(g_nw_b) == 0);
        TAP_CHECK(nw_logged("y2"));
        TAP_CHECK(h[2].cancel(KOS_CANCEL_KILL) == 0 and thread_end(&h[2]) == 0);
        TAP_CHECK(nw_logged("!T") and top.rc == -KOS_ECANCELED);
        // Parked last, and the highest: it goes first.
        top.mask = NW_A | NW_B;
        h[2] = nw_start(&top, 13);
        TAP_CHECK(h[2].valid());
        TAP_CHECK(kos_notify(g_nw_b) == 0);
        TAP_CHECK(nw_logged("T2"));
        TAP_CHECK(hold.close(&g_nw_b) == 0 and hold.close(&g_nw_note) == 0);
        TAP_CHECK(thread_end(&h[0]) == 0 and thread_end(&h[1]) == 0 and thread_end(&h[2]) == 0);
        TAP_CHECK(x.rc == -KOS_EBADF and y.rc == -KOS_EBADF and top.rc == -KOS_EBADF);
    }

    // A waiter that leaves by its deadline, a cancel or a slay takes nothing along.
    kos::thread::Handle g_nw_victim;
    int32_t g_nw_polled = 0;
    void nw_slayer(void*)
    {
        // Above the waiter: the raise chooses it, and it is slain before it runs. Its bit is not
        // there for a poll meanwhile.
        (void)kos_notify(g_nw_b);
        g_nw_polled = kos_notify_wait(g_nw_note, NW_B, KOS_POLL, nullptr);
        (void)g_nw_victim.cancel(KOS_CANCEL_SLAY);
    }
    void t_notify_waiters_leave()
    {
        kos::thread::Handle h[3];
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_nw_note) and hold.cap(&g_nw_b) and hold.thread(&h[0])
                 and hold.thread(&h[1]) and hold.thread(&h[2]));
        TAP_ASK(.workers = 3, .notifies = 1);
        TAP_CHECK(nw_open());
        static NwWaiter late = {};
        static NwWaiter gone = {};
        static NwWaiter stays = {};
        late = {'l', NW_B, after_us(20000), 0};
        gone = {'g', NW_B, KOS_NEVER, 0};
        stays = {'s', NW_B, KOS_NEVER, 0};
        h[2] = nw_start(&gone, 13);
        h[0] = nw_start(&stays, 12);
        // Last: a thread spawned once `late` has ended takes its slot, and its join is refused.
        h[1] = nw_start(&late, 14);
        TAP_CHECK(h[0].valid() and h[1].valid() and h[2].valid());
        TAP_CHECK(thread_end(&h[1]) == 0);
        TAP_CHECK(nw_logged("!l") and late.rc == -KOS_ETIMEDOUT);
        TAP_CHECK(h[2].cancel(KOS_CANCEL_KILL) == 0 and thread_end(&h[2]) == 0);
        TAP_CHECK(nw_logged("!g") and gone.rc == -KOS_ECANCELED);
        TAP_CHECK(kos_notify(g_nw_b) == 0);
        TAP_CHECK(nw_logged("s2"));

        // Chosen and slain before it ran: the bit goes to the thread that still waits.
        h[2] = nw_start(&gone, 13);
        TAP_CHECK(h[2].valid());
        g_nw_victim = h[2];
        h[1] = irq_spawn(nw_slayer, nullptr, "nwslay", 14);
        TAP_CHECK(h[1].valid() and thread_end(&h[1]) == 0 and thread_end(&h[2]) == 0);
        TAP_CHECK(g_nw_polled == -KOS_EAGAIN);
        TAP_CHECK(nw_logged("s2"));
        // With nobody left, it is pending.
        g_nw_victim = h[0];
        h[1] = irq_spawn(nw_slayer, nullptr, "nwslay", 14);
        TAP_CHECK(h[1].valid() and thread_end(&h[1]) == 0 and thread_end(&h[0]) == 0);
        uint32_t bits = 0;
        TAP_CHECK(nw_logged(""));
        TAP_CHECK(kos_notify_wait(g_nw_note, NOTE_ALL, KOS_POLL, &bits) == 0 and bits == NW_B);
    }

    // A receive that accepts bits is one waiter among others. caps: the endpoint is main's.
    kos_cap_t g_nw_ep = KOS_CAP_NONE;
    int32_t volatile g_nw_recv = 0;
    void nw_receiver(void*)
    {
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_nw_ep, KOS_RECV_NO_INFO, KOS_NEVER);
        opts.notify_cap = g_nw_note;
        char msg[4];
        while (true)
        {
            opts.notify = NW_A | NW_B;
            int32_t const n = kos_reply_recv(KOS_REPLY_NONE, msg,
                                             kos_call_lens_pack(0, sizeof(msg)), &opts);
            g_nw_recv = n;
            if (n < 0 and n != -KOS_ENOTIFY)
            {
                nw_put('!', 'r');
                return;
            }
            nw_put('r', static_cast<char>('0' + opts.notify));
        }
    }
    void t_notify_waiters_recv()
    {
        kos::thread::Handle h[2];
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_nw_note) and hold.cap(&g_nw_b) and hold.cap(&g_nw_ep)
                 and hold.thread(&h[0]) and hold.thread(&h[1]));
        TAP_ASK(.workers = 2, .endpoints = 1, .notifies = 1);
        TAP_CHECK(nw_open());
        TAP_CHECK(kos_endpoint_create(&g_nw_ep) == 0);
        static NwWaiter plain = {};
        plain = {'p', NW_B, KOS_NEVER, 0};
        h[0] = nw_start(&plain, 12);
        h[1] = irq_spawn(nw_receiver, nullptr, "nwrecv", 13);
        TAP_CHECK(h[0].valid() and h[1].valid());
        TAP_CHECK(kos_notify(g_nw_b) == 0);
        TAP_CHECK(nw_logged("r2"));
        // Off its endpoint and back on it: a message still finds it, and so does a bit after that.
        TAP_CHECK(kos_send(g_nw_ep, "m", 1, after_us(STALL_TOLERANT_US)) == 1);
        TAP_CHECK(nw_logged("r0"));
        TAP_CHECK(kos_notify(g_nw_note) == 0);
        TAP_CHECK(nw_logged("r1"));
        TAP_CHECK(h[1].cancel(KOS_CANCEL_KILL) == 0 and thread_end(&h[1]) == 0);
        TAP_CHECK(nw_logged("!r") and g_nw_recv == -KOS_ECANCELED);
        TAP_CHECK(kos_notify(g_nw_b) == 0);
        TAP_CHECK(nw_logged("p2"));
        TAP_CHECK(hold.close(&g_nw_b) == 0 and hold.close(&g_nw_note) == 0);
        TAP_CHECK(thread_end(&h[0]) == 0);
        TAP_CHECK(nw_logged("!p") and plain.rc == -KOS_EBADF);
    }

    // The last capability to wait ends the waits, with an attached line and a capability to signal
    // still there.
    void t_notify_waiters_end()
    {
        kos_cap_t line = KOS_CAP_NONE;
        kos::thread::Handle h[2];
        ArmHold hold;
        TAP_HOLD(hold.cap(&line) and hold.cap(&g_nw_note) and hold.cap(&g_nw_b)
                 and hold.cap(&g_nw_ep) and hold.thread(&h[0]) and hold.thread(&h[1]));
        TAP_ASK_LINE(&line, .workers = 2, .endpoints = 1, .notifies = 1, .irq_line = IRQ_CTX_LINE);
        TAP_CHECK(nw_open());
        TAP_CHECK(kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, line, g_nw_note, nullptr) == 0);
        TAP_CHECK(kos_endpoint_create(&g_nw_ep) == 0);
        static NwWaiter plain = {};
        plain = {'p', NW_B, KOS_NEVER, 0};
        h[0] = nw_start(&plain, 13);
        h[1] = irq_spawn(nw_receiver, nullptr, "nwrecv", 12);
        TAP_CHECK(h[0].valid() and h[1].valid());
        TAP_CHECK(kos_cap_narrow(g_nw_b, KOS_CAP_SIGNAL) == 0);
        TAP_CHECK(nw_logged(""));
        TAP_CHECK(hold.close(&g_nw_note) == 0);
        TAP_CHECK(thread_end(&h[0]) == 0 and thread_end(&h[1]) == 0);
        TAP_CHECK(nw_logged("!p!r"));
        TAP_CHECK(plain.rc == -KOS_EBADF and g_nw_recv == -KOS_EBADF);
        TAP_CHECK(kos_notify(g_nw_b) == 0);
    }

    // --- One driver per line: a second claim on a bound line is refused --------
    constexpr int OWNERSHIP_LINE = KICKOS_IRQ_FREE_BASE + 5;
    void t_irq_ownership()
    {
        kos_cap_t owned = KOS_CAP_NONE;
        kos_cap_t stolen = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&owned) and hold.cap(&stolen));
        TAP_ASK_LINE(&owned, .irq_line = OWNERSHIP_LINE);
        // main has AUTH_IRQ, so this tests an occupied line rather than missing authority.
        TAP_CHECK(kos_irq_claim(OWNERSHIP_LINE, KOS_IRQ_EDGE, &stolen) == -KOS_EBUSY
                  and stolen == KOS_CAP_NONE);
    }

    // --- A raise on a masked line is latched, and dispatched only at the rearm ---
    // A second source's bit is pending before the wait, so the wait answers under the lock its
    // own rearm runs under: the bits it answers are what was dispatched before that rearm.
    void t_irq_raise_masked()
    {
        kos_cap_t line = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos_cap_t other = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&line) and hold.notify(&note) and hold.cap(&other));
        TAP_ASK_LINE(&line, .notifies = 1, .irq_line = DISCARD_LINE);
        note = notify_for_line(line);
        TAP_CHECK(note != KOS_CAP_NONE);
        TAP_CHECK(kos_notify_badge(note, 1, &other) == 0);
        uint32_t first = 0;
        uint32_t before = 0;
        uint32_t after = 0;
        uint32_t acked = 0;
        TAP_CHECK(kos_irq_ack(line) == 0);
        TAP_CHECK(kos_irq_raise(line) == 0);
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, after_us(STALL_TOLERANT_US), &first) == 0
                  and first == 1u);
        TAP_CHECK(kos_irq_raise(line) == 0);
        TAP_CHECK(kos_notify(other) == 0);
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, after_us(STALL_TOLERANT_US), &before) == 0
                  and before == 2u);
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, after_us(STALL_TOLERANT_US), &after) == 0
                  and after == 1u);
        TAP_CHECK(kos_irq_raise(line) == 0);
        TAP_CHECK(kos_irq_ack(line) == 0);
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, after_us(STALL_TOLERANT_US), &acked) == 0
                  and acked == 1u);
    }

    // --- The tier-1 mint is gated on KOS_AUTH_IRQ ------------------------------
    // The refusal MUST be witnessed from a task holding no KOS_AUTH_IRQ: main's own word carries
    // it, so a claim there tests the GRANT and can never see the refusal.
    constexpr int CLAIM_GATE_LINE = KICKOS_IRQ_FREE_BASE + 7;

#if KICKOS_SELFTEST_PEER
    int claimgate_peer() // gives up its authority first
    {
        if (kos_cap_narrow(KOS_CAP_AUTHORITY, 0u) != 0)
        {
            return -1;
        }
        kos_cap_t line = KOS_CAP_NONE;
        return kos_irq_claim(CLAIM_GATE_LINE, KOS_IRQ_EDGE, &line);
    }
#endif
    void t_irq_claim_gate()
    {
        TAP_ASK(.tasks = 1);
        kos_cap_t owned = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&owned) and hold.task(&t));
        TAP_CHECK(PeerRun("clgate").start(&t) == 0);
        // EPERM, not EBUSY: the line is free, so only the authority gate can refuse it.
        int const refused = peer_dead_status(t);
        TAP_CHECK(task_end(&t) == 0);
        TAP_CHECK(refused == -KOS_EPERM);
        // The refusal left NOTHING behind: main can still claim that same line.
        TAP_CHECK(kos_irq_claim(CLAIM_GATE_LINE, KOS_IRQ_EDGE, &owned) == 0);
        TAP_CHECK(hold.close(&owned) == 0);
    }

    // --- A line comes back when its holder dies --------------------------------
    // A dying task's line cap is dropped and the binding slot freed, so the SAME line is
    // claimable again. Without that release the line returns -KOS_EBUSY forever.
    constexpr int RECLAIM_LINE = CLAIM_GATE_LINE;

    // Do NOT rewrite this as wait-then-raise: main's raise would land on a masked line and the arm
    // would deadlock instead of testing. The ack reaches the ARMED state with no event needed.
    constexpr kos_cap_t RECLAIM_AT = KOS_SPAWN_DELEGATED_CAP0 + 2;
#if KICKOS_SELFTEST_PEER
    int reclaim_peer() // holds the delegated line cap at RECLAIM_AT, then ends
    {
#if KICKOS_KERNEL_CORES > 1
        (void)kos_thread_affinity(kos_thread_self(), TAP_PIN_CORE); // the line's claim core
#endif
        return kos_irq_ack(RECLAIM_AT);
    }
#endif
    // The object the reclaim line signals, held by main for the arm's length: the line must
    // signal SOMEWHERE before the peer's ack can arm it.
    kos_cap_t g_reclaim_note = KOS_CAP_NONE;
    void t_irq_reclaim()
    {
        kos_cap_t first = KOS_CAP_NONE;
        kos_cap_t second = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&first) and hold.cap(&g_reclaim_note) and hold.cap(&second)
                  and hold.task(&t));
        TAP_ASK_LINE(&first, .tasks = 1, .notifies = 1, .irq_line = RECLAIM_LINE);
        g_reclaim_note = notify_for_line(first);
        TAP_CHECK(g_reclaim_note != KOS_CAP_NONE);
        // line@2, @0 and @1 deliberately EMPTY.
        kos_cap_grant const caps[] = {{first, KOS_CAP_WAIT}};
        uint16_t const dest[] = {RECLAIM_AT};
        PeerRun holder("reclaim");
        holder.caps(caps, 1).p.cap_dest = dest;
        TAP_CHECK(holder.start(&t) == 0);
        // main drops its copy, so the peer's end is what takes the refcount to zero, unless it is
        // over already. The NOTIFICATION's own name goes too: the line's attachment holds a
        // reference of its own, so a copy left open here would keep the object alive past the
        // line.
        TAP_CHECK(hold.close(&first) == 0);
        TAP_CHECK(hold.close(&g_reclaim_note) == 0);
        int const acked = peer_dead_status(t);
        TAP_CHECK(task_end(&t) == 0);
        TAP_CHECK(acked == 0);
        // A refusal means death did not release the line.
        TAP_CHECK(kos_irq_claim(RECLAIM_LINE, KOS_IRQ_EDGE, &second) == 0);
        TAP_CHECK(hold.close(&second) == 0);
    }

    // Notification handover across a death: the first server takes one event and ends, and the
    // next event finds nobody waiting. The pending bits live in the object, not the TCB, so the
    // successor's wait finds them. main's capability keeps the object and the line alive across
    // the gap.
    constexpr int HANDOVER_LINE = CLAIM_GATE_LINE;
    Atomic<int32_t, Order::RELAXED> g_ho_first{-99}; // event inherited from the first server
    Atomic<int32_t, Order::RELAXED> g_ho_second{-99}; // event after rearming
    Atomic<int32_t, Order::RELAXED> g_ho_left{-99}; // the first server's own event

    // caps: note@0. The LINE is not delegated: the successor's own wait is what rearms it,
    // which is the second half of this arm.
    void ho_leaver(void*)
    {
        g_ho_left = kos_notify_wait(handed(0), NOTE_ALL, after_us(STALL_TOLERANT_US), nullptr);
    }
    void ho_successor(void*)
    {
        uint32_t bits = 0;
        // main raises nothing before this wait returns, so it is the raise nobody waited for.
        g_ho_first = kos_notify_wait(handed(0), NOTE_ALL, after_us(STALL_TOLERANT_US), &bits);
        kos_sem_post(&g_irq_ready); // main may raise the second event
        g_ho_second = kos_notify_wait(handed(0), NOTE_ALL, after_us(STALL_TOLERANT_US), &bits);
    }
    void t_irq_server_handover()
    {
        g_ho_first = -99;
        g_ho_second = -99;
        g_ho_left = -99;
        kos_cap_t line = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle first;
        kos::thread::Handle second;
        ArmHold hold;
        TAP_HOLD(hold.cap(&line) and hold.cap(&note) and hold.thread(&first)
                 and hold.thread(&second));
        TAP_ASK_LINE(&line, .workers = 1, .notifies = 1, .irq_line = HANDOVER_LINE);
        note = notify_for_line(line);
        TAP_CHECK(note != KOS_CAP_NONE);
        // Arm the claimed line before the raise.
        TAP_CHECK(kos_irq_ack(line) == 0);
        TAP_CHECK(kos_sem_init(&g_irq_ready, 0) == 0);
        hand(note);
        first = irq_spawn(ho_leaver, nullptr, "hoL", 15);
        TAP_CHECK(first.valid());
        TAP_CHECK(kos_irq_raise(line) == 0);
        TAP_CHECK(thread_end(&first) == 0);
        // Reopened by main, the line fires with nobody waiting.
        TAP_CHECK(kos_irq_ack(line) == 0);
        TAP_CHECK(kos_irq_raise(line) == 0);
        hand(note);
        second = irq_spawn(ho_successor, nullptr, "hoS", 15);
        TAP_CHECK(second.valid());
        // Successor finished its first wait
        TAP_CHECK(kos_sem_wait(&g_irq_ready, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(kos_irq_raise(line) == 0);
        TAP_CHECK(hold.joined());
        tap::diag("handover: first server %d, inherited %d, next raise %d",
                  static_cast<int>(g_ho_left.load()),
                  static_cast<int>(g_ho_first.load()),
                  static_cast<int>(g_ho_second.load()));
        TAP_CHECK(g_ho_left.load() == 0);
        TAP_CHECK(g_ho_first.load() == 0);
        TAP_CHECK(g_ho_second.load() == 0);
        TAP_CHECK(hold.close(&line) == 0);
        TAP_CHECK(hold.close(&note) == 0);
    }

    // --- First-arm discards a raise latched before it ---------------------------
    // A raise that lands before a driver's first wait is latched on the line the claim left
    // masked, and the first arm must discard that stale latch (arch_irq_clear_pending) or the
    // first irq.wait() phantom-wakes on garbage. This is the one tier-1 arm where main must not
    // pre-arm the line: pre-arming moves the discard into main and stops testing the driver's
    // own first arm.
    int g_stale_seen = 0;
    constexpr int STALE_LINE = KICKOS_IRQ_FREE_BASE + 6;

    void stale_driver(void*) // caps: line(WAIT)@0, note@1
    {
        kos_cap_t const note = handed(1);
        kos_sem_post(&g_irq_ready);
        // first arm discards the latch, then MUST block
        kos_notify_wait(note, NOTE_ALL, KOS_NEVER, nullptr);
        g_stale_seen++;         // only after main raises a REAL event
    }
    void t_irq_stale_register()
    {
        g_stale_seen = 0;
        kos_cap_t irq = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle drv;
        ArmHold hold;
        TAP_HOLD(hold.cap(&irq) and hold.cap(&note) and hold.thread(&drv));
        TAP_ASK_LINE(&irq, .workers = 1, .notifies = 1, .irq_line = STALE_LINE);
        TAP_CHECK(kos_sem_init(&g_irq_ready, 0) == 0);
        // Neither the claim nor the attach below arms the line, so both raises latch for the
        // driver's own first wait to discard.
        int const early = kos_irq_raise(irq);
        int const again = kos_irq_raise(irq);
        note = notify_for_line(irq);
        TAP_CHECK(note != KOS_CAP_NONE);
        hand(irq, note);
        drv = irq_spawn(stale_driver, nullptr, "staleirq", IRQ_DRV_PRIO);
        TAP_CHECK(drv.valid());
        // Driver is about to take its first wait
        TAP_CHECK(kos_sem_wait(&g_irq_ready, after_us(STALL_TOLERANT_US)) == 0);
        bool no_phantom = true;
#if KICKOS_KERNEL_CORES > 1
        // The no-phantom half is not witnessed above one kernel core. A wake that must not
        // happen raises no event, and the liveness half below cannot separate the two: under
        // the phantom the driver wakes on the stale latch, and main's later raise then lands
        // on a line with no waiter, leaving the same count. Checked on every one-core preset.
        tap::partial("a phantom wake is a wake that must NOT happen");
#else
        TAP_CHECK(others_parked());
        no_phantom = (g_stale_seen == 0);
#endif
        // Liveness, on every core count. main cannot observe the driver REACH its first
        // wait, and that wait is what arms the line: a raise landing before it is cleared by
        // the arm itself, which is the behaviour under test. So raise until one is delivered,
        // bounded.
        kos_monotonic_t const deadline = after_us(STALL_TOLERANT_US);
        TAP_CHECK(kos_irq_raise(irq) == 0);
        while (g_stale_seen == 0 and kos_monotonic_now().ns <= deadline.ns)
        {
            kos_sleep_for(kos_ns(IRQ_EDGE_POLL_NS));
            TAP_CHECK(kos_irq_raise(irq) == 0);
        }
        bool const live = (g_stale_seen == 1);

        TAP_CHECK(early == 0 and again == 0);
        TAP_CHECK(no_phantom);
        TAP_CHECK(live);
        TAP_CHECK(hold.joined());
    }

    // --- Caller-owned thread stack: spawn takes a caller-provided stack, and rejects an
    // undersized or misaligned one -------------------------------------------------------
    kos_cap_t g_cstk_ep = KOS_CAP_NONE;
    void caller_stack_worker(void*) // caps: g_cstk_ep(SIGNAL)@0
    {
        (void)kos_send(handed(0), "", 0, KOS_NEVER);
    }

    // 0 where the spawn's child reported on g_cstk_ep and exited, else the spawn's refusal or
    // the receive's error: a child killed on its first push never reports. A child it saw gone
    // is forgotten: its slot is the next spawn's, and a join through the old handle then fails.
    int cstk_ran(kos::thread::Handle& t)
    {
        if (not t.valid())
        {
            return t.error();
        }
        char b = 0;
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, g_cstk_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        int32_t const rc = kos_reply_recv(KOS_REPLY_NONE, &b, kos_call_lens_pack(0, 0), &o);
        int const jrc = thread_end(&t);
        if (rc < 0)
        {
            return rc;
        }
        return jrc;
    }

    // The least a spawn charges a caller's stack above KICKOS_MIN_STACK_SIZE: the thread's libc
    // state, which is always carved.
    constexpr uint32_t CSTK_CARVE_LEAST = KICKOS_REENT_CARVE;

    // Where no region descriptor shapes a stack.
#if !KICKOS_MEMORY_ENFORCED
    // Not a power of two, and 16 past a 32-byte boundary: with no region descriptor, spawn owes it
    // the ABI's alignment and nothing more on every arch. The worker runs the deepest kernel dispatch on it, hence the floor.
    constexpr uint32_t CSTK_ODD = ((KICKOS_MIN_STACK_SIZE + CSTK_CARVE_LEAST + 31u) & ~31u) + 16u;
    constexpr uint32_t CSTK_BLOCK = CSTK_ODD + 32u;
    static_assert(CSTK_ODD >= KICKOS_MIN_STACK_SIZE + CSTK_CARVE_LEAST,
                  "below the per-arch stack floor");
    static_assert((CSTK_ODD & (CSTK_ODD - 1u)) != 0u, "a power of two proves nothing here");
    int g_cstk_odd_errno = 0;
    kos_sem_t g_cstk_release = KOS_SEM_INIT(0);
    void caller_stack_errno_worker(void*)
    {
        char* end = nullptr;
        (void)strtol("10", &end, 99);
        kos_sem_post(&g_done);
        kos_sem_wait(&g_cstk_release, KOS_NEVER);
        g_cstk_odd_errno = errno;
    }
#endif
    // A power of two, doubled until it is past the spawn floor, which the carve adds to.
    constexpr uint32_t cstk_size()
    {
        uint32_t size = 2048;
        while (size <= KICKOS_MIN_STACK_SIZE + CSTK_CARVE_LEAST)
        {
            size = size * 2u;
        }
        return size;
    }
    constexpr uint32_t CSTK_STK = cstk_size();
    // Where regions are powers of two the block is aligned to its own size, and 16 bytes past
    // the stack would double it. Elsewhere the 16 stand: the smallest parts' arena measurements
    // were taken with them.
#if defined(KICKOS_MPU_MIN_REGION_CFG) and defined(KICKOS_MPU_REGION_POW2_CFG) \
    and KICKOS_MPU_MIN_REGION_CFG != 0 and KICKOS_MPU_REGION_POW2_CFG != 0
    constexpr uint32_t CSTK_RESERVE = CSTK_STK;
#else
    constexpr uint32_t CSTK_RESERVE = CSTK_STK + 16u;
#endif

    // The block the caller-stack arms share.
    constexpr RamAsk CSTK_RAM = {CSTK_RESERVE};
    void* cstk_stack(void* raw)
    {
        return reinterpret_cast<void*>((reinterpret_cast<uintptr_t>(raw) + 15u) & ~uintptr_t{15});
    }
#if not KICKOS_MEMORY_ENFORCED
    // The odd stack, in the caller-stack block once the child before it has ended: a stack
    // must lie in a block its spawner reserved.
    static_assert(CSTK_BLOCK <= CSTK_RESERVE, "the odd stack leaves the block it shares");
    void* cstk_odd(void* raw)
    {
        uintptr_t const at = (reinterpret_cast<uintptr_t>(raw) + 31u) & ~uintptr_t{31};
        return reinterpret_cast<void*>(at + 16u);
    }
#endif

#if not KICKOS_HAVE_ASPACE
    // cstk_ran of a peer's entry: the create's refusal, or its end status once it has reported.
    int cstk_peer_ran(PeerRun& run, kos_task_t* t)
    {
        int const rc = run.start(t);
        if (rc != 0)
        {
            return rc;
        }
        char b = 0;
        bool const reported = report_await(g_cstk_ep, &b, 0);
        int const status = peer_dead_status(*t);
        if (task_end(t) != 0 or not reported)
        {
            return -KOS_ETIMEDOUT;
        }
        return status;
    }

    // A child whose stack lies whole in memory its task reads and writes runs on every MPU. One
    // whose stack leaves that memory is refused where the MPU faults on an address two regions
    // cover, and runs everywhere else.
    void t_caller_stack_overlap()
    {
        TAP_ASK(.endpoints = 1);
        void* const raw = st_ram<CSTK_RAM, 0>();
        TAP_CHECK(raw != nullptr);
        void* const stk = cstk_stack(raw);
        uint32_t const size = CSTK_STK;
        int want = 0;
        if (ST_MPU_OVERLAP == ARCH_MPU_OVERLAP_FAULTS)
        {
            want = -KOS_EINVAL;
        }
        kos_task_t task = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_cstk_ep) and hold.task(&task));
        TAP_CHECK(kos_endpoint_create(&g_cstk_ep) == 0);
        kos_cap_grant caps[] = {{g_cstk_ep, KOS_CAP_SIGNAL}};
        // The stack inside its task's block, under a window of its task, and half out of its block.
        kos_window const w = {stk, size, 0u, KOS_WINDOW_MEMORY, 0};
        int drc = 0;
        int wrc = 0;
        int prc = want;
        if (KICKOS_SELFTEST_PEERS > 0)
        {
            // The entry's stack, in the block the task is created over.
            PeerRun peer("cstk");
            peer.caps(caps, 1).stack(stk, size);
            drc = cstk_peer_ran(peer.block(stk, size), &task);
            prc = cstk_peer_ran(peer.block(stk, size / 2u), &task);
            wrc = cstk_peer_ran(peer.block(nullptr, 0).windows(&w, 1), &task);
        }
        else
        {
            tap::partial("data-region half not run: this image declares no peer");
        }
        TAP_CHECK(hold.close(&g_cstk_ep) == 0);
        tap::diag("a stack in its task's block %d, under a window of its task %d, half out of its "
                  "block %d (want %d)", drc, wrc, prc, want);
        TAP_CHECK(drc == 0);
        TAP_CHECK(wrc == 0);
        TAP_CHECK(prc == want);
    }
#endif

#if defined(__thumb2__)
    // --- A syscall issued inside an IT block -----------------------------------------------------
    // The three slots after the svc are false. The trap must still enter the kernel's own code
    // with no condition state of the caller's, and come back to the caller with the result.
    extern "C" int32_t it_block_syscall(uint32_t nr);
    __asm__(".section .text.it_block_syscall,\"ax\",%progbits\n"
            ".global it_block_syscall\n"
            ".type it_block_syscall, %function\n"
            ".thumb_func\n"
            "it_block_syscall:\n"
            "    cmp    r0, r0\n"
            "    iteee  eq\n"
            "    svceq  #0\n"
            "    movne  r0, #1\n"
            "    movne  r0, #2\n"
            "    movne  r0, #3\n"
            "    bx     lr\n"
            ".size it_block_syscall, . - it_block_syscall\n"
            ".previous\n");
    void t_svc_in_it_block()
    {
        TAP_CHECK(it_block_syscall(KOS_SYS_YIELD) == 0);
    }
#endif

#if defined(__arm__) and not KICKOS_HAVE_ASPACE and KICKOS_FAULT_ISOLATION
    // --- A thread's parked frame under a writer that is not the thread ------------------------
    // The victim, a peer, parks its user context by preemption at an SP it publishes, on a stack
    // main reserved; a helper of main's then rewrites the parked words. The resume must stay the
    // victim's own: never a handler-mode branch, never a privileged thread, and a fault it takes
    // there is its task's alone.
    constexpr uint32_t PF_MAGIC = 0x50465231u;
    constexpr uint32_t PF_SPINNING = 1u;
    constexpr uint32_t PF_RELEASED = 2u;
    // What the payload reports: unprivileged in thread mode, privileged in thread mode, or
    // entered in handler mode first.
    constexpr uint32_t PF_UNPRIV = 1u;
    constexpr uint32_t PF_PRIV_THREAD = 2u;
    constexpr uint32_t PF_HANDLER = 3u;
    // The parked words the scribble covers below the published SP: either hardware frame shape,
    // {s16-s31} and the callee block.
    constexpr uint32_t PF_WINDOW = 256u;

    // The victim's mailbox, a local of its own frame above the parked words.
    enum PfBox : uint32_t
    {
        PF_BOX_MAGIC,
        PF_BOX_SP,
        PF_BOX_PAYLOAD,
        PF_BOX_STATE,
        PF_BOX_WORDS
    };

#if KICKOS_SELFTEST_PEER
    // r4 is what the payload's handler-mode half leaves behind: exception return keeps it.
    extern "C" __attribute__((noreturn, used)) void pf_report(uint32_t r4, uint32_t control)
    {
        uint32_t verdict = PF_UNPRIV;
        if (r4 == 0x50574E44u)
        {
            verdict = PF_HANDLER;
        }
        else if ((control & 1u) == 0u)
        {
            verdict = PF_PRIV_THREAD;
        }
        (void)kos_send(child_cap(0), &verdict, sizeof(verdict), KOS_NEVER);
        kos_exit(0);
    }
    // Entered through a rewritten resume. In handler mode it marks r4 and returns to thread mode
    // on the PSP the switch left; in thread mode it reports. Its address has bit 4 set, so a
    // switcher reading it as EXC_RETURN pops no FP block.
    extern "C" void pf_payload(void);
    __asm__(".section .text.pf_payload,\"ax\",%progbits\n"
            ".balign 32\n"
            ".space 16\n"
            ".global pf_payload\n"
            ".type pf_payload, %function\n"
            ".thumb_func\n"
            "pf_payload:\n"
            "    mrs   r0, ipsr\n"
            "    cmp   r0, #0\n"
            "    beq   1f\n"
            "    ldr   r4, =0x50574E44\n"
            "    ldr   r0, =0xFFFFFFFD\n"
            "    bx    r0\n"
            "1:  mov   r0, r4\n"
            "    mrs   r1, control\n"
            "    ldr   r2, =pf_report\n"
            "    bx    r2\n"
            "    .ltorg\n"
            ".size pf_payload, . - pf_payload\n"
            ".previous\n");
    // Moves SP to `sp`, publishes the spin and spins on `state` with nothing pushed, so a
    // preemption parks the frame exactly under `sp`.
    extern "C" void pf_spin(uint32_t volatile* state, uintptr_t sp);
    __asm__(".section .text.pf_spin,\"ax\",%progbits\n"
            ".global pf_spin\n"
            ".type pf_spin, %function\n"
            ".thumb_func\n"
            "pf_spin:\n"
            "    mov   r12, sp\n"
            "    mov   sp, r1\n"
            "    movs  r2, #1\n"
            "    str   r2, [r0]\n"
            "1:  ldr   r2, [r0]\n"
            "    cmp   r2, #1\n"
            "    beq   1b\n"
            "    mov   sp, r12\n"
            "    bx    lr\n"
            ".size pf_spin, . - pf_spin\n"
            ".previous\n");
    static_assert(PF_SPINNING == 1u, "pf_spin stores and compares the literal 1");

    int pf_victim() // caps: E(SIGNAL)@0
    {
        peer_seat(TAP_PRIO_AFTER);
        uint32_t volatile box[PF_BOX_WORDS] = {};
        uintptr_t sp = 0;
        __asm__ volatile("mov %0, sp" : "=r"(sp));
        uintptr_t const park = (sp - 64u) & ~uintptr_t{7};
        box[PF_BOX_SP] = park;
        box[PF_BOX_PAYLOAD] = reinterpret_cast<uintptr_t>(&pf_payload);
        box[PF_BOX_MAGIC] = PF_MAGIC;
        pf_spin(&box[PF_BOX_STATE], park);
        return 0;
    }
#else
    enum PfScribble : uint32_t
    {
        PF_EXC_RETURN,
        PF_IPSR
    };
    struct PfJob
    {
        uintptr_t lo;
        uint32_t size;
        PfScribble how;
        int rc;
    };
    PfJob g_pf_job = {};

    // Runs once the victim spins, which it is no longer doing while this thread runs, and
    // rewrites the words parked under its SP: both frame shapes get a PC and an xPSR, at the
    // offsets each would have them.
    void pf_scribbler(void*)
    {
        PfJob& j = g_pf_job;
        j.rc = st_self_grant(reinterpret_cast<void*>(j.lo), j.size, 0);
        if (j.rc != 0)
        {
            return;
        }
        uint32_t volatile* box = nullptr;
        kos_monotonic_t const until = after_us(STALL_TOLERANT_US);
        while (box == nullptr and kos_monotonic_now().ns <= until.ns)
        {
            for (uintptr_t at = j.lo; at + PF_BOX_WORDS * 4u <= j.lo + j.size; at += 4u)
            {
                auto* const w = reinterpret_cast<uint32_t volatile*>(at);
                if (w[PF_BOX_MAGIC] == PF_MAGIC and w[PF_BOX_STATE] == PF_SPINNING)
                {
                    box = w;
                    break;
                }
            }
            if (box == nullptr)
            {
                kos::sleep_for(std::chrono::milliseconds{1});
            }
        }
        if (box == nullptr)
        {
            j.rc = -KOS_ETIMEDOUT;
            return;
        }
        uint32_t const payload = box[PF_BOX_PAYLOAD];
        auto* const top = reinterpret_cast<uint32_t volatile*>(box[PF_BOX_SP]);
        if (j.how == PF_EXC_RETURN)
        {
            for (uint32_t i = 1; i <= PF_WINDOW / 4u; i++)
            {
                top[-static_cast<int>(i)] = payload | 1u;
            }
            top[-2] = payload & ~1u;  // basic frame PC
            top[-1] = 0x01000000u;    // basic frame xPSR
            top[-20] = payload & ~1u; // extended frame PC
            top[-19] = 0x01000000u;   // extended frame xPSR
        }
        else
        {
            top[-1] = 0x0100000Eu;
            top[-19] = 0x0100000Eu;
        }
        box[PF_BOX_STATE] = PF_RELEASED;
    }

    // The victim's task status, and its report where the scribble makes it send one.
    void pf_run(PfScribble how, uint32_t* verdict, int* status)
    {
        void* const raw = st_ram<CSTK_RAM, 0>();
        TAP_CHECK(raw != nullptr);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_task_t task = KOS_TASK_NONE;
        kos::thread::Handle helper;
        // The scribbler's wait for the victim's spin, and its scribble.
        ArmHold hold(2u * STALL_TOLERANT_US);
        TAP_HOLD(hold.cap(&ep) and hold.task(&task) and hold.thread(&helper));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        g_pf_job = {reinterpret_cast<uintptr_t>(raw), CSTK_RESERVE, how, 1};
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL}};
        PeerRun victim("pfv");
        victim.p.instance = "peer0";
        TAP_CHECK(victim.caps(caps, 1).stack(cstk_stack(raw), CSTK_STK).start(&task) == 0);
        helper = kos::thread::create(pf_scribbler, nullptr, "pfS", TAP_PRIO_PARKS);
        TAP_CHECK(helper.valid());
        TAP_CHECK(hold.joined());
        tap::diag("scribbler: %d", g_pf_job.rc);
        TAP_CHECK(g_pf_job.rc == 0);
        if (how == PF_EXC_RETURN)
        {
            TAP_CHECK(report_await(ep, verdict, sizeof(*verdict)));
        }
        *status = peer_dead_status(task);
        TAP_CHECK(task_end(&task) == 0);
    }

    // A rewritten EXC_RETURN slot, PC and xPSR: the victim resumes at the writer's code as its
    // own unprivileged self, and never through a handler-mode branch.
    void t_parked_frame_exc_return()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .endpoints = 1);
        uint32_t verdict = 0;
        int status = -1;
        pf_run(PF_EXC_RETURN, &verdict, &status);
        tap::diag("payload verdict %u, victim status %d", static_cast<unsigned>(verdict), status);
        TAP_CHECK(verdict == PF_UNPRIV);
        TAP_CHECK(status == 0);
    }

    // A non-zero IPSR in the parked xPSR. ARMv7-M and ARMv8-M fault the return to thread mode,
    // which must be the victim task's fault; ARMv6-M leaves it UNPREDICTABLE, so its switcher
    // scrubs the field and the victim runs on.
    void t_parked_frame_ipsr()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .endpoints = 1);
        uint32_t verdict = 0;
        int status = -1;
        pf_run(PF_IPSR, &verdict, &status);
        tap::diag("victim status %d", status);
#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7)
        TAP_CHECK(status == KOS_EXIT_FAULT);
#else
        TAP_CHECK(status == 0);
#endif
    }
#endif
#endif

    void t_caller_stack()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        // Reject a non-null, tiny + misaligned caller stack: -KOS_EINVAL, not run or corrupt.
        TAP_CHECK(kos::thread::create(caller_stack_worker, nullptr, "badstk", 10,
                                      {.stack = reinterpret_cast<void*>(0x1),
                                       .stack_size = 8}).error()
                  == -KOS_EINVAL);
        // Accept a properly-sized, aligned caller-owned stack.
        constexpr uint32_t STK = CSTK_STK;
        void* const raw = st_ram<CSTK_RAM, 0>();
        TAP_CHECK(raw != nullptr);
        // Allocation grants nothing, and where a backend translates the block is not even
        // mapped: a child started on it would fault on its first push. The worker's stack then
        // lies in a block its task reads and writes, on every backend.
        TAP_CHECK(st_self_grant(raw, CSTK_RESERVE, 0) == 0);
        void* const stk = cstk_stack(raw);
        // One KICKOS_STACK_ALIGN unit below the least floor a spawn charges, with an aligned
        // base, so only the size check can reject it.
        constexpr uint32_t UNDER = KICKOS_MIN_STACK_SIZE + CSTK_CARVE_LEAST - 16u;
        TAP_CHECK(kos::thread::create(caller_stack_worker, nullptr, "undf", 10,
                                      {.stack = stk, .stack_size = UNDER}).error()
                  == -KOS_EINVAL);
        kos::thread::Handle t;
        kos::thread::Handle to;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_cstk_ep) and hold.thread(&t) and hold.thread(&to));
        TAP_CHECK(kos_endpoint_create(&g_cstk_ep) == 0);
        hand(g_cstk_ep);
        t = kos::thread::create(caller_stack_worker, nullptr, "cstk", 10,
                                {.stack = stk, .stack_size = STK});
        int const ran = cstk_ran(t);
        TAP_CHECK(hold.close(&g_cstk_ep) == 0);
        TAP_CHECK(ran == 0);
#if !KICKOS_MEMORY_ENFORCED
        // The worker sets its errno through libc, parks, and reads it back after this thread has
        // set a different one: a thread whose libc state was never seated shares this one's.
        TAP_CHECK(kos_sem_init(&g_cstk_release, 0) == 0);
        g_cstk_odd_errno = 0;
        to = kos::thread::create(caller_stack_errno_worker, nullptr, "cstkO", 10,
                                 {.stack = cstk_odd(raw), .stack_size = CSTK_ODD});
        TAP_CHECK(to.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        char* end = nullptr;
        (void)strtol("99999999999999999999999999", &end, 10);
        int const mine = errno;
        kos_sem_post(&g_cstk_release);
        TAP_CHECK(hold.joined());
        TAP_CHECK(mine == ERANGE);
        TAP_CHECK(g_cstk_odd_errno == EINVAL);
        TAP_CHECK(errno == ERANGE);
#endif
    }

    // --- When a stack is the caller's again ------------------------------------------------
    // At once where a join has answered or a create has refused: the stack is filled then, and what others do meanwhile
    // changes no byte of it. Each round builds its thread where the last one stood.
    enum CstkEnd
    {
        CSTK_RETURNS,
        CSTK_KILLED,
        CSTK_SLAIN,
        CSTK_REFUSED,
        CSTK_ENDS
    };
    enum CstkFault
    {
        CSTK_FINE,
        CSTK_NOT_BUILT,
        CSTK_NOT_ENDED,
        CSTK_WRITTEN,
        CSTK_NOT_RUN
    };
    struct CstkFree
    {
        unsigned char* stack;
        uint32_t core_mask;
        uint32_t rounds;
        uint32_t end;
        CstkFault fault;
        int rc;
    };
    CstkFree g_cstk_free = {};
    kos_sem_t g_cstk_park = KOS_SEM_INIT(0);
    void cstk_free_worker(void* parks)
    {
        kos_sem_post(&g_done);
        if (parks != nullptr)
        {
            kos_sem_wait(&g_cstk_park, KOS_NEVER);
        }
    }

    // Outranks its threads, so on its own core its join answers as early as one can.
    CstkFault cstk_free_round(CstkFree& job)
    {
        uint32_t const end = job.end;
        void* parks = nullptr;
        if (end == CSTK_KILLED or end == CSTK_SLAIN)
        {
            parks = &job;
        }
        if (end == CSTK_REFUSED)
        {
#if KICKOS_MEMORY_ENFORCED
            kos_thread_params p{};
            p.entry = cstk_free_worker;
            p.name = "cstkF";
            p.prio = TAP_PRIO_PARKS - 1u;
            p.stack_base = job.stack;
            p.stack_size = CSTK_STK;
            p.core_mask = job.core_mask;
            // Past the library, which writes the handle first. A backend that translates finds out with the thread built.
            job.rc = static_cast<int>(arch_syscall(KOS_SYS_THREAD_CREATE, reinterpret_cast<uintptr_t>(&p),
                                                   sizeof(kos_thread_t), 0, 0, 0));
            if (job.rc != -KOS_EFAULT)
            {
                return CSTK_NOT_BUILT;
            }
#endif
        }
        else
        {
            kos::thread::Handle t = kos::thread::create(cstk_free_worker, parks, "cstkF", TAP_PRIO_PARKS - 1u,
                                                        {.stack = job.stack, .stack_size = CSTK_STK,
                                                         .core_mask = job.core_mask});
            job.rc = t.error();
            if (not t.valid())
            {
                return CSTK_NOT_BUILT;
            }
            job.rc = kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US));
            if (job.rc != 0)
            {
                return CSTK_NOT_RUN;
            }
            if (end == CSTK_KILLED)
            {
                (void)t.cancel(KOS_CANCEL_KILL);
            }
            if (end == CSTK_SLAIN)
            {
                (void)t.cancel(KOS_CANCEL_SLAY);
            }
            job.rc = t.join_for(std::chrono::microseconds{STALL_TOLERANT_US});
            if (job.rc != 0)
            {
                return CSTK_NOT_ENDED;
            }
        }
        memset(job.stack, 0xA5, CSTK_STK);
        kos_sleep_for(kos_ns(1000000));
        for (uint32_t i = 0; i < CSTK_STK; i++)
        {
            if (job.stack[i] != 0xA5u)
            {
                job.rc = static_cast<int>(i);
                return CSTK_WRITTEN;
            }
        }
        return CSTK_FINE;
    }

    void cstk_free_owner(void*)
    {
        CstkFree& job = g_cstk_free;
        for (uint32_t round = 0; round < job.rounds; round++)
        {
            for (job.end = CSTK_RETURNS; job.end < CSTK_ENDS; job.end++)
            {
                job.fault = cstk_free_round(job);
                if (job.fault != CSTK_FINE)
                {
                    return;
                }
            }
        }
    }

    void t_caller_stack_free()
    {
        TAP_ASK(.workers = 2);
        void* const raw = st_ram<CSTK_RAM, 0>();
        TAP_CHECK(raw != nullptr);
        TAP_CHECK(st_self_grant(raw, CSTK_RESERVE, 0) == 0);
        kos::thread::Handle owner;
        ArmHold hold;
        TAP_HOLD(hold.thread(&owner));
        TAP_CHECK(kos_sem_init(&g_cstk_park, 0) == 0);
        for (uint32_t core = 0; core < KICKOS_KERNEL_CORES; core++)
        {
            // The owner stays on core 0: its threads end beside it, then on each other core.
            g_cstk_free = {static_cast<unsigned char*>(cstk_stack(raw)), 1u << core, 4u, 0u, CSTK_NOT_RUN, 0};
            owner = kos::thread::create(cstk_free_owner, nullptr, "cstkO", TAP_PRIO_PARKS,
                                        {.core_mask = 1u});
            TAP_CHECK(owner.valid());
            TAP_CHECK(thread_end(&owner) == 0);
            tap::diag("core %u: end %u, fault %u, rc %d", static_cast<unsigned>(core),
                      static_cast<unsigned>(g_cstk_free.end), static_cast<unsigned>(g_cstk_free.fault), g_cstk_free.rc);
            TAP_CHECK(g_cstk_free.fault == CSTK_FINE);
        }
    }

    // --- libc state at the base of the thread's own stack --------------------------------
    // The worker sets its errno and points its own stdout at stderr's stream, parks while main
    // sets a different errno, then reads both back; main's stdout must not have moved. A state
    // shared with main answers main's. Its _REENT must be the base of the stack it was handed.
    struct ReentReport
    {
        uintptr_t state;
        int first_err;
        int err;
        bool stdout_kept;
    };
    ReentReport g_reent_rep = {};
    kos_sem_t g_reent_release = KOS_SEM_INIT(0);
    void reent_stack_worker(void*)
    {
        g_reent_rep.state = reinterpret_cast<uintptr_t>(_REENT);
        g_reent_rep.first_err = errno;
        char* end = nullptr;
        (void)strtol("10", &end, 99);
        stdout = stderr;
        kos_sem_post(&g_done);
        kos_sem_wait(&g_reent_release, KOS_NEVER);
        g_reent_rep.err = errno;
        g_reent_rep.stdout_kept = stdout == stderr;
    }

    void t_reent_stack()
    {
        TAP_ASK(.workers = 1);
        void* const raw = st_ram<CSTK_RAM, 0>();
        TAP_CHECK(raw != nullptr);
#if KICKOS_HAVE_ASPACE
        TAP_CHECK(st_self_grant(raw, CSTK_RESERVE, 0) == 0);
#endif
        void* const stk = cstk_stack(raw);
        kos::thread::Handle t;
        ArmHold hold;
        TAP_HOLD(hold.thread(&t));
        TAP_CHECK(kos_sem_init(&g_reent_release, 0) == 0);
        g_reent_rep = {};
        FILE* const main_stdout = stdout;
        TAP_CHECK(main_stdout != stderr);
        // What a worker on main's state would start with.
        errno = EDOM;
        t = kos::thread::create(reent_stack_worker, nullptr, "rstk", 10,
                                {.stack = stk, .stack_size = CSTK_STK});
        TAP_CHECK(t.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        bool const main_kept = stdout == main_stdout;
        char* end = nullptr;
        (void)strtol("99999999999999999999999999", &end, 10);
        int const mine = errno;
        kos_sem_post(&g_reent_release);
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_reent_rep.state == reinterpret_cast<uintptr_t>(stk));
        TAP_CHECK(g_reent_rep.first_err == 0);
        TAP_CHECK(g_reent_rep.err == EINVAL);
        TAP_CHECK(g_reent_rep.stdout_kept);
        TAP_CHECK(main_kept);
        TAP_CHECK(stdout == main_stdout);
        TAP_CHECK(mine == ERANGE);
        TAP_CHECK(errno == ERANGE);
    }

    // --- Caller-owned stack outside the arena ------------------------------------
    // A static stack lands in app .bss, outside the user-RAM arena, and an
    // unprivileged child's stack is an arena-confined grant: -KOS_EPERM, and no other code.
    // Sized and aligned so the seat would admit it and only the arena bound can refuse it.
#if KICKOS_HAVE_ASPACE
    alignas(16) unsigned char g_cstk_outside[CSTK_STK];
    void t_caller_stack_arena()
    {
        TAP_CHECK(kos::thread::create(caller_stack_worker, nullptr, "cstkO", 10,
                                      {.stack = g_cstk_outside,
                                       .stack_size = sizeof(g_cstk_outside)}).error()
                  == -KOS_EPERM);
    }
#endif

#if KICKOS_HAVE_ASPACE
    long mem_census(uint32_t which)
    {
        uint32_t n = 0;
        if (kos_mem_count(which, &n) != 0)
        {
            return -1;
        }
        return static_cast<long>(n);
    }
    // A grant never unmaps, so the tables an arm's grant builds outlive the arm: a frame held as
    // a table is not one the arm leaked.
    long frames_census()
    {
        long const free = mem_census(KOS_MEM_FRAMES_FREE);
        long const tables = mem_census(KOS_MEM_TABLES_HELD);
        if (free < 0 or tables < 0)
        {
            return -1;
        }
        return free + tables;
    }
    long tables_census() { return mem_census(KOS_MEM_TABLES_HELD); }
    long spaces_census() { return mem_census(KOS_MEM_SPACES_HELD); }
    long ranges_census() { return mem_census(KOS_MEM_RANGES_FREE); }
#endif

    // --- A self-grant reaches the threads that are there already --------------------------
    // Two threads of main's task park before main grants the task a block: a writer on a stack
    // the kernel gave it and, where a stack takes a region, a dweller whose stack is that block.
    // The block is refused another memory type while the dweller lives, and half of the block is
    // refused where the MPU faults on an address two regions cover. The dweller then goes on, on
    // its stack, and ends; the writer writes the block, which main reads.
    volatile int* g_dshared = nullptr;
    constexpr int DOM_SENTINEL = 0x5A5A;
    kos_sem_t g_dom_go = KOS_SEM_INIT(0);
    void dom_writer(void*)
    {
        kos_sem_post(&g_done);
        (void)kos_sem_wait(&g_dom_go, KOS_NEVER);
        *g_dshared = DOM_SENTINEL;
    }
#if not KICKOS_HAVE_ASPACE
    constexpr int DEEP_WORDS = 32;
    constexpr int DEEP_SUM = DEEP_WORDS * (DEEP_WORDS - 1) / 2;
    // DEEP_SUM, through words written to and read from the caller's stack.
    __attribute__((noinline)) int deep_sum()
    {
        int volatile deep[DEEP_WORDS];
        for (int i = 0; i < DEEP_WORDS; i++)
        {
            deep[i] = i;
        }
        int sum = 0;
        for (int i = 0; i < DEEP_WORDS; i++)
        {
            sum = sum + deep[i];
        }
        return sum;
    }
    kos_sem_t g_dom_dwell = KOS_SEM_INIT(0);
    int g_dom_sum = 0;
    void dom_dweller(void*)
    {
        kos_sem_post(&g_done);
        (void)kos_sem_wait(&g_dom_dwell, KOS_NEVER);
        g_dom_sum = deep_sum();
    }
#endif
    void t_domain_share()
    {
        TAP_ASK(.workers = 2);
        void* const raw = st_ram<CSTK_RAM, 0>();
        TAP_CHECK(raw != nullptr);
        g_dshared = static_cast<volatile int*>(raw);
        kos::thread::Handle w;
        kos::thread::Handle d;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w) and hold.thread(&d));
        TAP_CHECK(kos_sem_init(&g_dom_go, 0) == 0);
#if KICKOS_HAVE_ASPACE
        long const before = tables_census();
#endif
        w = kos::thread::create(dom_writer, nullptr, "domW", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
#if not KICKOS_HAVE_ASPACE
        TAP_CHECK(kos_sem_init(&g_dom_dwell, 0) == 0);
        g_dom_sum = 0;
        d = kos::thread::create(dom_dweller, nullptr, "domD", 10,
                                {.stack = cstk_stack(raw), .stack_size = CSTK_STK});
        TAP_CHECK(d.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU
        int const retyped = kos_mem_self_grant(raw, CSTK_RESERVE, KOS_MEM_NOCACHE);
        if (retyped == -KOS_ENOTSUP)
        {
            tap::partial("type under a live stack not run (no uncached memory on this board)");
        }
        else
        {
            TAP_CHECK(retyped == -KOS_EBUSY);
        }
        // Half of the block leaves a part of the dweller's stack in two regions. Only the MPU that
        // refuses it is asked: a grant that passes stays to the end of the run.
        if (ST_MPU_OVERLAP == ARCH_MPU_OVERLAP_FAULTS)
        {
            TAP_CHECK(kos_mem_self_grant(raw, CSTK_RESERVE / 2u, 0) == -KOS_EINVAL);
        }
#endif
#endif
        int const granted = kos_mem_self_grant(raw, CSTK_RESERVE, 0);
        TAP_CHECK(granted == 0);
#if not KICKOS_HAVE_ASPACE
        kos_sem_post(&g_dom_dwell);
        TAP_CHECK(thread_end(&d) == 0);
        TAP_CHECK(g_dom_sum == DEEP_SUM);
#endif
        *g_dshared = 0;
        kos_sem_post(&g_dom_go);
        TAP_CHECK(hold.joined());
#if KICKOS_HAVE_ASPACE
        // The grant's tables stay, a leaf the writer's stack brought in among them.
        long const after = tables_census();
        if (before >= 0 and after >= 0)
        {
            tap::census_expect(tables_census, after - before);
        }
#endif
        TAP_CHECK(*g_dshared == DOM_SENTINEL);
    }

    // One task cannot use another's reservation through self-grant, a created task's block, or
    // a caller-supplied stack: -KOS_EPERM on every backend. The worker's zero-size self-grant,
    // refused for its size and not its authority, excludes missing authority as the cause.
    enum
    {
        XG_AUTH = 0,     // a zero-size self-grant: -KOS_EINVAL, the authority admitted
        XG_FOREIGN = 1,  // main's reservation, self-granted from another task: refused
        XG_MEMBASE = 2,  // main's reservation as a created task's block: refused
        XG_STACK = 3,    // main's reservation as a child's stack: refused
        XG_WORDS = 4
    };
    constexpr uint32_t XG_BLK = 64;
    // main's block doubles as the stack the third case names, so it must clear the spawn's
    // own size and alignment gates and leave ownership the only thing that can refuse it.
    constexpr uint32_t XG_STK = CSTK_STK;
#if KICKOS_SELFTEST_PEER
    void xg_noop(void*) {}
    void xg_worker(void* arg) // caps: E(SIGNAL)@0
    {
        int32_t rep[XG_WORDS] = {1, 1, 1, 1};
        rep[XG_AUTH] = st_self_grant(arg, 0, 0);
        // main's address, carried as a NUMBER and never dereferenced: this task does not
        // reach it, and the point is that it cannot make it reach it.
        rep[XG_FOREIGN] = st_self_grant(arg, XG_BLK, 0);
        char const* nop[] = {"peer", "nop", nullptr};
        kos_task_params p{};
        p.argv = nop;
        p.block = arg;
        p.size = XG_STK;
        kos_task_t t = KOS_TASK_NONE;
        rep[XG_MEMBASE] = kos_task_create(PEER_PROGRAM, &p, &t);
        if (rep[XG_MEMBASE] == 0)
        {
            (void)slay_dead(t, after_us(STALL_TOLERANT_US));
        }
        rep[XG_STACK] = kos::thread::create(xg_noop, nullptr, "xgstk", 10,
                                            {.stack = arg, .stack_size = XG_STK}).error();
        (void)kos_send(child_cap(0), rep, sizeof(rep), KOS_NEVER);
    }
#endif
    void t_cross_task_block()
    {
        // Its own task, and the one its create names.
        TAP_ASK(.tasks = 2, .endpoints = 1);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.task(&t));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        void* const raw = st_ram<CSTK_RAM, 0>();
        TAP_CHECK(raw != nullptr);
        // Granted, so that the peer names a range that really is live somewhere.
        TAP_CHECK(st_self_grant(raw, CSTK_RESERVE, 0) == 0);
        void* const theirs = cstk_stack(raw);
        kos_cap_grant caps[] = {{ep, KOS_CAP_SIGNAL}};
        PeerHex const at = peer_hex(reinterpret_cast<uintptr_t>(theirs));
        TAP_CHECK(PeerRun("xg", at.s).caps(caps, 1).start(&t) == 0);
        int32_t rep[XG_WORDS] = {1, 1, 1, 1};
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, rep, kos_call_lens_pack(0, sizeof(rep)), &o)
                  == static_cast<int32_t>(sizeof(rep)));
        TAP_CHECK(peer_dead_status(t) == 0);
        TAP_CHECK(rep[XG_AUTH] == -KOS_EINVAL);
        TAP_CHECK(rep[XG_FOREIGN] == -KOS_EPERM);
        TAP_CHECK(rep[XG_MEMBASE] == -KOS_EPERM);
        TAP_CHECK(rep[XG_STACK] == -KOS_EPERM);
    }

    // A one-entry device window list, alive until the end of the spawn expression naming it.
    struct DeviceWindow
    {
        kos_window w;
        DeviceWindow(uintptr_t base, uint32_t size) : w{reinterpret_cast<void*>(base), size, 0u, KOS_WINDOW_DEVICE, 0} {}
        kos_window const* list() const
        {
            return &w;
        }
    };

    // Where the device window discoveries start: the first bus aperture of a region chip.
#if defined(KICKOS_SELFTEST_DEV_BASE)
    constexpr uintptr_t ST_DEV_BASE = KICKOS_SELFTEST_DEV_BASE;
#else
    constexpr uintptr_t ST_DEV_BASE = 0x40000000u;
#endif
    constexpr uintptr_t ST_DEV_SPAN = 0x100000u;

#if KICKOS_MEMORY_ENFORCED && KICKOS_FAULT_ISOLATION
    // --- A read-only memory window ------------------------------------------------------
    // Peers name main's block as a memory window, main itself never reaching it, each at the
    // address kos_window_get answers: the block's own on a region board, one the kernel chose on a
    // translating one. The first writes a byte through a read-write window; the second reads it
    // through a read-only one and faults on its write, which ends that task and nothing else; on a
    // region board the third holds it both ways and has the kernel refuse a write into it; the last
    // reads back through a read-write window what the faulted and the refused writes left.
    constexpr unsigned char WRO_BYTE = 0x5A;
    constexpr int WRO_WROTE = 1; // the end status of a peer that wrote its byte
    // What a peer reports before it writes.
    struct WroSeen
    {
        int32_t read;
        int32_t moved; // the window's address differs from the block's
    };
#if KICKOS_SELFTEST_PEER
    // Writes `put` unless it is -1.
    int wro_task(char const* block, char const* put) // caps: E(SIGNAL)@0
    {
        kos_window w = {};
        WroSeen seen = {-1, -1};
        if (kos_window_get(0, &w) == 0)
        {
            seen.moved = 0;
            if (reinterpret_cast<uintptr_t>(w.address) != peer_word(block))
            {
                seen.moved = 1;
            }
            seen.read = *static_cast<volatile unsigned char*>(w.address);
        }
        (void)kos_send(child_cap(0), &seen, sizeof(seen), KOS_NEVER);
        if (seen.read < 0 or peer_is(put, "-1"))
        {
            return 0;
        }
        *static_cast<volatile unsigned char*>(w.address) =
            static_cast<unsigned char>(peer_word(put));
        return WRO_WROTE;
    }
#if not KICKOS_HAVE_ASPACE
    // Holds the block as its own task's block and through a read-only window, and names it as
    // a call's reply buffer, which the kernel checks for writing before it looks at the
    // capability: the read-only window must win there too. It never touches the block itself.
    // Its exit status is the call's answer.
    int wro_sys_child(char const* block)
    {
        return kos_call(child_cap(0), reinterpret_cast<void*>(peer_word(block)), 0,
                        sizeof(uint32_t), after_us(1000));
    }
#endif
#endif
    // Runs a peer that reports on `ep` to its end: its report, and its end status or the create's
    // refusal.
    int wro_run(PeerRun& run, kos_cap_t ep, WroSeen* seen, kos_task_t* t)
    {
        *seen = {-2, -2};
        int const rc = run.start(t);
        if (rc != 0)
        {
            return rc;
        }
        bool const reported = report_await(ep, seen, sizeof(*seen));
        int const status = peer_dead_status(*t);
        if (task_end(t) != 0 or not reported)
        {
            return PEER_UNDEAD;
        }
        return status;
    }
    constexpr RamAsk WRO_RAM = {ST_GRANULES(1), ST_GRANULES(1), ST_GRANULES(1), ST_GRANULES(1)};
    void t_window_memory_ro()
    {
        size_t const g = arena_granule();
        TAP_ASK(.tasks = 2, .endpoints = 1);
        void* const blk = st_ram<WRO_RAM, 0>();
        TAP_CHECK(blk != nullptr);
        kos_task_t t = KOS_TASK_NONE;
        kos_task_t nc_task = KOS_TASK_NONE;
        kos_task_t cached_task = KOS_TASK_NONE;
        kos_cap_t ep = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.task(&t) and hold.task(&nc_task)
                 and hold.task(&cached_task));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        uint32_t const size = static_cast<uint32_t>(g);
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL}};
        PeerHex const at = peer_hex(reinterpret_cast<uintptr_t>(blk));
        PeerHex const put = peer_hex(WRO_BYTE);
        kos_window const rw = {blk, size, 0u, KOS_WINDOW_MEMORY, 0};
        kos_window const ro = {blk, size, 0u, KOS_WINDOW_MEMORY, KOS_WINDOW_RO};
        WroSeen seen = {-1, -1};
        PeerRun writer("wro", at.s, put.s);
        TAP_CHECK(wro_run(writer.caps(caps, 1).windows(&rw, 1), ep, &seen, &t) == WRO_WROTE);
        TAP_CHECK(seen.moved == KICKOS_HAVE_ASPACE);
        // peer0, the instance whose fault the run permits, writes through a read-only window.
        PeerRun faulter("wro", at.s, put.s);
        faulter.p.instance = "peer0";
        TAP_CHECK(wro_run(faulter.caps(caps, 1).windows(&ro, 1), ep, &seen, &t) == KOS_EXIT_FAULT);
        TAP_CHECK(seen.read == WRO_BYTE);
        // A list names a block once.
        kos_window const twice[] = {rw, ro};
        TAP_CHECK(PeerRun("nop").windows(twice, 2).start(&t) == -KOS_EINVAL);
        // Held as the task's block and through no window, the block is no window:
        // kos_window_get answers the create's list alone.
        PeerRun blocked("wro", at.s, "-1");
        TAP_CHECK(wro_run(blocked.caps(caps, 1).block(blk, size), ep, &seen, &t) == 0);
        TAP_CHECK(seen.read == -1 and seen.moved == -1);
#if not KICKOS_HAVE_ASPACE
        int const sys = PeerRun("wros", at.s).block(blk, size).windows(&ro, 1).start(&t);
        // Only an MPU letting the higher-numbered window decide reads the block as the kernel
        // does; elsewhere the pair would fault the child or let it write.
        if (ST_MPU_OVERLAP == -1 or ST_MPU_OVERLAP == ARCH_MPU_OVERLAP_HIGHER)
        {
            TAP_CHECK(sys == 0 and peer_dead_status(t) == -KOS_EFAULT);
            TAP_CHECK(task_end(&t) == 0);
        }
        else
        {
            TAP_CHECK(sys == -KOS_EINVAL);
        }
#endif
        PeerRun reader("wro", at.s, "-1");
        TAP_CHECK(wro_run(reader.caps(caps, 1).windows(&rw, 1), ep, &seen, &t) == 0);
        TAP_CHECK(seen.read == WRO_BYTE);
        TAP_CHECK(hold.close(&ep) == 0);
        // A block held uncached keeps that type: a cacheable window over it, and the owner's
        // own cacheable grant, are both refused while the uncached window lives.
        void* const other = st_ram<WRO_RAM, 1>();
        kos_window const nc = {other, size, 0u, KOS_WINDOW_MEMORY, KOS_WINDOW_UNCACHED};
        int const uncached = PeerRun("hold").windows(&nc, 1).start(&nc_task);
        if (uncached == -KOS_ENOTSUP)
        {
            tap::partial("type agreement not run (no uncached memory on this board)");
            return;
        }
        TAP_CHECK(uncached == 0);
        kos_window const cached = {other, size, 0u, KOS_WINDOW_MEMORY, 0};
        TAP_CHECK(PeerRun("nop").windows(&cached, 1).start(&t) == -KOS_EBUSY);
        TAP_CHECK(st_self_grant(other, g, 0) == -KOS_EBUSY);
        // Nor may a new task take the block as its cacheable block.
        TAP_CHECK(PeerRun("nop").block(other, size).start(&t) == -KOS_EBUSY);
        TAP_CHECK(task_end(&nc_task) == 0);
        // One create asking for a block as cacheable task block and through an uncached window
        // is refused too, though neither mapping exists when its windows are admitted.
        void* const both = st_ram<WRO_RAM, 2>();
        kos_window const nc_both = {both, size, 0u, KOS_WINDOW_MEMORY, KOS_WINDOW_UNCACHED};
        TAP_CHECK(PeerRun("nop").block(both, size).windows(&nc_both, 1).start(&t) == -KOS_EBUSY);
        // A task holds its block: a second task taking the same block with another memory type
        // is refused.
        void* const shared = st_ram<WRO_RAM, 3>();
        TAP_CHECK(PeerRun("hold").block(shared, size, KOS_MEM_NOCACHE).start(&nc_task) == 0);
        TAP_CHECK(PeerRun("nop").block(shared, size).start(&cached_task) == -KOS_EBUSY);
    }
#endif

#if KICKOS_MEMORY_ENFORCED and not KICKOS_HAVE_ASPACE
    // --- A kernel store into a block the loaded map holds read-only --------------------------
    // Peers hold main's blocks through windows, main never reaching them. A receiver holds one
    // read-write and a sender read-only, so the kernel delivers under the sender's map. Where a
    // read-only region binds the kernel too (ARCH_USER_STORE_CHECKED) the send and the receive
    // answer -KOS_EFAULT and the block is untouched; so do a send and a call meeting a receive whose
    // info lies in the block, and a reply into a caller whose stack the server holds read-only. A
    // thread spawned on a stack another task holds read-only runs, first switched in from that task.
    constexpr uint32_t RS_WORD = 0xA5C3E10Fu;
    constexpr uint32_t RS_STACK = 4096;
#if ARCH_USER_STORE_CHECKED
    // A receive's options lie from the second granule on, past one granule of 32 bytes, and block 2,
    // outside every read-only window, holds its buffer. A window is a power of two on some units.
    constexpr uint32_t RS_GRANULES = 4;
    static_assert(sizeof(struct kos_reply_recv_opts) <= (RS_GRANULES - 1u) * 32u);
    constexpr RamAsk RS_RAM = {ST_GRANULES(RS_GRANULES), RS_STACK, ST_GRANULES(1)};
    constexpr uint32_t RS_WORD_REG = 0x5A3C1EF0u;
#else
    constexpr uint32_t RS_GRANULES = 1;
    constexpr RamAsk RS_RAM = {ST_GRANULES(RS_GRANULES)};
#endif
    // What a peer reports on R once its calls are over: the party it played, its call's answer, a
    // second answer (a receiver's reply, a caller's register call) and the word it read.
    enum RsWho : int32_t
    {
        RS_TAKER, // the receiver or the server
        RS_GIVER, // the sender or the caller
        RS_PARTIES
    };
    struct RsRep
    {
        int32_t who;
        int32_t rc;
        int32_t second;
        uint32_t seen;
    };
#if KICKOS_SELFTEST_PEER or ARCH_USER_STORE_CHECKED
#if KICKOS_ARCH_HAS_IPC_FASTPATH
    extern "C" int32_t arch_syscall_reg(uint32_t* io);
    // The register form alone, never re-issued: KOS_CALL_REG_FALLBACK is the fastpath's refusal.
    int32_t rs_call_reg(uint32_t word)
    {
        uint32_t io[KOS_CALL_REG_WORDS + 3] = {};
        io[0] = KOS_SYS_CALL_REG;
        io[1] = static_cast<uint32_t>(handed(0));
        io[2] = static_cast<uint32_t>(kos_call_lens_pack(sizeof(word), sizeof(word)));
        io[3] = word;
        return arch_syscall_reg(io);
    }
#endif
#endif
#if KICKOS_SELFTEST_PEER
    int rs_report(RsRep const& rep)
    {
        return kos_send(child_cap(1), &rep, sizeof(rep), KOS_NEVER);
    }
    uintptr_t rs_window(uint32_t place)
    {
        kos_window w = {};
        if (kos_window_get(place, &w) != 0)
        {
            return 0;
        }
        return reinterpret_cast<uintptr_t>(w.address);
    }
    // A receiver parks above main; a sender or a caller runs below it.
    int rs_receiver() // caps: E(WAIT)@0, R(SIGNAL)@1
    {
        void* const at = reinterpret_cast<void*>(rs_window(0) + sizeof(uint32_t));
        RsRep rep = {RS_TAKER, 1, 1, 0};
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, child_cap(0), KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        rep.rc = kos_reply_recv(KOS_REPLY_NONE, at, kos_call_lens_pack(0, sizeof(uint32_t)), &o);
        rep.seen = *static_cast<uint32_t volatile*>(at);
        return rs_report(rep);
    }
    int rs_sender() // caps: E(SIGNAL)@0, R(SIGNAL)@1
    {
        peer_seat(TAP_PRIO_AFTER);
        uint32_t const word = RS_WORD;
        RsRep rep = {RS_GIVER, 1, 1, 0};
        rep.rc = kos_send(child_cap(0), &word, sizeof(word), after_us(STALL_TOLERANT_US));
        return rs_report(rep);
    }
#if ARCH_USER_STORE_CHECKED
    // Its buffer is window 1; its options lie in window 0, or on its own stack.
    int rs_info_receiver(bool own_stack) // caps: E(WAIT)@0, R(SIGNAL)@1
    {
        struct kos_reply_recv_opts own;
        struct kos_reply_recv_opts* o = &own;
        if (not own_stack)
        {
            o = reinterpret_cast<struct kos_reply_recv_opts*>(rs_window(0) + arena_granule());
        }
        kos_reply_recv_opts_init(o, child_cap(0), 0, after_us(STALL_TOLERANT_US));
        uint32_t volatile* const box = reinterpret_cast<uint32_t volatile*>(rs_window(1));
        *box = 0;
        RsRep rep = {RS_TAKER, 1, 1, 0};
        rep.rc = kos_reply_recv(KOS_REPLY_NONE, const_cast<uint32_t*>(box),
                                kos_call_lens_pack(0, sizeof(uint32_t)), o);
        rep.seen = *box;
        if (rep.rc >= 0 and o->info.reply_to != KOS_REPLY_NONE)
        {
            uint32_t const back = RS_WORD;
            rep.second = kos_reply(o->info.reply_to, &back, sizeof(back));
        }
        return rs_report(rep);
    }
    // The register form, whose refusal leaves the box as the parked receiver zeroed it, then the
    // buffer form unless `reg_only`.
    int rs_caller_peer(bool reg_only) // caps: E(SIGNAL)@0, R(SIGNAL)@1
    {
        peer_seat(TAP_PRIO_AFTER);
        RsRep rep = {RS_GIVER, 1, 1, 0};
#if KICKOS_ARCH_HAS_IPC_FASTPATH
        rep.second = rs_call_reg(RS_WORD_REG);
        rep.seen = *reinterpret_cast<uint32_t volatile*>(rs_window(1));
#endif
        if (not reg_only)
        {
            uint32_t word = RS_WORD;
            rep.rc = kos_call_generic(child_cap(0), &word, sizeof(word), sizeof(word),
                                      after_us(STALL_TOLERANT_US));
        }
        return rs_report(rep);
    }
    // Holds window 0 read-only while it takes a call, sleeps where `sleeps`, and replies.
    int rs_server(bool sleeps) // caps: E(WAIT)@0, R(SIGNAL)@1
    {
        uint32_t got = 0;
        RsRep rep = {RS_TAKER, 1, 1, 0};
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, child_cap(0), 0, after_us(STALL_TOLERANT_US));
        rep.rc = kos_reply_recv(KOS_REPLY_NONE, &got, kos_call_lens_pack(0, sizeof(got)), &o);
        if (rep.rc >= 0)
        {
            if (sleeps)
            {
                kos_sleep_for(kos_us(1000));
            }
            uint32_t const back = RS_WORD;
            rep.second = kos_reply(o.info.reply_to, &back, sizeof(back));
        }
        return rs_report(rep);
    }
#endif
#endif
    // Starts the party that parks, then the other, and hears both out: heard[who], or false.
    bool rs_pair(PeerRun& taker, PeerRun& giver, kos_cap_t rep, kos_task_t* t, RsRep* heard)
    {
        bool ok = taker.start(&t[0]) == 0 and giver.start(&t[1]) == 0;
        for (int i = 0; i < RS_PARTIES; i++)
        {
            heard[i] = {-1, 1, 1, 0};
        }
        for (int i = 0; i < RS_PARTIES and ok; i++)
        {
            RsRep r = {-1, 1, 1, 0};
            ok = report_await(rep, &r, sizeof(r)) and r.who >= 0 and r.who < RS_PARTIES;
            if (ok)
            {
                heard[r.who] = r;
            }
        }
        for (int i = 0; i < RS_PARTIES; i++)
        {
            if (t[i] != KOS_TASK_NONE)
            {
                ok = task_end(&t[i]) == 0 and ok;
            }
        }
        return ok and heard[RS_TAKER].who == RS_TAKER and heard[RS_GIVER].who == RS_GIVER;
    }
#if ARCH_USER_STORE_CHECKED
    void* g_rs_stack = nullptr;
    int32_t g_rs_call = 1;
    // Under the fastpath the answer comes through the switch that resumes it, under the server's
    // map.
    void rs_caller(void*) // caps: E(SIGNAL)@0
    {
#if KICKOS_ARCH_HAS_IPC_FASTPATH
        g_rs_call = rs_call_reg(0);
#else
        uint32_t word = 0;
        g_rs_call = kos_call(handed(0), &word, sizeof(word), sizeof(word), KOS_NEVER);
#endif
    }
    // Holder above main above fresh: fresh first switches in from the holder.
    constexpr uint8_t RS_MAIN_PRIO = TAP_PRIO_PARKS - 1;
    constexpr uint8_t RS_FRESH_PRIO = TAP_PRIO_PARKS - 2;
    Atomic<uint32_t, Order::RELAXED> g_rs_fresh_ran{0};
    void rs_fresh(void*)
    {
        g_rs_fresh_ran = 1;
    }
#endif
    void t_window_ro_store()
    {
        TAP_ASK(.workers = 1, .tasks = 2, .endpoints = 2);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_cap_t rep = KOS_CAP_NONE;
        kos_task_t t[2] = {KOS_TASK_NONE, KOS_TASK_NONE};
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.cap(&rep) and hold.task(&t[0]) and hold.task(&t[1])
                 and hold.thread(&w));
        void* const blk = st_ram<RS_RAM, 0>();
        TAP_CHECK(blk != nullptr);
        TAP_CHECK(kos_endpoint_create(&ep) == 0 and kos_endpoint_create(&rep) == 0);
        kos_cap_grant const takes[] = {{ep, KOS_CAP_WAIT}, {rep, KOS_CAP_SIGNAL}};
        kos_cap_grant const gives[] = {{ep, KOS_CAP_SIGNAL}, {rep, KOS_CAP_SIGNAL}};
        RsRep heard[RS_PARTIES];
        RsRep const& taker = heard[RS_TAKER];
        RsRep const& giver = heard[RS_GIVER];
        uint32_t const size = static_cast<uint32_t>(arena_granule()) * RS_GRANULES;
        kos_window const rw = {blk, size, 0u, KOS_WINDOW_MEMORY, 0};
        kos_window const ro = {blk, size, 0u, KOS_WINDOW_MEMORY, KOS_WINDOW_RO};
        PeerRun receiver("rsr");
        PeerRun sender("rss");
        TAP_CHECK(rs_pair(receiver.caps(takes, 2).windows(&rw, 1),
                          sender.caps(gives, 2).windows(&ro, 1), rep, t, heard));
        tap::diag("send %ld, receive %ld, word 0x%x", static_cast<long>(giver.rc),
                  static_cast<long>(taker.rc), static_cast<unsigned>(taker.seen));
#if ARCH_USER_STORE_CHECKED
        TAP_CHECK(giver.rc == -KOS_EFAULT and taker.rc == -KOS_EFAULT);
        TAP_CHECK(taker.seen != RS_WORD);
        // The same block, read-write to the receiver and read-only to its peer, holds the
        // receive's info, its buffer in block 2: a send, then the register and the buffer form of
        // a call, and the register form again meeting a receive whose info is on its stack.
        void* const box = st_ram<RS_RAM, 2>();
        TAP_CHECK(box != nullptr);
        uint32_t const box_size = static_cast<uint32_t>(arena_granule());
        kos_window const rw_box = {box, box_size, 0u, KOS_WINDOW_MEMORY, 0};
        kos_window const rw_info[] = {rw, rw_box};
        kos_window const ro_info[] = {ro, rw_box};
        PeerRun info("rsi");
        info.caps(takes, 2).windows(rw_info, 2);
        TAP_CHECK(rs_pair(info, sender, rep, t, heard));
        tap::diag("info: send %ld, receive %ld, seen 0x%x", static_cast<long>(giver.rc),
                  static_cast<long>(taker.rc), static_cast<unsigned>(taker.seen));
        TAP_CHECK(giver.rc == -KOS_EFAULT and taker.rc == -KOS_EFAULT);
        TAP_CHECK(taker.seen == RS_WORD);
        PeerRun caller("rsl");
        TAP_CHECK(rs_pair(info, caller.caps(gives, 2).windows(ro_info, 2), rep, t, heard));
        tap::diag("info: register call %ld, seen 0x%x; call %ld, receive %ld, seen 0x%x",
                  static_cast<long>(giver.second), static_cast<unsigned>(giver.seen),
                  static_cast<long>(giver.rc), static_cast<long>(taker.rc),
                  static_cast<unsigned>(taker.seen));
#if KICKOS_ARCH_HAS_IPC_FASTPATH
        TAP_CHECK(giver.second == KOS_CALL_REG_FALLBACK and giver.seen == 0);
#endif
        TAP_CHECK(giver.rc == -KOS_EFAULT and taker.rc == -KOS_EFAULT);
        TAP_CHECK(taker.seen == RS_WORD);
#if KICKOS_ARCH_HAS_IPC_FASTPATH
        PeerRun own_info("rsio");
        PeerRun reg_caller("rslr");
        TAP_CHECK(rs_pair(own_info.caps(takes, 2).windows(rw_info, 2),
                          reg_caller.caps(gives, 2).windows(ro_info, 2), rep, t, heard));
        tap::diag("control: register call %ld, receive %ld, reply %ld",
                  static_cast<long>(giver.second), static_cast<long>(taker.rc),
                  static_cast<long>(taker.second));
        TAP_CHECK(giver.second == static_cast<int32_t>(sizeof(uint32_t)));
        TAP_CHECK(taker.rc == static_cast<int32_t>(sizeof(uint32_t)) and taker.second == 0);
        TAP_CHECK(taker.seen == RS_WORD_REG);
#endif
        g_rs_stack = st_ram<RS_RAM, 1>();
        TAP_CHECK(g_rs_stack != nullptr);
        kos_window const ro_stack = {g_rs_stack, RS_STACK, 0u, KOS_WINDOW_MEMORY, KOS_WINDOW_RO};
        // The server parks, then a caller on the stack the server holds read-only calls it.
        RsRep served = {-1, 1, 1, 0};
        g_rs_call = 1;
        TAP_CHECK(PeerRun("rsv").caps(takes, 2).windows(&ro_stack, 1).start(&t[0]) == 0);
        hand(ep);
        w = kos::thread::create(rs_caller, nullptr, "rsc", TAP_PRIO_PARKS,
                                {.stack = g_rs_stack, .stack_size = RS_STACK,
                                 .core_mask = TAP_PIN_CORE});
        TAP_CHECK(w.valid());
        TAP_CHECK(report_await(rep, &served, sizeof(served)));
        TAP_CHECK(thread_end(&w) == 0 and task_end(&t[0]) == 0);
        tap::diag("reply %ld, call %ld", static_cast<long>(served.second),
                  static_cast<long>(g_rs_call));
        TAP_CHECK(served.second == -KOS_EFAULT and g_rs_call == -KOS_EFAULT);
        g_rs_fresh_ran = 0;
        TAP_CHECK(main_above(RS_MAIN_PRIO));
        w = kos::thread::create(rs_fresh, nullptr, "rsf", RS_FRESH_PRIO,
                                {.stack = g_rs_stack, .stack_size = RS_STACK,
                                 .core_mask = TAP_PIN_CORE});
        int const held = PeerRun("rsh").caps(takes, 2).windows(&ro_stack, 1).start(&t[0]);
        uint32_t const ran_early = g_rs_fresh_ran;
        uint32_t word = RS_WORD;
        int32_t held_call = 1;
        if (held == 0)
        {
            held_call = kos_call(ep, &word, sizeof(word), sizeof(word), after_us(STALL_TOLERANT_US));
        }
        TAP_CHECK(main_back());
        TAP_CHECK(w.valid() and held == 0);
        served = {-1, 1, 1, 0};
        TAP_CHECK(report_await(rep, &served, sizeof(served)));
        TAP_CHECK(hold.joined());
        tap::diag("holder: call %ld, reply %ld, ran %u, before the call %u",
                  static_cast<long>(held_call), static_cast<long>(served.second),
                  static_cast<unsigned>(g_rs_fresh_ran.load()), static_cast<unsigned>(ran_early));
        TAP_CHECK(held_call == static_cast<int32_t>(sizeof(word)) and served.second == 0);
        TAP_CHECK(g_rs_fresh_ran == 1 and ran_early == 0);
#else
        TAP_CHECK(giver.rc == static_cast<int32_t>(sizeof(uint32_t))
                  and taker.rc == static_cast<int32_t>(sizeof(uint32_t)));
        TAP_CHECK(taker.seen == RS_WORD);
#endif
    }
#endif

    // --- MMIO grant boundary: privileged-only + encodable-only -------------------
    // The positive grant is HW-only, so this arm pins the refusals of a list no board seats. A
    // creator without KOS_AUTH_MEMORY is refused on the host (spawn_unwind, sys_memtype_admit).
    void t_mmio_grant()
    {
        TAP_ASK(.tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        // Non-encodable window (size 1, unaligned base): rejected -KOS_EINVAL, not rounded.
        TAP_CHECK(PeerRun("nop").windows(DeviceWindow(0x1001u, 1).list(), 1).start(&t)
                  == -KOS_EINVAL);
        // A non-null base with size 0 is rejected at the boundary (before any task is made).
        TAP_CHECK(PeerRun("nop").windows(DeviceWindow(0x2000u, 0).list(), 1).start(&t)
                  == -KOS_EINVAL);
        // A window whose base+size wraps the address space is rejected -KOS_EINVAL (32-bit
        // MCU; on the 64-bit sim the fail-closed encoder rejects it first, either way EINVAL).
        TAP_CHECK(PeerRun("nop").windows(DeviceWindow(0xFFFFFFF0u, 0x20).list(), 1).start(&t)
                  == -KOS_EINVAL);
        // The list's own refusals, ahead of any entry's geometry: a count past the bound, a
        // count with no list, the ports kind no board grants yet, an unknown kind, and a flag
        // on a device window.
        kos_window const over[1] = {};
        TAP_CHECK(PeerRun("nop").windows(over, UINT16_MAX).start(&t) == -KOS_EINVAL);
        TAP_CHECK(PeerRun("nop").windows(nullptr, 1).start(&t) == -KOS_EINVAL);
        kos_window const odd[] = {{reinterpret_cast<void*>(0x1000u), 8u, 0u, KOS_WINDOW_PORTS, 0},
                                  {reinterpret_cast<void*>(0x1000u), 0x1000u, 0u, 3u, 0},
                                  {reinterpret_cast<void*>(0x1000u), 0x1000u, 0u, KOS_WINDOW_DEVICE, KOS_WINDOW_RO}};
        // Ports are x86's alone, where 0x1000 is in no aperture q35 states. The sim runs on an
        // x86 host but grants no ports.
#if defined(__x86_64__) and not KICKOS_ARCH_SIM
        int const odd_rc[] = {-KOS_EINVAL, -KOS_EINVAL, -KOS_EINVAL};
#else
        int const odd_rc[] = {-KOS_ENOTSUP, -KOS_EINVAL, -KOS_EINVAL};
        TAP_CHECK(kos_port_reg_write(0, 0, 0) == -KOS_ENOSYS);
#endif
        for (int i = 0; i < 3; i++)
        {
            TAP_CHECK(PeerRun("nop").windows(&odd[i], 1).start(&t) == odd_rc[i]);
        }
#if KICKOS_HAVE_ASPACE
        // A memory window must name one of the creator's own reservations, whole.
        kos_window const mem = {reinterpret_cast<void*>(0x1000u), 0x1000u, 0u, KOS_WINDOW_MEMORY, 0};
        TAP_CHECK(PeerRun("nop").windows(&mem, 1).start(&t) == -KOS_EPERM);
#endif
    }

#if defined(__XTENSA__)
    // --- a buffer only the instruction bus reaches is refused, not read ----------
    // ESP32: a byte or unaligned load from the instruction bus raises an exception (TRM v5.8
    // 3.3.1), so the kernel refuses such a buffer before it reads one. Each subject is odd, so an
    // admitted one faults the kernel on its read: the worker's own text in flash, the kernel's
    // text in SRAM0, and SRAM1's instruction alias.
    constexpr int IBUS_SUBJECTS = 3;
    long g_ibus_rc[IBUS_SUBJECTS] = {};
    void ibus_worker(void*)
    {
        uintptr_t const at[IBUS_SUBJECTS] = {reinterpret_cast<uintptr_t>(&ibus_worker) + 1u,
                                             0x40080001u, 0x400A0001u};
        for (int i = 0; i < IBUS_SUBJECTS; i++)
        {
            g_ibus_rc[i] =
                KICKOS_KCONSOLE_MEASURED(ANSWER, reinterpret_cast<void const*>(at[i]), 3u);
        }
    }
    void t_ibus_buffer_refused()
    {
        TAP_ASK(.workers = 1);
        for (int i = 0; i < IBUS_SUBJECTS; i++)
        {
            g_ibus_rc[i] = 1;
        }
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(ibus_worker, nullptr, "ibusW", 10);
        if (not w.valid())
        {
            TAP_CHECK(w.valid());
            return;
        }
        // The kernel lived through the reads: it ran the worker to its end and joins it.
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_ibus_rc[0] == -KOS_EFAULT);
        TAP_CHECK(g_ibus_rc[1] == -KOS_EFAULT);
        TAP_CHECK(g_ibus_rc[2] == -KOS_EFAULT);
    }
#endif

    // --- stack_base arena containment (unprivileged self-grant) -----------------
    // The stack_base grant is the ONE unprivileged path that reaches an MPU region. Without
    // an arena bound an unprivileged thread spawns a child with stack_base in peripheral
    // space or kernel SRAM: an R|W window the MMIO gate would refuse. Enforcing backends
    // only: the escalation needs a region descriptor to land in.
#if KICKOS_HAVE_MPU
    int g_stkarena_rc = -2;
    void stkarena_noop(void*) {}
    void stkarena_unpriv_worker(void*)
    {
        // Unprivileged caller; stack_base far above any SRAM arena and naturally aligned
        // (clears the size/align/natural checks) so ONLY the arena bound can reject it.
        g_stkarena_rc = kos::thread::create(stkarena_noop, nullptr, "stkbad", 10,
                                            {.stack = reinterpret_cast<void*>(0xE0000000u),
                                             .stack_size = 2048})
                            .error();
    }
    void t_stackbase_arena()
    {
        TAP_ASK(.workers = 1);
        g_stkarena_rc = -2;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(stkarena_unpriv_worker, nullptr, "stkW", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_stkarena_rc == -KOS_EPERM);
    }

    // --- Rule 7 at the create: a grant outside the arena or over a reserved block -----
    // The predicates themselves are held on the host (grantnocache); these are the two
    // refusals a create reaches them by.
    void t_grant_reserved()
    {
        TAP_ASK(.tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        // A task whose block lies outside the arena is refused with -KOS_EPERM (policy
        // refusal), not -KOS_ENOMEM, before any slot is claimed. 0xE0000000 is 2048-aligned,
        // so ONLY arena containment can reject it.
        TAP_CHECK(PeerRun("nop").block(reinterpret_cast<void*>(0xE0000000u), 2048).start(&t)
                  == -KOS_EPERM);
#if defined(KICKOS_SELFTEST_RESERVED_BASE)
        // A device window inside the chip's first reserved block that lies in an aperture,
        // naturally aligned and a power of two from 32 bytes so every region backend can encode
        // it: only the overlap with the block can refuse it, though main holds the authority a
        // device window needs.
        uintptr_t const rbase = KICKOS_SELFTEST_RESERVED_BASE;
        uint32_t rsize = 32;
        while (2u * rsize <= KICKOS_SELFTEST_RESERVED_SIZE and rbase % (2u * rsize) == 0)
        {
            rsize = 2u * rsize;
        }
        int const rc = PeerRun("nop").windows(DeviceWindow(rbase, rsize).list(), 1).start(&t);
        TAP_CHECK(rbase % rsize == 0 and rsize <= KICKOS_SELFTEST_RESERVED_SIZE);
        TAP_CHECK(rc == -KOS_EPERM);
#else
        tap::partial("reserved-block create not run (no reserved block lies in an aperture)");
#endif
#if defined(KICKOS_SELFTEST_CODE_MAP_BLOCKS)
        // The blocks that remap or rewrite the flash every task's code runs from.
        uintptr_t const code_map[] = {KICKOS_SELFTEST_CODE_MAP_BLOCKS};
        int const answers[] = {KICKOS_SELFTEST_CODE_MAP_ANSWERS};
        static_assert(sizeof(code_map) / sizeof(code_map[0]) == sizeof(answers) / sizeof(answers[0]));
        for (size_t i = 0; i < sizeof(code_map) / sizeof(code_map[0]); i++)
        {
            int const answer =
                PeerRun("nop").windows(DeviceWindow(code_map[i], 0x1000).list(), 1).start(&t);
            if (answer != answers[i])
            {
                tap::fail("window 0x%lx answered %d, not %d", static_cast<unsigned long>(code_map[i]),
                          answer, answers[i]);
                return;
            }
            if (answer == 0)
            {
                TAP_CHECK(task_end(&t) == 0);
            }
        }
#endif
    }

    // --- One holder per device window (-KOS_EBUSY) --------------------------------
    // A DEV window overlapping one a LIVE task already holds is refused, matched on
    // RANGES: exact duplicate and partial overlap refuse, adjacent-but-disjoint admits. The
    // holder MUST stay alive for the whole matrix, so it parks for good and is slain. The window
    // is DISCOVERED; the sim admits exactly one, so a WIN-sized search there reports PARTIAL
    // while on any other enforcing board it must FAIL.
    void t_dev_window_exclusive()
    {
        // Each half must be a window the chip's MPU can state, or the partial overlap is refused
        // -KOS_EINVAL before the holder check can answer -KOS_EBUSY.
        constexpr uint32_t WIN_HALF_FLOOR = 0x80u;
#if defined(KICKOS_MPU_MIN_REGION_CFG)
        constexpr uint32_t WIN_HALF = []() constexpr
        {
            if (KICKOS_MPU_MIN_REGION_CFG > WIN_HALF_FLOOR)
            {
                return static_cast<uint32_t>(KICKOS_MPU_MIN_REGION_CFG);
            }
            return WIN_HALF_FLOOR;
        }();
#else
        constexpr uint32_t WIN_HALF = WIN_HALF_FLOOR;
#endif
        constexpr uint32_t WIN = 2u * WIN_HALF;
#if defined(KICKOS_MPU_MIN_REGION_CFG)
        static_assert(WIN / 2u >= KICKOS_MPU_MIN_REGION_CFG);
#endif
        // Step 2*WIN so both `base` and its sibling `base + WIN` stay WIN-aligned: PMSA needs
        // natural alignment, so an unaligned base would be refused as unencodable, not held.
        TAP_ASK(.tasks = 2);
        kos_task_t holder = KOS_TASK_NONE;
        kos_task_t adj = KOS_TASK_NONE;
        // Every create the arm expects refused: one admitted by mistake parks holding its window.
        kos_task_t stray = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&holder) and hold.task(&adj) and hold.task(&stray));
        uintptr_t win = 0;
        bool any_admissible = false;
        int last = 0;
        for (uintptr_t b = ST_DEV_BASE; b < ST_DEV_BASE + ST_DEV_SPAN; b += 2u * WIN)
        {
            // Both windows at once, by a task that ends at once: admitted only where each is
            // admissible and nothing holds either.
            kos_window const pair[] = {DeviceWindow(b, WIN).w, DeviceWindow(b + WIN, WIN).w};
            last = PeerRun("nop").windows(pair, 2).start(&stray);
            if (last == -KOS_EBUSY or last == -KOS_ENOMEM)
            {
                any_admissible = true;
            }
            if (last == -KOS_ENOMEM)
            {
                break;
            }
            if (last != 0)
            {
                continue; // held, reserved, alias or not encodable on this chip
            }
            any_admissible = true;
            TAP_CHECK(task_end(&stray) == 0);
            // A dead task holds no window, so a refusal here is a window never given back.
            int const again = PeerRun("hold").windows(DeviceWindow(b, WIN).list(), 1).start(&holder);
            if (again != 0)
            {
                tap::fail("the window a dead task held was refused rc %d", again);
                return;
            }
            win = b;
            break;
        }
        if (not any_admissible)
        {
            // Positively the sim, so a new arch with no DEV encoder fails loudly here.
#if KICKOS_ARCH_SIM
            // The sim admits exactly one DEV window shape (64 KiB), never a WIN-sized one.
            // Assert that premise instead of skipping: the sim gate reads a skip as an arm
            // that stopped running (FAIL_REGULAR_EXPRESSION "# skipped: [1-9]").
            TAP_CHECK(PeerRun("hold").windows(DeviceWindow(0x40000000u, WIN).list(), 1).start(&stray)
                      != 0);
            tap::partial("board mints no DEV window; exclusivity runs on enforcing boards "
                         "(e.g. the qemu base variant)");
#else
            // An enforcing board with no admissible DEV base means the discovery loop or the
            // create's admission regressed. Passing here would silently drop every -KOS_EBUSY
            // assertion below while the gate stayed green.
            tap::fail("no DEV-admissible window pair in [0x%lx, 0x%lx) (last rc %d)",
                      static_cast<unsigned long>(ST_DEV_BASE),
                      static_cast<unsigned long>(ST_DEV_BASE + ST_DEV_SPAN), last);
#endif
            return;
        }
        if (win == 0)
        {
            if (last != -KOS_EBUSY)
            {
                tap::fail("DEV pair create refused rc %d, expected 0 or -KOS_EBUSY", last);
                return;
            }
            tap::skip("every DEV-admissible window is already held (pair rc %d)", last);
            return;
        }
        // 0. One list naming the free neighbour twice: nothing else holds it, so only the
        //    check within the list can refuse it.
        kos_window const twice[] = {DeviceWindow(win + WIN, WIN).w,
                                    DeviceWindow(win + WIN, WIN).w};
        TAP_CHECK(PeerRun("hold").windows(twice, 2).start(&stray) == -KOS_EBUSY);
        // 1. Exact duplicate of the live holder's window: refused, and specifically
        //    EBUSY, not EPERM (the window is admissible) and not ENOMEM (the pool has
        //    room; the refusal lands before a slot is claimed).
        TAP_CHECK(PeerRun("hold").windows(DeviceWindow(win, WIN).list(), 1).start(&stray)
                  == -KOS_EBUSY);
        // 2. Partial overlap: the upper half of the held window. Its own base/size are
        //    independently admissible, so only the overlap scan can refuse it.
        TAP_CHECK(PeerRun("hold").windows(DeviceWindow(win + WIN / 2u, WIN / 2u).list(), 1)
                      .start(&stray)
                  == -KOS_EBUSY);
        // A run that ends off every unit's granule, over the same window: its shape is refused.
        TAP_CHECK(PeerRun("hold").windows(DeviceWindow(win, WIN - 8u).list(), 1).start(&stray)
                  == -KOS_EINVAL);
        // 3. Adjacent but disjoint (base == held last + 1): admitted. This is the mk64f PIT
        //    CH2 shape: a grant flush against a block, which must not be read as overlapping.
        TAP_CHECK(PeerRun("hold").windows(DeviceWindow(win + WIN, WIN).list(), 1).start(&adj) == 0);
        TAP_CHECK(task_end(&holder) == 0 and task_end(&adj) == 0);
        // The SAME grant refused above must now succeed, so the refusal tracked live holders
        // and not the address, and it succeeds as one list with its neighbour, whose second
        // entry is then held as the first is.
        kos_window const both[] = {DeviceWindow(win, WIN).w, DeviceWindow(win + WIN, WIN).w};
        TAP_CHECK(PeerRun("hold").windows(both, 2).start(&holder) == 0);
        TAP_CHECK(PeerRun("hold").windows(DeviceWindow(win + WIN, WIN).list(), 1).start(&stray)
                  == -KOS_EBUSY);
    }

#if not KICKOS_ARCH_SIM
    extern "C" char _sdata[]; // the first word of the kernel's .data, from the link
    extern "C" char _ebss[];  // one past the kernel's .bss, from the link

    // --- A device window lies inside a bus aperture --------------------------------------
    // main holds AUTH_MEMORY and AUTH_BUS_MASTER. A window over the kernel's own data lies in no
    // aperture the chip states. A window over the chip's first bus master is refused a peer that
    // asks it for a task it creates, holding no AUTH_BUS_MASTER, and main's create over it passes
    // that check, as an admission or as a holder's -KOS_EBUSY; on a chip whose bus gate opens
    // nothing to the bus masters, it is -KOS_EPERM.
    constexpr uint32_t APW = 0x100u;
#if KICKOS_SELFTEST_PEER and defined(KICKOS_SELFTEST_REGION_BUS_MASTER)
    // What a task short of KOS_AUTH_BUS_MASTER is answered, or 1 where its create of the same task
    // with no window does not go through.
    int apw_master_peer()
    {
        DeviceWindow const master(KICKOS_SELFTEST_REGION_BUS_MASTER, APW);
        kos_task_t t = KOS_TASK_NONE;
        if (PeerRun("nop").start(&t) != 0 or task_end(&t) != 0)
        {
            return 1;
        }
        int const rc = PeerRun("nop").windows(master.list(), 1).start(&t);
        if (rc == 0)
        {
            (void)slay_dead(t, after_us(STALL_TOLERANT_US));
        }
        return rc;
    }
#endif
    void t_dev_window_aperture()
    {
        TAP_ASK(.tasks = 2);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        uintptr_t const kram =
            reinterpret_cast<uintptr_t>(_sdata) & ~static_cast<uintptr_t>(APW - 1u);
        TAP_CHECK(PeerRun("nop").windows(DeviceWindow(kram, APW).list(), 1).start(&t)
                  == -KOS_EINVAL);
#if defined(KICKOS_SELFTEST_REGION_BUS_MASTER)
        TAP_CHECK(PeerRun("apwm").start(&t) == 0);
        TAP_CHECK(peer_dead_status(t) == -KOS_EPERM);
        TAP_CHECK(task_end(&t) == 0);
        DeviceWindow const master(KICKOS_SELFTEST_REGION_BUS_MASTER, APW);
        int const own = PeerRun("nop").windows(master.list(), 1).start(&t);
#if defined(KICKOS_SELFTEST_BUS_MASTER_REFUSED)
        TAP_CHECK(own == -KOS_EPERM);
#else
        TAP_CHECK(own == 0 or own == -KOS_EBUSY);
#endif
#else
        tap::partial("the chip file marks no bus master");
#endif
    }

    // --- A device window is no buffer of a kernel copy -----------------------------------
    // The holder names its window as kos_window_get's out pointer and as a call's buffer.
#if KICKOS_SELFTEST_PEER
    // 0, or which of the two was not refused -KOS_EFAULT.
    int outbuf_holder()
    {
        kos_window w = {};
        if (kos_window_get(0, &w) != 0)
        {
            return 1;
        }
        if (kos_window_get(0, static_cast<kos_window*>(w.address)) != -KOS_EFAULT)
        {
            return 2;
        }
        if (kos_call_generic(KOS_CAP_NONE, w.address, 0, sizeof(kos_window),
                             KOS_POLL)
            != -KOS_EFAULT)
        {
            return 3;
        }
        return 0;
    }
#endif
    void t_dev_window_out_buffer()
    {
        TAP_ASK(.tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        int rc = -KOS_EINVAL;
        for (uintptr_t b = ST_DEV_BASE; b < ST_DEV_BASE + ST_DEV_SPAN; b += APW)
        {
            rc = PeerRun("obuf").windows(DeviceWindow(b, APW).list(), 1).start(&t);
            if (rc == 0 or rc == -KOS_ENOMEM)
            {
                break;
            }
        }
        if (rc != 0)
        {
            tap::fail("no device window admitted (last rc %d)", rc);
            return;
        }
        TAP_CHECK(peer_dead_status(t) == 0);
    }
#endif
    // Memory no unprivileged thread reaches: [0] the last words of the kernel's own .bss, [1] an
    // arena block main reserved and nobody was granted. [0] stays null on the sim, whose pointer
    // checks admit its whole host image, kernel data included.
    constexpr int UNREACHED = 2;
    void* g_unreached[UNREACHED] = {};
    constexpr RamAsk UNREACHED_RAM = {64};
#define CD_RAM UNREACHED_RAM
    bool unreached_ready()
    {
#if not KICKOS_ARCH_SIM
        // Below _ebss, never at _sdata: RAM starts at address zero on RX, so _sdata there is
        // the null pointer that marks a subject absent.
        uintptr_t const span = sizeof(struct kos_reply_recv_opts);
        uintptr_t const align = alignof(struct kos_reply_recv_opts);
        g_unreached[0] = reinterpret_cast<void*>((reinterpret_cast<uintptr_t>(_ebss) - span)
                                                 & ~(align - 1));
#endif
        g_unreached[1] = st_ram<UNREACHED_RAM, 0>();
        return g_unreached[1] != nullptr;
    }
    // The half the sim cannot show, declared rather than passed.
    void unreached_partial()
    {
        if (g_unreached[0] == nullptr)
        {
            tap::partial("no kernel word is refused where the pointer checks admit the host image");
        }
    }
#else
#define CD_RAM ST_NO_RAM
#endif

    // --- Confused-deputy readable-buffer floor ---------------------------------
    // A user pointer syscall_dispatch READS must lie in memory the unprivileged caller could
    // itself reach. A rodata string literal MUST be accepted and a pointer into no granted
    // region MUST be rejected, never read; both run from a spawned unprivileged worker. The
    // positive half is non-vacuous only when PAIRED with the unreached-block negative below.
    char const CD_LIT[] = "# [confdep] unpriv rodata buffer accepted by the readable floor\n";
    // Plain: main reads these only after joining the worker.
    // worker: kconsole_write(rodata literal) -> a count or -KOS_EBUSY
    long g_cd_lit_rc = -99;
    int g_cd_goodspawn = -99;  // worker: spawn rc of a child NAMED from .rodata
    int g_cd_goodname_ran = 0; // that child ran (name-copy path did not break spawn)
    kos_cap_t g_cd_kidnote = KOS_CAP_NONE; // raised by a child, waited on by the worker
#if KICKOS_HAVE_MPU
    // One per g_unreached subject.
    int g_cd_neg_ran[UNREACHED] = {};        // the negative half ran over that subject
    long g_cd_bad_rc[UNREACHED] = {};        // worker: kconsole_write(subject) -> -KOS_EFAULT
    int g_cd_badname_spawn[UNREACHED] = {};  // spawn rc with the subject as NAME -> expect 0
    int g_cd_badname_ran[UNREACHED] = {};    // that child ran (kernel walked the bad name safely)
#endif
    void cd_kid(void* arg) // caps: g_cd_kidnote@0
    {
        *static_cast<int*>(arg) = 1;
        (void)kos_notify(handed(0));
    }
    void cd_kid_await()
    {
        uint32_t bits = 0;
        (void)kos_notify_wait(g_cd_kidnote, NOTE_ALL, KOS_NEVER, &bits);
    }
    void cd_worker(void*) // UNPRIVILEGED
    {
        size_t const lit_len = strlen(CD_LIT);
        int32_t const lit_took
            = KICKOS_KCONSOLE_MEASURED(ANSWER, CD_LIT, lit_len);
        g_cd_lit_rc = lit_took;
        write_rest(CD_LIT, lit_len, lit_took);

        (void)kos_notify_create(&g_cd_kidnote);
        // A child NAMED from .rodata: the kernel bounds + copies the string. Userspace
        // cannot read a TCB name back, so acceptance shows as the child running.
        // Each grandchild is joined before the next spawn: it holds a slot and a stack the next spawn
        // may need.
        hand(g_cd_kidnote);
        auto const good = kos::thread::create(cd_kid, &g_cd_goodname_ran, "cdgood", 9);
        g_cd_goodspawn = good.error();
        if (g_cd_goodspawn == 0)
        {
            cd_kid_await();
            (void)good.join();
        }
#if KICKOS_HAVE_MPU
        for (int i = 0; i < UNREACHED; i++)
        {
            void* const bad = g_unreached[i];
            if (bad == nullptr)
            {
                continue;
            }
            // Bogus console buffer: rejected, and never read (a wrong-accept would return 8,
            // having read memory the caller cannot reach).
            g_cd_bad_rc[i] = KICKOS_KCONSOLE_MEASURED(ANSWER, bad, 8);
            // Bogus NAME pointer: the kernel must bound the walk (no fault), drop the
            // name, and still spawn the child.
            hand(g_cd_kidnote);
            auto const badname = kos::thread::create(cd_kid, &g_cd_badname_ran[i],
                                                     static_cast<char const*>(bad), 9);
            g_cd_badname_spawn[i] = badname.error();
            if (g_cd_badname_spawn[i] == 0)
            {
                cd_kid_await();
                (void)badname.join();
            }
            g_cd_neg_ran[i] = 1;
        }
#endif
        (void)kos_handle_close(g_cd_kidnote);
    }

#if KICKOS_KERNEL_LINE_COUNT > 0 or defined(__aarch64__)
    // Claims `line` and closes what it took. 0, the claim's refusal, or -KOS_EINVAL where a
    // refusal handed back a capability, a banked line took a raise, or the close was refused.
    int irq_claim_and_close(int line, bool raise_banked)
    {
        kos_cap_t cap = KOS_CAP_NONE;
        int const rc = kos_irq_claim(line, KOS_IRQ_EDGE, &cap);
        if (rc != 0)
        {
            if (cap != KOS_CAP_NONE)
            {
                return -KOS_EINVAL;
            }
            return rc;
        }
        int verdict = 0;
        if (raise_banked and kos_irq_raise(cap) != -KOS_ENOTSUP)
        {
            verdict = -KOS_EINVAL;
        }
        if (kos_handle_close(cap) != 0)
        {
            verdict = -KOS_EINVAL;
        }
        return verdict;
    }
#endif

    // --- A line the arch dispatches to a kernel vector of its own --------------
    // The ordinary line below is what says the refusal is that line's and not every line's.
    void t_irq_kernel_line_reserved()
    {
        kos_cap_t line = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&line) and hold.notify(&note));
        TAP_ASK_LINE(&line, .notifies = 1, .irq_line = CLAIM_GATE_LINE);
        int named = 0;
        [[maybe_unused]] bool timer_named = false;
#if KICKOS_KERNEL_LINE_COUNT > 0
        constexpr int KERNEL_LINES[] = {KICKOS_KERNEL_LINES};
        for (int const kernel_line : KERNEL_LINES)
        {
            tap::diag("arch-owned irq line: %d", kernel_line);
            TAP_CHECK(irq_claim_and_close(kernel_line, false) == -KOS_EPERM);
            named++;
#if defined(__aarch64__)
            if (kernel_line == kickos::arm64::PPI_EL1_PHYS_TIMER)
            {
                timer_named = true;
            }
#endif
        }
#endif
#if defined(__aarch64__)
        // The timer's PPI, where the chip file states the timer with no line.
        if (not timer_named)
        {
            TAP_CHECK(irq_claim_and_close(kickos::arm64::PPI_EL1_PHYS_TIMER, false)
                      == -KOS_EPERM);
            named++;
        }
        // A banked line pends on the raising core alone, so every SGI is claimable but never
        // raised, except the doorbell's, which the kernel rings and nobody claims.
        constexpr int GIC_SGIS = 16;
        constexpr int GIC_SGI_DOORBELL = 0; // arch_arm64_gicv2.cc and arch_arm64_gicv3.cc
        uint32_t refused = 0;
        int other = 0;
        for (int sgi = 0; sgi < GIC_SGIS; sgi++)
        {
            int const rc = irq_claim_and_close(sgi, true);
            if (rc == -KOS_EPERM)
            {
                tap::diag("arch-owned irq line: %d", sgi);
                refused |= 1u << sgi;
            }
            else if (rc != 0)
            {
                tap::diag("SGI %d: claim, raise or close answered %d", sgi, rc);
                other++;
            }
        }
        uint32_t expected = 0;
        if (KICKOS_NUM_CORES > 1 or KICKOS_AMP_NODE)
        {
            expected = 1u << GIC_SGI_DOORBELL;
        }
        TAP_CHECK(refused == expected and other == 0);
#endif
        if (named == 0)
        {
            // A partial and never a plain pass: the control below still runs, so this is not a
            // skip, but a chip whose kernel takes no line of its own leaves the refusal no
            // subject.
            tap::partial("this chip routes every line through the first-level ISR");
        }
        // CLAIM_GATE_LINE, free outside its own arm: attached, armed, fired and closed here.
        note = notify_for_line(line);
        TAP_CHECK(note != KOS_CAP_NONE);
        TAP_CHECK(kos_irq_ack(line) == 0); // a claim leaves the line masked
        // The control for the refusal above: an ordinary line is claimed, raised and delivered.
        TAP_CHECK(kos_irq_raise(line) == 0);
        uint32_t bits = 0;
        TAP_CHECK(kos_notify_wait(note, NOTE_ALL, after_us(STALL_TOLERANT_US), &bits) == 0
                  and bits != 0);
        TAP_CHECK(kos_irq_ack(line) == 0);
        TAP_CHECK(hold.close(&note) == 0);
        TAP_CHECK(hold.close(&line) == 0);
    }


    // --- A task's ceiling ----------------------------------------------------------------
#if KICKOS_SELFTEST_PEER
    void pc_idle_worker(void*)
    {
    }
    // A thread above the declared ceiling is refused, one at it admitted: 0, or the bit of
    // each answer that was not.
    int pc_task()
    {
        int wrong = 0;
        auto const above = kos::thread::create(pc_idle_worker, nullptr, "pcabv", PEER_CEILING + 1);
        if (above.error() != -KOS_EPERM)
        {
            wrong |= 1 << 0;
        }
        auto const at = kos::thread::create(pc_idle_worker, nullptr, "pcat", PEER_CEILING);
        if (not at.valid() or at.join_for(std::chrono::microseconds{STALL_TOLERANT_US}) != 0)
        {
            wrong |= 1 << 1;
        }
        return wrong;
    }
#endif

    void t_prio_ceiling_refused()
    {
        TAP_ASK(.tasks = 1, .peer_workers = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        TAP_CHECK(PeerRun("pcc").start(&t) == 0);
        TAP_CHECK(peer_dead_status(t) == 0);
    }


    // --- One buffer named by both ends of a rendezvous ---------------------------------
    // ep_copy refuses a copy whose two ends are the same memory under one owner, because the
    // primitive under it is the ascending-only kmemcpy. Two threads of ONE task reach that:
    // they share a space, so one static array is one address for both, and neither end had to
    // be granted anything. The refusal must reach BOTH of them as -KOS_EFAULT.
    constexpr size_t SB_LEN = 32;
    char g_sb_buf[SB_LEN];
    int32_t g_sb_sent = 1; // 1 is no answer a send can give
    void sb_sender(void*)  // caps: E(SIGNAL)@0
    {
        g_sb_sent = kos_send(handed(0), g_sb_buf, SB_LEN, KOS_NEVER);
    }
    void t_ipc_one_buffer_both_ends()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        kos_cap_t ep = KOS_CAP_NONE;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.thread(&w));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        for (size_t i = 0; i < SB_LEN; i++)
        {
            g_sb_buf[i] = static_cast<char>('a' + (i & 15u));
        }
        g_sb_sent = 1;
        // No task named, so the child is a thread of main's task and the array below is one
        // address in one space.
        hand(ep);
        w = kos::thread::create(sb_sender, nullptr, "sbuf", 10);
        TAP_CHECK(w.valid());
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        int32_t const got =
            kos_reply_recv(KOS_REPLY_NONE, g_sb_buf, kos_call_lens_pack(0, SB_LEN), &o);
        TAP_CHECK(hold.joined());
        tap::diag("one buffer both ends: recv %d, send %d",
                  static_cast<int>(got), static_cast<int>(g_sb_sent));
        TAP_CHECK(got == -KOS_EFAULT);
        TAP_CHECK(g_sb_sent == -KOS_EFAULT);
    }

    void t_confused_deputy()
    {
#if KICKOS_HAVE_MPU
        TAP_CHECK(unreached_ready());
#endif
        TAP_ASK(.workers = 2, .notifies = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
#if KICKOS_HAVE_MPU
        for (int i = 0; i < UNREACHED; i++)
        {
            g_cd_neg_ran[i] = 0;
            g_cd_bad_rc[i] = -99;
            g_cd_badname_spawn[i] = -99;
            g_cd_badname_ran[i] = 0;
        }
#endif
        w = kos::thread::create(cd_worker, nullptr, "cdwork", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        // Positive (every backend): the floor accepted an unprivileged caller's rodata
        // pointer. kos_kconsole_write waits for the console, and answers -KOS_EBUSY when a
        // published driver serves the caller and -KOS_EFAULT when it rejects the buffer.
        if (g_cd_lit_rc < 0 and g_cd_lit_rc != -KOS_EBUSY)
        {
            tap::fail("readable floor refused an unprivileged rodata buffer: rc %ld",
                      g_cd_lit_rc);
            return;
        }
        // The grandchild needs its own stack, and on a 16 KiB-SRAM part that alloc can fail.
        // The rodata-literal positive above already covered the read path.
        if (g_cd_goodspawn != 0)
        {
            tap::partial("grandchild-name half not run (arena too small for its stack)");
            return;
        }
        TAP_CHECK(g_cd_goodname_ran == 1);
#if KICKOS_HAVE_MPU
        // Negative (enforcing backend): a bogus buffer/name is rejected, never read,
        // and never faults the kernel.
        for (int i = 0; i < UNREACHED; i++)
        {
            if (g_unreached[i] != nullptr)
            {
                TAP_CHECK(g_cd_neg_ran[i] == 1);
                TAP_CHECK(g_cd_bad_rc[i] == -KOS_EFAULT); // bogus buffer rejected, never read
                TAP_CHECK(g_cd_badname_spawn[i] == 0 and g_cd_badname_ran[i] == 1);
            }
        }
        unreached_partial();
#endif
    }

    // --- Endpoint IPC: synchronous rendezvous send/recv ----------
    // The endpoint cap is delegated to workers as child_cap(0). Workers
    // are UNPRIVILEGED so the kernel's copy into/from a parked peer runs against real
    // enforcement (the cross-domain privileged write).
    char const EP_MSG[] = "hello-endpoint"; // no NUL sent
    constexpr uint8_t EP_SIGNAL_ONLY = KOS_CAP_SIGNAL;
    constexpr uint8_t EP_WAIT_ONLY = KOS_CAP_WAIT;
    kos_cap_t g_ep = KOS_CAP_NONE; // main's endpoint cap (created per test)
    char g_ep_rbuf[64];
    Atomic<int32_t, Order::RELAXED> g_ep_rn{-99};         // worker recv return
    Atomic<uint32_t, Order::RELAXED> g_ep_rbadge{0xffffffffu};
    Atomic<int, Order::RELAXED> g_ep_rcall{-1}; // whether the arrival was a call
    Atomic<int, Order::RELAXED> g_ep_rcap{64}; // capacity the recv worker passes
    Atomic<int32_t, Order::RELAXED> g_ep_sn{-99}; // worker send return

    void ep_recv_worker(void*) // caps: E@0 (unpriv)
    {
        // Keep the recv buffer thread-private: a global one is also accepted
        // (user_writable_ok has a static-data fallback, covered by endpoint_zero_accept) and
        // would make this arm about the writable check instead of the rendezvous.
        char buf[64];
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, g_ep, 0, KOS_NEVER);
        o.info.badge = 0xdeadu; // sentinel: both outputs must be overwritten
        o.info.reply_to = 0x55;
        int32_t n = kos_reply_recv(KOS_REPLY_NONE, buf,
                                   kos_call_lens_pack(0, static_cast<size_t>(g_ep_rcap)), &o);
        g_ep_rn = n;
        g_ep_rbadge = o.info.badge;
        g_ep_rcall = static_cast<int>(o.info.reply_to != KOS_REPLY_NONE);
        size_t k = 0;
        if (n > 0)
        {
            k = static_cast<size_t>(n);
            if (k > sizeof(buf))
            {
                k = sizeof(buf);
            }
            memcpy(g_ep_rbuf, buf, k);
        }
    }
    void ep_send_worker(void*) // caps: E@0 (unpriv)
    {
        g_ep_sn = kos_send(g_ep, EP_MSG, strlen(EP_MSG), KOS_NEVER);
    }

    void t_endpoint_rendezvous()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&w));
        size_t const mlen = strlen(EP_MSG);
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);

        // (A) receiver parks first; sender (main) delivers into the parked buffer.
        g_ep_rn = -99; g_ep_rbadge = 0xdeadu; g_ep_rcall = -1; g_ep_rcap = 64;
        w = irq_spawn(ep_recv_worker, nullptr, "eprx", TAP_PRIO_PARKS);
        TAP_CHECK(w.valid());
        kos_yield();
        int32_t sc = kos_send(g_ep, EP_MSG, mlen, after_us(STALL_TOLERANT_US));
        TAP_CHECK(sc == static_cast<int32_t>(mlen));
        TAP_CHECK(thread_end(&w) == 0);
        int32_t const ep_rn_a = g_ep_rn;
        TAP_CHECK(ep_rn_a == static_cast<int32_t>(mlen) and memcmp(g_ep_rbuf, EP_MSG, mlen) == 0);
        uint32_t const ep_rbadge = g_ep_rbadge;
        TAP_CHECK(ep_rbadge == 0); // badge always written on success; unbadged is 0
        TAP_CHECK(g_ep_rcall.load() == 0); // a plain send carries no reply address

        // (B) sender parks first; receiver (main) takes from the parked buffer.
        g_ep_sn = -99;
        w = irq_spawn(ep_send_worker, nullptr, "eptx", TAP_PRIO_PARKS);
        TAP_CHECK(w.valid());
        kos_yield();
        char rbuf[64];
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, g_ep, 0, after_us(STALL_TOLERANT_US));
        o.info.badge = 0xdeadu; // sentinel for write-back
        o.info.reply_to = 0x55;
        int32_t rc = kos_reply_recv(KOS_REPLY_NONE, rbuf, kos_call_lens_pack(0, sizeof(rbuf)), &o);
        TAP_CHECK(rc == static_cast<int32_t>(mlen) and memcmp(rbuf, EP_MSG, mlen) == 0);
        TAP_CHECK(o.info.badge == 0);
        TAP_CHECK(o.info.reply_to == KOS_REPLY_NONE); // a plain send carries no reply address
        TAP_CHECK(thread_end(&w) == 0);
        int32_t const ep_sn = g_ep_sn;
        TAP_CHECK(ep_sn == static_cast<int32_t>(mlen));

        // (C) zero-length is a valid signal, not an error.
        g_ep_rn = -99; g_ep_rcap = 64;
        w = irq_spawn(ep_recv_worker, nullptr, "epz", TAP_PRIO_PARKS);
        TAP_CHECK(w.valid());
        kos_yield();
        TAP_CHECK(kos_send(g_ep, EP_MSG, 0, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(thread_end(&w) == 0);
        int32_t const ep_rn_c = g_ep_rn;
        TAP_CHECK(ep_rn_c == 0);

        // (D) truncation: a capacity below the message length.
        g_ep_rn = -99; g_ep_rcap = 4;
        w = irq_spawn(ep_recv_worker, nullptr, "eptr", TAP_PRIO_PARKS);
        TAP_CHECK(w.valid());
        kos_yield();
        TAP_CHECK(kos_send(g_ep, EP_MSG, mlen, after_us(STALL_TOLERANT_US)) == 4);
        TAP_CHECK(thread_end(&w) == 0);
        int32_t const ep_rn_d = g_ep_rn;
        TAP_CHECK(ep_rn_d == 4 and memcmp(g_ep_rbuf, EP_MSG, 4) == 0);

        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // --- Oversize reject + bad cap (main only; no parking) -----------------------
    void t_endpoint_reject()
    {
        TAP_ASK(.endpoints = 1);
        char big[KOS_EP_MSG_MAX + 8];
        memset(big, 'x', sizeof(big));
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        // Oversize send is rejected up front with -KOS_EINVAL, WITHOUT parking (main is
        // the sole WAIT holder, so a park would hang the suite).
        TAP_CHECK(kos_send(g_ep, big, KOS_EP_MSG_MAX + 1, KOS_NEVER) == -KOS_EINVAL);
        // Bad caps reject at the resolve boundary on both paths with -KOS_EBADF.
        char one[1] = {0};
        TAP_CHECK(kos_send(0x7fffffff, one, 1, KOS_NEVER) == -KOS_EBADF);
        struct kos_reply_recv_opts bad_ep;
        kos_reply_recv_opts_init(&bad_ep, 0x7fffffff, KOS_RECV_NO_INFO, KOS_NEVER);
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, g_ep_rbuf, kos_call_lens_pack(0, 1), &bad_ep)
                  == -KOS_EBADF);
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // --- Rights denial: send needs SIGNAL, recv needs WAIT -----------------------
    void t_endpoint_rights()
    {
        TAP_ASK(.endpoints = 1, .caps = 1);
        kos_cap_t signal_only = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.cap(&signal_only));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(kos_endpoint_badge(g_ep, 1u, &signal_only) == 0);
        TAP_CHECK(kos_cap_narrow(g_ep, EP_WAIT_ONLY) == 0);
        char b[8] = {0};
        TAP_CHECK(kos_send(g_ep, b, 1, KOS_POLL) == -KOS_EACCES);
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, signal_only, KOS_RECV_NO_INFO, KOS_POLL);
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, b, kos_call_lens_pack(0, sizeof(b)), &o)
                  == -KOS_EACCES);
    }

    // --- One table for every thread of the task ---------------------------------------------
    // A worker mints a notification and ends; main raises it. A second worker, which raises the
    // same bit again, closes it, and the handle is dead in main too, which still gives up the
    // binding it made through it and takes another.
    void ht_minter(void*)
    {
        (void)kos_notify_create(&g_handed[0]);
    }
    int g_ht_seen = -99;
    int g_ht_closed = -99;
    int g_ht_stale = -99;
    void ht_closer(void*)
    {
        g_ht_seen = kos_notify(handed(0));
        g_ht_closed = kos_handle_close(handed(0));
        g_ht_stale = kos_notify(handed(0));
    }
    void t_handle_task_wide()
    {
        TAP_ASK(.workers = 1, .notifies = 1);
        hand(KOS_CAP_NONE);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_handed[0]) and hold.thread(&w));
        w = kos::thread::create(ht_minter, nullptr, "htM", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(thread_end(&w) == 0);
        TAP_CHECK(kos_notify(handed(0)) == 0);
        g_ht_seen = -99;
        g_ht_closed = -99;
        g_ht_stale = -99;
        w = kos::thread::create(ht_closer, nullptr, "htC", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_ht_seen == 0);
        TAP_CHECK(g_ht_closed == 0);
        TAP_CHECK(g_ht_stale == -KOS_EBADF);
        TAP_CHECK(kos_notify(handed(0)) == -KOS_EBADF);
        TAP_CHECK(kos_handle_close(handed(0)) == -KOS_EBADF);
        TAP_CHECK(kos_notify_create(&g_handed[0]) == 0);
    }

    // What a worker opened outlives it: its line still raises its notification, which main waits on,
    // and its endpoint, which it served, takes main as its next server.
    int g_wl_rc = -99;
    void wl_opener(void*) // leaves line@0, note@1, E@2
    {
        g_wl_rc = kos_irq_claim(HANDOVER_LINE, KOS_IRQ_EDGE, &g_handed[0]);
        if (g_wl_rc != 0)
        {
            return;
        }
        g_handed[1] = notify_for_line(handed(0));
        g_wl_rc = kos_endpoint_create(&g_handed[2]);
        if (g_wl_rc != 0)
        {
            return;
        }
        char none = 0;
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, handed(2), KOS_RECV_NO_INFO, KOS_POLL);
        g_wl_rc = kos_reply_recv(KOS_REPLY_NONE, &none, kos_call_lens_pack(0, 1), &o);
    }
    void t_worker_leaves_objects()
    {
        hand(KOS_CAP_NONE);
        kos_cap_t line = KOS_CAP_NONE;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&line) and hold.cap(&g_handed[0]) and hold.cap(&g_handed[2])
                 and hold.notify(&g_handed[1]) and hold.thread(&w));
        TAP_ASK_LINE(&line, .workers = 1, .endpoints = 1, .notifies = 1, .irq_line = HANDOVER_LINE);
        // The worker claims it for itself.
        TAP_CHECK(hold.close(&line) == 0);
        g_wl_rc = -99;
        w = irq_spawn(wl_opener, nullptr, "wlO", 15);
        TAP_CHECK(w.valid());
        TAP_CHECK(thread_end(&w) == 0);
        TAP_CHECK(g_wl_rc == -KOS_EAGAIN); // its last call, a receive that found nothing
        TAP_CHECK(kos_irq_ack(handed(0)) == 0);
        TAP_CHECK(kos_irq_raise(handed(0)) == 0);
        uint32_t bits = 0;
        TAP_CHECK(kos_notify_wait(handed(1), NOTE_ALL, after_us(STALL_TOLERANT_US), &bits) == 0
                  and bits == 1u);
        g_ep = handed(2);
        g_ep_sn = -99;
        w = kos::thread::create(ep_send_worker, nullptr, "wlS", 10);
        TAP_CHECK(w.valid());
        char buf[sizeof(EP_MSG)];
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, g_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        int32_t const mlen = static_cast<int32_t>(strlen(EP_MSG));
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &o)
                  == mlen);
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_ep_sn == mlen);
        g_ep = KOS_CAP_NONE;
    }

    // --- A wait to receive ends with the last capability to receive --------------------------
    // A worker parks receiving on main's endpoint, by itself or with its notification open, then
    // main closes the endpoint, or gives up the right alone: the wait ends with -KOS_EBADF.
    enum RecvEnd : uint32_t
    {
        RE_CLOSED = 0,
        RE_NARROWED = 1,
        RE_NOTIFY_OPEN = 2,
        RE_CASES = 3
    };
    Atomic<int32_t, Order::RELAXED> g_re_rc{-99};
    void re_receiver(void* arg) // caps: E@0, note@1
    {
        uint32_t buf = 0;
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, handed(0), 0, KOS_NEVER);
        if (reinterpret_cast<uintptr_t>(arg) == RE_NOTIFY_OPEN)
        {
            o.notify_cap = handed(1);
            o.notify = NOTE_ALL;
        }
        g_re_rc = kos_reply_recv(KOS_REPLY_NONE, &buf, kos_call_lens_pack(0, sizeof(buf)), &o);
    }
    void t_recv_ends_with_last_cap()
    {
        TAP_ASK(.workers = 1, .endpoints = 1, .notifies = 1);
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.cap(&note) and hold.thread(&w));
        TAP_CHECK(kos_notify_create(&note) == 0);
        for (uint32_t how = 0; how < RE_CASES; how++)
        {
            TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
            hand(g_ep, note);
            g_re_rc = -99;
            w = irq_spawn(re_receiver, reinterpret_cast<void*>(static_cast<uintptr_t>(how)), "reR",
                          TAP_PRIO_PARKS);
            TAP_CHECK(w.valid());
            kos_yield();
            if (how == RE_NARROWED)
            {
                TAP_CHECK(kos_cap_narrow(g_ep, EP_SIGNAL_ONLY) == 0);
            }
            else
            {
                TAP_CHECK(hold.close(&g_ep) == 0);
            }
            TAP_CHECK(thread_end(&w) == 0);
            tap::diag("receive ended with %ld", static_cast<long>(g_re_rc.load()));
            TAP_CHECK(g_re_rc == -KOS_EBADF);
            if (how == RE_NARROWED)
            {
                // Nothing can receive there any more.
                TAP_CHECK(kos_send(g_ep, "x", 1, after_us(STALL_TOLERANT_US))
                          == -KOS_ECONNREFUSED);
                TAP_CHECK(hold.close(&g_ep) == 0);
            }
        }
    }

    // --- The handout right: an endpoint nobody receives on can still be served --------------
    // Main narrows its creator cap to SIGNAL, TRANSFER and HANDOUT and cannot receive through it.
    // No receiver remains, yet the handout right can seat one, so a send waits under its own
    // deadline as for a busy server, and a sender parked there is served by the receiver main
    // seats. With that receiver gone a send still waits; with the handout right dropped too the
    // endpoint is dead for good, a send is refused at once and a WAIT grant from the cap too.
    constexpr uint8_t EP_HANDOUT_ONLY = KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT;
    // Bounds a send that must wait and time out.
    constexpr uint32_t HO_WAIT_US = 50000u;
    Atomic<int32_t, Order::RELAXED> g_ho_sent{-99};
#if KICKOS_SELFTEST_PEER
    // The bytes received, its exit status.
    int ho_receiver() // caps: E(WAIT)@0
    {
        char buf[sizeof(EP_MSG)];
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, child_cap(0), KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        return kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &o);
    }
#endif
    void ho_sender(void*)
    {
        // parks: nobody receives yet
        g_ho_sent = kos_send(g_ep, EP_MSG, strlen(EP_MSG), after_us(STALL_TOLERANT_US));
    }
    // A task given the right to receive, which main does not hold.
    int ho_seat(kos_task_t* t)
    {
        kos_cap_grant const caps[] = {{g_ep, KOS_CAP_WAIT}};
        return PeerRun("hor").caps(caps, 1).start(t);
    }
    void t_endpoint_handout()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .endpoints = 1);
        kos_task_t w = KOS_TASK_NONE;
        kos::thread::Handle snd;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.task(&w) and hold.thread(&snd));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        int32_t const mlen = static_cast<int32_t>(strlen(EP_MSG));
        TAP_CHECK(kos_cap_narrow(g_ep, EP_HANDOUT_ONLY) == 0);
        TAP_CHECK(kos_send(g_ep, EP_MSG, strlen(EP_MSG), KOS_POLL) == -KOS_EAGAIN);
        TAP_CHECK(kos_send(g_ep, EP_MSG, strlen(EP_MSG), after_us(HO_WAIT_US)) == -KOS_ETIMEDOUT);
        char buf[sizeof(EP_MSG)];
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, g_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &o)
                  == -KOS_EACCES);
        g_ho_sent = -99;
        snd = irq_spawn(ho_sender, nullptr, "hoS", TAP_PRIO_PARKS);
        TAP_CHECK(snd.valid());
        kos_yield();
        int32_t const parked = g_ho_sent;
        TAP_CHECK(ho_seat(&w) == 0);
        int const received = peer_dead_status(w);
        TAP_CHECK(task_end(&w) == 0);
        TAP_CHECK(thread_end(&snd) == 0);
        tap::diag("handout: sender %ld before the receiver, then %ld; receiver %ld",
                  static_cast<long>(parked), static_cast<long>(g_ho_sent.load()),
                  static_cast<long>(received));
        TAP_CHECK(parked == -99);
        TAP_CHECK(g_ho_sent.load() == mlen);
        TAP_CHECK(received == mlen);
        TAP_CHECK(kos_send(g_ep, EP_MSG, strlen(EP_MSG), after_us(HO_WAIT_US)) == -KOS_ETIMEDOUT);
        TAP_CHECK(kos_cap_narrow(g_ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER) == 0);
        TAP_CHECK(kos_send(g_ep, EP_MSG, strlen(EP_MSG), after_us(STALL_TOLERANT_US))
                  == -KOS_ECONNREFUSED);
        TAP_CHECK(ho_seat(&w) == -KOS_EACCES);
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // --- A parked sender refused when the endpoint dies for good -----------------------------
    // Main's creator cap is the only receiver; a worker parks sending. Main narrows WAIT away
    // while keeping the handout right: the endpoint can still be served and the sender keeps
    // waiting. Then main closes the cap, the handout right going with it, and the parked sender is
    // refused. A creator cap closed outright refuses its parked sender the same way.
    constexpr uint64_t HP_STILL_NS = 20ull * 1000ull * 1000ull;
    Atomic<int32_t, Order::RELAXED> g_hp_rc{-99};
    void hp_sender(void*)
    {
        // parks: a receiver exists, none waits
        g_hp_rc = kos_send(g_ep, EP_MSG, strlen(EP_MSG), KOS_NEVER);
    }
    void t_endpoint_handout_parked()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&w));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        g_hp_rc = -99;
        w = irq_spawn(hp_sender, nullptr, "hpS", TAP_PRIO_PARKS);
        TAP_CHECK(w.valid());
        kos_yield();
        TAP_CHECK(kos_cap_narrow(g_ep, EP_HANDOUT_ONLY) == 0);
        kos_sleep_for(kos_ns(HP_STILL_NS));
        int32_t const still = g_hp_rc;
        TAP_CHECK(still == -99);
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(hold.joined());
        int32_t const hp_rc = g_hp_rc;
        TAP_CHECK(hp_rc == -KOS_ECONNREFUSED);

        g_hp_rc = -99;
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        w = irq_spawn(hp_sender, nullptr, "hpS2", TAP_PRIO_PARKS);
        TAP_CHECK(w.valid());
        kos_yield();
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(hold.joined());
        int32_t const refused_rc = g_hp_rc;
        TAP_CHECK(refused_rc == -KOS_ECONNREFUSED);
    }

    // --- A receiver taking nothing, against a writer offering the rest again ---------------
    // A rendezvous consumes the receive it completes, a zero-byte one included, so every offer
    // after the first waits for the receiver to receive again.
    constexpr int ZA_ZEROS = 64;
    constexpr uint8_t ZA_RECEIVER_PRIO = 12;
    constexpr uint8_t ZA_WRITER_START_PRIO = 11;
    constexpr uint8_t ZA_WRITER_PRIO = 14;
    char const ZA_MSG[] = "zero-accept line\n";
    Atomic<int, Order::RELAXED> g_za_posted{0};
    Atomic<int, Order::RELAXED> g_za_sends{0};
    Atomic<int, Order::RELAXED> g_za_spun{0};
    Atomic<int32_t, Order::RELAXED> g_za_send_rc{0};
    Atomic<int32_t, Order::RELAXED> g_za_recv_rc{0};
    Atomic<int, Order::RELAXED> g_za_got{0};
    Atomic<int, Order::RELAXED> g_za_raised{-99};
    char g_za_buf[sizeof(ZA_MSG)];

    // The lowest core of this task's set, or no placement on one core.
    uint32_t za_core_mask()
    {
#if KICKOS_KERNEL_CORES > 1
        int const cores = kos_task_cores(KOS_TASK_NONE);
        if (cores <= 0)
        {
            return 1u;
        }
        uint32_t const set = static_cast<uint32_t>(cores);
        return set & (0u - set);
#else
        return 0;
#endif
    }

    void za_receiver(void*)
    {
        size_t const n = strlen(ZA_MSG);
        size_t got = 0;
        int32_t rc = 0;
        for (int i = 0; i <= ZA_ZEROS + 1 and got < n; i++)
        {
            size_t cap = 0;
            if (i == ZA_ZEROS)
            {
                cap = 2;
            }
            else if (i > ZA_ZEROS)
            {
                cap = sizeof(g_za_buf) - got;
            }
            g_za_posted = g_za_posted.load() + 1;
            struct kos_reply_recv_opts o;
            kos_reply_recv_opts_init(&o, g_ep, KOS_RECV_NO_INFO,
                                     after_us(STALL_TOLERANT_US));
            rc = kos_reply_recv(KOS_REPLY_NONE, g_za_buf + got, kos_call_lens_pack(0, cap), &o);
            if (rc < 0)
            {
                break;
            }
            got += static_cast<size_t>(rc);
        }
        g_za_recv_rc = rc;
        g_za_got = static_cast<int>(got);
    }

    void za_writer(void*)
    {
        size_t const n = strlen(ZA_MSG);
        size_t sent = 0;
        int sends = 0;
        g_za_raised = kos_thread_set_priority(kos_thread_self(), ZA_WRITER_PRIO);
        while (sent < n)
        {
            int32_t const rc = kos_send(g_ep, ZA_MSG + sent, n - sent, KOS_NEVER);
            sends++;
            if (rc < 0)
            {
                g_za_send_rc = rc;
                break;
            }
            if (sends > g_za_posted.load())
            {
                g_za_spun = sends - g_za_posted.load();
                break;
            }
            sent += static_cast<size_t>(rc);
        }
        g_za_sends = sends;
    }

    void t_endpoint_zero_accept()
    {
        TAP_ASK(.workers = 2, .endpoints = 1);
        kos::thread::Handle r;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&r) and hold.thread(&w));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        g_za_posted = 0;
        g_za_sends = 0;
        g_za_spun = 0;
        g_za_send_rc = 0;
        g_za_recv_rc = 0;
        g_za_got = 0;
        g_za_raised = -99;
        memset(g_za_buf, 0, sizeof(g_za_buf));
        uint32_t const core = za_core_mask();
        r = kos::thread::create(za_receiver, nullptr, "zaR", ZA_RECEIVER_PRIO,
                                {.core_mask = core});
        TAP_CHECK(r.valid());
        w = kos::thread::create(za_writer, nullptr, "zaW", ZA_WRITER_START_PRIO,
                                {.core_mask = core});
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        size_t const n = strlen(ZA_MSG);
        int const sends = g_za_sends;
        int const posted = g_za_posted;
        int const spun = g_za_spun;
        int const got = g_za_got;
        int const raised = g_za_raised;
        tap::diag("core mask 0x%x, raise %d: %d send(s) against %d receive(s), %d past them; "
                  "send rc %d, recv rc %d, %d of %u byte(s) received",
                  static_cast<unsigned>(core), raised, sends, posted, spun,
                  static_cast<int>(g_za_send_rc.load()), static_cast<int>(g_za_recv_rc.load()),
                  got, static_cast<unsigned>(n));
        TAP_CHECK(raised == 0);
        TAP_CHECK(spun == 0 and sends == ZA_ZEROS + 2 and posted == sends);
        TAP_CHECK(got == static_cast<int>(n) and memcmp(g_za_buf, ZA_MSG, n) == 0);
    }

    // --- Timed send: the deadline expires with a live endpoint and nobody in recv ------
    // Main keeps its WAIT cap for the whole arm, so recv_holders stays 1 and no EPIPE can
    // fire: the only thing missing is a parked receiver. The worker's report rides an
    // UNTIMED send on the SAME endpoint, so the report arriving proves that form still parks.
    constexpr uint32_t EP_SEND_TIMEOUT_US = 4000;
    // Set by the timed arms' workers once their timed call has returned. Main acts on the
    // endpoint only after it, so the deadline has fired whatever the host did to either thread.
    Atomic<int, Order::RELAXED> g_ep_timed_returned{0};

    // Whether g_ep_timed_returned was set within STALL_TOLERANT_US.
    bool ep_timed_awaited()
    {
        kos_monotonic_t const give_up = after_us(STALL_TOLERANT_US);
        while (g_ep_timed_returned.load() == 0 and kos_monotonic_now().ns < give_up.ns)
        {
            kos_sleep_for(kos_ms(1));
        }
        return g_ep_timed_returned.load() != 0;
    }

    struct EpTimedSend
    {
        int32_t rc;
        uint32_t waited_us;
    };
    void ep_timed_worker(void*)
    {
        EpTimedSend r;
        kos_monotonic_t const t0 = kos_monotonic_now();
        r.rc = static_cast<int32_t>(
            kos_send(g_ep, EP_MSG, strlen(EP_MSG), after_us(EP_SEND_TIMEOUT_US)));
        r.waited_us = static_cast<uint32_t>(kos_between(t0, kos_monotonic_now()).ns / 1000ull);
        g_ep_timed_returned = 1;
        // untimed: parks until main's recv, long after
        (void)kos_send(g_ep, &r, sizeof(r), KOS_NEVER);
    }
    void t_endpoint_send_timeout()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&w));
        g_ep_timed_returned = 0;
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        w = kos::thread::create(ep_timed_worker, nullptr, "eptm", 12);
        TAP_CHECK(w.valid());
        TAP_CHECK(ep_timed_awaited());
        EpTimedSend r;
        memset(&r, 0, sizeof(r));
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, g_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        int32_t const n =
            kos_reply_recv(KOS_REPLY_NONE, &r, kos_call_lens_pack(0, sizeof(r)), &o);
        TAP_CHECK(n == static_cast<int32_t>(sizeof(r))); // the untimed report parked and landed
        TAP_CHECK(r.rc == -KOS_ETIMEDOUT);            // expired, and no bytes crossed
        // Both clock reads bracket the syscall, so this cannot pass on a deadline the
        // kernel fired immediately.
        TAP_CHECK(r.waited_us >= EP_SEND_TIMEOUT_US);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // --- A deadline's high word crosses the trap -----------------------------------------
    // The deadline's low 32 bits are 0 and its high 32 bits are not, seconds ahead: a trap that
    // drops its fifth argument word reads 0, a passed deadline, and the send or call answers
    // -KOS_ETIMEDOUT at once instead of parking. The peer runs below main on main's core, so it
    // reaches its receive only once main has parked. The call is kos_call_generic and the
    // payload above KOS_CALL_REG_BYTES: the register form carries no deadline.
    constexpr size_t DHW_LEN = KOS_CALL_REG_BYTES + 4;
    char const DHW_REPLY[] = "hi";
    Atomic<int32_t, Order::RELAXED> g_dhw_got{0};
    Atomic<int32_t, Order::RELAXED> g_dhw_replied{0};
    kos_monotonic_t dhw_far()
    {
        uint64_t const high = static_cast<uint64_t>(kos_monotonic_now().ns) >> 32;
        return kos_monotonic_t{static_cast<int64_t>((high + 2u) << 32)};
    }
    void dhw_peer(void*)
    {
        kos_sleep_for(kos_ms(1));
        char buf[DHW_LEN];
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, g_ep, 0, after_us(STALL_TOLERANT_US));
        int32_t const n =
            kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &o);
        g_dhw_got = n;
        if (n >= 0 and o.info.reply_to != KOS_REPLY_NONE)
        {
            g_dhw_replied = kos_reply(o.info.reply_to, DHW_REPLY, sizeof(DHW_REPLY));
        }
    }
    void t_send_call_deadline_high_word()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&w));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        char msg[DHW_LEN];
        memset(msg, 'w', sizeof(msg));
        int32_t const len = static_cast<int32_t>(sizeof(msg));

        g_dhw_got = -99;
        g_dhw_replied = -99;
        w = irq_spawn(dhw_peer, nullptr, "dhws", TAP_PRIO_AFTER);
        TAP_CHECK(w.valid());
        TAP_CHECK(kos_send(g_ep, msg, sizeof(msg), dhw_far()) == len);
        TAP_CHECK(thread_end(&w) == 0);
        TAP_CHECK(g_dhw_got.load() == len);

        g_dhw_got = -99;
        g_dhw_replied = -99;
        w = irq_spawn(dhw_peer, nullptr, "dhwc", TAP_PRIO_AFTER);
        TAP_CHECK(w.valid());
        int32_t const got = kos_call_generic(g_ep, msg, sizeof(msg), sizeof(msg), dhw_far());
        TAP_CHECK(got == static_cast<int32_t>(sizeof(DHW_REPLY))
                  and memcmp(msg, DHW_REPLY, sizeof(DHW_REPLY)) == 0);
        TAP_CHECK(thread_end(&w) == 0);
        TAP_CHECK(g_dhw_got.load() == len and g_dhw_replied.load() == 0);
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // The three timed-call arms share one deadline, and each waits for its caller's call to
    // return before it acts. Main keeps its WAIT cap for the whole of each, so recv_holders
    // stays 1 and no EPIPE can be mistaken for an expiry.
    constexpr uint32_t EP_CALL_TIMEOUT_US = 4000;
    // The reply-wait arm needs the OPPOSITE ordering: the server must pop the caller BEFORE
    // its deadline fires. A host that stalls main past it makes the arm vacuous.
    constexpr uint32_t EP_CALL_REPLY_TIMEOUT_US = 60000;
    // A deadline no arm here can reach: it is on a recv that pops an ALREADY-parked peer,
    // so it never arms, and it doubles as the witness that the kernel leaves the input word
    // alone.
    constexpr uint32_t EP_RECV_GENEROUS_US = 200000;

    // --- Timed call: the deadline expires while parked on send_waiters ------------------
    // The endpoint HAS a conventional server (main's warm-up recv seats ep->server) but
    // nobody is in recv when the call lands, so the caller parks as CALL_SEND_WAIT and the
    // unwind has a real D2 boost to revert rather than the null-server shortcut.
    void ep_call_pending_worker(void*)
    {
        char warm[1] = {0};
        // main's warm-up recv takes this and seats ep->server
        kos_send(g_ep, warm, sizeof(warm), KOS_NEVER);
        char buf[8] = {0};
        EpTimedSend r;
        kos_monotonic_t const t0 = kos_monotonic_now();
        r.rc = kos_call(g_ep, buf, 4, sizeof(buf), after_us(EP_CALL_TIMEOUT_US));
        r.waited_us = static_cast<uint32_t>(kos_between(t0, kos_monotonic_now()).ns / 1000ull);
        g_ep_timed_returned = 1;
        // untimed: parks until main's recv, long after
        (void)kos_send(g_ep, &r, sizeof(r), KOS_NEVER);
    }
    void t_call_timeout_pending()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&w));
        g_ep_timed_returned = 0;
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        w = kos::thread::create(ep_call_pending_worker, nullptr, "cltp", 12);
        TAP_CHECK(w.valid());
        char warm[1] = {0};
        struct kos_reply_recv_opts warm_o;
        kos_reply_recv_opts_init(&warm_o, g_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, warm, kos_call_lens_pack(0, sizeof(warm)),
                                 &warm_o)
                  == 1);
        TAP_CHECK(ep_timed_awaited());
        EpTimedSend r;
        memset(&r, 0, sizeof(r));
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, g_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        int32_t const n =
            kos_reply_recv(KOS_REPLY_NONE, &r, kos_call_lens_pack(0, sizeof(r)), &o);
        TAP_CHECK(n == static_cast<int32_t>(sizeof(r))); // the untimed report parked and landed
        TAP_CHECK(r.rc == -KOS_ETIMEDOUT);            // expired on send_waiters, never taken
        // Both clock reads bracket the syscall, so this cannot pass on a deadline the
        // kernel fired immediately.
        TAP_CHECK(r.waited_us >= EP_CALL_TIMEOUT_US);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // --- Timed call: the deadline expires in CALL_REPLY_WAIT, reached by the slow path ---
    // The caller parks on send_waiters first, and main's info-bearing recv then MIGRATES it
    // onto main's reply_waiters. That migration is a park-to-park move and not an unpark, so
    // the deadline armed once at the call must survive it; were the cancel back in
    // wq_pop_highest this caller would park forever and the arm would HANG. Staged on the
    // fast path every rc, duration and cap assertion still passes; only the caller's mark,
    // read by main before its recv, separates them.
    Atomic<int, Order::RELAXED> g_cltr_calling{0};
    kos_sem_t g_cltr_go = KOS_SEM_INIT(0);
    void ep_call_reply_worker(void*)
    {
        char buf[8] = {0};
        EpTimedSend r;
        kos_sem_post(&g_cltr_go);
        g_cltr_calling = 1;
        kos_monotonic_t const t0 = kos_monotonic_now();
        r.rc = kos_call(g_ep, buf, 4, sizeof(buf), after_us(EP_CALL_REPLY_TIMEOUT_US));
        r.waited_us = static_cast<uint32_t>(kos_between(t0, kos_monotonic_now()).ns / 1000ull);
        g_ep_timed_returned = 1;
        (void)kos_send(g_ep, &r, sizeof(r), KOS_NEVER);
    }
    void t_call_timeout_reply()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        g_ep_timed_returned = 0;
        g_cltr_calling = 0;
        kos_reply_t reply_to = KOS_REPLY_NONE;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w) and hold.cap(&g_ep));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(kos_sem_init(&g_cltr_go, 0) == 0);
        w = kos::thread::create(ep_call_reply_worker, nullptr, "cltr", TAP_PRIO_PARKS,
                                {.core_mask = TAP_PIN_CORE});
        TAP_CHECK(w.valid());
        TAP_CHECK(kos_sem_wait(&g_cltr_go, after_us(STALL_TOLERANT_US)) == 0);
        int const caller_first = g_cltr_calling.load();
        char req[8];
        // The caller is already queued. Check that writing receive metadata
        // preserves the input deadline.
        struct kos_reply_recv_opts opts;
        kos_monotonic_t const recv_until = after_us(EP_RECV_GENEROUS_US);
        kos_reply_recv_opts_init(&opts, g_ep, 0, recv_until);
        int32_t const got = kos_reply_recv(KOS_REPLY_NONE, req,
                                           kos_call_lens_pack(0, sizeof(req)),
                                           &opts); // slow-path pop + migration
        reply_to = opts.info.reply_to;
        TAP_CHECK(caller_first == 1);
        if (got == static_cast<int32_t>(sizeof(EpTimedSend)) and reply_to == KOS_REPLY_NONE)
        {
            // The report, not the request: the deadline fired on send_waiters first.
            EpTimedSend early;
            memcpy(&early, req, sizeof(early));
            TAP_CHECK(early.rc == -KOS_ETIMEDOUT);
            TAP_CHECK(early.waited_us >= EP_CALL_REPLY_TIMEOUT_US);
            TAP_SKIP_VACUOUS("the caller's %u us deadline fired before main's recv popped it",
                             static_cast<unsigned>(EP_CALL_REPLY_TIMEOUT_US));
            return;
        }
        TAP_CHECK(got == 4);
        TAP_CHECK(reply_to != KOS_REPLY_NONE); // kept unanswered until its caller is gone
        TAP_CHECK(opts.until.ns == recv_until.ns);
        TAP_CHECK(ep_timed_awaited());
        EpTimedSend r;
        memset(&r, 0, sizeof(r));
        struct kos_reply_recv_opts ro;
        kos_reply_recv_opts_init(&ro, g_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        int32_t const n =
            kos_reply_recv(KOS_REPLY_NONE, &r, kos_call_lens_pack(0, sizeof(r)), &ro);
        TAP_CHECK(n == static_cast<int32_t>(sizeof(r)));
        TAP_CHECK(r.rc == -KOS_ETIMEDOUT); // the deadline crossed the handoff and fired
        TAP_CHECK(r.waited_us >= EP_CALL_REPLY_TIMEOUT_US);
        TAP_CHECK(kos_reply(reply_to, req, 1) == -KOS_ESRCH);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // --- Reply to a caller that already timed out: -KOS_ESRCH ----------------------------
    // Staged on the FAST path (main is already parked in recv when the call lands), which
    // is the other half of the CALL_REPLY_WAIT unwind: there the deadline is armed straight
    // onto the reply park. The caller reads main's mark before its call, so a slow-path
    // staging fails on the mark instead of duplicating the reply-wait arm.
    Atomic<int, Order::RELAXED> g_rpst_main_receiving{0};
    Atomic<int, Order::RELAXED> g_rpst_caller_saw{-1};
    Atomic<int, Order::RELAXED> g_rpst_main_got{0};
    void ep_reply_stale_worker(void*)
    {
        char buf[8] = {0};
        EpTimedSend r;
        g_rpst_caller_saw = g_rpst_main_receiving.load();
        kos_monotonic_t const t0 = kos_monotonic_now();
        while (true)
        {
            r.rc = kos_call(g_ep, buf, 4, sizeof(buf), after_us(EP_CALL_TIMEOUT_US));
            // A deadline past at entry takes nothing; main outranks this thread, so it marks
            // any receipt before the call returns here.
            if (r.rc != -KOS_ETIMEDOUT or g_rpst_main_got.load() != 0)
            {
                break;
            }
        }
        r.waited_us = static_cast<uint32_t>(kos_between(t0, kos_monotonic_now()).ns / 1000ull);
        g_ep_timed_returned = 1;
        (void)kos_send(g_ep, &r, sizeof(r), KOS_NEVER);
    }
    void t_reply_stale_caller()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        g_ep_timed_returned = 0;
        g_rpst_main_receiving = 0;
        g_rpst_caller_saw = -1;
        g_rpst_main_got = 0;
        kos_reply_t reply_to = KOS_REPLY_NONE;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w) and hold.cap(&g_ep));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        w = kos::thread::create(ep_reply_stale_worker, nullptr, "rpst", TAP_PRIO_AFTER,
                                {.core_mask = TAP_PIN_CORE});
        TAP_CHECK(w.valid());
        char req[8];
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, after_us(STALL_TOLERANT_US));
        g_rpst_main_receiving = 1;
        int32_t const got =
            kos_reply_recv(KOS_REPLY_NONE, req, kos_call_lens_pack(0, sizeof(req)), &opts);
        g_rpst_main_got = 1;
        reply_to = opts.info.reply_to;
        TAP_CHECK(g_rpst_caller_saw.load() == 1);
        TAP_CHECK(got == 4 and reply_to != KOS_REPLY_NONE);
        TAP_CHECK(ep_timed_awaited());
        char rep[4] = {0};
        // The caller the address names left its reply wait, so the reply has nowhere to land.
        TAP_CHECK(kos_reply(reply_to, rep, sizeof(rep)) == -KOS_ESRCH);
        EpTimedSend r;
        memset(&r, 0, sizeof(r));
        struct kos_reply_recv_opts opts2;
        kos_reply_recv_opts_init(&opts2, g_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, &r, kos_call_lens_pack(0, sizeof(r)), &opts2);
        TAP_CHECK(n == static_cast<int32_t>(sizeof(r)));
        TAP_CHECK(r.rc == -KOS_ETIMEDOUT); // expired on the reply park, not on send_waiters
        TAP_CHECK(r.waited_us >= EP_CALL_TIMEOUT_US);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // --- A kept address reaches no later call of the same thread --------------------------
    // The kept call timed out, its caller makes SR_LATER more, and the last is kept too: the first
    // address must not answer it. SR_LATER is where a counter of 8 bits comes round.
    char const SR_GOOD[] = "OK!!";
    char const SR_BAD[] = "BAD!";
    constexpr int SR_LATER = 1 << 8;
    // Main's mark before its first receive, and what the caller read of it before calling.
    Atomic<int, Order::RELAXED> g_sr_main_receiving{0};
    Atomic<int, Order::RELAXED> g_sr_caller_saw{-1};
    Atomic<int, Order::RELAXED> g_sr_main_got{0};

    // One call that times out once main took it: 'T'.
    void sr_timed_out_call()
    {
        char buf[8] = {0};
        g_sr_caller_saw = g_sr_main_receiving.load();
        int32_t rc = 0;
        while (true)
        {
            rc = kos_call(g_ep, buf, 4, sizeof(buf), after_us(EP_CALL_TIMEOUT_US));
            // A deadline past at entry takes nothing; main outranks this thread, so it marks
            // any receipt before the call returns here.
            if (rc != -KOS_ETIMEDOUT or g_sr_main_got.load() != 0)
            {
                break;
            }
        }
        if (rc == -KOS_ETIMEDOUT)
        {
            log_put('T');
        }
    }
    // `calls` calls, each answered with its own bytes: 'K', else 'X'.
    void sr_answered_calls(int calls)
    {
        char c = 'K';
        for (int k = 0; k < calls; k++)
        {
            char buf[8] = {0};
            int32_t const rc =
                kos_call(g_ep, buf, 4, sizeof(buf), after_us(STALL_TOLERANT_US));
            if (rc != 4 or memcmp(buf, SR_GOOD, 4) != 0)
            {
                c = 'X';
            }
        }
        log_put(c);
    }
    void sr_caller(void*)
    {
        sr_timed_out_call();
        sr_answered_calls(SR_LATER);
    }
    void sr_first_occupant(void*)
    {
        sr_timed_out_call();
    }
    void sr_second_occupant(void*)
    {
        sr_answered_calls(1);
    }
    // Main's receive of one call: its address, or KOS_REPLY_NONE.
    kos_reply_t sr_take()
    {
        char req[8];
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, after_us(STALL_TOLERANT_US));
        g_sr_main_receiving = 1;
        int32_t const got =
            kos_reply_recv(KOS_REPLY_NONE, req, kos_call_lens_pack(0, sizeof(req)), &opts);
        g_sr_main_got = 1;
        if (got != 4)
        {
            return KOS_REPLY_NONE;
        }
        return opts.info.reply_to;
    }
    void sr_reset()
    {
        log_reset();
        g_sr_main_receiving = 0;
        g_sr_caller_saw = -1;
        g_sr_main_got = 0;
    }
    void t_reply_abandoned()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        sr_reset();
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        cl = irq_spawn(sr_caller, nullptr, "srC", TAP_PRIO_AFTER);
        TAP_CHECK(cl.valid());
        kos_reply_t const abandoned = sr_take();
        TAP_CHECK(g_sr_caller_saw.load() == 1);
        TAP_CHECK(abandoned != KOS_REPLY_NONE);
        for (int k = 1; k < SR_LATER; k++)
        {
            kos_reply_t const next = sr_take();
            TAP_CHECK(next != KOS_REPLY_NONE);
            TAP_CHECK(kos_reply(next, SR_GOOD, 4) == 0);
        }
        kos_reply_t const live = sr_take();
        TAP_CHECK(live != KOS_REPLY_NONE);
        TAP_CHECK(kos_reply(abandoned, SR_BAD, 4) == -KOS_ESRCH);
        TAP_CHECK(kos_reply(live, SR_GOOD, 4) == 0);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(log_eq("TK")); // timed out, then every call answered with its own bytes
    }

    // --- A kept address does not reach the thread that takes its caller's slot ------------
    // Both occupants make as many calls to one server, so only a count that outlives the slot's
    // occupant tells the two addresses apart.
    void t_reply_slot_reuse()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        sr_reset();
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        cl = irq_spawn(sr_first_occupant, nullptr, "srA", TAP_PRIO_AFTER);
        TAP_CHECK(cl.valid());
        uint32_t const slot = cl.id() & 0xFFFFu;
        kos_reply_t const kept = sr_take();
        TAP_CHECK(g_sr_caller_saw.load() == 1);
        TAP_CHECK(kept != KOS_REPLY_NONE);
        TAP_CHECK(thread_end(&cl) == 0);
        cl = irq_spawn(sr_second_occupant, nullptr, "srB", TAP_PRIO_AFTER);
        TAP_CHECK(cl.valid());
        TAP_CHECK((cl.id() & 0xFFFFu) == slot); // the slot that exited last is taken first
        kos_reply_t const live = sr_take();
        TAP_CHECK(live != KOS_REPLY_NONE);
        TAP_CHECK(kos_reply(kept, SR_BAD, 4) == -KOS_ESRCH);
        TAP_CHECK(kos_reply(live, SR_GOOD, 4) == 0);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(log_eq("TK"));
    }

    // --- A server keeps several calls and answers them in its own order --------------------
    constexpr int KEPT_CALLS = 3;
    // Sends its number, and expects it back with '!' behind it. Logs the number, 'P' for
    // -KOS_EPIPE, or 'X'.
    void kept_caller(void* arg)
    {
        char const me = static_cast<char>('0' + reinterpret_cast<uintptr_t>(arg));
        char buf[4] = {me};
        int32_t const rc = kos_call(g_ep, buf, 1, sizeof(buf), after_us(STALL_TOLERANT_US));
        char c = 'X';
        if (rc == 2 and buf[0] == me and buf[1] == '!')
        {
            c = me;
        }
        if (rc == -KOS_EPIPE)
        {
            c = 'P';
        }
        log_put(c);
    }
    void t_reply_any_order()
    {
        TAP_ASK(.workers = 3, .endpoints = 1);
        log_reset();
        kos::thread::Handle cl[KEPT_CALLS];
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        for (uintptr_t i = 0; i < KEPT_CALLS; i++)
        {
            TAP_HOLD(hold.thread(&cl[i]));
            cl[i] = kos::thread::create(kept_caller, reinterpret_cast<void*>(i), "kept", 12);
            TAP_CHECK(cl[i].valid());
        }
        kos_reply_t kept[KEPT_CALLS];
        char from[KEPT_CALLS];
        for (int i = 0; i < KEPT_CALLS; i++)
        {
            struct kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, g_ep, 0, after_us(STALL_TOLERANT_US));
            TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, &from[i], kos_call_lens_pack(0, 1), &opts)
                      == 1);
            kept[i] = opts.info.reply_to;
            TAP_CHECK(kept[i] != KOS_REPLY_NONE);
        }
        // Numbers that name none of the three answer no one.
        TAP_CHECK(kos_reply(~KOS_REPLY_NONE, "?", 1) == -KOS_ESRCH);
        TAP_CHECK(kos_reply(kept[0] + (1ull << 63), "?", 1) == -KOS_ESRCH);
        int const order[KEPT_CALLS] = {1, 2, 0};
        for (int const i : order)
        {
            char const answer[2] = {from[i], '!'};
            TAP_CHECK(kos_reply(kept[i], answer, sizeof(answer)) == 0);
            TAP_CHECK(kos_reply(kept[i], answer, sizeof(answer)) == -KOS_ESRCH);
        }
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(count('0') == 1 and count('1') == 1 and count('2') == 1);
    }

    // --- The fused reply carries both words of an address -----------------------------------
    // It does not report a reply that reached nobody, so the caller still waiting is the witness.
    void t_reply_recv_whole_address()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        log_reset();
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        cl = kos::thread::create(kept_caller, nullptr, "kept", 12);
        TAP_CHECK(cl.valid());
        char msg[2] = {};
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, after_us(STALL_TOLERANT_US));
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0, 1), &opts) == 1);
        kos_reply_t const kept = opts.info.reply_to;
        TAP_CHECK(kept != KOS_REPLY_NONE);
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_POLL);
        TAP_CHECK(kos_reply_recv(kept + (1ull << 32), msg, kos_call_lens_pack(1, 1), &opts)
                  == -KOS_EAGAIN);
        msg[1] = '!';
        TAP_CHECK(kos_reply(kept, msg, sizeof(msg)) == 0);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(log_eq("0"));
    }

    // --- A server that ends wakes every caller it kept --------------------------------------
    constexpr int KEPT_AT_DEATH = 2;
    void kept_dying_server(void*)
    {
        for (int i = 0; i < KEPT_AT_DEATH; i++)
        {
            char b[4];
            struct kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, g_ep, 0, after_us(STALL_TOLERANT_US));
            (void)kos_reply_recv(KOS_REPLY_NONE, b, kos_call_lens_pack(0, sizeof(b)), &opts);
        }
        log_put('d');
    }
    void t_reply_server_death()
    {
        TAP_ASK(.workers = 3, .endpoints = 1);
        log_reset();
        kos::thread::Handle sv;
        kos::thread::Handle cl[KEPT_AT_DEATH];
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = kos::thread::create(kept_dying_server, nullptr, "kdS", 8);
        TAP_CHECK(sv.valid());
        for (uintptr_t i = 0; i < KEPT_AT_DEATH; i++)
        {
            TAP_HOLD(hold.thread(&cl[i]));
            cl[i] = kos::thread::create(kept_caller, reinterpret_cast<void*>(i), "kept", 12);
            TAP_CHECK(cl[i].valid());
        }
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(count('d') == 1);
        TAP_CHECK(count('P') == KEPT_AT_DEATH);
    }

    // --- Any thread of the task answers a call one of them received ---------------------------
    // Every thread is pinned to one core, so a rank orders them: the receiver parks behind the
    // address it hands over, main answers, and the loan its caller made goes back at that moment.
    constexpr uint8_t SIB_RECEIVER = 5;
    constexpr uint8_t SIB_MEDIUM = 8; // between the receiver's own priority and the lent one
    constexpr uint8_t SIB_CALLER = 12;
    constexpr uint8_t SIB_ANSWERER = 14;
    kos_sem_t g_sib_go = KOS_SEM_INIT(0);
    kos_sem_t g_sib_medium_go = KOS_SEM_INIT(0);
    kos_reply_t g_sib_first = KOS_REPLY_NONE;  // the receiver's call, main's to answer
    kos_reply_t g_sib_second = KOS_REPLY_NONE; // main's, the receiver's to answer
    Atomic<int32_t, Order::RELAXED> g_sib_rc{-99};
    // Keeps one call for main, waits for main's turn to be over, then answers `g_sib_second`.
    void sib_receiver(void*)
    {
        char req[4];
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, after_us(STALL_TOLERANT_US));
        if (kos_reply_recv(KOS_REPLY_NONE, req, kos_call_lens_pack(0, sizeof(req)), &opts) > 0)
        {
            g_sib_first = opts.info.reply_to;
        }
        (void)kos_sem_wait(&g_sib_go, after_us(STALL_TOLERANT_US));
        log_put('r');
        g_sib_rc = kos_reply(g_sib_second, SR_GOOD, 4);
    }
    void sib_ending_receiver(void*)
    {
        char req[4];
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, after_us(STALL_TOLERANT_US));
        if (kos_reply_recv(KOS_REPLY_NONE, req, kos_call_lens_pack(0, sizeof(req)), &opts) > 0)
        {
            g_sib_first = opts.info.reply_to;
        }
    }
    void sib_medium(void*)
    {
        (void)kos_sem_wait(&g_sib_medium_go, after_us(STALL_TOLERANT_US));
        log_put('m');
    }
    void sib_caller(void*)
    {
        sr_answered_calls(1);
    }
    bool sib_reset()
    {
        log_reset();
        g_sib_first = KOS_REPLY_NONE;
        g_sib_second = KOS_REPLY_NONE;
        g_sib_rc = -99;
        return kos_sem_init(&g_sib_go, 0) == 0 and kos_sem_init(&g_sib_medium_go, 0) == 0;
    }
    void t_reply_by_sibling()
    {
        TAP_ASK(.workers = 3, .endpoints = 1);
        kos::thread::Handle sv;
        kos::thread::Handle md;
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&md) and hold.thread(&cl));
        TAP_CHECK(sib_reset());
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = irq_spawn(sib_receiver, nullptr, "rsR", SIB_RECEIVER);
        md = irq_spawn(sib_medium, nullptr, "rsM", SIB_MEDIUM);
        cl = irq_spawn(sib_caller, nullptr, "rsC", SIB_CALLER);
        TAP_CHECK(sv.valid() and md.valid() and cl.valid());
        // Each ran until it parked, main being the lowest of them.
        TAP_CHECK(g_sib_first != KOS_REPLY_NONE);
        g_sib_second = g_sib_first;
        TAP_CHECK(main_above(SIB_ANSWERER));
        int const answered = kos_reply(g_sib_first, SR_GOOD, 4);
        int const again = kos_reply(g_sib_first, SR_BAD, 4);
        (void)kos_sem_post(&g_sib_go);
        (void)kos_sem_post(&g_sib_medium_go);
        TAP_CHECK(main_back());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(answered == 0);
        TAP_CHECK(again == -KOS_ESRCH);
        TAP_CHECK(g_sib_rc.load() == -KOS_ESRCH); // the receiver, after its sibling
        TAP_CHECK(log_eq("Kmr"));                // the receiver no longer lent its caller's rank
    }

    // Main answers the receiver's call and takes the next in one kernel entry, and the receiver
    // answers main's.
    void t_reply_recv_by_sibling()
    {
        TAP_ASK(.workers = 3, .endpoints = 1);
        kos::thread::Handle sv;
        kos::thread::Handle cl[2];
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl[0])
                 and hold.thread(&cl[1]));
        TAP_CHECK(sib_reset());
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = irq_spawn(sib_receiver, nullptr, "rrR", SIB_RECEIVER);
        cl[0] = irq_spawn(sib_caller, nullptr, "rrC", SIB_CALLER);
        cl[1] = irq_spawn(sib_caller, nullptr, "rrD", SIB_CALLER);
        TAP_CHECK(sv.valid() and cl[0].valid() and cl[1].valid());
        TAP_CHECK(g_sib_first != KOS_REPLY_NONE);
        char msg[8];
        memcpy(msg, SR_GOOD, 4);
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, after_us(STALL_TOLERANT_US));
        TAP_CHECK(kos_reply_recv(g_sib_first, msg, kos_call_lens_pack(4, sizeof(msg)), &opts) == 4);
        g_sib_second = opts.info.reply_to;
        TAP_CHECK(g_sib_second != KOS_REPLY_NONE and g_sib_second != g_sib_first);
        TAP_CHECK(kos_sem_post(&g_sib_go) >= 0);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(g_sib_rc.load() == 0);
        TAP_CHECK(count('K') == 2 and count('X') == 0 and count('r') == 1);
    }

    // The thread that received a call ends: its caller is told, whoever kept the address.
    void t_reply_receiver_ends()
    {
        TAP_ASK(.workers = 2, .endpoints = 1);
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl));
        TAP_CHECK(sib_reset());
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = irq_spawn(sib_ending_receiver, nullptr, "reR", SIB_RECEIVER);
        cl = irq_spawn(kept_caller, nullptr, "reC", SIB_CALLER);
        TAP_CHECK(sv.valid() and cl.valid());
        TAP_CHECK(thread_end(&sv) == 0);
        TAP_CHECK(g_sib_first != KOS_REPLY_NONE);
        TAP_CHECK(kos_reply(g_sib_first, SR_BAD, 4) == -KOS_ESRCH);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(log_eq("P"));
    }

    // A thread of another task holds the number and answers nobody with it.
#if KICKOS_SELFTEST_PEER
    // kos_reply's answer, its exit status.
    int reply_stranger(char const* low, char const* high)
    {
        kos_reply_t const to = kos_u64_join(static_cast<uint32_t>(peer_word(low)),
                                            static_cast<uint32_t>(peer_word(high)));
        return kos_reply(to, "BAD!", 4);
    }
#endif
    void t_reply_other_task()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .endpoints = 1);
        log_reset();
        kos_task_t t = KOS_TASK_NONE;
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.task(&t) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        cl = kos::thread::create(sib_caller, nullptr, "roC", SIB_CALLER);
        TAP_CHECK(cl.valid());
        kos_reply_t const kept = sr_take();
        TAP_CHECK(kept != KOS_REPLY_NONE);
        PeerHex const low = peer_hex(static_cast<uint32_t>(kept));
        PeerHex const high = peer_hex(static_cast<uint32_t>(kept >> 32));
        TAP_CHECK(PeerRun("rpother", low.s, high.s).start(&t) == 0);
        TAP_CHECK(peer_dead_status(t) == -KOS_ESRCH);
        TAP_CHECK(kos_reply(kept, SR_GOOD, 4) == 0);
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(log_eq("K"));
    }

    // --- Timed recv: the deadline expires with nobody sending ---------------------------
    // Runs in main with NO worker: nothing arrives, so the deadline alone is what expires
    // and no cross-domain copy is involved. Both lengths are past KOS_EP_MSG_MAX: a length
    // refused rather than clamped turns the expiry into EINVAL.
    void t_recv_timeout()
    {
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        // KOS_EP_MSG_MAX bytes, so buffer validation does not hide the clamp.
        char buf[KOS_EP_MSG_MAX];
        memset(buf, 0, sizeof(buf));
        struct kos_reply_recv_opts opts;
        kos_monotonic_t const recv_until = after_us(EP_CALL_TIMEOUT_US);
        kos_reply_recv_opts_init(&opts, g_ep, 0, recv_until);
        opts.notify = 0u; // no accepted IRQs; output must stay zero
        uintptr_t const over = kos_call_lens_pack(2 * KOS_EP_MSG_MAX, 2 * KOS_EP_MSG_MAX);
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, buf, over, &opts);
        kos_monotonic_t const ended = kos_monotonic_now();
        TAP_CHECK(n == -KOS_ETIMEDOUT); // expired, and no bytes arrived
        TAP_CHECK(ended.ns >= recv_until.ns);
        TAP_CHECK(opts.until.ns == recv_until.ns); // an input, never written back
        // With no accepted IRQs, notify must remain zero.
        TAP_CHECK(opts.notify == 0u);
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    // --- Malformed arguments to the timed forms -----------------------------------------
    // Every refusal here is decided before anything parks or copies. The EFAULT half needs a
    // pointer the caller does not own, which a privileged
    // caller can never present: it lives in t_endpoint_bound.
    void t_timed_arg_refusals()
    {
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        char buf[8];
        uintptr_t const lens = kos_call_lens_pack(0, sizeof(buf));
        // Missing opts is the reply alone, which receives nothing: here to no call.
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, buf, lens, nullptr) == -KOS_ESRCH);
        // Misaligned opts must return EINVAL before any privileged word access.
        alignas(alignof(struct kos_reply_recv_opts))
            unsigned char raw[sizeof(struct kos_reply_recv_opts) + alignof(uint32_t)];
        memset(raw, 0, sizeof(raw));
        struct kos_reply_recv_opts* const skewed =
            reinterpret_cast<struct kos_reply_recv_opts*>(raw + 1);
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, buf, lens, skewed) == -KOS_EINVAL);
        // An undefined flag bit is refused and never masked: the field is an INPUT in a
        // struct callers declare, so a word nobody set must not read as a posture nobody
        // asked for. Refused before the park, so nothing here can block.
        struct kos_reply_recv_opts bad;
        kos_reply_recv_opts_init(&bad, g_ep, KOS_RECV_NO_INFO | 0x2u, after_us(EP_CALL_TIMEOUT_US));
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, buf, lens, &bad) == -KOS_EINVAL);
        bad.flags = 0xFFFFFFFFu;
        TAP_CHECK(kos_reply_recv(KOS_REPLY_NONE, buf, lens, &bad) == -KOS_EINVAL);
        // The timed call packs both lengths into one argument word and SATURATES rather than
        // masking. A masked 512 would arrive as 0 and become a silent zero-length call; the
        // saturated value is still above KOS_EP_MSG_MAX, so the oversize refusal survives it.
        TAP_CHECK(kos_call(g_ep, buf, KOS_EP_MSG_MAX + 1, sizeof(buf),
                                 after_us(EP_CALL_TIMEOUT_US))
                  == -KOS_EINVAL);
        TAP_CHECK(kos_call(g_ep, buf, 512, sizeof(buf), after_us(EP_CALL_TIMEOUT_US))
                  == -KOS_EINVAL);
        TAP_CHECK(hold.close(&g_ep) == 0);
    }

    uint64_t g_call_unit = 1000000ull;

    // --- Timed call: the expiry unwind reverts the D2 boost ------------------------------
    // The only arm that can tell whether endpoint_wait_timeout still calls set_prio on the
    // WAIT_EP_SEND branch: a lost boost changes no return code anywhere else. Staging, in
    // units of mtx_time_unit(): the server takes main's plain send first, seating it as the
    // endpoint's conventional server, then busy-spins so the caller must park on
    // send_waiters. The caller (high) wakes mid-spin and calls with a deadline, the spoiler
    // (medium) after that, held off only by the boost. 'u' before 'm' is the boost holding.
    // Three spans decide whether this arm has a subject at all: the call must land inside
    // the first spin (that is what parks it and seats the boost), the spoiler must fall due
    // before that spin ends, and the deadline must expire inside the second spin (that is
    // where a revert is visible), which lasts until the spoiler has run. A spoiler due before
    // the call is still a subject: its sleep is armed after the caller's and ends later, so the
    // caller always runs and parks first. The third is read from the log: stamps tie on a
    // coarse clock.
    Window g_ctr_spin1;
    Atomic<uint32_t, Order::RELAXED> g_ctr_call_at{0};
    Atomic<uint32_t, Order::RELAXED> g_ctr_spoiler_due{0};
    // Set by the spoiler once it has run. The second span lasts until then rather than for a
    // fixed time: the revert is taken when the deadline's interrupt is, which a loaded host can
    // deliver after any fixed span. CTR_GIVE_UP_NS only turns a revert that never comes, the
    // defect, into a failure instead of a hang.
    Atomic<uint32_t, Order::RELAXED> g_ctr_spoiler_ran{0};
    constexpr uint64_t CTR_GIVE_UP_NS = 5000000000ull;
    void ctr_server(void*)
    {
        char buf[16];
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, KOS_RECV_NO_INFO, KOS_NEVER);
        kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts); // takes main's plain send; ep->server = us
        log_put('a');
        window_open(g_ctr_spin1);
        mtx_spin(g_call_unit * 6);  // the caller wakes and D2-boosts us inside this
        window_close(g_ctr_spin1);
        log_put('u');
        uint64_t const spin2_from = kos_monotonic_now().ns;
        while (g_ctr_spoiler_ran.load() == 0u
               and kos_monotonic_now().ns - spin2_from < CTR_GIVE_UP_NS)
        {
        }
        log_put('z');
    }
    void ctr_caller(void*)
    {
        char buf[8] = {0};
        // wake mid-spin: the server is not in recv, so we park
        kos_sleep_for(kos_ns(g_call_unit * 2));
        kos_monotonic_t const deadline = kos_after(kos_monotonic_now(), kos_ns(g_call_unit * 8ull));
        g_ctr_call_at = stamp_now();
        int32_t const rc = kos_call(g_ep, buf, 4, sizeof(buf), deadline);
        char c = 'X';
        if (rc == -KOS_ETIMEDOUT)
        {
            c = 'c';
        }
        log_put(c);
    }
    void ctr_spoiler(void*) // medium prio
    {
        g_ctr_spoiler_due = stamp_due(g_call_unit * 4);
        // ready while the server is boosted, so it must wait
        kos_sleep_for(kos_ns(g_call_unit * 4));
        log_put('m');
        g_ctr_spoiler_ran = 1;
    }
    void t_call_timeout_revert()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 3, .endpoints = 1);
        log_reset();
        g_call_unit = mtx_time_unit();
        window_reset(g_ctr_spin1);
        g_ctr_call_at = 0;
        g_ctr_spoiler_due = 0;
        g_ctr_spoiler_ran = 0;
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        kos::thread::Handle sp;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl) and hold.thread(&sp));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = kos::thread::create(ctr_server, nullptr, "ctrS", 8);
        cl = kos::thread::create(ctr_caller, nullptr, "ctrC", 20);
        sp = kos::thread::create(ctr_spoiler, nullptr, "ctrM", 12);
        TAP_CHECK(sv.valid() and cl.valid() and sp.valid());
        char warm[4] = {0};
        TAP_CHECK(kos_send(g_ep, warm, 4, after_us(STALL_TOLERANT_US)) == 4);
        TAP_CHECK(hold.joined());
        TAP_CHECK(count('a') == 1 and count('u') == 1);
        uint32_t const ctr_call_at = g_ctr_call_at;
        uint32_t const ctr_spoiler_due = g_ctr_spoiler_due;
        if (not window_held(g_ctr_spin1, ctr_call_at))
        {
            skip_window_lost("the timed call landing inside the server's first spin, which is "
                             "what parks it on send_waiters and seats the D2 boost",
                             g_ctr_spin1, ctr_call_at);
            return;
        }
        if (nth('c', 1) < nth('u', 1))
        {
            TAP_SKIP_VACUOUS("the call expired inside the server's first spin, before the "
                             "second, which is the only place the revert is observable");
            return;
        }
        if (not window_reached(g_ctr_spin1, ctr_spoiler_due))
        {
            skip_window_lost("the spoiler falling due before the server's boosted first spin "
                             "ends, which is what the boost has to hold off",
                             g_ctr_spin1, ctr_spoiler_due);
            return;
        }
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(count('c') == 1 and count('X') == 0); // the call expired, it did not bounce
        TAP_CHECK(count('m') == 1 and count('z') == 1);
        TAP_CHECK(nth('u', 1) < nth('m', 1)); // BOOST held while the caller was parked
        TAP_CHECK(nth('m', 1) < nth('z', 1)); // REVERT: the unwind put the server back at base
    }

    // An info-less receive rejects a high-priority call with ENOSYS and removes
    // its donation. Check u before m while boosted, then m before z after rejection.
    // Stage both plain sends through the filler so the second receive sees only
    // the call, rejects it, and parks. main must not add another sender.
    Atomic<int32_t, Order::RELAXED> g_ci_rc{-99};
    kos_sem_t g_ci_bounced = KOS_SEM_INIT(0); // caller -> filler: the call has bounced
    void ci_server(void*)
    {
        char buf[16];
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, KOS_RECV_NO_INFO, KOS_NEVER);
        // Receive the filler's first send and register this server.
        kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        log_put('a');
        // Only now is the caller released: the D2 boost is conditional on ep->server, which
        // recv#1 above is what seats, so a caller that ran first would boost nothing.
        kos_sem_post(&g_gate);
        mtx_spin(g_call_unit * 4);              // the caller D2-boosted us inside this
        log_put('u');
        struct kos_reply_recv_opts opts2;
        kos_reply_recv_opts_init(&opts2, g_ep, KOS_RECV_NO_INFO, KOS_NEVER);
        // Reject the queued call, remove its donation, then park.
        kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts2);
        log_put('z');                          // reached at base prio: spoiler ran first IFF we reverted
    }
    void ci_caller(void*)
    {
        char buf[8] = {0};
        kos_sem_wait(&g_gate, KOS_NEVER); // the server is seated
        kos_sem_post(&g_gate);
        g_ci_rc = kos_call(g_ep, buf, 4, sizeof(buf), KOS_NEVER);
        log_put('c');
        // The reject and the park are one masked window, so the bounce returning here is
        // the proof recv#2 is already on recv_waiters.
        kos_sem_post(&g_ci_bounced);
    }
    void ci_spoiler(void*) // medium prio
    {
        kos_sem_wait(&g_gate, KOS_NEVER);
        log_put('m');
    }
    void ci_filler(void*)
    {
        char b[4] = {0};
        kos_send(g_ep, b, 4, KOS_NEVER);   // the only sender recv#1 can see
        kos_sem_wait(&g_ci_bounced, KOS_NEVER);
        kos_send(g_ep, b, 4, KOS_NEVER);   // wakes the parked recv#2
    }
    void t_call_infoless_revert()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 4, .endpoints = 1);
        log_reset();
        g_call_unit = mtx_time_unit();
        g_ci_rc = -99;
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        kos::thread::Handle sp;
        kos::thread::Handle fl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl) and hold.thread(&sp)
                 and hold.thread(&fl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(kos_sem_init(&g_gate, 0) == 0);
        // Its own semaphore, not a third post on g_gate: a shared gate hands the caller's
        // pre-call post to the filler.
        TAP_CHECK(kos_sem_init(&g_ci_bounced, 0) == 0);
        sv = kos::thread::create(ci_server, nullptr, "ciS", 8);
        cl = kos::thread::create(ci_caller, nullptr, "ciC", 20);
        sp = kos::thread::create(ci_spoiler, nullptr, "ciM", 12);
        // Above the spoiler: its second send is what wakes the parked server, and that wake
        // must land while the spoiler is still only ready. Below the spoiler, 'm' is logged
        // before the server is woken at all and the revert check below passes either way.
        fl = kos::thread::create(ci_filler, nullptr, "ciF", 14);
        TAP_CHECK(sv.valid() and cl.valid() and sp.valid() and fl.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        int32_t const ci_rc = g_ci_rc;
        TAP_CHECK(ci_rc == -KOS_ENOTSUP); // the call bounced off the info-less receiver
        TAP_CHECK(count('a') == 1 and count('u') == 1 and count('m') == 1 and count('z') == 1);
        TAP_CHECK(nth('u', 1) < nth('m', 1)); // BOOST held: boosted server outran the spoiler's wake
        TAP_CHECK(nth('m', 1) < nth('z', 1)); // REVERT: server back at base, spoiler ran before it resumed
    }

    // An echo server: records the request it receives and replies "pong!".
    Atomic<int32_t, Order::RELAXED> g_echo_reqn{-99}; // request bytes the server observed
    char g_echo_reqbuf[8];           // request content the server observed
    void echo_server(void*)          // caps: E(WAIT)@0
    {
        char buf[16];
        struct kos_recv_info info = {};
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_NEVER);
        int32_t n = kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        info = opts.info;
        g_echo_reqn = n;
        if (n > 0)
        {
            size_t k = static_cast<size_t>(n);
            if (k > sizeof(g_echo_reqbuf)) { k = sizeof(g_echo_reqbuf); }
            memcpy(g_echo_reqbuf, buf, k);
        }
        if (info.reply_to != KOS_REPLY_NONE)
        {
            char rpl[8];
            memcpy(rpl, "pong!", 5); // reply from the server's OWN stack (unpriv-readable)
            kos_reply(info.reply_to, rpl, 5);
        }
        kos_sem_post(&g_done);
    }
    // Two transactions through reply-receive: first receive only, then send
    // the first reply while receiving the second request.
    Atomic<int32_t, Order::RELAXED> g_frr_served{-99}; // requests the fused loop served
    Atomic<int32_t, Order::RELAXED> g_frr_ok{-99};     // round trips the caller got right
    void frr_server(void*)
    {
        char buf[16];
        struct kos_reply_recv_opts opts;
        memset(&opts, 0, sizeof(opts));
        opts.ep = g_ep;
        opts.until = KOS_NEVER;
        kos_reply_t reply_to = KOS_REPLY_NONE;
        int served = 0;
        while (served < 2)
        {
            int32_t const n =
                kos_reply_recv(reply_to, buf, kos_call_lens_pack(5, sizeof(buf)), &opts);
            reply_to = KOS_REPLY_NONE;
            if (n != 4 or memcmp(buf, "ping", 4) != 0)
            {
                break;
            }
            served++;
            memcpy(buf, "pong!", 5);
            reply_to = opts.info.reply_to;
            if (reply_to == KOS_REPLY_NONE)
            {
                break;
            }
        }
        // Send the final reply without receiving again.
        if (reply_to != KOS_REPLY_NONE)
        {
            kos_reply(reply_to, buf, 5);
        }
        g_frr_served = served;
    }
    void frr_caller(void*)
    {
        char buf[16];
        int32_t ok = 0;
        for (int i = 0; i < 2; i++)
        {
            memcpy(buf, "ping", 4);
            int32_t const rc = kos_call(g_ep, buf, 4, sizeof(buf), KOS_NEVER);
            if (rc == 5 and memcmp(buf, "pong!", 5) == 0)
            {
                ok++;
            }
        }
        g_frr_ok = ok;
    }
    // A receive error must still complete the reply's deferred wake. Pin the
    // higher-priority caller and server to one core so the caller must run
    // before the server continues.
    Atomic<int32_t, Order::RELAXED> g_frb_rc{-99};
    Atomic<uint32_t, Order::RELAXED> g_frb_caller_ran{0};  // written by the caller only
    Atomic<uint32_t, Order::RELAXED> g_frb_server_saw{9u}; // what the server read after its refusal
    void frb_server(void*)
    {
        char buf[16];
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_NEVER);
        int32_t const got =
            kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        if (got < 0 or opts.info.reply_to == KOS_REPLY_NONE)
        {
            g_frb_rc = -1;
            return;
        }
        kos_reply_t const reply = opts.info.reply_to;
        // An invalid endpoint fails the receive after the reply has woken its caller.
        kos_reply_recv_opts_init(&opts, 0x7fffu, 0, KOS_NEVER);
        memcpy(buf, "pong!", 5);
        g_frb_rc = kos_reply_recv(reply, buf, kos_call_lens_pack(5, sizeof(buf)), &opts);
        g_frb_server_saw = g_frb_caller_ran.load();
    }
    void frb_caller(void*)
    {
        char buf[16];
        memcpy(buf, "ping", 4);
        (void)kos_call(g_ep, buf, 4, sizeof(buf), KOS_NEVER);
        g_frb_caller_ran = 1;
    }
    void t_reply_recv_bad_ep_wakes_caller()
    {
        TAP_ASK(.workers = 2, .endpoints = 1);
        g_frb_rc = -99;
        g_frb_caller_ran = 0;
        g_frb_server_saw = 9u;
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = irq_spawn(frb_server, nullptr, "frbS", TAP_PRIO_PARKS);
        TAP_CHECK(sv.valid());
        kos_yield();
        cl = irq_spawn(frb_caller, nullptr, "frbC", 20);
        TAP_CHECK(cl.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        tap::diag("fused refusal %d, caller had run: %u", static_cast<int>(g_frb_rc.load()),
                  static_cast<unsigned>(g_frb_server_saw.load()));
        TAP_CHECK(g_frb_rc.load() == -KOS_EBADF);
        TAP_CHECK(g_frb_server_saw.load() == 1u);
    }

    // A client reply-buffer fault must not terminate a shared service.
    // Use buffers with an offset: the short request does not overlap, but the
    // longer reply does and ep_copy rejects it. Then serve a second client.
    constexpr size_t F4_SKEW = 8;       // server buffer start inside the client's
    constexpr size_t F4_REQ_LEN = 4;    // <= F4_SKEW, so the request does not overlap
    constexpr size_t F4_REPLY_LEN = 24; // > F4_SKEW, so the reply does
    constexpr size_t F4_CAP = 32;
    constexpr int F4_CALLS = 2;
    // Bound calls with a deadline. main retains a WAIT cap, so a service exit
    // would not trigger the last-receiver wake.
    constexpr uint32_t F4_CALL_US = STALL_TOLERANT_US;
    alignas(8) uint8_t g_f4_aliased[F4_SKEW + F4_CAP]; // overlapping client/server buffers
    alignas(8) uint8_t g_f4_clean[F4_CAP]; // separate client buffer
    Atomic<int32_t, Order::RELAXED> g_f4_bad{-99};
    Atomic<int32_t, Order::RELAXED> g_f4_good{-99};
    Atomic<int32_t, Order::RELAXED> g_f4_served{-99};
    Atomic<int32_t, Order::RELAXED> g_f4_dropped{-99};

    void f4_service(void*)
    {
        struct kos_reply_recv_opts opts;
        memset(&opts, 0, sizeof(opts));
        opts.ep = g_ep;
        opts.until = after_us(STALL_TOLERANT_US);
        kos_reply_t reply_to = KOS_REPLY_NONE;
        size_t reply_len = 0;
        int served = 0;
        int dropped = 0;
        while (served < F4_CALLS)
        {
            opts.info.reply_to = KOS_REPLY_NONE;
            int32_t const n = kos_reply_recv(reply_to, g_f4_aliased + F4_SKEW,
                                             kos_call_lens_pack(reply_len, F4_CAP), &opts);
            reply_to = KOS_REPLY_NONE;
            reply_len = 0;
            if (n < 0)
            {
                // Exercise the same error classifier as production service loops.
                if (kos::serve_transaction_failed(n))
                {
                    dropped++;
                    continue;
                }
                break;
            }
            if (opts.info.reply_to == KOS_REPLY_NONE)
            {
                continue;
            }
            served++;
            memcpy(g_f4_aliased + F4_SKEW, "pong!", 5);
            reply_len = F4_REPLY_LEN;
            reply_to = opts.info.reply_to;
        }
        if (reply_to != KOS_REPLY_NONE)
        {
            (void)kos_reply(reply_to, g_f4_aliased + F4_SKEW, reply_len);
        }
        g_f4_served = served;
        g_f4_dropped = dropped;
    }
    void f4_client(void*)
    {
        memcpy(g_f4_aliased, "ping", F4_REQ_LEN);
        g_f4_bad = kos_call(g_ep, g_f4_aliased, F4_REQ_LEN, F4_CAP, after_us(F4_CALL_US));
        memcpy(g_f4_clean, "ping", F4_REQ_LEN);
        g_f4_good = kos_call(g_ep, g_f4_clean, F4_REQ_LEN, F4_CAP, after_us(F4_CALL_US));
    }
    void t_service_survives_client_fault()
    {
        TAP_ASK(.workers = 2, .endpoints = 1);
        g_f4_bad = -99;
        g_f4_good = -99;
        g_f4_served = -99;
        g_f4_dropped = -99;
        memset(g_f4_aliased, 0, sizeof(g_f4_aliased));
        memset(g_f4_clean, 0, sizeof(g_f4_clean));
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = irq_spawn(f4_service, nullptr, "f4S", TAP_PRIO_PARKS);
        TAP_CHECK(sv.valid());
        kos_yield();
        cl = kos::thread::create(f4_client, nullptr, "f4C", 12);
        TAP_CHECK(cl.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        tap::diag("aliased reply %d, next call %d, served %d, dropped %d",
                  static_cast<int>(g_f4_bad.load()), static_cast<int>(g_f4_good.load()),
                  static_cast<int>(g_f4_served.load()),
                  static_cast<int>(g_f4_dropped.load()));
        TAP_CHECK(g_f4_bad.load() == -KOS_EFAULT);
        TAP_CHECK(g_f4_dropped.load() == 1);
        TAP_CHECK(g_f4_good.load() == static_cast<int32_t>(F4_REPLY_LEN));
        TAP_CHECK(g_f4_served.load() == F4_CALLS);
    }

    // Raise two watched IRQs, consume both bits, then repeat to verify rearming.
    // Use a deadline so a failure reports instead of hanging. These lines are
    // not held by other tests while this test runs.
    constexpr uint32_t FRN_WAIT_US = STALL_TOLERANT_US;
    constexpr int FRN_LINE2 = KICKOS_IRQ_FREE_BASE + 3;
    // The two lines raise DIFFERENT bits of one object, because main attached each through a
    // copy badged for that bit. The server takes the unbadged capability and so waits on
    // both. Their distinctness is witnessed by round 2 below, which accepts one and leaves
    // the other pending, and not by an attach call that could hand back the same bit twice.
    constexpr uint32_t FRN_BIT1 = 1u << 0;
    constexpr uint32_t FRN_BIT2 = 1u << 1;
    kos_sem_t g_frn_go = KOS_SEM_INIT(0);
    Atomic<int32_t, Order::RELAXED> g_frn_r1{-99};
    Atomic<int32_t, Order::RELAXED> g_frn_r2{-99};
    Atomic<uint32_t, Order::RELAXED> g_frn_bits1{0};
    Atomic<uint32_t, Order::RELAXED> g_frn_bits2{0};
    Atomic<int32_t, Order::RELAXED> g_frn_r3{-99};
    Atomic<int32_t, Order::RELAXED> g_frn_r4{-99};
    Atomic<uint32_t, Order::RELAXED> g_frn_bits3{0};
    Atomic<uint32_t, Order::RELAXED> g_frn_bits4{0};
    Atomic<uint32_t, Order::RELAXED> g_frn_mask{0};
    Atomic<uint32_t, Order::RELAXED> g_frn_m1{0};
    Atomic<uint32_t, Order::RELAXED> g_frn_m2{0};
    void frr_notify_server(void*) // caps: E(WAIT)@0, note@1
    {
        char buf[16];
        uint32_t const m1 = FRN_BIT1;
        uint32_t const m2 = FRN_BIT2;
        g_frn_mask = m1 | m2;
        g_frn_m1 = m1;
        g_frn_m2 = m2;
        struct kos_reply_recv_opts opts;
        memset(&opts, 0, sizeof(opts));
        opts.ep = handed(0);
        opts.notify_cap = handed(1);
        for (int round = 0; round < 3; round++)
        {
            // Wait on a semaphore while main raises both IRQs. Semaphore waits
            // leave notification bits pending.
            kos_sem_wait(&g_frn_go, KOS_NEVER);
            // Round 2 accepts only one line.
            uint32_t accept = m1 | m2;
            if (round == 2)
            {
                accept = m1;
            }
            opts.notify = accept; // IN: the lines this wait accepts
            opts.until = after_us(FRN_WAIT_US);
            int32_t const n =
                kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
            if (round == 0)
            {
                g_frn_bits1 = opts.notify; // OUT: the bits it consumed
                g_frn_r1 = n;
            }
            else if (round == 1)
            {
                g_frn_bits2 = opts.notify;
                g_frn_r2 = n;
            }
            else
            {
                g_frn_bits3 = opts.notify;
                g_frn_r3 = n;
                // The unaccepted line must remain pending for the next wait.
                opts.notify = m2;
                opts.until = after_us(FRN_WAIT_US);
                g_frn_r4 = kos_reply_recv(KOS_REPLY_NONE, buf,
                                          kos_call_lens_pack(0, sizeof(buf)), &opts);
                g_frn_bits4 = opts.notify;
            }
            // No ack: the next receive's own accept mask is what rearms the lines chained on
            // this object, and round 2 leaving one unaccepted is what says it rearms only
            // those.
        }
    }
    // Claim, attach, bind and arm without raising the line; only the timeout can end the
    // wait.
    Atomic<int32_t, Order::RELAXED> g_irqto_rc{-99};
    void irqto_worker(void*) // caps: note(FULL)@0
    {
        kos_cap_t const note = handed(0);
        uint32_t bits = 0;
        g_irqto_rc = kos_notify_wait(note, NOTE_ALL, after_us(20000), &bits);
    }
    void t_irq_wait_timeout()
    {
        g_irqto_rc = -99;
        kos_cap_t line = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&line) and hold.cap(&note) and hold.thread(&w));
        TAP_ASK_LINE(&line, .workers = 1, .notifies = 1, .irq_line = IRQ_CTX_LINE);
        note = notify_for_line(line);
        TAP_CHECK(note != KOS_CAP_NONE);
        kos_irq_ack(line); // armed, and still nothing raises it
        hand(note);
        w = irq_spawn(irqto_worker, nullptr, "irqT", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_irqto_rc.load() == -KOS_ETIMEDOUT);
    }

    // Test notification delivery to a parked receive, including the resume barrier.
    // A deferred-switch backend must complete that switch before reading notification bits.
    Atomic<int32_t, Order::RELAXED> g_frp_rc{-99};
    Atomic<uint32_t, Order::RELAXED> g_frp_bits{0};
    Atomic<uint32_t, Order::RELAXED> g_frp_mask{0};
    void frp_server(void*) // caps: E(WAIT)@0, note@1
    {
        char buf[16];
        uint32_t const mask = FRN_BIT1; // main attached the line through an unbadged copy
        g_frp_mask = mask;
        struct kos_reply_recv_opts opts;
        memset(&opts, 0, sizeof(opts));
        opts.ep = handed(0);
        opts.notify_cap = handed(1);
        opts.notify = mask; // no event pending; this receive must park
        opts.until = after_us(FRN_WAIT_US);
        g_frp_rc =
            kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        g_frp_bits = opts.notify;
    }
    Atomic<int32_t, Order::RELAXED> g_frp_raised{-99};
    void frp_raiser(void*) // caps: line@2
    {
        g_frp_raised = kos_irq_raise(handed(2));
    }
    void t_reply_recv_notify_park()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        kos_cap_t line = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos::thread::Handle sv;
        kos::thread::Handle rz;
        ArmHold hold;
        TAP_HOLD(hold.cap(&line) and hold.cap(&note) and hold.cap(&g_ep) and hold.thread(&sv)
                 and hold.thread(&rz));
        TAP_ASK_LINE(&line, .workers = 2, .endpoints = 1, .notifies = 1, .irq_line = IRQ_CTX_LINE);
        note = notify_for_line(line); // unbadged: this line raises bit 0
        TAP_CHECK(note != KOS_CAP_NONE);
        kos_irq_ack(line); // a claim leaves the line masked
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        g_frp_raised = -99;
        g_frp_rc = -99;
        g_frp_bits = 0;
        g_frp_mask = 0;
        hand(g_ep, note, line);
        sv = irq_spawn(frp_server, nullptr, "frpS", 12);
        TAP_CHECK(sv.valid());
        rz = kos::thread::create(frp_raiser, nullptr, "frpR", 8);
        TAP_CHECK(rz.valid());
        TAP_CHECK(hold.joined());
        uint32_t const mask = g_frp_mask.load();
        TAP_CHECK(g_frp_raised.load() == 0);
        TAP_CHECK(mask != 0);
        TAP_CHECK(g_frp_rc.load() == -KOS_ENOTIFY and g_frp_bits.load() == mask);
    }

    void t_reply_recv_notify()
    {
        // This ordering requires the server to reach its gate before main raises.
        TAP_SKIP_ONE_CORE_ORDER();
        kos_cap_t l1 = KOS_CAP_NONE;
        kos_cap_t l2 = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos_cap_t b1 = KOS_CAP_NONE;
        kos_cap_t b2 = KOS_CAP_NONE;
        kos::thread::Handle sv;
        ArmHold hold;
        TAP_HOLD(hold.cap(&l1) and hold.cap(&l2) and hold.cap(&note) and hold.cap(&b1)
                 and hold.cap(&b2) and hold.cap(&g_ep) and hold.thread(&sv));
        TAP_ASK_LINE(&l1, .workers = 1, .endpoints = 1, .notifies = 1, .irqs = 2,
                          .irq_line = IRQ_CTX_LINE);
        // One object, two lines, one bit each: the badge is what tells them apart, and it is
        // seated at the MINT, so main holds two badged copies just long enough to attach.
        TAP_CHECK(kos_irq_claim(FRN_LINE2, KOS_IRQ_EDGE, &l2) == 0);
        TAP_CHECK(kos_notify_create(&note) == 0);
        TAP_CHECK(kos_notify_badge(note, 0u, &b1) == 0);
        TAP_CHECK(kos_notify_badge(note, 1u, &b2) == 0);
        TAP_CHECK(kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, l1, b1, nullptr) == 0);
        TAP_CHECK(kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, l2, b2, nullptr) == 0);
        // The attachment holds its own reference.
        TAP_CHECK(hold.close(&b1) == 0);
        TAP_CHECK(hold.close(&b2) == 0);
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(kos_sem_init(&g_frn_go, 0) == 0);
        // Arm before the first raise.
        kos_irq_ack(l1);
        kos_irq_ack(l2);
        g_frn_r1 = -99;
        g_frn_r2 = -99;
        g_frn_r3 = -99;
        g_frn_r4 = -99;
        g_frn_bits1 = 0;
        g_frn_bits2 = 0;
        g_frn_bits3 = 0;
        g_frn_bits4 = 0;
        g_frn_mask = 0;
        hand(g_ep, note);
        sv = irq_spawn(frr_notify_server, nullptr, "frrN", 10);
        TAP_CHECK(sv.valid());
        kos_yield();
        for (int round = 0; round < 3; round++)
        {
            // main rearms, because main is the one holding the line capabilities: the server
            // holds only the object. Both raises must be pending before the wait looks, or
            // the wait parks on the first and the arm measures which ISR won rather than
            // which bits the mask accepted.
            kos_irq_ack(l1);
            kos_irq_ack(l2);
            TAP_CHECK(kos_irq_raise(l1) == 0);
            TAP_CHECK(kos_irq_raise(l2) == 0);
            kos_sem_post(&g_frn_go);
        }
        TAP_CHECK(hold.joined());
        uint32_t const mask = g_frn_mask.load();
        TAP_CHECK(mask != 0);
        // One wait consumes both accepted bits.
        TAP_CHECK(g_frn_r1.load() == -KOS_ENOTIFY and g_frn_bits1.load() == mask);
        // Repeat to check rearming.
        TAP_CHECK(g_frn_r2.load() == -KOS_ENOTIFY and g_frn_bits2.load() == mask);
        // Accept one line and leave the other pending for the next wait.
        TAP_CHECK(g_frn_r3.load() == -KOS_ENOTIFY and g_frn_bits3.load() == g_frn_m1.load());
        TAP_CHECK(g_frn_r4.load() == -KOS_ENOTIFY and g_frn_bits4.load() == g_frn_m2.load());
    }

    void t_reply_recv_loop()
    {
        TAP_ASK(.workers = 2, .endpoints = 1);
        g_frr_served = -99;
        g_frr_ok = -99;
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = irq_spawn(frr_server, nullptr, "frrS", TAP_PRIO_PARKS);
        TAP_CHECK(sv.valid());
        kos_yield();
        cl = kos::thread::create(frr_caller, nullptr, "frrC", 12);
        TAP_CHECK(cl.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        TAP_CHECK(g_frr_served.load() == 2);
        TAP_CHECK(g_frr_ok.load() == 2);
    }

    // --- Call/reply: the lengths at and around the register fastpath's budget ------------
    // It no longer tells whether the fastpath ran: no production call reads that (ruled).
    // The peers MUST run at equal priority: the fastpath refuses when the caller outranks the
    // server. The reply travels back through the caller's saved trap frame, so the server
    // transforms the request: a reply byte-identical to the request cannot distinguish a
    // correct copy from a buffer the kernel left alone.
    constexpr unsigned char FP_XOR = 0xA5;
    constexpr size_t FP_MAX = 20; // KOS_CALL_REG_BYTES
    Atomic<int32_t, Order::RELAXED> g_fp_reqn{-99};
    Atomic<int32_t, Order::RELAXED> g_fp_rc{-99};
    unsigned char g_fp_rpl[FP_MAX];
    size_t g_fp_send_len = 0;
    size_t g_fp_recv_cap = 0;

    void fp_server(void*)
    {
        unsigned char buf[64];
        struct kos_recv_info info = {};
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_NEVER);
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        info = opts.info;
        g_fp_reqn = n;
        if (info.reply_to != KOS_REPLY_NONE and n >= 0)
        {
            for (int32_t i = 0; i < n; i++)
            {
                buf[i] = static_cast<unsigned char>(buf[i] ^ FP_XOR);
            }
            kos_reply(info.reply_to, buf, static_cast<size_t>(n));
        }
    }
    void fp_caller(void*)
    {
        unsigned char buf[64];
        for (size_t i = 0; i < sizeof(buf); i++)
        {
            buf[i] = static_cast<unsigned char>(i + 1); // no zero byte: a cleared buffer shows
        }
        g_fp_rc = kos_call(g_ep, buf, g_fp_send_len, g_fp_recv_cap, KOS_NEVER);
        int32_t const rc = g_fp_rc;
        if (rc > 0)
        {
            size_t k = static_cast<size_t>(rc);
            if (k > FP_MAX)
            {
                k = FP_MAX;
            }
            memcpy(g_fp_rpl, buf, k);
        }
    }
    // One call at the given lengths, the server parked in recv first: 0, or what stopped it.
    int fp_run(size_t send_len, size_t recv_cap, uint8_t caller_prio = 11)
    {
        g_fp_send_len = send_len;
        g_fp_recv_cap = recv_cap;
        g_fp_reqn = -99;
        g_fp_rc = -99;
        memset(g_fp_rpl, 0, sizeof(g_fp_rpl));
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        ArmHold hold;
        if (not(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl)))
        {
            return -KOS_EINVAL;
        }
        int const rc = kos_endpoint_create(&g_ep);
        if (rc != 0)
        {
            return rc;
        }
        sv = irq_spawn(fp_server, nullptr, "fpS", 11);
        if (not sv.valid())
        {
            return sv.error();
        }
        kos_yield();
        cl = irq_spawn(fp_caller, nullptr, "fpC", caller_prio);
        if (not cl.valid())
        {
            return cl.error();
        }
        if (not hold.joined())
        {
            return -KOS_ETIMEDOUT;
        }
        return hold.close(&g_ep);
    }
    bool fp_echoed(size_t n)
    {
        for (size_t i = 0; i < n; i++)
        {
            if (g_fp_rpl[i] != static_cast<unsigned char>((i + 1) ^ FP_XOR))
            {
                return false;
            }
        }
        return true;
    }
    void t_call_reg_fastpath()
    {
        TAP_ASK(.workers = 2, .endpoints = 1);
        // (A) both lengths inside the register budget.
        TAP_CHECK(fp_run(8, 8) == 0);
        int32_t const rc_a = g_fp_rc;
        TAP_CHECK(g_fp_reqn == 8);
        TAP_CHECK(rc_a == 8);
        TAP_CHECK(fp_echoed(8)); // every reply byte, through the caller's saved trap frame

        // (B) the boundary, exactly KOS_CALL_REG_BYTES each way.
        TAP_CHECK(fp_run(FP_MAX, FP_MAX) == 0);
        int32_t const rc_b = g_fp_rc;
        TAP_CHECK(g_fp_reqn == static_cast<int32_t>(FP_MAX));
        TAP_CHECK(rc_b == static_cast<int32_t>(FP_MAX));
        TAP_CHECK(fp_echoed(FP_MAX));

        // (C) a reply capacity ABOVE the budget.
        TAP_CHECK(fp_run(8, 64) == 0);
        int32_t const rc_c = g_fp_rc;
        TAP_CHECK(g_fp_reqn == 8);
        TAP_CHECK(rc_c == 8);
        TAP_CHECK(fp_echoed(8));

        // (D) inside the budget with the caller outranking the server: where a fastpath exists
        // it refuses, and the stub reissues the same call through the buffer-carrying trap.
        TAP_CHECK(fp_run(8, 8, 12) == 0);
        int32_t const rc_d = g_fp_rc;
        TAP_CHECK(g_fp_reqn == 8);
        TAP_CHECK(rc_d == 8);
        TAP_CHECK(fp_echoed(8));
    }

    // --- Call/reply: main calls like any other thread --------------------------------
    // main holds an ordinary thread-pool slot, so a reply address can name it. Both
    // dispatch sites run against one spawned echo server: (A) the server parked in recv first,
    // (B) main's call first. Main holds WAIT, so a call with no server parks until its timeout.
    // The server runs at KICKOS_PRIO_MIN: a server main outranks makes main DONATE.
    void rt_witness(void*) {}
    void t_call_from_root()
    {
        TAP_ASK(.workers = 2, .endpoints = 1);
        kos::thread::Handle sv;
        kos::thread::Handle wit;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&wit));
        char buf[16];

        g_echo_reqn = -99;
        memset(g_echo_reqbuf, 0, sizeof(g_echo_reqbuf));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = irq_spawn(echo_server, nullptr, "rtS", KICKOS_PRIO_MIN);
        TAP_CHECK(sv.valid());
        // Queued behind the server at its priority, so it runs once the server has parked.
        wit = irq_spawn(rt_witness, nullptr, "rtW", KICKOS_PRIO_MIN);
        TAP_CHECK(wit.valid());
        TAP_CHECK(thread_end(&wit) == 0);
        memcpy(buf, "ping", 4);
        int32_t rc = kos_call(g_ep, buf, 4, sizeof(buf), after_us(STALL_TOLERANT_US));
        TAP_CHECK(hold.joined());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0); // echo_server's
        TAP_CHECK(hold.close(&g_ep) == 0);
        int32_t const echo_reqn_a = g_echo_reqn;
        TAP_CHECK(echo_reqn_a == 4 and memcmp(g_echo_reqbuf, "ping", 4) == 0);
        TAP_CHECK(rc == 5 and memcmp(buf, "pong!", 5) == 0);

        g_echo_reqn = -99;
        memset(g_echo_reqbuf, 0, sizeof(g_echo_reqbuf));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        sv = irq_spawn(echo_server, nullptr, "rtS2", KICKOS_PRIO_MIN);
        TAP_CHECK(sv.valid());
        memcpy(buf, "ping", 4);
        rc = kos_call(g_ep, buf, 4, sizeof(buf), after_us(STALL_TOLERANT_US));
        TAP_CHECK(hold.joined());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0); // echo_server's
        TAP_CHECK(hold.close(&g_ep) == 0);
        int32_t const echo_reqn_b = g_echo_reqn;
        TAP_CHECK(echo_reqn_b == 4 and memcmp(g_echo_reqbuf, "ping", 4) == 0);
        TAP_CHECK(rc == 5 and memcmp(buf, "pong!", 5) == 0);
    }

    // Spawns `server` at TAP_PRIO_PARKS, lets it park in recv, then `caller` above it, and
    // joins both: the one-call shape of the arms below. Both take E@0.
    bool serve_one_call(void (*server)(void*), void (*caller)(void*), ArmHold& hold,
                        kos::thread::Handle& sv, kos::thread::Handle& cl)
    {
        sv = irq_spawn(server, nullptr, "srv", TAP_PRIO_PARKS);
        if (not sv.valid())
        {
            return false;
        }
        kos_yield();
        cl = irq_spawn(caller, nullptr, "cli", 12);
        return cl.valid() and hold.joined();
    }

    // --- Call/reply: reply + request truncation (datagram clamp, not an error) ---
    // One call exercises BOTH clamps: the caller sends 8 bytes into a server recv buffer of
    // 3 (request truncated to 3), and the server replies 8 bytes into a caller recv_cap of 3
    // (reply truncated to 3). Neither is an error: the byte counts just clamp.
    Atomic<int32_t, Order::RELAXED> g_trunc_reqn{-99}; // request bytes the server saw (its buffer < send_len)
    char g_trunc_reqbuf[4];
    Atomic<int32_t, Order::RELAXED> g_trunc_rc{-99}; // caller's kos_call return (clamped to recv_cap)
    char g_trunc_rplbuf[4];
    void trunc_server(void*) // caps: E(WAIT)@0
    {
        char buf[3]; // smaller than the 8-byte request
        struct kos_recv_info info = {};
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_NEVER);
        int32_t n = kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        info = opts.info;
        g_trunc_reqn = n;
        if (n > 0)
        {
            size_t k = static_cast<size_t>(n);
            if (k > sizeof(g_trunc_reqbuf)) { k = sizeof(g_trunc_reqbuf); }
            memcpy(g_trunc_reqbuf, buf, k);
        }
        if (info.reply_to != KOS_REPLY_NONE)
        {
            char rpl[8];
            memcpy(rpl, "12345678", 8);
            kos_reply(info.reply_to, rpl, 8); // 8 offered, caller cap is 3 -> clamps to 3
        }
    }
    void trunc_caller(void*) // caps: E(SIGNAL)@0
    {
        char buf[8];
        memcpy(buf, "ABCDEFGH", 8);
        // recv_cap = 3 -> the reply clamps into it
        g_trunc_rc = kos_call(g_ep, buf, 8, 3, KOS_NEVER);
        if (g_trunc_rc > 0)
        {
            size_t k = static_cast<size_t>(g_trunc_rc);
            if (k > sizeof(g_trunc_rplbuf)) { k = sizeof(g_trunc_rplbuf); }
            memcpy(g_trunc_rplbuf, buf, k);
        }
    }
    void t_call_truncation()
    {
        TAP_ASK(.workers = 2, .endpoints = 1);
        g_trunc_reqn = -99; g_trunc_rc = -99;
        memset(g_trunc_reqbuf, 0, sizeof(g_trunc_reqbuf));
        memset(g_trunc_rplbuf, 0, sizeof(g_trunc_rplbuf));
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(serve_one_call(trunc_server, trunc_caller, hold, sv, cl));
        TAP_CHECK(hold.close(&g_ep) == 0);
        int32_t const trunc_reqn = g_trunc_reqn;
        int32_t const trunc_rc = g_trunc_rc;
        TAP_CHECK(trunc_reqn == 3 and memcmp(g_trunc_reqbuf, "ABC", 3) == 0);
        TAP_CHECK(trunc_rc == 3 and memcmp(g_trunc_rplbuf, "123", 3) == 0);
    }

    // --- Call/reply: server dies pre-pop -> caller refused (recv_holders -> 0) ---
    // The caller parks in SEND_WAIT (no receiver has popped it yet). MAIN holds the sole
    // WAIT cap; closing it drives recv_holders to 0, which drains send_waiters and refuses
    // the parked call.
    Atomic<int32_t, Order::RELAXED> g_pp_callrc{-99};
    void pp_caller(void*)
    {
        char buf[8] = {0};
        // parks SEND_WAIT; woken refused
        g_pp_callrc = kos_call(g_ep, buf, 4, sizeof(buf), KOS_NEVER);
    }
    void t_call_prepop_death()
    {
        TAP_ASK(.workers = 1, .endpoints = 1);
        g_pp_callrc = -99;
        kos::thread::Handle cl;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&cl));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        // Caller gets SIGNAL only; MAIN is the sole WAIT holder. No server ever recvs.
        cl = irq_spawn(pp_caller, nullptr, "ppC", TAP_PRIO_PARKS);
        TAP_CHECK(cl.valid());
        kos_yield();
        TAP_CHECK(hold.close(&g_ep) == 0);  // last WAIT cap -> recv_holders 0 -> refuse the call
        TAP_CHECK(hold.joined());
        int32_t const pp_callrc = g_pp_callrc;
        TAP_CHECK(pp_callrc == -KOS_ECONNREFUSED);
    }

    // --- Call/reply: donation ordering ------------------------------------------
    // low(8) server, high(20) caller, medium(12) spoiler, one core. With donation the reply reaches
    // the caller ('c') before the spoiler ('m').
    Atomic<int32_t, Order::RELAXED> g_don_rc{-99};
    char g_don_rpl[8];
    kos_mutex_t g_don_m = KOS_MUTEX_INIT;
    kos_sem_t g_don_go = KOS_SEM_INIT(0);
    void don_server(void* arg)
    {
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        char buf[16];
        struct kos_recv_info info = {};
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_NEVER);
        kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts); // parks first (no senders); D1-boosted at the call
        info = opts.info;
        log_put('a');
        kos_sem_post(&g_don_go); // the spoiler is ready from here, under the boost
        // the reply donor must hold the boost across the unlock
        kos_mutex_unlock(mtx_arg(arg));
        log_put('r');
        if (info.reply_to != KOS_REPLY_NONE)
        {
            char rpl[8];
            memcpy(rpl, "pong!", 5);
            kos_reply(info.reply_to, rpl, 5);
        }
    }
    void don_caller(void*)
    {
        char buf[8];
        kos_sem_wait(&g_don_go, KOS_NEVER);
        log_put('k');
        memcpy(buf, "req", 3);
        g_don_rc = kos_call(g_ep, buf, 3, sizeof(buf), KOS_NEVER);
        if (g_don_rc > 0)
        {
            size_t k = static_cast<size_t>(g_don_rc);
            if (k > sizeof(g_don_rpl)) { k = sizeof(g_don_rpl); }
            memcpy(g_don_rpl, buf, k);
        }
        log_put('c');
    }
    void don_spoiler(void*) // medium prio
    {
        kos_sem_wait(&g_don_go, KOS_NEVER);
        log_put('m');
    }
    // Spawns the donation trio and starts the caller once every party has parked. `mutex` is
    // the one the server holds across its receive.
    bool don_run(ArmHold& hold, kos_mutex_t* mutex, kos::thread::Handle& sv,
                 kos::thread::Handle& cl, kos::thread::Handle& sp)
    {
        sv = kos::thread::create(don_server, mutex, "dnS", 8);
        cl = kos::thread::create(don_caller, nullptr, "dnC", 20);
        sp = kos::thread::create(don_spoiler, nullptr, "dnM", 12);
        if (not sv.valid() or not cl.valid() or not sp.valid())
        {
            return false;
        }
        kos_yield();
        kos_sem_post(&g_don_go);
        return hold.joined();
    }
    // Unlock an unrelated mutex during an IPC transaction and verify the server keeps its
    // donation. If its priority falls to base(8) at the unlock, the ready spoiler(12) runs
    // first.
    void t_call_donation_hold()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 3, .endpoints = 1);
        log_reset();
        g_don_rc = -99;
        memset(g_don_rpl, 0, sizeof(g_don_rpl));
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        kos::thread::Handle sp;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl) and hold.thread(&sp));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(kos_sem_init(&g_don_go, 0) == 0);
        TAP_CHECK(don_run(hold, mtx_fresh(&g_don_m), sv, cl, sp));
        TAP_CHECK(hold.close(&g_ep) == 0);
        int32_t const dh_rc = g_don_rc;
        TAP_CHECK(dh_rc == 5 and memcmp(g_don_rpl, "pong!", 5) == 0);
        TAP_CHECK(count('a') == 1 and count('r') == 1 and count('c') == 1 and count('m') == 1);
        TAP_CHECK(nth('r', 1) < nth('c', 1)); // reply delivered: the caller ran after the server replied
        // The unlock's recompute did NOT deflate the server, and the reply reached the caller
        // before the spoiler ran.
        TAP_CHECK(nth('c', 1) < nth('m', 1));
    }

    // Same again for the OTHER mint site: the caller parks in SEND_WAIT first and the
    // server's recv pops it, so its reply address is handed over in the server's own syscall. The
    // two sites link the donor independently.
    //
    // Staged by handoff on one semaphore, never by a duration: the first post makes the slowpath
    // call, the second readies the spoiler under the boost.
    void ds_server(void* arg)
    {
        char buf[16];
        struct kos_recv_info info = {};
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        log_put('s');
        kos_sem_post(&g_don_go);
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_NEVER);
        kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        info = opts.info;
        log_put('a');
        kos_sem_post(&g_don_go);
        kos_mutex_unlock(mtx_arg(arg));
        log_put('r');
        if (info.reply_to != KOS_REPLY_NONE)
        {
            char rpl[8];
            memcpy(rpl, "pong!", 5);
            kos_reply(info.reply_to, rpl, 5);
        }
    }
    void t_call_donation_slow()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 3, .endpoints = 1);
        log_reset();
        g_don_rc = -99;
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        kos::thread::Handle sp;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl) and hold.thread(&sp));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(kos_sem_init(&g_don_go, 0) == 0);
        // The two waiters first: the server must find both parked when it first runs.
        cl = kos::thread::create(don_caller, nullptr, "dsC", 20);
        sp = kos::thread::create(don_spoiler, nullptr, "dsM", 12);
        sv = kos::thread::create(ds_server, mtx_fresh(&g_don_m), "dsS", 8);
        TAP_CHECK(sv.valid() and cl.valid() and sp.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        int32_t const dh_rc = g_don_rc;
        TAP_CHECK(dh_rc == 5);
        TAP_CHECK(count('s') == 1 and count('k') == 1 and count('a') == 1 and count('r') == 1
                  and count('m') == 1);
        TAP_CHECK(nth('s', 1) < nth('k', 1) and nth('k', 1) < nth('a', 1)); // called while awake
        TAP_CHECK(nth('r', 1) < nth('m', 1));
    }

    // Same shape, but the donor is a caller parked in SEND_WAIT rather than one in the reply wait:
    // the server takes and replies to a first call, so no caller waits for a reply, and the
    // caller's SECOND call arrives while the server is awake (slowpath -> D2 boost).
    Atomic<int, Order::RELAXED> g_dp_call2{0};
    Atomic<int, Order::RELAXED> g_dp_parked{-1};
    void dp_server(void* arg)
    {
        char buf[16];
        struct kos_recv_info i1 = {};
        kos_mutex_lock(mtx_arg(arg), KOS_NEVER);
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_NEVER);
        kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts); // call #1, fastpath
        i1 = opts.info;
        if (i1.reply_to != KOS_REPLY_NONE)
        {
            char rpl[4];
            memcpy(rpl, "1", 1);
            kos_reply(i1.reply_to, rpl, 1); // no caller waits for a reply past here
        }
        g_dp_parked = g_dp_call2.load();
        log_put('a');
        kos_sem_post(&g_don_go);         // the spoiler is ready from here
        // the SEND_WAIT donor must hold the boost across the unlock
        kos_mutex_unlock(mtx_arg(arg));
        log_put('r');
        struct kos_recv_info i2 = {};
        struct kos_reply_recv_opts opts2;
        kos_reply_recv_opts_init(&opts2, g_ep, 0, KOS_NEVER);
        kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts2);
        i2 = opts2.info;
        if (i2.reply_to != KOS_REPLY_NONE)
        {
            char rpl[4];
            memcpy(rpl, "2", 1);
            kos_reply(i2.reply_to, rpl, 1);
        }
    }
    void dp_caller(void*)
    {
        char buf[8];
        kos_sem_wait(&g_don_go, KOS_NEVER);
        memcpy(buf, "a", 1);
        int32_t const r1 = kos_call(g_ep, buf, 1, sizeof(buf), KOS_NEVER);
        memcpy(buf, "b", 1);
        g_dp_call2 = 1;
        // server is awake -> slowpath
        int32_t const r2 = kos_call(g_ep, buf, 1, sizeof(buf), KOS_NEVER);
        g_don_rc = r1 + r2;
        log_put('c');
    }
    void t_call_donation_pending()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 3, .endpoints = 1);
        log_reset();
        g_dp_call2 = 0;
        g_dp_parked = -1;
        g_don_rc = -99;
        kos::thread::Handle sv;
        kos::thread::Handle cl;
        kos::thread::Handle sp;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&sv) and hold.thread(&cl) and hold.thread(&sp));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(kos_sem_init(&g_don_go, 0) == 0);
        sv = kos::thread::create(dp_server, mtx_fresh(&g_don_m), "dpS", 8);
        cl = kos::thread::create(dp_caller, nullptr, "dpC", 20);
        sp = kos::thread::create(don_spoiler, nullptr, "dpM", 12);
        TAP_CHECK(sv.valid() and cl.valid() and sp.valid());
        kos_yield();
        kos_sem_post(&g_don_go);
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_dp_parked.load() == 1);
        TAP_CHECK(hold.close(&g_ep) == 0);
        int32_t const dh_rc = g_don_rc;
        TAP_CHECK(dh_rc == 2);
        TAP_CHECK(count('a') == 1 and count('r') == 1 and count('m') == 1);
        TAP_CHECK(nth('r', 1) < nth('m', 1));
    }

    // --- A narrow that ends the narrower's own loan ------------------------------
    // The caller(20) waits on E, which the middle(10) served last, and the middle waits for the
    // server(8): the loan reaches the server through both. The server gives up the right to receive
    // on E, so it falls to the middle's priority while the caller waits on, and nobody is woken: the
    // spoiler(12) runs before the narrow returns.
    kos_cap_t g_ln_ep = KOS_CAP_NONE;
    kos_sem_t g_ln_call = KOS_SEM_INIT(0);
    Atomic<int, Order::RELAXED> g_ln_narrowed{-99};
    Atomic<int32_t, Order::RELAXED> g_ln_polled{-99};
    Atomic<int32_t, Order::RELAXED> g_ln_middle{-99};
    void ln_server(void*)
    {
        char buf[4];
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ln_ep, 0, KOS_NEVER);
        kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        kos_sem_post(&g_ln_call); // the caller parks on E before this returns
        kos_sem_post(&g_don_go);  // the spoiler is ready from here
        log_put('a');
        g_ln_narrowed = kos_cap_narrow(g_ep, EP_HANDOUT_ONLY);
        log_put('n');
        kos_reply(opts.info.reply_to, buf, 1);
        (void)kos_handle_close(g_ep); // ends the caller's wait
        g_ep = KOS_CAP_NONE;
    }
    void ln_middle(void*)
    {
        char buf[4] = {};
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, 0, KOS_POLL);
        g_ln_polled =
            kos_reply_recv(KOS_REPLY_NONE, buf, kos_call_lens_pack(0, sizeof(buf)), &opts);
        g_ln_middle = kos_call(g_ln_ep, buf, 1, sizeof(buf), KOS_NEVER);
    }
    void ln_caller(void*)
    {
        char buf[4] = {};
        kos_sem_wait(&g_ln_call, KOS_NEVER);
        g_don_rc = kos_call(g_ep, buf, 1, sizeof(buf), KOS_NEVER);
    }
    void t_narrow_ends_own_loan()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 4, .endpoints = 2);
        log_reset();
        g_don_rc = -99;
        g_ln_narrowed = -99;
        g_ln_polled = -99;
        g_ln_middle = -99;
        kos::thread::Handle sv;
        kos::thread::Handle md;
        kos::thread::Handle cl;
        kos::thread::Handle sp;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.cap(&g_ln_ep) and hold.thread(&sv) and hold.thread(&md)
                 and hold.thread(&cl) and hold.thread(&sp));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        TAP_CHECK(kos_endpoint_create(&g_ln_ep) == 0);
        TAP_CHECK(kos_sem_init(&g_don_go, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_ln_call, 0) == 0);
        cl = kos::thread::create(ln_caller, nullptr, "lnC", 20);
        sp = kos::thread::create(don_spoiler, nullptr, "lnP", 12);
        md = kos::thread::create(ln_middle, nullptr, "lnM", 10);
        sv = kos::thread::create(ln_server, nullptr, "lnS", 8);
        TAP_CHECK(cl.valid() and sp.valid() and md.valid() and sv.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ln_ep) == 0);
        TAP_CHECK(g_ln_polled.load() == -KOS_EAGAIN);
        TAP_CHECK(g_ln_narrowed.load() == 0);
        TAP_CHECK(g_ln_middle.load() == 1);
        TAP_CHECK(g_don_rc.load() == -KOS_ECONNREFUSED);
        TAP_CHECK(count('a') == 1 and count('m') == 1 and count('n') == 1);
        TAP_CHECK(nth('a', 1) < nth('m', 1)); // the loan reached the server
        TAP_CHECK(nth('m', 1) < nth('n', 1)); // and its end let the spoiler in at once
    }

#if KICKOS_HAVE_MPU
    // --- Bound-check: a recv/send pointer outside the caller's regions -> -KOS_EFAULT
    // The write-oracle / cross-domain-read is closed the same way as the console
    // buffer: an unprivileged caller cannot launder an un-owned page through IPC.
    // One per g_unreached subject.
    Atomic<int32_t, Order::RELAXED> g_ep_badrecv_rc[UNREACHED];
    Atomic<int32_t, Order::RELAXED> g_ep_badsend_rc[UNREACHED];
    Atomic<int32_t, Order::RELAXED> g_ep_badopts_rc[UNREACHED];
    void ep_bound_worker(void*) // caps: E@0 (unpriv)
    {
        for (int i = 0; i < UNREACHED; i++)
        {
            void* const bad = g_unreached[i];
            if (bad == nullptr)
            {
                continue;
            }
            struct kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, g_ep, KOS_RECV_NO_INFO, KOS_NEVER);
            g_ep_badrecv_rc[i] = kos_reply_recv(KOS_REPLY_NONE, bad, kos_call_lens_pack(0, 8), &opts); // write oracle -> -KOS_EFAULT
            // cross-domain read -> -KOS_EFAULT
            g_ep_badsend_rc[i] =
                kos_send(g_ep, static_cast<char const*>(bad), 8, KOS_NEVER);
            // The opts struct is IN-OUT, and both subjects are word-aligned, so this clears
            // the alignment gate above and lands on the readable+writable check. The message
            // buffer is a valid stack local: the refusal is about opts alone.
            char obuf[8];
            g_ep_badopts_rc[i] =
                kos_reply_recv(KOS_REPLY_NONE, obuf, kos_call_lens_pack(0, sizeof(obuf)),
                               static_cast<struct kos_reply_recv_opts*>(bad));
        }
    }
    void t_endpoint_bound()
    {
        TAP_CHECK(unreached_ready());
        TAP_ASK(.workers = 1, .endpoints = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.thread(&w));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        for (int i = 0; i < UNREACHED; i++)
        {
            g_ep_badrecv_rc[i] = -99;
            g_ep_badsend_rc[i] = -99;
            g_ep_badopts_rc[i] = -99;
        }
        w = kos::thread::create(ep_bound_worker, nullptr, "epbn", 12);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(hold.close(&g_ep) == 0);
        for (int i = 0; i < UNREACHED; i++)
        {
            if (g_unreached[i] != nullptr)
            {
                TAP_CHECK(g_ep_badrecv_rc[i].load() == -KOS_EFAULT); // rejected, never parked
                TAP_CHECK(g_ep_badsend_rc[i].load() == -KOS_EFAULT); // rejected, never parked
                TAP_CHECK(g_ep_badopts_rc[i].load() == -KOS_EFAULT); // no deadline read
            }
        }
        unreached_partial();
    }
#endif

    // --- Cross-domain rendezvous under enforcement -------------------------------
    // main and an UNPRIVILEGED worker in a DIFFERENT memory domain rendezvous both ways: the
    // arriving side's kernel copy lands in the parked peer's domain, not the arriver's loaded
    // regions. The worker's payload buffer lives in its own granted domain region, and the
    // clean endpoint free at the end is what validates the delegation accounting.
    // A round trip and not a pair of reports: the worker is a peer, so an app global it
    // writes is its own copy. Its verdict comes back over the endpoint.
#if KICKOS_SELFTEST_PEER
    void xd_worker(void* arg) // caps: E(FULL)@0; arg = its task's block
    {
        char* b = static_cast<char*>(arg);
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, handed(0), KOS_RECV_NO_INFO,
                                 after_us(STALL_TOLERANT_US));
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, b, kos_call_lens_pack(0, 8), &opts);
        int32_t verdict = n;
        for (int i = 0; i < 8; i++)
        {
            if (b[i] != static_cast<char>('a' + i))
            {
                verdict = -1;
            }
        }
        (void)kos_send(handed(0), &verdict, sizeof(verdict), after_us(STALL_TOLERANT_US));
    }
#endif
    constexpr RamAsk XD_RAM = {256};
    void t_endpoint_crossdomain()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .endpoints = 1);
        void* const wbuf = st_ram<XD_RAM, 0>();
        TAP_CHECK(wbuf != nullptr);
        kos_task_t w = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&g_ep) and hold.task(&w));
        TAP_CHECK(kos_endpoint_create(&g_ep) == 0);
        kos_cap_grant wcaps[] = {{g_ep, CH_FULL}};
        PeerHex const at = peer_hex(reinterpret_cast<uintptr_t>(wbuf));
        TAP_CHECK(PeerRun("xd", at.s).caps(wcaps, 1).block(wbuf, 256).start(&w) == 0);
        char out[8];
        for (int i = 0; i < 8; i++)
        {
            out[i] = static_cast<char>('a' + i);
        }
        int32_t const sent = kos_send(g_ep, out, 8, after_us(STALL_TOLERANT_US));
        int32_t verdict = -99;
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, g_ep, KOS_RECV_NO_INFO, after_us(STALL_TOLERANT_US));
        int32_t const got = kos_reply_recv(KOS_REPLY_NONE, &verdict, kos_call_lens_pack(0, sizeof(verdict)), &opts);
        TAP_CHECK(peer_dead_status(w) == 0);
        int const closed = hold.close(&g_ep); // both delegated caps torn down -> freed
        TAP_CHECK(sent == 8);
        TAP_CHECK(got == static_cast<int32_t>(sizeof(verdict)));
        // 8 is the worker's own recv count, so this says the byte-exact payload crossed the
        // address-space boundary and the verdict crossed it back.
        TAP_CHECK(verdict == 8);
        TAP_CHECK(closed == 0);
    }

    // A capability slot taken with no object of its own: a badged copy of the notification
    // `base`, so the table refuses before any object budget does.
    int fill_one_cap(kos_cap_t base, kos_cap_t* out)
    {
        return kos_notify_badge(base, 0u, out);
    }

    // The low 16 bits of a cap handle are its table slot and the high 16 its cap-gen; the
    // split is fixed fleet-wide (cap.h), so neither is board-derived.
    constexpr kos_cap_t CAP_IDX_MASK = 0xFFFFu;
    constexpr int CAP_GEN_SHIFT = 16;

    // One notification and its copies until the table refuses, closed on the way out unless
    // the arm closed them itself: a failing TAP_CHECK returns from the middle of an arm, and a
    // table left full fails every later create for a reason that is not the one under test.
    // held[0] is the notification.
    struct TableFill
    {
        kos_cap_t held[TABLE_FILL_MAX];
        int n = 0;
        int stop = 0; // -KOS_EMFILE ends it on the table, anything else on the notification pool

        TableFill()
        {
            kos_cap_t base = KOS_CAP_NONE;
            stop = kos_notify_create(&base);
            if (stop != 0)
            {
                return;
            }
            held[n] = base;
            n = n + 1;
            while (n < static_cast<int>(TABLE_FILL_MAX))
            {
                kos_cap_t h = KOS_CAP_NONE;
                stop = fill_one_cap(base, &h);
                if (stop != 0)
                {
                    return;
                }
                held[n] = h;
                n = n + 1;
            }
        }
        TableFill(TableFill const&) = delete;
        TableFill& operator=(TableFill const&) = delete;
        ~TableFill()
        {
            for (int i = n - 1; i >= 0; i--)
            {
                if (held[i] != KOS_CAP_NONE)
                {
                    kos_handle_close(held[i]);
                }
            }
        }

        // Forgets the entry as well as closing it: the slot can be recycled onto a live object
        // before this goes out of scope, and a second close of a staled handle is refused.
        int close(int i)
        {
            int const rc = kos_handle_close(held[i]);
            held[i] = KOS_CAP_NONE;
            return rc;
        }
    };

    // --- the cap-gen half of the handle codec: a recycled slot stales the old handle -------
    void t_cap_gen_reuse()
    {
        TableFill fill;
        TAP_CHECK(fill.n >= 2);
        // The table has to be FULL, and -KOS_EMFILE is the only thing that says so. A close
        // then leaves the released slot as the free list's ONLY node, forcing the next install
        // back onto that index; with any slot still free the mint lands elsewhere (a release
        // goes to the TAIL, cap.h) and the cap-gen test stays unreachable.
        kos_cap_t refused = 0; // not KOS_CAP_NONE: the refusal must be what writes that word
        TAP_CHECK(fill_one_cap(fill.held[0], &refused) == -KOS_EMFILE
                  and refused == KOS_CAP_NONE);

        int const last = fill.n - 1;
        kos_cap_t const stale = fill.held[last];
        TAP_CHECK(fill.close(last) == 0);
        kos_cap_t fresh = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&fresh));
        TAP_CHECK(fill_one_cap(fill.held[0], &fresh) == 0);
        TAP_CHECK((fresh & CAP_IDX_MASK) == (stale & CAP_IDX_MASK));     // the same slot
        TAP_CHECK((fresh >> CAP_GEN_SHIFT) != (stale >> CAP_GEN_SHIFT)); // a new cap-gen

        // The slot is in range and NOT empty, so the cap-gen comparison is the only test in
        // cap_lookup left that can refuse `stale`. `fresh` on that same index is the control:
        // without it a refusal for any other reason would read identically.
        TAP_CHECK(kos_notify(stale) == -KOS_EBADF);
        TAP_CHECK(kos_notify(fresh) == 0);
        TAP_CHECK(kos_handle_close(stale) == -KOS_EBADF);
        TAP_CHECK(hold.close(&fresh) == 0);
        for (int i = last - 1; i >= 0; i--)
        {
            TAP_CHECK(fill.close(i) == 0);
        }
    }

    // --- Per-task table width, and the inbound reply bound ------------------------
    //
    // No new file-scope state below: every worker reports through the shared event log, and
    // a static here would come straight out of the 16 KiB boards' user arena.

    // Marks one '#' per capability it got: what main leaves free in the table they share.
    void width_child(void*)
    {
        TableFill fill;
        if (fill.stop == -KOS_EMFILE)
        {
            log_put('E'); // the TABLE refused, not the notification pool
        }
        for (int i = fill.n - 1; i >= 0; i--)
        {
            if (fill.close(i) == 0)
            {
                log_put('#');
            }
        }
    }

    // --- main and its worker fill one table, as wide as the composition says ----------------
    void t_cap_child_width()
    {
        // The init's delegations land from KOS_SPAWN_DELEGATED_CAP0.
        uint32_t const seated = KOS_SPAWN_DELEGATED_CAP0 + g_self->cap_grant_count;
        {
            TableFill fill;
            tap::diag("main's table: %u seated, %d filled to %d, of %u",
                      static_cast<unsigned>(seated), fill.n, fill.stop,
                      static_cast<unsigned>(table_width()));
            TAP_CHECK(fill.stop == -KOS_EMFILE);
            TAP_CHECK(seated + static_cast<uint32_t>(fill.n) == table_width());
        }
        TAP_ASK(.workers = 1);
        log_reset();
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(width_child, nullptr, "cw", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(count('E') == 1);
        TAP_CHECK(static_cast<uint32_t>(count('#')) == table_width() - seated);
    }

    // --- A shutdown's outcome answers to the caller's authority: refusals only ---------
    // An admitted outcome ends the run on a chip with that entry, truncating the TAP stream.
    // The other words, each bit without its fellow, are tests/unit/sysdispatch/shutdown.cc's.
#if KICKOS_SELFTEST_PEER
    // 0, or which of a task's outcomes, holding neither KOS_AUTH_SYSTEM nor KOS_AUTH_BOOTLOADER,
    // was not refused -KOS_EPERM.
    int outcome_peer()
    {
        if (kos_shutdown(0, static_cast<kos_shutdown_outcome>(KOS_SHUTDOWN_BOOTLOADER + 1))
            != -KOS_EPERM)
        {
            return 1;
        }
        if (kos_shutdown(0, KOS_SHUTDOWN_BOOTLOADER) != -KOS_EPERM)
        {
            return 2;
        }
        if (kos_terminal_outcome(KOS_SHUTDOWN_HALT) != -KOS_EPERM)
        {
            return 3;
        }
        if (kos_shutdown(0, KOS_SHUTDOWN_REBOOT) != -KOS_EPERM)
        {
            return 4;
        }
        return 0;
    }
#endif
    void t_reboot_denied()
    {
        // main holds KOS_AUTH_SYSTEM: past that gate, an outcome no value names.
        TAP_CHECK(kos_shutdown(0, static_cast<kos_shutdown_outcome>(KOS_SHUTDOWN_BOOTLOADER + 1))
                  == -KOS_EINVAL);
        if (SELFTEST_OWNS_RESET)
        {
            TAP_CHECK(kos_terminal_outcome(KOS_SHUTDOWN_HALT) == 0);
            // The last call stands: a board with a bootloader goes back to it if an arm below panics.
            TAP_CHECK(kos_terminal_outcome(KOS_SHUTDOWN_BOOTLOADER) == 0);
        }
        else
        {
            TAP_CHECK(kos_terminal_outcome(KOS_SHUTDOWN_BOOTLOADER) == -KOS_EPERM);
        }
        TAP_ASK(.tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        TAP_CHECK(PeerRun("rbden").start(&t) == 0);
        int const denied = peer_dead_status(t);
        TAP_CHECK(task_end(&t) == 0);
        TAP_CHECK(denied == 0);
    }

    // --- The authority word: one per task, narrowed for all its threads ----------------------
    // main holds the bits SELFTEST_AUTHORITY names, so the rest of the suite only exercises the
    // bit-held arm of each gate. The peer keeps KOS_AUTH_IRQ alone, so exactly one gate must
    // accept it and the rest must refuse. Acceptance reads as "not -KOS_EPERM": a gate that lets
    // the call through returns its own answer, -KOS_EINVAL for a line no chip has.
    constexpr int NO_LINE = 0xFFFF;
#if KICKOS_SELFTEST_PEER
    // Past the RAM budget of any peer.
    constexpr int RAM_ASKS_MAX = 300;
    bool auth_claims()
    {
        kos_cap_t line = KOS_CAP_NONE;
        int const rc = kos_irq_claim(NO_LINE, KOS_IRQ_EDGE, &line);
        return rc < 0 and rc != -KOS_EPERM;
    }
    bool auth_worker_claims = false;
    int auth_worker_narrowed = -99;
    // Holds what its task does, and gives it up for its task.
    void auth_worker(void*)
    {
        auth_worker_claims = auth_claims();
        auth_worker_narrowed = kos_cap_narrow(KOS_CAP_AUTHORITY, 0u);
    }
    // 0, or the step that answered wrong.
    int auth_peer() // caps: note@0
    {
        size_t const own = arena_granule();
        void* const block = st_ram_own(own);
        if (block == nullptr)
        {
            return 10;
        }
        if (kos_cap_narrow(KOS_CAP_AUTHORITY, KOS_AUTH_IRQ) != 0 or not auth_claims())
        {
            return 1;
        }
        // A bit it does NOT hold, at a different gate: the bits are independent rather than one
        // lump. Were it granted the run ends here, which the harness sees as a truncated TAP
        // stream.
        if (kos_shutdown(0, KOS_SHUTDOWN_HALT) != -KOS_EPERM)
        {
            return 2;
        }
        kos_task_params p{};
        p.instance = "peer0";
        kos_task_t t = KOS_TASK_NONE;
        if (kos_task_create(PEER_PROGRAM, &p, &t) != -KOS_EPERM)
        {
            return 9;
        }
        // An object cap narrows too: the notification keeps SIGNAL and gives up the rest.
        if (kos_cap_narrow(child_cap(0), KOS_CAP_SIGNAL) != 0 or kos_notify(child_cap(0)) != 0
            or kos_notify_wait(child_cap(0), NOTE_ALL, KOS_POLL, nullptr) != -KOS_EACCES)
        {
            return 3;
        }
        // Every bit of the word in the mask: narrowing by it gives nothing up.
        if (kos_cap_narrow(KOS_CAP_AUTHORITY, 0xFFFFFFFFu) != 0 or not auth_claims())
        {
            return 4;
        }
        // A NONZERO mask naming a bit the task does not hold. Narrowing intersects, so this must
        // not grant it: a verbatim-seat bug (word = mask) passes a mask-0 test and fails this one.
        if (kos_cap_narrow(KOS_CAP_AUTHORITY, KOS_AUTH_IRQ | KOS_AUTH_SYSTEM) != 0
            or kos_shutdown(0, KOS_SHUTDOWN_HALT) != -KOS_EPERM)
        {
            return 5;
        }
        // Needs no authority of its own, and holds for every thread of the task.
        auto const w = kos::thread::create(auth_worker, nullptr, "authW", 10);
        if (not w.valid() or w.join_for(std::chrono::microseconds{STALL_TOLERANT_US}) != 0
            or not auth_worker_claims or auth_worker_narrowed != 0)
        {
            return 6;
        }
        kos_cap_t line = KOS_CAP_NONE;
        if (kos_irq_claim(NO_LINE, KOS_IRQ_EDGE, &line) != -KOS_EPERM)
        {
            return 7;
        }
        // Nothing left to give up.
        if (kos_cap_narrow(KOS_CAP_AUTHORITY, 0u) != -KOS_EBADF)
        {
            return 8;
        }
        // RAM asks for no authority: the budget admits a block and then refuses one. Last, as it
        // leaves nothing for a thread's stack.
        if (st_self_grant(block, own, 0) != 0 or st_ram_own(own) == nullptr)
        {
            return 11;
        }
        int more = 0;
        while (more < RAM_ASKS_MAX and st_ram_own(own) != nullptr)
        {
            more = more + 1;
        }
        if (more == RAM_ASKS_MAX)
        {
            return 12;
        }
        return 0;
    }
#endif
    // Deliberately static: the create reads its grant array through the same check as any other
    // user memory, and a caller may keep it in static data.
    kos_cap_grant g_auth_two[2];
    void t_authority_cap()
    {
        // main holds exactly its composition's word.
        TAP_CHECK(g_self->authority == SELFTEST_AUTHORITY);
        TAP_ASK(.tasks = 1, .notifies = 1, .peer_workers = 1);
        kos_cap_t note = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&note) and hold.task(&t));
        TAP_CHECK(kos_notify_create(&note) == 0);
        // cap_count is bounded by KICKOS_MAX_SPAWN_GRANTS. 255 exceeds it on every board. Refused
        // on the COUNT, before the array is read: g_auth_two is two entries long, so a bound
        // checked after the read would fault here.
        g_auth_two[0] = {note, CH_FULL};
        g_auth_two[1] = {note, CH_FULL};
        TAP_CHECK(PeerRun("nop").caps(g_auth_two, 255).try_start("peer0", &t) == -KOS_EINVAL);
        // Only an admitted array reaches its first unresolvable source.
        g_auth_two[0] = {0x7fffffff, CH_FULL};
        TAP_CHECK(PeerRun("nop").caps(g_auth_two, 1).try_start("peer0", &t) == -KOS_EBADF);
        g_auth_two[0] = {note, CH_FULL};
        TAP_CHECK(PeerRun("auth").caps(g_auth_two, 1).start(&t) == 0);
        int const step = peer_dead_status(t);
        TAP_CHECK(task_end(&t) == 0);
        tap::diag("the narrowed peer: step %d", step);
        TAP_CHECK(step == 0);
    }

    // --- Creating a task is an authority ------------------------------------------------
    // A peer holding every bit a declaration names but KOS_AUTH_TASKS, then one short of another
    // declared bit, then its twin holding them all, each create a peer. The missing bit is the only
    // difference between the runs, so a refusal is that gate and nothing checked before it. The
    // first run is a task that would create tasks until the pools are empty.
#if KICKOS_SELFTEST_PEER
    int task_auth_peer(char const* dropped)
    {
        uint32_t const drop = static_cast<uint32_t>(peer_word(dropped));
        if (kos_cap_narrow(KOS_CAP_AUTHORITY, ~drop) != 0)
        {
            return 1;
        }
        kos_task_t t = KOS_TASK_NONE;
        int const made = PeerRun("nop").start(&t);
        if (made == 0)
        {
            (void)slay_dead(t, after_us(STALL_TOLERANT_US));
        }
        int want = 0;
        if (drop != 0u)
        {
            want = -KOS_EPERM;
        }
        if (made != want)
        {
            return made;
        }
        return 0;
    }
#endif
    void t_task_authority()
    {
        TAP_ASK(.tasks = 2);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        uint32_t const drops[] = {KOS_AUTH_TASKS, KOS_AUTH_IRQ, 0u};
        for (uint32_t const drop : drops)
        {
            PeerHex const word = peer_hex(drop);
            TAP_CHECK(PeerRun("tauth", word.s).start(&t) == 0);
            int const rc = peer_dead_status(t);
            TAP_CHECK(task_end(&t) == 0);
            tap::diag("without 0x%x: %d", static_cast<unsigned>(drop), rc);
            TAP_CHECK(rc == 0);
        }
    }

    // --- Peripheral enable: possession is the whole gate ------------------------
    // kos_periph_enable and kos_periph_disable name a device window by its place in the
    // caller's task's list, and no authority bit gates them. The place check runs before the
    // chip backend, so both halves stop in kernel code and never reach silicon. The peer holds
    // a memory window at place 0 and nothing at place 1: on a region board the memory window
    // is a region seated at a place like a device's, which pins the ARCH_MPU_DEV filter.
    constexpr int PE_UNHELD_OK = 1 << 0;
    constexpr int PE_RAM_OK = 1 << 1;
    constexpr int PD_UNHELD_OK = 1 << 2;
    constexpr int PD_RAM_OK = 1 << 3;
    constexpr int PE_CLOCK_OK = 1 << 4;
    constexpr RamAsk PE_RAM = {ST_GRANULES(1)};
#if KICKOS_SELFTEST_PEER
    // The bit of each refusal that answered -KOS_EBADF, or of a clock that read 0.
    int periph_enable_peer()
    {
        int seen = 0;
        if (kos_periph_enable(1) == -KOS_EBADF)
        {
            seen |= PE_UNHELD_OK;
        }
        if (kos_periph_disable(1) == -KOS_EBADF)
        {
            seen |= PD_UNHELD_OK;
        }
        if (kos_periph_enable(0) == -KOS_EBADF)
        {
            seen |= PE_RAM_OK;
        }
        if (kos_periph_disable(0) == -KOS_EBADF)
        {
            seen |= PD_RAM_OK;
        }
        if (kos_periph_clock_hz(0) == 0u and kos_periph_clock_hz(1) == 0u)
        {
            seen |= PE_CLOCK_OK;
        }
        return seen;
    }
#endif
    void t_periph_enable_unheld()
    {
        TAP_ASK(.tasks = 1);
        void* const blk = st_ram<PE_RAM, 0>();
        TAP_CHECK(blk != nullptr);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        kos_window const mem = {blk, static_cast<uint32_t>(arena_granule()), 0u, KOS_WINDOW_MEMORY, 0};
        TAP_CHECK(PeerRun("pe").windows(&mem, 1).start(&t) == 0);
        int const seen = peer_dead_status(t);
        tap::diag("answered as stated: 0x%x", static_cast<unsigned>(seen));
        TAP_CHECK(seen == (PE_UNHELD_OK | PE_RAM_OK | PD_UNHELD_OK | PD_RAM_OK | PE_CLOCK_OK));
    }

    // --- Privileged register write: the same possession gate, plus the refusal ------
    // Arm 2 finds its DEV window by TRYING the create; a board that mints no window reports
    // PARTIAL. Where the build names a device (KICKOS_SELFTEST_PERIPH_BASE) the window is that
    // device's, and the arm also drives its enable and disable: a block the discovery found is
    // never gated. Arm 3 runs from the UNHELD worker, alignment being checked before the place.
    // Arm 4 reuses arm 2's window, at place 0 of its holder's task. PRW_OFFSET MUST be 4-aligned or
    // arm 2 stops short of the chip layer, and the BASE keeps it unnameable: the discovery loop
    // steps 0x1000 and the tree's only allowlist is XMC4800's.
    constexpr uint32_t PRW_OFFSET = 0x4u;
#if defined(KICKOS_SELFTEST_PERIPH_BASE)
    constexpr uint32_t PRW_WIN = KICKOS_SELFTEST_PERIPH_SIZE;
#else
    // Pow2 >= the 32 B PMSA minimum; the discovery step is a multiple of it, so every
    // candidate base stays WIN-aligned (PMSA masks an unaligned base down).
    constexpr uint32_t PRW_WIN = 0x100u;
#endif
    // The unheld worker's bits come back in one byte of .bss, which comes out of the arena on the
    // smallest parts, and the holder's as its end status.
    constexpr uint8_t PRW_UNHELD_OK = 1u << 0;     // arm 1: a place with no window refused
    constexpr uint8_t PRW_HELD_RAN = 1u << 1;      // arm 2: a window was minted
    constexpr uint8_t PRW_HELD_OK = 1u << 2;       // arm 2: declined by the chip layer
    constexpr uint8_t PRW_MISALIGNED_OK = 1u << 3; // arm 3: offset not 4-aligned
    constexpr uint8_t PRW_GATE_OK = 1u << 4;       // arm 2: enable and disable reach the seam
    constexpr uint8_t PRW_PAST_END_OK = 1u << 5;   // arm 4: first word beyond the window
    constexpr uint8_t PRW_FAR_OK = 1u << 6;        // arm 4: the last aligned offset there is
    constexpr uint8_t PRW_OTHER_OK = 1u << 7;      // arm 4: the place after the window's
    Atomic<uint8_t, Order::RELAXED> g_prw{0};
#if KICKOS_SELFTEST_PEER
    // Past the seam: every answer but the place's and the bound's.
    bool prw_reached(int32_t rc)
    {
        return rc != -KOS_EBADF and rc != -KOS_EINVAL;
    }
    int periph_reg_write_held()
    {
        int seen = PRW_HELD_RAN;
        int32_t const held = kos_periph_reg_write(0, PRW_OFFSET, 0);
        if (held == -KOS_ENOTSUP or held == -KOS_EPERM)
        {
            seen |= PRW_HELD_OK;
        }
        // The last whole word of the window reaches the chip layer, and the next does not.
        if (prw_reached(kos_periph_reg_write(0, PRW_WIN - 4u, 0))
            and kos_periph_reg_write(0, PRW_WIN, 0) == -KOS_EINVAL)
        {
            seen |= PRW_PAST_END_OK;
        }
        if (kos_periph_reg_write(0, 0xFFFFFFFCu, 0) == -KOS_EINVAL)
        {
            seen |= PRW_FAR_OK;
        }
        if (kos_periph_reg_write(1, PRW_OFFSET, 0) == -KOS_EBADF)
        {
            seen |= PRW_OTHER_OK;
        }
#if defined(KICKOS_SELFTEST_PERIPH_BASE)
        // Disable first: nothing has enabled the block. The place beside it reaches no seam.
        if (prw_reached(kos_periph_disable(0)) and prw_reached(kos_periph_enable(0))
            and prw_reached(kos_periph_disable(0)) and kos_periph_enable(1) == -KOS_EBADF
            and kos_periph_disable(1) == -KOS_EBADF)
        {
            seen |= PRW_GATE_OK;
        }
#endif
        return seen;
    }
#endif
    void periph_reg_write_worker(void*)
    {
        uint32_t seen = 0;
        if (kos_periph_reg_write(0, PRW_OFFSET, 0) == -KOS_EBADF)
        {
            seen |= PRW_UNHELD_OK;
        }
        // Checked from a caller holding NO window, which is what makes it discriminate: it
        // runs AHEAD of the place, so dropping the check answers -KOS_EBADF.
        if (kos_periph_reg_write(0, 0x2u, 0) == -KOS_EINVAL)
        {
            seen |= PRW_MISALIGNED_OK;
        }
        g_prw = static_cast<uint8_t>(seen);
    }
    void t_periph_reg_write_unheld()
    {
        TAP_ASK(.workers = 1, .tasks = 1);
        kos::thread::Handle w;
        kos_task_t holder = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w) and hold.task(&holder));
        w = kos::thread::create(periph_reg_write_worker, nullptr, "prwW", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        w = kos::thread::Handle();
        uint8_t const prw = g_prw;
        TAP_CHECK((prw & PRW_UNHELD_OK) != 0);
        // Arm 3: no DEV window needed, so these run on EVERY board including the ones
        // that mint none.
        TAP_CHECK((prw & PRW_MISALIGNED_OK) != 0);

        // Arms 2 and 4 share one window.
#if defined(KICKOS_SELFTEST_PERIPH_BASE)
        DeviceWindow const regs(KICKOS_SELFTEST_PERIPH_BASE, PRW_WIN);
        int held = PeerRun("prwh").windows(regs.list(), 1).start(&holder);
        TAP_CHECK(held == 0);
#else
        int held = -KOS_EINVAL;
        for (uintptr_t b = ST_DEV_BASE; b < ST_DEV_BASE + ST_DEV_SPAN; b += 0x1000u)
        {
            held = PeerRun("prwh").windows(DeviceWindow(b, PRW_WIN).list(), 1).start(&holder);
            if (held == 0 or held == -KOS_ENOMEM)
            {
                break;
            }
        }
#endif
        // A window the space cannot map also answers -KOS_ENOMEM: the same create without it
        // tells the two apart.
        if (held == -KOS_ENOMEM)
        {
            TAP_CHECK(PeerRun("nop").start(&holder) == 0);
            TAP_CHECK(peer_dead_status(holder) == 0);
        }
        if (held != 0)
        {
            // The sim admits exactly one DEV window shape (64 KiB, at the base its fake
            // register block landed on), and PRW_WIN is not it, so this discovery loop
            // finds nothing there.
            tap::partial("board mints no free DEV window, so the held arm runs on enforcing "
                         "boards (e.g. the qemu base variant) and, on the host, in "
                         "periph_reg_write_mask");
            return;
        }
        int const prw_held = peer_dead_status(holder);
        TAP_CHECK(prw_held >= 0);
        TAP_CHECK((prw_held & PRW_HELD_RAN) != 0);
        TAP_CHECK((prw_held & PRW_HELD_OK) != 0);
        // Arm 4. -KOS_ENOTSUP on either of these would mean the offset reached the chip
        // layer, so they discriminate on a board with a backend AND on one without.
        TAP_CHECK((prw_held & PRW_PAST_END_OK) != 0);
        TAP_CHECK((prw_held & PRW_FAR_OK) != 0);
        TAP_CHECK((prw_held & PRW_OTHER_OK) != 0);
#if defined(KICKOS_SELFTEST_PERIPH_BASE)
        TAP_CHECK((prw_held & PRW_GATE_OK) != 0);
#endif
    }

    // --- The allowlist and its value mask, reached on the host ---------------------
#if KICKOS_ARCH_SIM
    // Sim models a privileged-write register block to test allowlist and mask
    // checks. It cannot model the bus privilege rule, so use read-back to check
    // the helper's writes. Other than XMC4800, hardware targets return ENOTSUP.
    // Keep the PVS constants equal to sim.cc's SIM_PVREG_WINDOW and allowlist. The block's address is
    // the chip file's, and a holder reaches it where kos_window_get says.
    constexpr uintptr_t PVS_BASE = KICKOS_SELFTEST_DEV_BASE;
    constexpr uint32_t PVS_WIN = 0x10000u;       // the only DEV window shape the sim admits
    constexpr uint32_t PVS_REG = 0x010u;         // the masked entry, inside the window
    constexpr uint32_t PVS_UNLISTED = 0x014u;    // inside the window, not on the table
    constexpr uint32_t PVS_BEYOND = PVS_WIN;     // on the table, OUTSIDE the window
    constexpr uint32_t PVS_MASK = 0x0000C3FFu;   // the entry's whole grant
    constexpr uint32_t PVS_IN = 0x000080FFu;     // a strict subset of it
    // Bit 16 is outside the mask, and the in-mask bits differ from PVS_IN, so a silent
    // TRIM of this value is distinguishable from the refusal by read-back alone.
    constexpr uint32_t PVS_OFF = 0x00010042u;
    constexpr unsigned PVS_RAN = 1u << 0;
    constexpr unsigned PVS_STORE_OK = 1u << 1;      // in-mask value accepted
    constexpr unsigned PVS_STORE_LANDED = 1u << 2;  // and read back exact
    constexpr unsigned PVS_FULLMASK_OK = 1u << 3;   // the whole mask is inside the grant
    constexpr unsigned PVS_OFF_REFUSED = 1u << 4;   // off-mask value -KOS_EPERM
    constexpr unsigned PVS_OFF_NOTRIM = 1u << 5;    // and the register kept its value
    constexpr unsigned PVS_UNLISTED_OK = 1u << 6;   // untabled offset refused, no store
    constexpr unsigned PVS_BEYOND_OK = 1u << 7;     // tabled but uncontained: -KOS_EINVAL
#if KICKOS_SELFTEST_PEER
    int pvs_holder()
    {
        kos_window held = {};
        if (kos_window_get(0, &held) != 0)
        {
            return 0;
        }
        unsigned seen = PVS_RAN;
        volatile uint32_t* const reg = reinterpret_cast<volatile uint32_t*>(reinterpret_cast<uintptr_t>(held.address) + PVS_REG);
        volatile uint32_t* const unlisted = reinterpret_cast<volatile uint32_t*>(reinterpret_cast<uintptr_t>(held.address) + PVS_UNLISTED);
        if (kos_periph_reg_write(0, PVS_REG, PVS_IN) == 0)
        {
            seen |= PVS_STORE_OK;
        }
        if (*reg == PVS_IN)
        {
            seen |= PVS_STORE_LANDED;
        }
        // The mask's own value must be admitted: this pins the refusal at the mask EDGE,
        // so a predicate that refuses more than (value & ~mask) cannot pass.
        if (kos_periph_reg_write(0, PVS_REG, PVS_MASK) == 0 and *reg == PVS_MASK)
        {
            seen |= PVS_FULLMASK_OK;
        }
        kos_periph_reg_write(0, PVS_REG, PVS_IN); // known word before the refusal
        if (kos_periph_reg_write(0, PVS_REG, PVS_OFF) == -KOS_EPERM)
        {
            seen |= PVS_OFF_REFUSED;
        }
        if (*reg == PVS_IN)
        {
            seen |= PVS_OFF_NOTRIM;
        }
        *unlisted = 0;
        if (kos_periph_reg_write(0, PVS_UNLISTED, 0x1u) == -KOS_EPERM
            and *unlisted == 0)
        {
            seen |= PVS_UNLISTED_OK;
        }
        // Named by the table, one word past the held window: the kernel's containment
        // check is the only thing that refuses it, and -KOS_EINVAL (not -KOS_EPERM)
        // is what proves the refusal came from there and not from the chip layer.
        if (kos_periph_reg_write(0, PVS_BEYOND, 0x1u) == -KOS_EINVAL)
        {
            seen |= PVS_BEYOND_OK;
        }
        return static_cast<int>(seen);
    }
    // Reports where the block's first window is, for tasks that hold none of it.
    int pvs_at() // caps: E(SIGNAL)@0
    {
        kos_window held = {};
        (void)kos_window_get(0, &held);
        uintptr_t const at = reinterpret_cast<uintptr_t>(held.address);
        return kos_send(child_cap(0), &at, sizeof(at), KOS_NEVER);
    }
#endif
    void t_periph_reg_write_mask()
    {
        TAP_ASK(.tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        int const rc = PeerRun("pvs").windows(DeviceWindow(PVS_BASE, PVS_WIN).list(), 1).start(&t);
        if (rc != 0)
        {
            tap::fail("no DEV window at the sim's fake register block (rc %d)", rc);
            return;
        }
        int const pvs = peer_dead_status(t);
        TAP_CHECK(pvs >= 0);
        TAP_CHECK((pvs & PVS_RAN) != 0);
        TAP_CHECK((pvs & PVS_STORE_OK) != 0);
        TAP_CHECK((pvs & PVS_STORE_LANDED) != 0);
        TAP_CHECK((pvs & PVS_FULLMASK_OK) != 0);
        TAP_CHECK((pvs & PVS_OFF_REFUSED) != 0);
        TAP_CHECK((pvs & PVS_OFF_NOTRIM) != 0);
        TAP_CHECK((pvs & PVS_UNLISTED_OK) != 0);
        TAP_CHECK((pvs & PVS_BEYOND_OK) != 0);
    }

    // --- Two device windows in one list, on the host ------------------------------------
    // The sim grants either half of its register span, so one list names both. A list naming
    // a half twice is refused though nothing holds it; the holder of both reaches the seam
    // through each place, the chip layer answering the second as the base it does not table;
    // and while it lives the second half alone is refused.
    constexpr uint32_t WL_FIRST_OK = 1u << 0;
    constexpr uint32_t WL_SECOND_OK = 1u << 1;
    constexpr uint32_t WL_ADDR_OK = 1u << 2; // each window answers at its place, nothing past
#if KICKOS_SELFTEST_PEER
    int wl_holder() // caps: E(SIGNAL)@0
    {
        uint32_t seen = 0;
        if (kos_periph_reg_write(0, PVS_REG, PVS_IN) == 0)
        {
            seen |= WL_FIRST_OK;
        }
        if (kos_periph_reg_write(1, PVS_REG, PVS_IN) == -KOS_EPERM
            and kos_periph_reg_write(2, PVS_REG, PVS_IN) == -KOS_EBADF)
        {
            seen |= WL_SECOND_OK;
        }
        kos_window first = {};
        kos_window second = {};
        kos_window none = {};
        if (kos_window_get(0, &first) == 0 and first.address != nullptr and first.size == PVS_WIN
            and kos_window_get(1, &second) == 0 and reinterpret_cast<uintptr_t>(second.address) == reinterpret_cast<uintptr_t>(first.address) + PVS_WIN
            and kos_window_get(2, &none) == -KOS_EBADF)
        {
            seen |= WL_ADDR_OK;
        }
        (void)kos_send(child_cap(0), &seen, sizeof(seen), KOS_NEVER);
        while (true)
        {
            kos_sleep_for(kos_s(1));
        }
    }
    // Ends holding the call, whose caller the teardown answers -KOS_EPIPE.
    int wl_server() // caps: E(WAIT)@0
    {
        char b[4];
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, child_cap(0), 0, KOS_NEVER);
        (void)kos_reply_recv(KOS_REPLY_NONE, b, kos_call_lens_pack(0, sizeof(b)), &o);
        return 0;
    }
#endif
    void t_window_list()
    {
        TAP_ASK(.tasks = 2, .endpoints = 1);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        kos_task_t other = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.task(&t) and hold.task(&other));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        DeviceWindow const lower(PVS_BASE, PVS_WIN);
        DeviceWindow const upper(PVS_BASE + PVS_WIN, PVS_WIN);
        kos_window const dup[] = {lower.w, lower.w};
        TAP_CHECK(PeerRun("nop").windows(dup, 2).start(&t) == -KOS_EBUSY);
        kos_window const both[] = {lower.w, upper.w};
        kos_cap_grant const signals[] = {{ep, KOS_CAP_SIGNAL}};
        TAP_CHECK(PeerRun("wlh").caps(signals, 1).windows(both, 2).start(&t) == 0);
        uint32_t wl = 0;
        TAP_CHECK(report_await(ep, &wl, sizeof(wl)));
        TAP_CHECK(PeerRun("nop").windows(upper.list(), 1).start(&other) == -KOS_EBUSY);
        TAP_CHECK(task_end(&t) == 0);
        TAP_CHECK((wl & WL_FIRST_OK) != 0);
        TAP_CHECK((wl & WL_SECOND_OK) != 0);
        TAP_CHECK((wl & WL_ADDR_OK) != 0);

        // The server ends holding main's call: the call is answered, and once the server's death
        // is told its window is free.
        kos_cap_grant const waits[] = {{ep, KOS_CAP_WAIT}};
        TAP_CHECK(PeerRun("wls").caps(waits, 1).windows(lower.list(), 1).start(&t) == 0);
        char b[4] = {};
        int32_t const call = kos_call(ep, b, sizeof(b), sizeof(b), after_us(STALL_TOLERANT_US));
        TAP_CHECK(peer_dead_status(t) == 0);
        int const respawn = PeerRun("nop").windows(lower.list(), 1).try_start("peer1", &other);
        TAP_CHECK(call == -KOS_EPIPE);
        TAP_CHECK(respawn == 0);
    }
#endif // KICKOS_ARCH_SIM

    // --- Join: the death is observed, and an unreclaimed exit still resolves ----
    // Generous, and only ever spent by a refusal: every join it bounds must answer without
    // parking, so an expiry here is the failure and not the schedule.
    constexpr uint32_t JOIN_GENEROUS_US = 60000;

    Atomic<int, Order::RELAXED> g_join_ran{0};
    constexpr int JOIN_EXIT_CODE = -7; // any int is a code, a negative one included
    void join_target(void*)
    {
        g_join_ran = 1;
        kos_exit(JOIN_EXIT_CODE);
    }

    // caps: none. Exists only to occupy a slot and free it again.
    void join_probe(void*) {}

    // A sibling is admitted where main created it and not main: the join parks on main, which
    // outlives the bound. Issued from a CHILD because main naming itself is the -KOS_EDEADLK case
    // below and would witness nothing about the gate.
    constexpr uint32_t JOIN_SIBLING_US = 2000;
    void join_sibling(void*)
    {
        char c = 'x';
        int const rc = kos_thread_join(g_main, nullptr, after_us(JOIN_SIBLING_US));
        if (rc == -KOS_ETIMEDOUT)
        {
            c = 'T';
        }
        else if (rc == -KOS_EPERM)
        {
            c = 'P';
        }
        log_put(c);
    }

#if KICKOS_SELFTEST_PEER
    // A thread of another task, which main's task did not create either, names main.
    int join_foreign_task(char const* who)
    {
        if (kos_thread_join(static_cast<kos_thread_t>(peer_word(who)), nullptr,
                            after_us(JOIN_GENEROUS_US))
            == -KOS_EPERM)
        {
            return 0;
        }
        return 1;
    }
#endif

    void t_thread_join()
    {
        TAP_CHECK(g_main != KOS_THREAD_NONE);
        TAP_ASK(.workers = 1);
        log_reset();
        g_join_ran = 0;
        kos::thread::Handle w;
        kos::thread::Handle s;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w) and hold.thread(&s));
        w = irq_spawn(join_target, nullptr, "join", TAP_PRIO_AFTER);
        TAP_CHECK(w.valid());
        // The parked path: the target has not run when the join is entered.
        int parked_status = -99;
        int const parked_rc =
            w.join_for(std::chrono::microseconds{STALL_TOLERANT_US}, &parked_status);
        int const ran = g_join_ran;
        TAP_CHECK(parked_rc == 0 and parked_status == JOIN_EXIT_CODE);
        TAP_CHECK(ran == 1);
        // The generation bumps at RECLAIM and not at exit, and main has spawned nothing
        // since, so this handle still names the slot its EXITED occupant holds. The bound
        // is what makes the case total instead of a hang: a kernel that read that state as
        // "still running" answers -KOS_ETIMEDOUT here, and one that read it as a stale
        // handle answers -KOS_EBADF.
        int exited_status = -99;
        int const exited_rc =
            kos_thread_join(w.id(), &exited_status, after_us(JOIN_GENEROUS_US));
        TAP_CHECK(exited_rc == 0 and exited_status == JOIN_EXIT_CODE);
        w = kos::thread::Handle();
        // Refusals that need no target thread: a handle the pool never seats, one whose
        // index is past every slot, and main naming itself.
        TAP_CHECK(kos_thread_join(KOS_THREAD_NONE, nullptr, after_us(JOIN_GENEROUS_US)) == -KOS_EBADF);
        TAP_CHECK(kos_thread_join(0x7fffffffu, nullptr, after_us(JOIN_GENEROUS_US)) == -KOS_EBADF);
        int refused_status = -99;
        TAP_CHECK(kos_thread_join(g_main, &refused_status, after_us(JOIN_GENEROUS_US))
                      == -KOS_EDEADLK
                  and refused_status == -99);
        s = kos::thread::create(join_sibling, nullptr, "jsib", 10);
        TAP_CHECK(s.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(log_eq("T")); // the task is the gate, not parenthood
    }

    void t_join_foreign_task()
    {
        TAP_ASK(.tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        PeerHex const main_id = peer_hex(g_main);
        TAP_CHECK(PeerRun("jft", main_id.s).start(&t) == 0);
        TAP_CHECK(peer_dead_status(t) == 0);
    }

    // --- Join: a handle whose slot changed hands --------------------------------
    // ThreadPool::resolve has two ways to answer nullptr, and t_thread_join's refusals reach only
    // the first (KOS_THREAD_NONE and 0x7fffffff both mask to an index no pool seats). The
    // second is reached by RECLAIM: the pool hands out the LOWEST exited slot, so the second
    // spawn lands on the first target's slot and bumps its generation, leaving the first
    // handle with a seated index and a generation nothing holds.
    // Reclamation is LAZY, at the next spawn, and WHICH slot that spawn takes is not
    // promised: an exited neighbour at a lower index takes it instead, and the stale handle
    // then still names its own seated occupant, which answers 0 rather than -EBADF. So the
    // reseat is established as a FACT from the handle layout (sys/abi.h, 16 index bits under
    // 16 generation bits) before it is asserted on, and a probe that landed elsewhere is
    // PARKED rather than joined, or the allocator hands the same wrong slot back every retry.
    constexpr kos_thread_t JOIN_SLOT_MASK = 0xFFFFu;
    constexpr int JOIN_RESEAT_TRIES = 3;

    kos_sem_t g_join_gate = KOS_SEM_INIT(0);
    void join_holder(void*)
    {
        kos_sem_wait(&g_join_gate, KOS_NEVER);
    }

    void t_join_stale_gen()
    {
        TAP_ASK(.workers = JOIN_RESEAT_TRIES);
        kos::thread::Handle first;
        kos::thread::Handle probes[JOIN_RESEAT_TRIES];
        ArmHold hold;
        TAP_HOLD(hold.thread(&first));
        for (int i = 0; i < JOIN_RESEAT_TRIES; i++)
        {
            TAP_HOLD(hold.thread(&probes[i]));
        }
        first = kos::thread::create(join_probe, nullptr, "jgn1", 10);
        TAP_CHECK(first.valid());
        kos_thread_t const stale = first.id();
        TAP_CHECK(thread_end(&first) == 0); // EXITED, and its slot is now reclaimable
        TAP_CHECK(kos_sem_init(&g_join_gate, 0) == 0);
        int made = 0;
        int reseated = -1;
        for (int i = 0; i < JOIN_RESEAT_TRIES; i++)
        {
            probes[i] = kos::thread::create(join_holder, nullptr, "jgn2", 10);
            TAP_CHECK(probes[i].valid());
            made++;
            if ((probes[i].id() & JOIN_SLOT_MASK) == (stale & JOIN_SLOT_MASK))
            {
                reseated = i;
                break;
            }
        }
        // The claim, made only where the premise is a fact: the reseating spawn bumped the
        // generation, so the old handle carries an index the pool DOES seat and a generation
        // nothing holds, which is ThreadPool::resolve's second nullptr branch and no other.
        int stale_rc = 0;
        kos_thread_t reseated_id = KOS_THREAD_NONE;
        if (reseated >= 0)
        {
            reseated_id = probes[reseated].id();
            stale_rc = kos_thread_join(stale, nullptr, after_us(JOIN_GENEROUS_US));
        }
        for (int i = 0; i < made; i++)
        {
            TAP_CHECK(kos_sem_post(&g_join_gate) == 0);
        }
        TAP_CHECK(hold.joined());
        if (reseated < 0)
        {
            // Vacuity, not provisioning: whether a spawn lands on the freed slot depends on
            // what else is live at that instant, so this fires on a loaded box and not on an
            // idle one. A declared skip would have to be present every run to mean anything.
            TAP_SKIP_VACUOUS("%d spawn(s) all landed on slots other than 0x%x, so no handle with "
                             "a seated index and a dead generation was ever constructed",
                             made, static_cast<unsigned>(stale & JOIN_SLOT_MASK));
            return;
        }
        TAP_CHECK(reseated_id != stale); // same index, and the generation moved
        TAP_CHECK(stale_rc == -KOS_EBADF);
    }

    // --- Join: the freed slot taken before the joiner runs ----------------------
    // The taker joins the same target from above main, so one exit wakes both and the taker runs
    // first: it spawns onto the freed slot a thread that exits with a code of its own.
    constexpr int JOIN_TAKEN_CODE = 6;
    constexpr uint8_t JOIN_TAKER_PRIO = 10;
    kos_thread_t g_join_freed = KOS_THREAD_NONE;
    volatile bool g_join_taken = false;

    void join_occupant(void*)
    {
        kos_exit(JOIN_TAKEN_CODE);
    }

    void join_taker(void*)
    {
        if (kos_thread_join(g_join_freed, nullptr, after_us(STALL_TOLERANT_US)) != 0)
        {
            return;
        }
        kos::thread::Handle const o =
            irq_spawn(join_occupant, nullptr, "jocc", JOIN_TAKER_PRIO + 1);
        int status = 0;
        g_join_taken = o.valid()
                       and (o.id() & JOIN_SLOT_MASK) == (g_join_freed & JOIN_SLOT_MASK)
                       and kos_thread_join(o.id(), &status, KOS_POLL) == 0
                       and status == JOIN_TAKEN_CODE;
    }

    void t_join_slot_taken()
    {
        TAP_ASK(.workers = 2);
        g_join_taken = false;
        kos::thread::Handle w;
        kos::thread::Handle taker;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w) and hold.thread(&taker));
        w = irq_spawn(join_target, nullptr, "join", TAP_PRIO_AFTER);
        TAP_CHECK(w.valid());
        g_join_freed = w.id();
        taker = irq_spawn(join_taker, nullptr, "jtkr", JOIN_TAKER_PRIO);
        TAP_CHECK(taker.valid());
        int status = -99;
        int const rc = w.join_for(std::chrono::microseconds{STALL_TOLERANT_US}, &status);
        bool const taken = g_join_taken;
        TAP_CHECK(hold.joined());
        TAP_CHECK(rc == 0 and status == JOIN_EXIT_CODE);
        if (not taken)
        {
            TAP_SKIP_VACUOUS("no thread took slot 0x%x and exited ahead of the joiner",
                             static_cast<unsigned>(g_join_freed & JOIN_SLOT_MASK));
        }
    }

    // --- Join: a target that outlives its deadline ------------------------------
    constexpr uint32_t JOIN_TIMEOUT_US = 4000;

    void join_slow(void*)
    {
        kos_sem_wait(&g_join_gate, KOS_NEVER);
    }

    void t_join_timeout()
    {
        TAP_ASK(.workers = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        TAP_CHECK(kos_sem_init(&g_join_gate, 0) == 0);
        w = irq_spawn(join_slow, nullptr, "jslo", TAP_PRIO_AFTER);
        TAP_CHECK(w.valid());
        kos_monotonic_t const t0 = kos_monotonic_now();
        int const rc = w.join_for(std::chrono::microseconds{JOIN_TIMEOUT_US});
        uint32_t const waited_us =
            static_cast<uint32_t>(kos_between(t0, kos_monotonic_now()).ns / 1000ull);
        TAP_CHECK(rc == -KOS_ETIMEDOUT); // the target is still running, and nothing waits on it
        // Both clock reads bracket the syscall, so this cannot pass on a deadline the
        // kernel fired immediately.
        TAP_CHECK(waited_us >= JOIN_TIMEOUT_US);
        TAP_CHECK(kos_sem_post(&g_join_gate) == 0);
        // The expiry cleared the wait edge, so the target's exit sweep finds nothing to
        // wake and this is a FRESH park. It must still be woken by that same exit.
        TAP_CHECK(thread_end(&w) == 0);
    }

    // --- Tasks: the handle codec, the owner gate, and the group kill ----------
    //
    // A task handle carries a generation over a BIASED index, so the all-zero word is
    // KOS_TASK_NONE and no live task is ever named by it. The gate is the owner's and takes
    // a second task to witness, so this arm covers what one thread can see: every refusal
    // the codec produces, that a slay answers at once and keeps the hold until the death a watch
    // armed before it waits for, and that the handle names nothing once that death arrives.
    void t_task_handles()
    {
        TAP_ASK(.tasks = 1, .notifies = 1);
        kos_task_t task = KOS_TASK_NONE;
        kos_cap_t n = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&task) and hold.notify(&n));
        // The out-pointer is validated BEFORE the task exists: a null one is malformed and a
        // misaligned one would take a privileged store the kernel must not make. Checked first,
        // because a create that cannot deliver its handle leaves a task nothing can name.
        char const* hold_argv[] = {"peer", "hold", nullptr};
        kos_task_params p{};
        p.argv = hold_argv;
        TAP_CHECK(kos_task_create(PEER_PROGRAM, &p, nullptr) == -KOS_EINVAL);
        TAP_CHECK(PeerRun("hold").start(&task) == 0);
        TAP_CHECK(task != KOS_TASK_NONE); // the bias is what makes this assertion possible
        // The two words nothing can mint: the sentinel, and a generation the slot never held.
        TAP_CHECK(kos_task_slay(KOS_TASK_NONE) == -KOS_EBADF);
        TAP_CHECK(kos_task_slay(task ^ 0xFFFF0000u) == -KOS_EBADF);
        // An out-of-range index, whatever generation rides it.
        TAP_CHECK(kos_task_slay(0x0000FFFFu) == -KOS_EBADF);
        // The idle and root tasks are unnameable: idle's task is created first and root's second, so
        // slots 0 and 1 hold them and the biased codec names those two handles 1 and 2 at
        // generation 0. Neither slot is ever freed. Idle's carries the KERNEL domain, the
        // whole arena at R|W, so a handle that resolved would hand an unprivileged thread
        // the arena.
        TAP_CHECK(kos_task_slay(1u) == -KOS_EBADF);
        TAP_CHECK(kos_task_slay(2u) == -KOS_EBADF);
        TAP_CHECK(kos_notify_create(&n) == 0);
        TAP_CHECK(kos_watch(KOS_WATCH_TASK, KOS_TASK_DEAD, task, n, nullptr) == 0);
        kos_task_t const killed = task;
        TAP_CHECK(kos_task_slay(task) == 0);
        task = KOS_TASK_NONE;
        // Ended and not dead while its member tears down, or already dead on another core.
        int const right_after = kos_task_state(killed, nullptr);
        TAP_CHECK((right_after >= 0 and (right_after & KOS_TASK_ENDED) != 0
                   and (right_after & KOS_TASK_DEAD) == 0)
                  or right_after == -KOS_EBADF);
        uint32_t bits = 0;
        TAP_CHECK(kos_notify_wait(n, 1u, after_us(ARM_SLAY_US), &bits) == 0 and bits == 1u);
        // Dead, the handle names nothing, to a read as to a second slay, which is not idempotent
        // and must not be.
        TAP_CHECK(kos_task_state(killed, nullptr) == -KOS_EBADF);
        TAP_CHECK(kos_task_slay(killed) == -KOS_EBADF);
    }

    // The gate is the owner task: a handle is no secret, the codec being guessable, and a thread of
    // another task that holds it is refused. It answers with a bit per refusal.
    constexpr int OG_SLAY = 1 << 0;
    constexpr int OG_STATE = 1 << 1;
    constexpr int OG_WATCH = 1 << 2;
#if KICKOS_KERNEL_CORES > 1
    constexpr int OG_CORES = 1 << 3;
#else
    constexpr int OG_CORES = 0; // no call to refuse
#endif
#if KICKOS_SELFTEST_PEER
    int og_stranger(char const* handle)
    {
        kos_task_t const t = static_cast<kos_task_t>(peer_word(handle));
        int refused = 0;
        if (kos_task_slay(t) == -KOS_EPERM)
        {
            refused |= OG_SLAY;
        }
        if (kos_task_state(t, nullptr) == -KOS_EPERM)
        {
            refused |= OG_STATE;
        }
        if (kos_watch(KOS_WATCH_TASK, 0, t, KOS_CAP_NONE, nullptr) == -KOS_EPERM)
        {
            refused |= OG_WATCH;
        }
#if KICKOS_KERNEL_CORES > 1
        if (kos_task_cores(t) == -KOS_EPERM)
        {
            refused |= OG_CORES;
        }
#endif
        return refused;
    }
#endif
    void t_task_owner_gate()
    {
        TAP_ASK(.tasks = 2);
        kos_task_t task = KOS_TASK_NONE;
        kos_task_t stranger = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&task) and hold.task(&stranger));
        TAP_CHECK(PeerRun("hold").start(&task) == 0);
        PeerHex const handle = peer_hex(task);
        TAP_CHECK(PeerRun("og", handle.s).start(&stranger) == 0);
        TAP_CHECK(peer_dead_status(stranger) == (OG_SLAY | OG_STATE | OG_WATCH | OG_CORES));
        TAP_CHECK(kos_task_state(task, nullptr) == KOS_TASK_LIVE);
        TAP_CHECK(task_end(&task) == 0);
    }

    // The end of the thread that made a task ends nothing: the task goes on, and any other thread
    // of the owner reads it, watches it and ends it.
    struct OmRun
    {
        kos_task_t task;
        kos_cap_t note;
        int started, state, watched, cores, slain;
    };
    void om_maker(void* arg)
    {
        OmRun* const r = static_cast<OmRun*>(arg);
        r->started = PeerRun("hold").start(&r->task);
    }
    void om_sibling(void* arg)
    {
        OmRun* const r = static_cast<OmRun*>(arg);
        r->state = kos_task_state(r->task, nullptr);
        r->watched = kos_watch(KOS_WATCH_TASK, KOS_TASK_DEAD, r->task, r->note, nullptr);
#if KICKOS_KERNEL_CORES > 1
        r->cores = kos_task_cores(r->task);
#endif
        r->slain = kos_task_slay(r->task);
    }
    void t_task_outlives_its_maker()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .notifies = 1);
        static OmRun r;
        r = {KOS_TASK_NONE, KOS_CAP_NONE, -99, -99, -99, 1, -99};
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.notify(&r.note) and hold.task(&r.task) and hold.thread(&w));
        TAP_CHECK(kos_notify_create(&r.note) == 0);
        w = kos::thread::create(om_maker, &r, "ommk", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(thread_end(&w) == 0);
        TAP_CHECK(r.started == 0);
        w = kos::thread::create(om_sibling, &r, "omsb", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(thread_end(&w) == 0);
        TAP_CHECK(r.state == KOS_TASK_LIVE);
        TAP_CHECK(r.watched == 0 and r.cores > 0 and r.slain == 0);
        uint32_t bits = 0;
        TAP_CHECK(kos_notify_wait(r.note, 1u, after_us(ARM_SLAY_US), &bits) == 0 and bits == 1u);
        TAP_CHECK(kos_task_state(r.task, nullptr) == -KOS_EBADF);
        r.task = KOS_TASK_NONE;
    }

#if KICKOS_HAVE_MPU || defined(KICKOS_SELFTEST_SPARE_DEV)
    // The end of a task ends the tasks it owns, whichever of its threads made them. peer0's worker
    // starts peer1 and ends; peer1 lives on until peer0 ends.
#if KICKOS_SELFTEST_PEER
    int32_t g_eo_started = -99;
    void eo_maker(void*)
    {
        kos_task_t t = KOS_TASK_NONE;
        g_eo_started = PeerRun("hold").try_start("peer1", &t);
    }
    int eo_owner() // caps: E(SIGNAL)@0, its release N(WAIT)@1
    {
        auto const w = kos::thread::create(eo_maker, nullptr, "eomk", 10);
        if (w.valid())
        {
            (void)w.join_for(std::chrono::microseconds{STALL_TOLERANT_US});
        }
        (void)kos_send(child_cap(0), &g_eo_started, sizeof(g_eo_started), after_us(STALL_TOLERANT_US));
        peer_park(child_cap(1));
        return 0;
    }
#endif
    void t_task_ends_with_its_owner()
    {
        TAP_ASK(.tasks = 2, .endpoints = 1, .notifies = 2, .peer_workers = 1);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_cap_t release = KOS_CAP_NONE;
        kos_task_t owner = KOS_TASK_NONE;
        kos_task_t next = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.cap(&release) and hold.task(&owner) and hold.task(&next));
        TAP_CHECK(kos_endpoint_create(&ep) == 0 and kos_notify_create(&release) == 0);
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL}, {release, KOS_CAP_WAIT}};
        TAP_CHECK(PeerRun("eo").caps(caps, 2).start(&owner) == 0);
        int32_t started = -99;
        TAP_CHECK(report_await(ep, &started, sizeof(started)));
        TAP_CHECK(started == 0);
        PeerRun again("nop");
        TAP_CHECK(again.try_start("peer1", &next) == -KOS_EBUSY);
        TAP_CHECK(kos_notify(release) == 0);
        TAP_CHECK(peer_dead_status(owner) == 0);
        again.p.instance = "peer1";
        TAP_CHECK(again.start(&next) == 0);
        TAP_CHECK(peer_dead_status(next) == 0);
    }
#endif

    // --- The creator's reports: the end, and the death ------------------------------------
    // A worker holding the task authority is the creator, so the reports go to whoever armed
    // and never to main by name.
    // It arms the watch with a badged copy of its notification and closes the copy: the watch
    // names the object, and the worker still waits on it through its own capability. The entry waits on an
    // endpoint, which reports nothing; its exit reports the end and then the death. The
    // "nothing" is read with no wait once the creator's send was taken, the entry then held on
    // the endpoint until the creator's next send there. The state follows each step, and a
    // released task answers -KOS_EBADF.
    constexpr uint32_t TW_BIT = 5;
    // A watch of the end and the death of `t`, a task of a program that names no ready endpoint.
    int tw_watch_ends(kos_task_t t, kos_cap_t note)
    {
        return kos_watch(KOS_WATCH_TASK, KOS_TASK_ENDED | KOS_TASK_DEAD, t, note, nullptr);
    }
    constexpr uint8_t TW_CREATOR_PRIO = 14;
    constexpr uint8_t TW_MEMBER_PRIO = 11;
    // The creator's steps: the start, five sends, and the ready, ended and dead waits.
    constexpr uint32_t TW_CHAIN = 9;
    // Above the creator's whole chain: no event the creator reads may be a member's timeout.
    constexpr uint32_t TW_MEMBER_US = (TW_CHAIN + 1u) * STALL_TOLERANT_US;
#if KICKOS_SELFTEST_PEER
    void tw_recv(kos_cap_t ep)
    {
        char b[4];
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, ep, KOS_RECV_NO_INFO, after_us(TW_MEMBER_US));
        (void)kos_reply_recv(KOS_REPLY_NONE, b, kos_call_lens_pack(0, sizeof(b)), &o);
    }
    int tw_member() // caps: served E(WAIT)@0, other E(WAIT)@1
    {
        peer_seat(TW_MEMBER_PRIO, TAP_PIN_CORE);
        tw_recv(child_cap(1));
        tw_recv(child_cap(1));
        tw_recv(child_cap(0));
        tw_recv(child_cap(0));
        tw_recv(child_cap(1));
        return 0;
    }
#endif
    struct TwRun
    {
        int setup, armed, closed, before, quiet, quiet_state, ready, ready_state, again, ended,
            ended_state, dead, dead_state, killed, stale;
        uint32_t ready_bits, ended_bits;
    };
    TwRun g_tw;
    void tw_play(kos_cap_t n, kos_cap_t ep, kos_cap_t other, TwRun* r,
                 kos_monotonic_t until)
    {
        uint32_t const mask = 1u << TW_BIT;
        uint32_t bits = 0;
        kos_cap_grant const caps[] = {{ep, KOS_CAP_WAIT}, {other, KOS_CAP_WAIT}};
        kos_task_t t = KOS_TASK_NONE;
        r->setup = PeerRun("tw").caps(caps, 2).notify(n).start(&t, "stserve");
        if (r->setup != 0)
        {
            return;
        }
        kos_cap_t badged = KOS_CAP_NONE;
        r->armed = kos_notify_badge(n, TW_BIT, &badged);
        if (r->armed == 0)
        {
            r->armed = kos_watch(KOS_WATCH_TASK, KOS_TASK_READY | KOS_TASK_ENDED | KOS_TASK_DEAD, t,
                                 badged, nullptr);
        }
        r->closed = kos_handle_close(badged);
        r->before = kos_task_state(t, nullptr);
        (void)kos_send(other, "x", 1, until);
        r->quiet = kos_notify_wait(n, mask, KOS_POLL, &bits);
        r->quiet_state = kos_task_state(t, nullptr);
        (void)kos_send(other, "x", 1, until);
        r->ready = kos_notify_wait(n, mask, until, &r->ready_bits);
        r->ready_state = kos_task_state(t, nullptr);
        (void)kos_send(ep, "x", 1, until);
        (void)kos_send(ep, "x", 1, until);
        r->again = kos_notify_wait(n, mask, KOS_POLL, &bits);
        (void)kos_send(other, "x", 1, until);
        r->ended = kos_notify_wait(n, mask, until, &r->ended_bits);
        r->ended_state = kos_task_state(t, nullptr);
        r->dead = 0;
        if (r->ended_state >= 0 and (r->ended_state & KOS_TASK_DEAD) == 0)
        {
            r->dead = kos_notify_wait(n, mask, until, &bits);
        }
        r->dead_state = kos_task_state(t, nullptr);
        r->killed = kos_task_slay(t);
        r->stale = kos_task_state(t, nullptr);
    }
    void tw_creator(void*)
    {
        kos_cap_t n = KOS_CAP_NONE;
        kos_cap_t ep = KOS_CAP_NONE;
        kos_cap_t other = KOS_CAP_NONE;
        if (kos_notify_create(&n) == 0
            and kos_endpoint_create(&ep) == 0 and kos_endpoint_create(&other) == 0)
        {
            tw_play(n, ep, other, &g_tw, deadline_in(TW_CHAIN * STALL_TOLERANT_US));
        }
        (void)kos_handle_close(n);
        (void)kos_handle_close(ep);
        (void)kos_handle_close(other);
    }
    void t_task_watch_reports()
    {
        // The creator's notification and two endpoints come out of main's task budgets.
        TAP_ASK(.workers = 2, .tasks = 1, .endpoints = 2, .notifies = 1);
        g_tw = {-99, -99, -99, -99, -99, -99, -99, -99, -99, -99, -99, -99, -99, -99, -99, 0u,
                0u};
        kos::thread::Handle w;
        ArmHold hold((TW_CHAIN + 1u) * STALL_TOLERANT_US);
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(tw_creator, nullptr, "twC", TW_CREATOR_PRIO,
                                {.core_mask = TAP_PIN_CORE});
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TwRun const r = g_tw;
        uint32_t const mask = 1u << TW_BIT;
        TAP_CHECK(r.setup == 0 and r.armed == 0 and r.closed == 0 and r.before == KOS_TASK_LIVE);
        TAP_CHECK(r.quiet == -KOS_EAGAIN and r.quiet_state == KOS_TASK_LIVE);
        TAP_CHECK(r.ready == 0 and r.ready_bits == mask
                  and r.ready_state == (KOS_TASK_LIVE | KOS_TASK_READY));
        TAP_CHECK(r.again == -KOS_EAGAIN);
        TAP_CHECK(r.ended == 0 and r.ended_bits == mask and r.ended_state >= 0
                  and (r.ended_state & KOS_TASK_ENDED) != 0);
        TAP_CHECK(r.dead == 0 and r.dead_state == (KOS_TASK_DEAD | KOS_TASK_ENDED));
        TAP_CHECK(r.killed == 0 and r.stale == -KOS_EBADF);
    }

    // --- A task ends with its entry, or with a member's fault -----------------------------
    // main creates each task, whose entry spawns the siblings sharing it. The entry's own exit,
    // by returning or through kos_exit, ends the task: its status is set and readable, the
    // watch is raised, and every other member is stopped at once, one running no system call
    // included. A sibling's own exit ends only the sibling; a sibling's fault ends the task with
    // the fault's status. The task is dead
    // once every member's teardown is done. Every reading is taken before any check, so a
    // failing check leaves nothing behind for the arms that follow.
    constexpr uint32_t TX_WAIT_US = STALL_TOLERANT_US;
    constexpr uint64_t TX_POLL_NS = 1000000ull;
    // The instant a TX_WAIT_US wait begun now gives up at, which every polling loop below
    // shares instead of counting passes.
    kos_monotonic_t tx_give_up()
    {
        return after_us(TX_WAIT_US);
    }
    constexpr int TX_ENTRY_EXIT = -3;
    constexpr int TX_SIBLING_EXIT = 7;
    Atomic<int32_t, Order::RELAXED> g_tx_sibling{-99};
    // Bounded: true once kos_task_state(t) carries every bit of `bits`.
    bool tx_await_until(kos_task_t t, int bits, kos_monotonic_t give_up)
    {
        while (true)
        {
            int const state = kos_task_state(t, nullptr);
            if (state >= 0 and (state & bits) == bits)
            {
                return true;
            }
            if (kos_monotonic_now().ns >= give_up.ns)
            {
                return false;
            }
            kos_sleep_for(kos_ns(TX_POLL_NS));
        }
    }
    bool tx_await(kos_task_t t, int bits)
    {
        return tx_await_until(t, bits, tx_give_up());
    }
    // Never enters the kernel once it runs, and counts its turns where a member of its own task
    // reads them.
#if KICKOS_SELFTEST_PEER
    // Never posted.
    kos_sem_t g_tx_never = KOS_SEM_INIT(0);
    volatile uint32_t g_tx_turns = 0;
    void tx_spins(void*)
    {
        while (true)
        {
            g_tx_turns = g_tx_turns + 1u;
        }
    }
    void tx_quits(void*)
    {
        kos_exit(TX_SIBLING_EXIT);
    }
#endif
    void tx_sibling(void* arg)
    {
        uintptr_t const t = reinterpret_cast<uintptr_t>(arg);
        int status = 0;
        g_tx_sibling = kos_task_state(static_cast<kos_task_t>(t), &status);
    }
    // Tells main on `ep` whether the spinner had spun.
    constexpr uint64_t TX_SPIN_NS = 5000000ull;
#if KICKOS_SELFTEST_PEER
    void tx_report_spun(kos_cap_t ep)
    {
        kos_sleep_for(kos_ns(TX_SPIN_NS));
        char spun = 'n';
        if (g_tx_turns != 0u)
        {
            spun = 's';
        }
        (void)kos_send(ep, &spun, 1, after_us(TX_WAIT_US));
    }
    int tx_entry_returns() // caps: E(SIGNAL)@0
    {
        peer_seat(10, TAP_PIN_CORE);
        (void)kos::thread::create(tx_spins, nullptr, "txs", KICKOS_PRIO_MIN,
                                  {.core_mask = TAP_PIN_CORE});
        tx_report_spun(child_cap(0));
        return 0;
    }
    int tx_entry_exits() // caps: E(SIGNAL)@0, main's go N(WAIT)@1
    {
        auto const quits = kos::thread::create(tx_quits, nullptr, "txq", 9);
        if (quits.valid())
        {
            (void)quits.join_for(std::chrono::microseconds{TX_WAIT_US});
        }
        (void)kos_send(child_cap(0), "r", 1, after_us(TX_WAIT_US));
        peer_park(child_cap(1));
        kos_exit(TX_ENTRY_EXIT);
    }
#endif
    // A timed receive of one byte on `ep`: what kos_reply_recv answered.
    int32_t tx_recv_one(kos_cap_t ep)
    {
        char r = 0;
        struct kos_reply_recv_opts o;
        kos_reply_recv_opts_init(&o, ep, KOS_RECV_NO_INFO, after_us(TX_WAIT_US));
        return kos_reply_recv(KOS_REPLY_NONE, &r, kos_call_lens_pack(0, 1), &o);
    }
    void t_task_exit_entry_return()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .endpoints = 1, .notifies = 1, .peer_workers = 1);
        kos_cap_t ready = KOS_CAP_NONE;
        kos_cap_t n = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        kos::thread::Handle sibling;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ready) and hold.notify(&n) and hold.task(&t)
                 and hold.thread(&sibling));
        TAP_CHECK(kos_endpoint_create(&ready) == 0);
        TAP_CHECK(kos_notify_create(&n) == 0);
        kos_cap_grant const caps[] = {{ready, KOS_CAP_SIGNAL}};
        TAP_CHECK(PeerRun("txret").caps(caps, 1).start(&t) == 0);
        constexpr uint32_t mask = 1u << TW_BIT;
        kos_cap_t badged = KOS_CAP_NONE;
        int armed = kos_notify_badge(n, TW_BIT, &badged);
        if (armed == 0)
        {
            armed = tw_watch_ends(t, badged);
        }
        (void)kos_handle_close(badged);
        g_tx_sibling = -99;
        sibling = kos::thread::create(tx_sibling,
                                      reinterpret_cast<void*>(static_cast<uintptr_t>(t)), "txx",
                                      10);
        TAP_CHECK(sibling.valid());
        TAP_CHECK(thread_end(&sibling, TX_WAIT_US) == 0);
        int live_status = -99;
        int const live = kos_task_state(t, &live_status);
        int status = -99;
        char spun = 0;
        bool const heard = report_await(ready, &spun, 1);
        uint32_t bits = 0;
        int const ended = kos_notify_wait(n, mask, after_us(TX_WAIT_US), &bits);
        int const state = kos_task_state(t, nullptr);
        bool const dead = tx_await(t, KOS_TASK_DEAD);
        int const later = kos_task_state(t, &status);
        kos_task_t const stale = t;
        int const slain = task_end(&t, TX_WAIT_US, n);
        TAP_CHECK(armed == 0);
        // A live task leaves the status untouched.
        TAP_CHECK(live >= 0 and (live & KOS_TASK_ENDED) == 0 and live_status == -99);
        TAP_CHECK(g_tx_sibling == live);
        TAP_CHECK(heard);
        if (spun != 's')
        {
            TAP_SKIP_VACUOUS("the sibling never ran its own code before the entry returned");
            return;
        }
        TAP_CHECK(ended == 0 and bits == mask and state >= 0 and (state & KOS_TASK_ENDED) != 0);
        TAP_CHECK(dead and later == (KOS_TASK_DEAD | KOS_TASK_ENDED));
        TAP_CHECK(status == 0);
        TAP_CHECK(slain == 0);
        int stale_status = -99;
        TAP_CHECK(kos_task_state(stale, &stale_status) == -KOS_EBADF and stale_status == -99);
    }
    void t_task_exit_member_exit()
    {
        TAP_ASK(.tasks = 1, .endpoints = 1, .notifies = 1, .peer_workers = 1);
        kos_cap_t ready = KOS_CAP_NONE;
        kos_cap_t go = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ready) and hold.cap(&go) and hold.task(&t));
        TAP_CHECK(kos_endpoint_create(&ready) == 0 and kos_notify_create(&go) == 0);
        kos_cap_grant const caps[] = {{ready, KOS_CAP_SIGNAL}, {go, KOS_CAP_WAIT}};
        TAP_CHECK(PeerRun("txexit").caps(caps, 2).start(&t) == 0);
        int32_t const said = tx_recv_one(ready);
        // The sibling has exited with its own code, and the task lives on.
        int status = -99;
        int const state = kos_task_state(t, &status);
        int const live_status = status;
        TAP_CHECK(kos_notify(go) == 0);
        bool const dead = tx_await(t, KOS_TASK_DEAD);
        int const final_state = kos_task_state(t, &status);
        int const killed = kos_task_slay(t);
        if (killed == 0)
        {
            t = KOS_TASK_NONE;
        }
        TAP_CHECK(said == 1);
        TAP_CHECK(state == KOS_TASK_LIVE and live_status == -99);
        TAP_CHECK(dead and final_state == (KOS_TASK_DEAD | KOS_TASK_ENDED));
        TAP_CHECK(status == TX_ENTRY_EXIT);
        TAP_CHECK(killed == 0);
    }

    // --- A start waits out a peer still dying ---------------------------------------------
    // peer0's entry returns while its worker, below main on main's core, has not run its
    // teardown: the task has ended and is not dead. A start of peer0 is refused; an instance
    // watch armed then raises its bit once the worker is dead, and the start after it lands on
    // peer0, whose budget seats the worker it spawns.
#if KICKOS_SELFTEST_PEER
    constexpr uint8_t PD_WORKER_PRIO = 9;
    void pd_parks(void*)
    {
        kos_sem_wait(&g_tx_never, KOS_NEVER);
    }
    int pd_slow_end()
    {
        (void)kos::thread::create(pd_parks, nullptr, "pdw", KICKOS_PRIO_MIN,
                                  {.core_mask = TAP_PIN_CORE});
        return 0;
    }
    void pd_worker(void*)
    {
    }
    // 0 once its worker ran, else the create that refused it.
    int pd_spawns()
    {
        kos::thread::Handle h = kos::thread::create(pd_worker, nullptr, "pdx", PD_WORKER_PRIO);
        if (not h.valid())
        {
            return h.error();
        }
        (void)h.join();
        return 0;
    }
#endif
    // A KOS_WATCH_INSTANCE watch of peer0 raising `badged`'s bit, its handle at *out.
    int pd_watch_peer0(kos_cap_t badged, kos_cap_t* out)
    {
        return kos_watch(KOS_WATCH_INSTANCE, KOS_INSTANCE_STARTABLE,
                         static_cast<uintptr_t>(kos_instance_find(PEER_PROGRAM, "peer0")), badged,
                         out);
    }
    void t_peer_start_waits_out_dying()
    {
        TAP_ASK(.tasks = 1, .notifies = 1, .caps = 2, .peer_workers = 1);
        kos_cap_t n = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        kos_task_t next = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.notify(&n) and hold.task(&t) and hold.task(&next));
        TAP_CHECK(kos_notify_create(&n) == 0);
        TAP_CHECK(PeerRun("pdslow").start(&t) == 0);
        constexpr uint32_t mask = 1u << TW_BIT;
        constexpr uint32_t startable = 1u << PEER_START_BIT;
        kos_cap_t badged = KOS_CAP_NONE;
        int armed = kos_notify_badge(n, TW_BIT, &badged);
        if (armed == 0)
        {
            armed = tw_watch_ends(t, badged);
        }
        (void)kos_handle_close(badged);
        uint32_t bits = 0;
        int const ended = kos_notify_wait(n, mask, after_us(TX_WAIT_US), &bits);
        int const state = kos_task_state(t, nullptr);
        PeerRun spawn("pdspawn");
        int const refused = spawn.try_start("peer0", &next);
        int watch = -KOS_EINVAL;
        kos_cap_t watch_cap = KOS_CAP_NONE;
        int waited = -KOS_EINVAL;
        uint32_t woke = 0;
        int started = refused;
        if (refused == -KOS_EAGAIN)
        {
            badged = KOS_CAP_NONE;
            int const minted = kos_notify_badge(n, PEER_START_BIT, &badged);
            if (minted == 0)
            {
                watch = pd_watch_peer0(badged, &watch_cap);
            }
            else
            {
                watch = minted;
            }
            (void)kos_handle_close(badged);
            if (watch == 0)
            {
                waited = kos_notify_wait(n, startable, after_us(TX_WAIT_US), &woke);
                (void)kos_handle_close(watch_cap);
                started = spawn.try_start("peer0", &next);
            }
        }
        // A create of peer0 ends its dead incarnation's hold.
        int const stale = kos_task_state(t, nullptr);
        if (stale == -KOS_EBADF)
        {
            t = KOS_TASK_NONE;
        }
        int status = PEER_UNDEAD;
        if (started == 0)
        {
            status = peer_dead_status(next);
        }
        TAP_CHECK(armed == 0 and ended == 0 and bits == mask);
        if (state < 0 or (state & KOS_TASK_DEAD) != 0)
        {
            TAP_SKIP_VACUOUS("peer0 was dead before the next start");
            return;
        }
        TAP_CHECK((state & KOS_TASK_ENDED) != 0);
        TAP_CHECK(refused == -KOS_EAGAIN);
        TAP_CHECK(watch == 0);
        TAP_CHECK(waited == 0 and woke == startable);
        TAP_CHECK(started == 0 and stale == -KOS_EBADF);
        TAP_CHECK(status == 0);
    }

    // --- A task is dead only once its members' teardown is done --------------------------
    // A creator calls the endpoint the entry alone receives on. The entry fills its table and
    // returns; its teardown closes that receive right first, which ends the call, and sweeps the
    // rest across lock gaps. The creator reads the task then: ended, no member, not yet dead.
    constexpr int TD_LOAD = 8;
    // The creator's steps: the start, the call, the death.
    constexpr uint32_t TD_CHAIN = 3;
    struct TdRun
    {
        int setup, called, mid, dead, final_state;
    };
    TdRun g_td;
    // TD_LOAD capabilities held at exit: one notification and its copies.
#if KICKOS_SELFTEST_PEER
    void td_load()
    {
        kos_cap_t base = KOS_CAP_NONE;
        if (kos_notify_create(&base) != 0)
        {
            return;
        }
        for (int i = 1; i < TD_LOAD; i++)
        {
            kos_cap_t copy = KOS_CAP_NONE;
            if (kos_notify_badge(base, 0u, &copy) != 0)
            {
                break;
            }
        }
    }
#endif
#if KICKOS_SELFTEST_PEER
    int td_entry() // caps: E(WAIT)@0
    {
        peer_seat(11, 1u);
        td_load();
        return 0;
    }
#endif
    void td_creator(void*)
    {
        kos_monotonic_t const until = deadline_in(TD_CHAIN * STALL_TOLERANT_US);
        kos_task_t t = KOS_TASK_NONE;
        kos_cap_t ep = KOS_CAP_NONE;
        if (kos_endpoint_create(&ep) == 0)
        {
            kos_cap_grant const caps[] = {{ep, KOS_CAP_WAIT}};
            g_td.setup = PeerRun("td").caps(caps, 1).start(&t);
            if (g_td.setup == 0)
            {
                g_td.setup = kos_cap_narrow(ep, KOS_CAP_SIGNAL);
            }
            if (g_td.setup == 0)
            {
                char b[4] = {};
                g_td.called = kos_call(ep, b, sizeof(b), sizeof(b), until);
                g_td.mid = kos_task_state(t, nullptr);
                g_td.dead = tx_await_until(t, KOS_TASK_DEAD, until);
                g_td.final_state = kos_task_state(t, nullptr);
            }
        }
        (void)kos_task_slay(t);
        (void)kos_handle_close(ep);
    }
    void t_task_dead_after_sweep()
    {
        // The creator's task and endpoint come out of main's task budgets.
        TAP_ASK(.workers = 2, .tasks = 1, .endpoints = 1);
        g_td = {-99, -99, -99, 0, -99};
        kos::thread::Handle w;
        ArmHold hold((TD_CHAIN + 1u) * STALL_TOLERANT_US);
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(td_creator, nullptr, "tdc", 12,
                                {.core_mask = 1u});
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TdRun const r = g_td;
        TAP_CHECK(r.setup == 0);
        TAP_CHECK(r.called < 0);
        TAP_CHECK(r.mid == KOS_TASK_ENDED);
        TAP_CHECK(r.dead == 1 and r.final_state == (KOS_TASK_DEAD | KOS_TASK_ENDED));
    }

#if KICKOS_FAULT_ISOLATION
    // KOS_TRAP_ILLEGAL in a thread beside the entry: this arch's encoding takes the fault path, which ends
    // the task with the fault's status.
#if KICKOS_SELFTEST_PEER
    void tx_driver_traps(void*)
    {
        KOS_TRAP_ILLEGAL();
    }
    // The trapping thread, named for the fault it takes, beside the entry.
    int tx_trap_task()
    {
        auto const m = kos::thread::create(tx_driver_traps, nullptr, "txtrap", 10);
        if (not m.valid())
        {
            return 1;
        }
        (void)m.join();
        return 1;
    }
#endif
    void t_task_exit_driver_trap()
    {
        TAP_ASK(.tasks = 1, .peer_workers = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        TAP_CHECK(PeerRun("txtrap").start(&t) == 0);
        bool const dead = tx_await(t, KOS_TASK_DEAD);
        int status = -99;
        int const got = kos_task_state(t, &status);
        int const killed = kos_task_slay(t);
        if (killed == 0)
        {
            t = KOS_TASK_NONE;
        }
        TAP_CHECK(dead);
        TAP_CHECK(state_ended(got) and status == KOS_EXIT_FAULT);
        TAP_CHECK(killed == 0);
    }
#endif
#if KICKOS_MEMORY_ENFORCED && KICKOS_FAULT_ISOLATION
    // main's reservation in `absent`, which no member of a peer reaches. Each peer reports over
    // the endpoint main passes it, its threads' shared word in its own statics.
    constexpr RamAsk TX_RAM = {64};
#if KICKOS_KERNEL_CORES > 1
    constexpr uint32_t TX_ONE_CORE = 1u;
#else
    constexpr uint32_t TX_ONE_CORE = 0u;
#endif

#if KICKOS_SELFTEST_PEER
    // The entry's and its siblings' report.
    struct TxShared
    {
        void* absent;
        int32_t volatile spinning;
    };
    TxShared g_txs = {nullptr, 0};
    void tx_spins_marked(void*)
    {
        g_txs.spinning = 1;
        tx_spins(nullptr);
    }
    // Waits for the spinner's first turn, or past the bound, and tells main on the endpoint.
    void tx_spun_send()
    {
        kos_monotonic_t const give_up = tx_give_up();
        while (g_txs.spinning == 0 and kos_monotonic_now().ns < give_up.ns)
        {
            kos_sleep_for(kos_ns(TX_POLL_NS));
        }
        char const spun = static_cast<char>('0' + g_txs.spinning);
        (void)kos_send(handed(0), &spun, 1, after_us(TX_WAIT_US));
    }
    // A sibling's fault, with the entry parked and a second sibling spinning with no system
    // call: the task ends with the fault's status and both are stopped at once, the entry never
    // getting back to its own code. The faulting sibling tells main the spinner had spun.
    void tx_touches_once_spinning(void*) // caps: E(SIGNAL)@0
    {
        tx_spun_send();
        *static_cast<volatile uint32_t*>(g_txs.absent) = 1u;
        kos_exit(TX_SIBLING_EXIT); // unreachable: the store faults
    }
    int tx_entry_waits(void (*faults)(void*)) // caps: E(SIGNAL | TRANSFER)@0
    {
        peer_seat(10, TX_ONE_CORE);
        (void)kos::thread::create(tx_spins_marked, nullptr, "txs", KICKOS_PRIO_MIN,
                                  {.core_mask = TX_ONE_CORE});
        (void)kos::thread::create(faults, nullptr, "txf", 9,
                                  {.core_mask = TX_ONE_CORE});
        // nothing posts it, and the sibling's fault slays this thread in it
        kos_sem_wait(&g_tx_never, KOS_NEVER);
        char const woke = 'w';
        (void)kos_send(child_cap(0), &woke, 1, after_us(TX_WAIT_US));
        return TX_ENTRY_EXIT;
    }
    int tx_member_touches(char const* absent) // caps: E(SIGNAL | TRANSFER)@0
    {
        g_txs.absent = reinterpret_cast<void*>(peer_word(absent));
        return tx_entry_waits(tx_touches_once_spinning);
    }
#if KICKOS_SELFTEST_WILD_SP
    // Off the thread's stack and inside the task's own data, so an entry that stacks a frame there
    // completes and the kernel's own test of the stack pointer is what refuses it.
    alignas(16) volatile unsigned char g_tx_off_stack[128];
    void tx_goes_wild_once_spinning(void*) // caps: E(SIGNAL)@0
    {
        tx_spun_send();
        uintptr_t const top = reinterpret_cast<uintptr_t>(&g_tx_off_stack[sizeof(g_tx_off_stack)]);
        // The syscall is KOS_SYS_MONOTONIC_NOW, and nothing runs on the moved SP behind it.
#if defined(__thumb__)
        __asm volatile("mov sp, %0\n movs r0, #12\n svc #0\n1: b 1b" ::"r"(top) : "r0", "memory");
#elif defined(__riscv)
        __asm volatile("mv sp, %0\n li a7, 12\n ecall\n1: j 1b" ::"r"(top) : "a7", "memory");
#elif defined(__RX__)
        __asm volatile("mov.l %0, r0\n mov.l #12, r1\n int #1\n1: bra 1b" ::"r"(top) : "r1", "memory");
#else
#error "KICKOS_SELFTEST_WILD_SP needs this ISA's spelling for moving SP"
#endif
    }
#endif
    kos_thread_t g_tx_entry = KOS_THREAD_NONE;
    // The spinner had spun, so the entry is parked.
    void tx_parked_kills(void*) // caps: E(SIGNAL)@0
    {
        tx_spun_send();
        (void)kos_thread_cancel(g_tx_entry, KOS_CANCEL_KILL);
    }
    // The entry, killed by a sibling while parked, faults on its way out.
    int tx_killed_faults(char const* absent) // caps: E(SIGNAL | TRANSFER)@0
    {
        peer_seat(10, TX_ONE_CORE);
        g_txs.absent = reinterpret_cast<void*>(peer_word(absent));
        g_tx_entry = kos_thread_self();
        (void)kos::thread::create(tx_spins_marked, nullptr, "txs", KICKOS_PRIO_MIN,
                                  {.core_mask = TX_ONE_CORE});
        (void)kos::thread::create(tx_parked_kills, nullptr, "txp", 9,
                                  {.core_mask = TX_ONE_CORE});
        kos_sem_wait(&g_tx_never, KOS_NEVER); // nothing posts it: the kill ends this wait
        *static_cast<volatile uint32_t*>(g_txs.absent) = 1u;
        return TX_ENTRY_EXIT; // unreachable: the store faults
    }
#endif
    void tx_member_fault(char const* role)
    {
        TAP_ASK(.tasks = 1, .endpoints = 1, .peer_workers = 2);
        kos_task_t t = KOS_TASK_NONE;
        kos_cap_t ep = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t) and hold.cap(&ep));
        void* const absent = st_ram<TX_RAM, 0>();
        TAP_CHECK(absent != nullptr and kos_endpoint_create(&ep) == 0);
        PeerHex const at = peer_hex(reinterpret_cast<uintptr_t>(absent));
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER}};
        TAP_CHECK(PeerRun(role, at.s).caps(caps, 1).start(&t) == 0);
        char spun = 0;
        bool const heard = report_await(ep, &spun, 1);
        bool const dead = tx_await(t, KOS_TASK_DEAD);
        int status = -99;
        int const got = kos_task_state(t, &status);
        int const killed = kos_task_slay(t);
        if (killed == 0)
        {
            t = KOS_TASK_NONE;
        }
        // An absence after the death, not an order: the entry never woke to report.
        char woke = 0;
        struct kos_reply_recv_opts lo;
        kos_reply_recv_opts_init(&lo, ep, KOS_RECV_NO_INFO, after_us(20000));
        bool const late = kos_reply_recv(KOS_REPLY_NONE, &woke, kos_call_lens_pack(0, 1), &lo) >= 0;
        TAP_CHECK(heard and spun == '1');
        TAP_CHECK(dead);
        TAP_CHECK(state_ended(got) and status == KOS_EXIT_FAULT);
        TAP_CHECK(killed == 0);
        TAP_CHECK(not late);
    }
    void t_task_exit_member_fault()
    {
        tx_member_fault("txmf");
    }
#if KICKOS_SELFTEST_WILD_SP
    // The same end where the kernel, and not a fault handler, stops the sibling: its system call
    // enters on a stack pointer outside its stack.
    void t_task_exit_member_wild_sp()
    {
        tx_member_fault("txws");
    }
#endif

    // The entry, killed by a sibling while parked, faults on its way out: the task ends, but the
    // fault is the canceller's doing and gives it no status. The fault stops the spinning
    // sibling at once, whose first turn tells main the entry has parked.
    void t_task_exit_cancelled_fault()
    {
        TAP_ASK(.tasks = 1, .endpoints = 1, .peer_workers = 2);
        kos_task_t t = KOS_TASK_NONE;
        kos_cap_t ep = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t) and hold.cap(&ep));
        void* const absent = st_ram<TX_RAM, 0>();
        TAP_CHECK(absent != nullptr and kos_endpoint_create(&ep) == 0);
        PeerHex const at = peer_hex(reinterpret_cast<uintptr_t>(absent));
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER}};
        // peer0, the instance whose fault the run permits.
        PeerRun run("txcf", at.s);
        run.p.instance = "peer0";
        TAP_CHECK(run.caps(caps, 1).start(&t) == 0);
        char spun = 0;
        bool const parked = report_await(ep, &spun, 1) and spun == '1';
        bool const dead = tx_await(t, KOS_TASK_DEAD);
        int const state = kos_task_state(t, nullptr);
        int status = -99;
        int const got = kos_task_state(t, &status);
        int const slain = task_end(&t, TX_WAIT_US);
        TAP_CHECK(parked);
        TAP_CHECK(dead and state == (KOS_TASK_DEAD | KOS_TASK_ENDED));
        TAP_CHECK(state_ended(got) and status == KOS_EXIT_CANCELLED);
        TAP_CHECK(slain == 0);
    }

    // The entry, refused to main, then killed by a sibling, and in a second run slain by it:
    // either death ends the task, so the sibling, then parked on a word nothing posts, is slain,
    // and the task answers KOS_EXIT_CANCELLED.
#if KICKOS_SELFTEST_PEER
    struct TxCancel
    {
        kos_thread_t entry;
        enum kos_cancel kind;
    };
    TxCancel g_tx_cancel = {KOS_THREAD_NONE, KOS_CANCEL_KILL};
    void tx_cancels(void*)
    {
        (void)kos_thread_cancel(g_tx_cancel.entry, g_tx_cancel.kind);
        kos_sem_wait(&g_tx_never, KOS_NEVER);
        kos_exit(TX_SIBLING_EXIT);
    }
    // Hands main its own thread, and once main has answered makes the sibling that cancels it.
    int tx_entry_cancelled(enum kos_cancel kind) // caps: E(SIGNAL)@0
    {
        g_tx_cancel = {kos_thread_self(), kind};
        kos_thread_t self = g_tx_cancel.entry;
        (void)kos_call(child_cap(0), &self, sizeof(self), sizeof(self), after_us(TX_WAIT_US));
        (void)kos::thread::create(tx_cancels, nullptr, "txw", 9);
        kos_sem_wait(&g_tx_never, KOS_NEVER); // nothing posts it: the cancel ends this wait
        return TX_ENTRY_EXIT;
    }
#endif
    struct TxCancelled
    {
        bool spawned;
        int32_t said;
        int cancel_refusal;
        int join_refusal;
        int ended;
        int state;
        bool dead;
        int got;
        int status;
        int released;
    };
    TxCancelled tx_cancel_entry(char const* role)
    {
        TxCancelled r = {false, -99, -99, -99, -99, -99, false, -99, -99, -99};
        kos_cap_t ready = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        if (kos_endpoint_create(&ready) == 0)
        {
            kos_cap_grant const granted[] = {{ready, KOS_CAP_SIGNAL}};
            r.spawned = PeerRun(role).caps(granted, 1).start(&t) == 0;
            if (r.spawned)
            {
                kos_thread_t entry = KOS_THREAD_NONE;
                struct kos_reply_recv_opts o;
                kos_reply_recv_opts_init(&o, ready, 0, after_us(TX_WAIT_US));
                r.said = kos_reply_recv(KOS_REPLY_NONE, &entry, kos_call_lens_pack(0, sizeof(entry)),
                                        &o);
                // The task's creator, but of another task: its end is the task's to tell.
                r.cancel_refusal = kos_thread_cancel(entry, KOS_CANCEL_SLAY);
                r.join_refusal = kos_thread_join(entry, nullptr, after_us(TX_WAIT_US));
                (void)kos_reply(o.info.reply_to, &entry, sizeof(entry));
                // The entry is gone once its task has ended.
                r.ended = -KOS_ETIMEDOUT;
                if (tx_await(t, KOS_TASK_ENDED))
                {
                    r.ended = 0;
                }
                r.state = kos_task_state(t, nullptr);
                r.dead = tx_await(t, KOS_TASK_DEAD);
                r.got = kos_task_state(t, &r.status);
            }
        }
        if (t != KOS_TASK_NONE)
        {
            r.released = kos_task_slay(t);
        }
        if (ready != KOS_CAP_NONE)
        {
            (void)kos_handle_close(ready);
        }
        return r;
    }
    void t_task_exit_entry_killed()
    {
        TAP_ASK(.tasks = 1, .endpoints = 1, .peer_workers = 1);
        TxCancelled const killed = tx_cancel_entry("txkill");
        TxCancelled const slain = tx_cancel_entry("txslay");
        TAP_CHECK(killed.spawned and slain.spawned);
        TAP_CHECK(killed.said == static_cast<int32_t>(sizeof(kos_thread_t))
                  and killed.cancel_refusal == -KOS_EPERM and killed.join_refusal == -KOS_EPERM
                  and killed.ended == 0);
        TAP_CHECK((killed.state & KOS_TASK_ENDED) != 0);
        TAP_CHECK(killed.dead and state_ended(killed.got) and killed.status == KOS_EXIT_CANCELLED);
        TAP_CHECK(killed.released == 0);
        TAP_CHECK(slain.said == static_cast<int32_t>(sizeof(kos_thread_t))
                  and slain.cancel_refusal == -KOS_EPERM and slain.join_refusal == -KOS_EPERM
                  and slain.ended == 0);
        TAP_CHECK((slain.state & KOS_TASK_ENDED) != 0);
        TAP_CHECK(slain.dead and state_ended(slain.got) and slain.status == KOS_EXIT_CANCELLED);
        TAP_CHECK(slain.released == 0);
    }
#endif

    // --- What a task's window list answers ------------------------------------------------
    // A peer asks each place of its list, a device and a block in each order, and is answered the
    // base it reaches it at, its size and the kind and flags it was given: a device at its physical
    // base on a region board and where the kernel mapped it on a translating one, a port window at
    // its first port, the block likewise; nothing past the list. It writes a byte through the
    // block, and a second peer holding only the block, read-only, reads that byte at its own place
    // 0. Two peers alive at once each answer their own place 0.
#if KICKOS_HAVE_MPU || defined(KICKOS_SELFTEST_SPARE_DEV)
    constexpr unsigned char WG_BYTE = 0x3C;
    constexpr int WG_MAX = 3;
    struct WgSeen
    {
        int32_t rc[WG_MAX];
        kos_window got[WG_MAX];
        int32_t past;
        int32_t bad_out;
        int32_t read;
    };
    static_assert(sizeof(WgSeen) <= KOS_EP_MSG_MAX);
#if KICKOS_SELFTEST_PEER
    int wg_peer(char const* count) // caps: E(SIGNAL)@0
    {
        int const n = static_cast<int>(peer_word(count));
        WgSeen seen = {};
        for (int i = 0; i < n and i < WG_MAX; i++)
        {
            seen.rc[i] = kos_window_get(static_cast<uint32_t>(i), &seen.got[i]);
            if (seen.rc[i] == 0 and seen.got[i].kind == KOS_WINDOW_MEMORY
                and (seen.got[i].flags & KOS_WINDOW_RO) == 0)
            {
                *static_cast<volatile unsigned char*>(seen.got[i].address) = WG_BYTE;
            }
            else if (seen.rc[i] == 0 and seen.got[i].kind == KOS_WINDOW_MEMORY)
            {
                seen.read = *static_cast<volatile unsigned char*>(seen.got[i].address);
            }
        }
        kos_window past = {};
        seen.past = kos_window_get(static_cast<uint32_t>(n), &past);
        seen.bad_out = kos_window_get(0, nullptr);
        return kos_send(child_cap(0), &seen, sizeof(seen), KOS_NEVER);
    }
#endif
    // Runs a peer over `list` and has its report on `ep`: 0, or the create's refusal.
    int wg_run(kos_window const* list, int n, kos_cap_t ep, kos_task_t* t, WgSeen* seen)
    {
        *seen = {};
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL}};
        PeerHex const count = peer_hex(static_cast<uintptr_t>(n));
        int const rc = PeerRun("wg", count.s).caps(caps, 1)
                           .windows(list, static_cast<uint16_t>(n)).start(t);
        if (rc != 0)
        {
            return rc;
        }
        bool const heard = report_await(ep, seen, sizeof(*seen));
        if (task_end(t) != 0 or not heard)
        {
            return -KOS_ETIMEDOUT;
        }
        return 0;
    }
    // Whether the peer answered `list` window by window and nothing past it.
    bool wg_answered(kos_window const* list, int n, WgSeen const& seen)
    {
        bool ok = seen.past == -KOS_EBADF and seen.bad_out == -KOS_EFAULT;
        for (int i = 0; i < n; i++)
        {
            kos_window const& got = seen.got[i];
            ok = ok and seen.rc[i] == 0 and got.kind == list[i].kind
                 and got.size == list[i].size and got.flags == list[i].flags and got.address != nullptr;
            if (list[i].kind == KOS_WINDOW_PORTS)
            {
                ok = ok and got.address == list[i].address;
            }
            else
            {
                // The sim's host places the device's registers.
                bool const moved = KICKOS_HAVE_ASPACE or (KICKOS_ARCH_SIM and list[i].kind == KOS_WINDOW_DEVICE);
                ok = ok and (got.address != list[i].address) == moved;
            }
        }
        return ok;
    }
    constexpr RamAsk WG_RAM = {ST_GRANULES(1), ST_GRANULES(2)};
    // The first device window this board admits that nothing holds: 0, or the last refusal.
    int device_find(kos_window* dev, kos_task_t* t)
    {
#if defined(KICKOS_SELFTEST_SPARE_DEV)
        (void)t;
        *dev = {reinterpret_cast<void*>(KICKOS_SELFTEST_SPARE_DEV), 0x1000u, 0u, KOS_WINDOW_DEVICE, 0};
        return 0;
#elif KICKOS_ARCH_SIM
        (void)t;
        *dev = {reinterpret_cast<void*>(PVS_BASE), PVS_WIN, 0u, KOS_WINDOW_DEVICE, 0};
        return 0;
#else
        constexpr uint32_t WIN = 0x100u;
        int rc = -KOS_EINVAL;
        for (uintptr_t b = ST_DEV_BASE; b < ST_DEV_BASE + ST_DEV_SPAN; b += 2u * WIN)
        {
            *dev = {reinterpret_cast<void*>(b), WIN, 0u, KOS_WINDOW_DEVICE, 0};
            rc = PeerRun("nop").windows(dev, 1).start(t);
            if (rc == 0)
            {
                return task_end(t);
            }
            if (rc == -KOS_ENOMEM)
            {
                break;
            }
        }
        return rc;
#endif
    }
    void t_window_get()
    {
        TAP_ASK(.tasks = 2, .endpoints = 1);
        size_t const g = arena_granule();
        void* const blk = st_ram<WG_RAM, 0>();
        void* const wide = st_ram<WG_RAM, 1>();
        TAP_CHECK(blk != nullptr and wide != nullptr);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        kos_task_t other = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.task(&t) and hold.task(&other));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        kos_window const mem = {blk, static_cast<uint32_t>(g), 0u, KOS_WINDOW_MEMORY, 0};
        kos_window dev = {};
        int const found = device_find(&dev, &t);
        if (found != 0)
        {
            tap::fail("no device window admitted (last rc %d)", found);
            return;
        }
        WgSeen seen = {};
        kos_window const first[] = {dev, mem};
        TAP_CHECK(wg_run(first, 2, ep, &t, &seen) == 0 and wg_answered(first, 2, seen));
        kos_window const second[] = {mem, dev};
        TAP_CHECK(wg_run(second, 2, ep, &t, &seen) == 0 and wg_answered(second, 2, seen));
#if KICKOS_HAVE_ASPACE && defined(__x86_64__)
        kos_window const com = {reinterpret_cast<void*>(selftest::other_com()), 8u, 0u, KOS_WINDOW_PORTS, 0};
        kos_window const ports_first[] = {com, mem};
        TAP_CHECK(wg_run(ports_first, 2, ep, &t, &seen) == 0 and wg_answered(ports_first, 2, seen));
        kos_window const mem_first[] = {mem, com};
        TAP_CHECK(wg_run(mem_first, 2, ep, &t, &seen) == 0 and wg_answered(mem_first, 2, seen));
        kos_window const all[] = {dev, com, mem};
        TAP_CHECK(wg_run(all, 3, ep, &t, &seen) == 0 and wg_answered(all, 3, seen));
#endif
        kos_window const ro = {mem.address, mem.size, 0u, KOS_WINDOW_MEMORY, KOS_WINDOW_RO};
        TAP_CHECK(wg_run(&ro, 1, ep, &t, &seen) == 0 and wg_answered(&ro, 1, seen));
        TAP_CHECK(seen.read == WG_BYTE);
        // Two holders alive at once, each answered its own place 0.
        kos_window const lists[2] = {
            mem, {wide, 2u * mem.size, 0u, KOS_WINDOW_MEMORY, 0}};
        kos_task_t* const holder[2] = {&t, &other};
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL}};
        WgSeen both[2] = {};
        for (int i = 0; i < 2; i++)
        {
            TAP_CHECK(PeerRun("wgh").caps(caps, 1).windows(&lists[i], 1).start(holder[i]) == 0);
            TAP_CHECK(report_await(ep, &both[i], sizeof(both[i])));
        }
        int const first_state = kos_task_state(t, nullptr);
        TAP_CHECK(first_state >= 0 and not state_ended(first_state));
        TAP_CHECK(wg_answered(&lists[0], 1, both[0]) and wg_answered(&lists[1], 1, both[1]));
    }

    // --- Windows are the task's, in each thread, until its last one is out --------------------
    // A peer's worker, created with nothing passed, finds the device and the block at the places
    // its entry does, writes the block through its own and ends. The task still holds the device:
    // another task is refused it. The next task is given it at once when the death is told.
    constexpr int WT_GOT_OK = 1 << 0;  // the worker's places are the entry's
    constexpr int WT_BYTE_OK = 1 << 1; // the entry reads what the worker wrote
    constexpr int WT_KEPT_OK = 1 << 2; // the places answer the same once the worker has ended
    constexpr int WT_REG_OK = 1 << 3;  // the worker's store is in the device, where one may be made
#if KICKOS_SELFTEST_PEER
    kos_window g_wt_got[2] = {};
    int32_t g_wt_rc[2] = {-99, -99};
    void wt_worker(void*)
    {
        for (uint32_t i = 0; i < 2; i++)
        {
            g_wt_rc[i] = kos_window_get(i, &g_wt_got[i]);
        }
        if (g_wt_rc[0] != 0 or g_wt_rc[1] != 0)
        {
            return;
        }
#if KICKOS_ARCH_SIM
        *reinterpret_cast<volatile uint32_t*>(reinterpret_cast<uintptr_t>(g_wt_got[0].address) + PVS_REG) = PVS_IN;
#elif defined(KICKOS_SELFTEST_SPARE_DEV)
        (void)*static_cast<volatile uint32_t*>(g_wt_got[0].address);
#endif
        *static_cast<volatile unsigned char*>(g_wt_got[1].address) = WG_BYTE;
    }
    bool wt_same(kos_window const& a, kos_window const& b)
    {
        return a.address == b.address and a.size == b.size and a.kind == b.kind and a.flags == b.flags;
    }
    int wt_peer() // caps: E(SIGNAL)@0, its release N(WAIT)@1
    {
        kos_window mine[2] = {};
        kos_window kept[2] = {};
        if (kos_window_get(0, &mine[0]) != 0 or kos_window_get(1, &mine[1]) != 0)
        {
            return 1;
        }
        // An earlier arm may have left the worker's own values in both.
        *static_cast<unsigned char volatile*>(mine[1].address) = static_cast<unsigned char>(~WG_BYTE);
#if KICKOS_ARCH_SIM
        *reinterpret_cast<uint32_t volatile*>(reinterpret_cast<uintptr_t>(mine[0].address) + PVS_REG) = PVS_IN ^ 1u;
#endif
        auto const w = kos::thread::create(wt_worker, nullptr, "wtW", 10);
        if (not w.valid() or w.join_for(std::chrono::microseconds{STALL_TOLERANT_US}) != 0)
        {
            return 2;
        }
        uint32_t seen = 0;
        if (g_wt_rc[0] == 0 and g_wt_rc[1] == 0 and wt_same(mine[0], g_wt_got[0])
            and wt_same(mine[1], g_wt_got[1]))
        {
            seen |= WT_GOT_OK;
        }
        if (*static_cast<volatile unsigned char*>(mine[1].address) == WG_BYTE)
        {
            seen |= WT_BYTE_OK;
        }
#if KICKOS_ARCH_SIM
        if (*reinterpret_cast<volatile uint32_t*>(reinterpret_cast<uintptr_t>(mine[0].address) + PVS_REG) == PVS_IN)
        {
            seen |= WT_REG_OK;
        }
#else
        seen |= WT_REG_OK;
#endif
        if (kos_window_get(0, &kept[0]) == 0 and kos_window_get(1, &kept[1]) == 0
            and wt_same(mine[0], kept[0]) and wt_same(mine[1], kept[1]))
        {
            seen |= WT_KEPT_OK;
        }
        (void)kos_send(child_cap(0), &seen, sizeof(seen), KOS_NEVER);
        peer_park(child_cap(1));
        return 0;
    }
#endif
    void t_window_task_wide()
    {
        TAP_ASK(.tasks = 2, .endpoints = 1, .notifies = 2, .caps = 1, .peer_workers = 1);
        void* const blk = st_ram<WG_RAM, 0>();
        TAP_CHECK(blk != nullptr);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_cap_t release = KOS_CAP_NONE;
        kos_cap_t note = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        kos_task_t next = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.cap(&release) and hold.notify(&note) and hold.task(&t)
                 and hold.task(&next));
        kos_window dev = {};
        int const found = device_find(&dev, &t);
        if (found != 0)
        {
            tap::fail("no device window admitted (last rc %d)", found);
            return;
        }
        TAP_CHECK(kos_endpoint_create(&ep) == 0 and kos_notify_create(&release) == 0
                  and kos_notify_create(&note) == 0);
        kos_window const list[] = {
            dev, {blk, static_cast<uint32_t>(arena_granule()), 0u, KOS_WINDOW_MEMORY, 0}};
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL}, {release, KOS_CAP_WAIT}};
        TAP_CHECK(PeerRun("wt").notify(note).caps(caps, 2).windows(list, 2).start(&t) == 0);
        uint32_t seen = 0;
        TAP_CHECK(report_await(ep, &seen, sizeof(seen)));
        tap::diag("a worker's places: 0x%x", static_cast<unsigned>(seen));
        TAP_CHECK(seen == (WT_GOT_OK | WT_BYTE_OK | WT_KEPT_OK | WT_REG_OK));
        TAP_CHECK(PeerRun("nop").notify(note).windows(&dev, 1).start(&next) == -KOS_EBUSY);
        TAP_CHECK(kos_watch(KOS_WATCH_TASK, KOS_TASK_DEAD, t, note, nullptr) == 0);
        TAP_CHECK(kos_notify(release) == 0);
        uint32_t bits = 0;
        int const told = kos_notify_wait(note, 1u, after_us(STALL_TOLERANT_US), &bits);
        int const taken = PeerRun("nop").windows(&dev, 1).try_start("peer1", &next);
        TAP_CHECK(told == 0);
        TAP_CHECK(taken == 0);
        TAP_CHECK(peer_dead_status(t) == 0);
    }
#endif

#if not KICKOS_HAVE_ASPACE
    // --- A block held non-cacheable, through its grants, IPC and retype -------------------
    // The bytes are what is checked here. The cache maintenance each grant and copy owes is
    // counted on the host (region_sync, alias_sync): no emulated board models a data cache.
    constexpr uint32_t UG_BLK = 64;
    constexpr uint32_t UG_STACK = 4096;
    // [0] a peer's uncached window, [1] a peer's block, [2] where no unit seats regions the
    // cacheable block, else a peer's stack. main's own are SCRATCH_RAM's block, non-cacheable for
    // the length of the arm, and CSTK_RAM's, cacheable.
#if KICKOS_MEMORY_ENFORCED
    constexpr RamAsk UG_RAM = {UG_BLK, UG_BLK, UG_STACK};
#define UG_STACK_ASK CSTK_RAM
#else
    constexpr RamAsk UG_RAM = {UG_BLK, UG_BLK, UG_BLK};
#define UG_STACK_ASK ST_NO_RAM
#endif
    static_assert(UG_BLK <= SCRATCH_BLK);
    constexpr size_t UG_LEN = 16;
    // [0] the first block's self-grant, non-cacheable where the board seats one, [1] the
    // second's, cacheable, [2] and [3] the receives into each, [4] the first block's retype to
    // cacheable: 0, the call's refusal, or -1 where a receive delivered other bytes.
    unsigned char* g_ug_blk[2] = {};
    uint32_t g_ug_size[2] = {};
    bool g_ug_nocache = false;
    Atomic<int32_t, Order::RELAXED> g_ug_rc[5];
    void ug_receiver(void*) // caps: E(WAIT)@0
    {
        uint32_t flags[2] = {0, 0};
        if (g_ug_nocache)
        {
            flags[0] = KOS_MEM_NOCACHE;
        }
        for (int i = 0; i < 2; i++)
        {
            g_ug_rc[i] = st_self_grant(g_ug_blk[i], g_ug_size[i], flags[i]);
        }
        for (int i = 0; i < 2; i++)
        {
            struct kos_reply_recv_opts o;
            kos_reply_recv_opts_init(&o, handed(0), KOS_RECV_NO_INFO,
                                     after_us(STALL_TOLERANT_US));
            int32_t const n =
                kos_reply_recv(KOS_REPLY_NONE, g_ug_blk[i], kos_call_lens_pack(0, UG_LEN), &o);
            int32_t rc = n;
            if (n == static_cast<int32_t>(UG_LEN))
            {
                rc = 0;
                for (size_t k = 0; k < UG_LEN; k++)
                {
                    if (g_ug_blk[i][k] != 0x30u + k)
                    {
                        rc = -1;
                    }
                }
            }
            else if (n >= 0)
            {
                rc = -1;
            }
            g_ug_rc[2 + i] = rc;
        }
        g_ug_rc[4] = st_self_grant(g_ug_blk[0], g_ug_size[0], 0);
    }
#if KICKOS_MEMORY_ENFORCED
    void ug_noop(void*) {}
    kos_sem_t g_ug_go = KOS_SEM_INIT(0);
    void ug_parked(void*)
    {
        (void)kos_sem_wait(&g_ug_go, KOS_NEVER);
    }
#endif
    void t_uncached_grant_sync()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .endpoints = 1);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        kos::thread::Handle receiver;
        kos::thread::Handle child;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.task(&t) and hold.thread(&receiver)
                 and hold.thread(&child));
        g_ug_blk[0] = static_cast<unsigned char*>(st_ram<SCRATCH_RAM, 0>());
        g_ug_size[0] = SCRATCH_BLK;
#if KICKOS_MEMORY_ENFORCED
        g_ug_blk[1] = static_cast<unsigned char*>(st_ram<CSTK_RAM, 0>());
        g_ug_size[1] = CSTK_RESERVE;
#else
        g_ug_blk[1] = static_cast<unsigned char*>(st_ram<UG_RAM, 2>());
        g_ug_size[1] = UG_BLK;
#endif
        void* const win = st_ram<UG_RAM, 0>();
        void* const hand = st_ram<UG_RAM, 1>();
        TAP_CHECK(g_ug_blk[0] != nullptr and g_ug_blk[1] != nullptr and win != nullptr
                  and hand != nullptr);
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        g_ug_nocache = KICKOS_HAVE_MPU != 0;
        if (g_ug_nocache)
        {
            kos_window const w = {win, UG_BLK, 0u, KOS_WINDOW_MEMORY, KOS_WINDOW_UNCACHED};
            int const held = PeerRun("hold").windows(&w, 1).start(&t);
            bool const gone = held == 0 and task_end(&t) == 0;
            int const trc = PeerRun("hold").block(hand, UG_BLK, KOS_MEM_NOCACHE).start(&t);
            tap::diag("uncached window: %ld, task block: %ld", static_cast<long>(held),
                      static_cast<long>(trc));
            TAP_CHECK(held == 0 and gone);
            TAP_CHECK(trc == 0);
            TAP_CHECK(task_end(&t) == 0);
        }
        for (int i = 0; i < 5; i++)
        {
            g_ug_rc[i] = -99;
        }
        unsigned char msg[UG_LEN];
        for (size_t i = 0; i < UG_LEN; i++)
        {
            msg[i] = static_cast<unsigned char>(0x30u + i);
        }
        ::selftest::hand(ep);
        receiver = kos::thread::create(ug_receiver, nullptr, "ugr", TAP_PRIO_PARKS,
                                       {.core_mask = TAP_PIN_CORE});
        TAP_CHECK(receiver.valid());
        kos_yield();
        int32_t sent[2] = {-1, -1};
        for (int i = 0; i < 2; i++)
        {
            sent[i] = kos_send(ep, msg, UG_LEN, after_us(STALL_TOLERANT_US));
        }
        TAP_CHECK(hold.joined());
        receiver = kos::thread::Handle();
        TAP_CHECK(hold.close(&ep) == 0);
        tap::diag("self-grant %ld, cacheable %ld, recv %ld, cacheable recv %ld, "
                  "retype to cacheable %ld",
                  static_cast<long>(g_ug_rc[0].load()), static_cast<long>(g_ug_rc[1].load()),
                  static_cast<long>(g_ug_rc[2].load()), static_cast<long>(g_ug_rc[3].load()),
                  static_cast<long>(g_ug_rc[4].load()));
        TAP_CHECK(sent[0] == static_cast<int32_t>(UG_LEN)
                  and sent[1] == static_cast<int32_t>(UG_LEN));
        TAP_CHECK(g_ug_rc[0].load() == 0 and g_ug_rc[1].load() == 0);
        TAP_CHECK(g_ug_rc[2].load() == 0 and g_ug_rc[3].load() == 0);
        TAP_CHECK(g_ug_rc[4].load() == 0);
#if KICKOS_MEMORY_ENFORCED
        if (not g_ug_nocache)
        {
            return;
        }
        // main's block as a stack: refused while main's task holds it non-cacheable, and held to
        // its type while a thread stands on it.
        void* const blk = g_ug_blk[1];
        void* const stk = cstk_stack(blk);
        TAP_CHECK(kos_sem_init(&g_ug_go, 0) == 0);
        TAP_CHECK(st_self_grant(blk, CSTK_RESERVE, KOS_MEM_NOCACHE) == 0);
        child = kos::thread::create(ug_noop, nullptr, "ugs", 10,
                                    {.stack = stk, .stack_size = CSTK_STK});
        int const uncached = child.error();
        tap::diag("a stack over a block held non-cacheable: %d", uncached);
        TAP_CHECK(st_self_grant(blk, CSTK_RESERVE, 0) == 0);
        TAP_CHECK(uncached == -KOS_EBUSY);
        child = kos::thread::create(ug_parked, nullptr, "ugs", 10,
                                    {.stack = stk, .stack_size = CSTK_STK});
        TAP_CHECK(child.valid());
        int const retype = st_self_grant(blk, CSTK_RESERVE, KOS_MEM_NOCACHE);
        kos_sem_post(&g_ug_go);
        TAP_CHECK(thread_end(&child) == 0);
        tap::diag("that type under a live stack: %d", retype);
        TAP_CHECK(retype == -KOS_EBUSY);
        // An entry's stack inside its task's own uncached window, then over its task's
        // non-cacheable block.
        void* const lent = st_ram<UG_RAM, 2>();
        kos_window const uw = {lent, UG_STACK, 0u, KOS_WINDOW_MEMORY, KOS_WINDOW_UNCACHED};
        int32_t const over_window =
            PeerRun("nop").windows(&uw, 1).stack(lent, UG_STACK).start(&t);
        tap::diag("inside its own uncached window: %ld", static_cast<long>(over_window));
        TAP_CHECK(over_window == -KOS_EBUSY);
        int32_t const over_data = PeerRun("nop")
                                      .block(lent, UG_STACK, KOS_MEM_NOCACHE)
                                      .stack(lent, UG_STACK)
                                      .start(&t);
        tap::diag("over its task's non-cacheable block: %ld", static_cast<long>(over_data));
        TAP_CHECK(over_data == -KOS_EBUSY);
#endif
    }

#if KICKOS_MEMORY_ENFORCED
    // --- A block granted by a thread whose stack lies in it ------------------------------------
    // No other arm grants main's task this block, so the thread's stack holds a region of its own
    // until its grant, which covers it. The thread then goes on, on that stack, and writes the end
    // of the block.
    static_assert(CSTK_STK < UG_STACK);
    constexpr uint32_t OSG_END = UG_STACK - 64u;
    static_assert(sizeof(kos_window) <= UG_STACK - OSG_END);
    constexpr unsigned char OSG_BYTE = 0xA7;
    struct OwnStackGrant
    {
        unsigned char* block;
        int before; // a kernel write to the end of the block, ahead of the grant
        int granted;
        int sum;
    };
    OwnStackGrant g_osg = {};
    void osg_worker(void*)
    {
        g_osg.before = kos_window_get(0, reinterpret_cast<kos_window*>(g_osg.block + OSG_END));
        g_osg.granted = kos_mem_self_grant(g_osg.block, UG_STACK, 0);
        g_osg.sum = deep_sum();
        if (g_osg.granted == 0)
        {
            *static_cast<unsigned char volatile*>(g_osg.block + OSG_END) = OSG_BYTE;
        }
    }
    void t_self_grant_own_stack()
    {
        TAP_ASK(.workers = 1);
        g_osg = {static_cast<unsigned char*>(st_ram<UG_RAM, 2>()), 1, 1, 0};
        TAP_CHECK(g_osg.block != nullptr);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(osg_worker, nullptr, "osgW", 10,
                                {.stack = g_osg.block, .stack_size = CSTK_STK});
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        tap::diag("the block's end before the grant %d, the grant %d", g_osg.before, g_osg.granted);
        TAP_CHECK(g_osg.before == -KOS_EFAULT);
        TAP_CHECK(g_osg.granted == 0);
        TAP_CHECK(g_osg.sum == DEEP_SUM);
        TAP_CHECK(*static_cast<unsigned char volatile*>(g_osg.block + OSG_END) == OSG_BYTE);
    }
#endif
#endif

    // The entry parks on a semaphore nothing posts, a sibling spins in its own code. The arm
    // shows that the spinner ran, and that the slay leaves every member gone.
#if KICKOS_SELFTEST_PEER
    // The entry beside a spinner pinned with it, parked once it has reported the spinner's turn.
    int task_member() // caps: E(SIGNAL)@0
    {
        peer_seat(TAP_PRIO_PARKS, TAP_PIN_CORE);
        (void)kos::thread::create(tx_spins, nullptr, "tspn", KICKOS_PRIO_MIN,
                                  {.core_mask = TAP_PIN_CORE});
        tx_report_spun(child_cap(0));
        kos_sem_wait(&g_tx_never, KOS_NEVER);
        return 1;
    }
#endif

    void t_task_group_kill()
    {
        TAP_ASK(.tasks = 1, .endpoints = 1, .peer_workers = 1);
        kos_cap_t ready = KOS_CAP_NONE;
        kos_task_t task = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ready) and hold.task(&task));
        TAP_CHECK(kos_endpoint_create(&ready) == 0);
        kos_cap_grant const caps[1] = {{ready, KOS_CAP_SIGNAL}};
        TAP_CHECK(PeerRun("tgk").caps(caps, 1).start(&task) == 0);
        char spun = 0;
        TAP_CHECK(report_await(ready, &spun, 1));
        // 0, not ETIMEDOUT: each member has to be GONE, not just marked.
        int const killed = slay_dead(task, after_us(TX_WAIT_US));
        task = KOS_TASK_NONE;
        TAP_CHECK(killed == 0);
        if (spun != 's')
        {
            TAP_SKIP_VACUOUS("the spinner never ran its own code before the kill");
            return;
        }
    }

    // --- A thread raises itself within its task's ceiling -----------------------------------
    // The member starts below a narrowed ceiling: a raise to it is admitted and one past it
    // refused, and so is a priority outside the build's range, the whole argument word read.
    // Each answer it reads wrong sets one bit of the status its task ends with.
    constexpr uint8_t SC_CEILING = PEER_CEILING;
    constexpr uint8_t SC_START = 8;
#if KICKOS_SELFTEST_PEER
    void sc_worker(void*)
    {
        int wrong = 0;
        if (kos_thread_set_priority(kos_thread_self(), SC_CEILING) != 0)
        {
            wrong |= 1 << 0;
        }
        if (kos_thread_set_priority(kos_thread_self(), SC_CEILING + 1) != -KOS_EPERM)
        {
            wrong |= 1 << 1;
        }
        if (kos_thread_set_priority(kos_thread_self(), 0) != -KOS_EINVAL)
        {
            wrong |= 1 << 2;
        }
        if (kos_thread_set_priority(kos_thread_self(), KICKOS_PRIO_MAX + 1) != -KOS_EINVAL)
        {
            wrong |= 1 << 3;
        }
        // A word whose low byte is in range.
        if (static_cast<int32_t>(arch_syscall(KOS_SYS_THREAD_SET_PRIORITY, kos_thread_self(),
                                              0x100u | SC_START, 0, 0, 0))
            != -KOS_EINVAL)
        {
            wrong |= 1 << 4;
        }
        if (kos_thread_set_priority(kos_thread_self(), KICKOS_PRIO_MIN) != 0)
        {
            wrong |= 1 << 5;
        }
        kos_exit(wrong);
    }
#endif

    void t_prio_self_ceiling()
    {
        TAP_ASK(.workers = 1, .tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        // main's own ceiling is the one its composition declares.
        int above = -KOS_EPERM;
        if (g_self->ceiling == KICKOS_PRIO_MAX)
        {
            above = -KOS_EINVAL;
        }
        int const at = kos_thread_set_priority(kos_thread_self(), g_self->ceiling);
        int const past = kos_thread_set_priority(kos_thread_self(),
                                                 static_cast<uint8_t>(g_self->ceiling + 1u));
        int const back = kos_thread_set_priority(kos_thread_self(), g_self->priority);
        TAP_CHECK(at == 0);
        TAP_CHECK(past == above);
        TAP_CHECK(back == 0);
        // A peer's ceiling is its declaration's.
        TAP_CHECK(PeerRun("scself").start(&t) == 0);
        TAP_CHECK(peer_dead_status(t) == 0);
    }

    // --- A thread changes how another of its task is scheduled ------------------------------
    // S spins and W is ready behind it on the same core, main's or another one. W runs only once
    // main has changed S, which makes no system call.
    constexpr uint8_t SB_MAIN = 12;
    constexpr uint8_t SB_PRIO = 8;
    constexpr uint8_t SB_UNDER = 6;
    constexpr uint8_t SB_LOW = 4;
    constexpr uint32_t SB_CORE = 1u << (KICKOS_KERNEL_CORES - 1);
    Atomic<uint32_t, Order::RELAXED> g_sb_spins{0};
    Atomic<uint32_t, Order::RELAXED> g_sb_ran{0};
    Atomic<uint32_t, Order::RELAXED> g_sb_stop{0};
    void sb_spinner(void*)
    {
        g_sb_spins = 1;
        while (g_sb_stop.load() == 0 and g_sb_ran.load() == 0)
        {
        }
    }
    void sb_waiter(void*)
    {
        g_sb_ran = 1;
    }
    void sibling_change(uint8_t waiter_prio, int (*change)(kos::thread::Handle const& spinner))
    {
        g_sb_spins = 0;
        g_sb_ran = 0;
        g_sb_stop = 0;
        kos::thread::Handle s;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&s) and hold.thread(&w));
        bool const above = main_above(SB_MAIN);
        s = kos::thread::create(sb_spinner, nullptr, "sbS", SB_PRIO, {.core_mask = SB_CORE});
        w = kos::thread::create(sb_waiter, nullptr, "sbW", waiter_prio, {.core_mask = SB_CORE});
        bool const spins = s.valid() and w.valid() and flag_await(g_sb_spins, 1);
        (void)kos_sleep_for(kos_ms(5));
        uint32_t const early = g_sb_ran.load();
        int const changed = change(s);
        bool const ran = flag_await(g_sb_ran, 1);
        g_sb_stop = 1;
        bool const back = main_back();
        TAP_CHECK(above and back);
        TAP_CHECK(spins);
        TAP_CHECK(hold.joined());
        TAP_CHECK(early == 0);
        TAP_CHECK(changed == 0);
        TAP_CHECK(ran);
    }
    int sb_lower(kos::thread::Handle const& spinner)
    {
        return spinner.set_priority(SB_LOW);
    }
    int sb_slice(kos::thread::Handle const& spinner)
    {
        return spinner.set_policy(KOS_POLICY_RR, std::chrono::milliseconds{1});
    }
    void t_prio_sibling_lowered()
    {
        TAP_ASK(.workers = 2);
        sibling_change(SB_UNDER, sb_lower);
    }
    void t_policy_sibling_sliced()
    {
        TAP_ASK(.workers = 2);
        sibling_change(SB_PRIO, sb_slice);
    }

    // The init's first thread, slot 0 at generation 0, is of another task.
    void t_sched_sibling_refused()
    {
        TAP_CHECK(kos_thread_set_priority(0, KICKOS_PRIO_MIN) == -KOS_EPERM);
        TAP_CHECK(kos_thread_set_policy(0, KOS_POLICY_FIFO, kos_ns(0)) == -KOS_EPERM);
        TAP_CHECK(kos_thread_set_priority(KOS_THREAD_NONE, KICKOS_PRIO_MIN) == -KOS_EBADF);
        TAP_CHECK(kos_thread_set_policy(KOS_THREAD_NONE, KOS_POLICY_FIFO, kos_ns(0)) == -KOS_EBADF);
        TAP_CHECK(kos_thread_set_policy(g_main, static_cast<enum kos_policy>(2), kos_ns(0))
                  == -KOS_EINVAL);
        TAP_CHECK(kos_thread_set_policy(g_main, KOS_POLICY_RR, kos_ns(-1)) == -KOS_EINVAL);
    }

    // --- Slay: the cleanup window a kill leaves and a slay denies ---------------
    // A slain thread's resume is CLAIMED: it runs no further unprivileged instruction and
    // never reaches the window a kill leaves. The window is a plain memory write and it has
    // to be: the death point is the next syscall entry, so a syscall here would make a kill
    // look slain.
    Atomic<int, Order::RELAXED> g_slay_window{0};

    // NOTHING ever posts it: the only way past a wait on it is a cancellation breaking the park.
    kos_sem_t g_slay_park = KOS_SEM_INIT(0);

    // Announces itself on `arg`, or on xsem(0) through its window where that is null, then
    // parks on g_slay_park.
    void slay_window_worker(void* arg)
    {
        kos_sem_t* done = static_cast<kos_sem_t*>(arg);
        if (done == nullptr)
        {
            done = xsem_child(0);
        }
        kos_sem_post(done);
        kos_sem_wait(&g_slay_park, KOS_NEVER);
        g_slay_window = g_slay_window + 1;
        kos_exit(0); // never returns: the kernel ends the thread at this syscall's entry
    }

    // Without the park both arms below pass vacuously, the worker having died at the entry to a
    // wait it never reached.
    bool stage_a_parked_slay_worker(kos::thread::Handle* out)
    {
        *out = kos::thread::create(slay_window_worker, &g_done, "slay", 10);
        if (not out->valid())
        {
            return false;
        }
        return kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0;
    }

    // How many times leg 1 may restage. The worker posts before it parks, and above one
    // kernel core a kill can land in that gap, ending it at its next syscall entry with no
    // window at all. That is a staging that did not take, not a failure of the property.
    constexpr int SLAY_STAGE_TRIES = 8;

    void t_thread_slay_window()
    {
        TAP_ASK(.workers = 1);
        kos::thread::Handle killed;
        kos::thread::Handle slain;
        kos::thread::Handle waited;
        ArmHold hold;
        TAP_HOLD(hold.thread(&killed) and hold.thread(&slain) and hold.thread(&waited));
        TAP_CHECK(kos_sem_init(&g_slay_park, 0) == 0);
        // LEG 1, the control. A kill breaks the park and the target returns to userspace for
        // exactly as long as it takes to reach its next syscall.
        int slay_window = 0;
        for (int attempt = 0; attempt < SLAY_STAGE_TRIES and slay_window != 1; attempt++)
        {
            TAP_CHECK(stage_a_parked_slay_worker(&killed));
            g_slay_window = 0;
            TAP_CHECK(killed.cancel(KOS_CANCEL_KILL) == 0);
            TAP_CHECK(thread_end(&killed) == 0);
            slay_window = g_slay_window;
        }
        // The window is the machine's to grant: every restage lost the race to main's kill.
        if (slay_window != 1)
        {
            TAP_SKIP_VACUOUS("the kill window never opened in %d stagings", SLAY_STAGE_TRIES);
            return;
        }

        // LEG 2, the subject. Same body, same park, same parent: only the verb differs.
        TAP_CHECK(stage_a_parked_slay_worker(&slain));
        // The claim holds on either interleaving, which is why this leg needs no restaging.
        // A slay reaching a victim already parked aborts the park and switch_to redirects its
        // resume; one reaching a victim still short of that park is found at the victim's own
        // syscall entry. Neither lets it run a further user instruction, and above one kernel
        // core both are reachable.
        TAP_CHECK(slain.cancel(KOS_CANCEL_SLAY) == 0);
        TAP_CHECK(slain.join_for(std::chrono::microseconds{STALL_TOLERANT_US}) == 0);
        int const slay_window_after = g_slay_window;
        TAP_CHECK(slay_window_after == 1); // unchanged: it executed no further user instruction
        slain = kos::thread::Handle();

        // LEG 3, a kill and then its join. The cancel answers once raised; the worker, which
        // outranks main, may take its window and exit before the join parks, which then answers
        // its end at once.
        TAP_CHECK(stage_a_parked_slay_worker(&waited));
        TAP_CHECK(waited.cancel(KOS_CANCEL_KILL) == 0);
        TAP_CHECK(waited.join_for(std::chrono::microseconds{STALL_TOLERANT_US}) == 0);
        waited = kos::thread::Handle();
    }

    void slay_raise_worker(void*)
    {
        g_slay_window = g_slay_window + 1;
    }

    // The victim sits below main on main's core, so it runs only once main parks.
    void t_thread_slay_raise()
    {
        TAP_ASK(.workers = 1);
        kos::thread::Handle victim;
        ArmHold hold;
        TAP_HOLD(hold.thread(&victim));
        g_slay_window = 0;
        victim = irq_spawn(slay_raise_worker, nullptr, "slrz", TAP_PRIO_AFTER);
        TAP_CHECK(victim.valid());
        TAP_CHECK(kos_thread_cancel(victim.id(), static_cast<enum kos_cancel>(2))
                  == -KOS_EINVAL);
        TAP_CHECK(kos_thread_cancel(victim.id(), KOS_CANCEL_SLAY) == 0);
        // Below main, the victim has not run: a second cancel finds it not yet gone.
        TAP_CHECK(kos_thread_cancel(victim.id(), KOS_CANCEL_KILL) == 0);
        TAP_CHECK(victim.join_for(std::chrono::microseconds{STALL_TOLERANT_US}) == 0);
        TAP_CHECK(g_slay_window == 0);
        victim = kos::thread::Handle();
    }

    // --- A thread cancels itself ------------------------------------------------------------
    // The call returns 0, plain code runs on, and the next system call ends the thread.
    Atomic<int, Order::RELAXED> g_cs_rc{-99};
    Atomic<int, Order::RELAXED> g_cs_after{0};
    void cancel_self_worker(void*)
    {
        g_cs_rc = kos_thread_cancel(kos_thread_self(), KOS_CANCEL_KILL);
        g_cs_after = 1;
        (void)kos_yield();
        g_cs_after = 2;
    }
    void t_thread_cancel_self()
    {
        TAP_ASK(.workers = 1);
        g_cs_rc = -99;
        g_cs_after = 0;
        kos::thread::Handle h;
        ArmHold hold;
        TAP_HOLD(hold.thread(&h));
        h = kos::thread::create(cancel_self_worker, nullptr, "slfc", 10);
        TAP_CHECK(h.valid());
        int status = 0;
        TAP_CHECK(h.join_for(std::chrono::microseconds{STALL_TOLERANT_US}, &status) == 0);
        h = kos::thread::Handle();
        TAP_CHECK(g_cs_rc.load() == 0);
        TAP_CHECK(g_cs_after.load() == 1);
        TAP_CHECK(status == KOS_EXIT_CANCELLED);
    }

    // A task's first thread: its end is its task's.
#if KICKOS_SELFTEST_PEER
    int cancel_self_entry()
    {
        if (kos_thread_cancel(kos_thread_self(), KOS_CANCEL_KILL) != 0)
        {
            return 1;
        }
        (void)kos_yield();
        return 2;
    }
#endif
    void t_task_cancel_self_entry()
    {
        TAP_ASK(.tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        TAP_CHECK(PeerRun("cself").start(&t) == 0);
        TAP_CHECK(peer_dead_status(t) == KOS_EXIT_CANCELLED);
    }

    // --- An own-id read is no death point ----------------------------------------------------
    // kos_thread_self makes no kernel entry, so a thread a kill broke out of its park reads its
    // own handle and runs on to its next syscall, where it dies. The handle is the one its
    // spawner got, on a reclaimed slot whose generation is past zero.
    constexpr int SELF_NOT_WOKEN = 1;
    Atomic<int, Order::RELAXED> g_self_wait{SELF_NOT_WOKEN};
    Atomic<int, Order::RELAXED> g_self_read{0};
    Atomic<uint32_t, Order::RELAXED> g_self_seen{KOS_THREAD_NONE};

    void self_spent(void*) {}

    // The park is g_slay_park, which NOTHING posts.
    void self_after_kill_worker(void*)
    {
        kos_sem_post(&g_done);
        g_self_wait = kos_sem_wait(&g_slay_park, KOS_NEVER);
        g_self_seen = kos_thread_self();
        g_self_read = 1;
        kos_exit(0); // the death point
    }

    void t_thread_self_after_kill()
    {
        TAP_ASK(.workers = 1);
        kos::thread::Handle spent;
        kos::thread::Handle killed;
        ArmHold hold;
        TAP_HOLD(hold.thread(&spent) and hold.thread(&killed));
        TAP_CHECK(kos_sem_init(&g_slay_park, 0) == 0);
        spent = kos::thread::create(self_spent, nullptr, "spent", 10);
        TAP_CHECK(spent.valid());
        TAP_CHECK(thread_end(&spent) == 0);
        // Above one kernel core the kill can land before the park, ending the worker at the
        // wait's entry: a staging that did not take.
        kos_thread_t got = KOS_THREAD_NONE;
        g_self_wait = SELF_NOT_WOKEN;
        g_self_read = 0;
        g_self_seen = KOS_THREAD_NONE;
        for (int attempt = 0; attempt < SLAY_STAGE_TRIES and g_self_wait != -KOS_ECANCELED;
             attempt++)
        {
            killed = kos::thread::create(self_after_kill_worker, nullptr, "selfk", 10);
            TAP_CHECK(killed.valid());
            got = killed.id();
            TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
            TAP_CHECK(killed.cancel(KOS_CANCEL_KILL) == 0);
            TAP_CHECK(thread_end(&killed) == 0);
        }
        if (g_self_wait != -KOS_ECANCELED)
        {
            TAP_SKIP_VACUOUS("the park was never reached in %d stagings", SLAY_STAGE_TRIES);
            return;
        }
        TAP_CHECK(g_self_read == 1);
        TAP_CHECK(g_self_seen == got);
        TAP_CHECK((got >> 16) != 0);
    }

    // --- The clock a thread reads agrees with the kernel's ------------------------------------
    // On each core a kernel read lies between two user reads. A wrong scale or counter breaks the
    // bracket, and a core whose user read was never opened ends the task.
    constexpr uint32_t CLOCK_BRACKETS = 64;
    Atomic<uint32_t, Order::RELAXED> g_clock_held{0};

    void clock_bracket(void*)
    {
        uint32_t held = 0;
        for (uint32_t i = 0; i < CLOCK_BRACKETS; i++)
        {
            uint64_t const u0 = kos_monotonic_now().ns;
            uint64_t const k = arch_syscall64(KOS_SYS_MONOTONIC_NOW, 0, 0, 0, 0, 0);
            uint64_t const u1 = kos_monotonic_now().ns;
            if (u0 <= k and k <= u1)
            {
                held++;
            }
            else
            {
                tap::diag("bracket broken: user %llu, kernel %llu, user %llu",
                          static_cast<unsigned long long>(u0), static_cast<unsigned long long>(k),
                          static_cast<unsigned long long>(u1));
            }
        }
        g_clock_held = held;
    }

    void t_user_clock_agrees()
    {
        TAP_ASK(.workers = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        for (uint32_t core = 0; core < static_cast<uint32_t>(KICKOS_KERNEL_CORES); core++)
        {
            uint32_t mask = 0;
            if (KICKOS_KERNEL_CORES > 1)
            {
                mask = 1u << core;
            }
            g_clock_held = 0;
            w = kos::thread::create(clock_bracket, nullptr, "clkbr", 10, {.core_mask = mask});
            TAP_CHECK(w.valid());
            TAP_CHECK(thread_end(&w) == 0);
            uint32_t const held = g_clock_held;
            tap::diag("core %u: %u of %u brackets held", static_cast<unsigned>(core),
                      static_cast<unsigned>(held), static_cast<unsigned>(CLOCK_BRACKETS));
            TAP_CHECK(held == CLOCK_BRACKETS);
        }
    }

    // --- A clock read is a death point exactly where it is a kernel call -----------------------
    // A thread a kill broke out of its park reads the clock. Where KICKOS_CLOCK_USER reads it in
    // user mode the thread runs on to its next syscall and dies there; elsewhere it dies at the
    // read.
    constexpr int CLOCK_NOT_WOKEN = 1;
    Atomic<int, Order::RELAXED> g_clock_wait{CLOCK_NOT_WOKEN};
    Atomic<int, Order::RELAXED> g_clock_read{0};

    // The park is g_slay_park, which NOTHING posts.
    void clock_after_kill_worker(void*)
    {
        kos_sem_post(&g_done);
        g_clock_wait = kos_sem_wait(&g_slay_park, KOS_NEVER);
        (void)kos_monotonic_now().ns;
        g_clock_read = 1;
        kos_exit(0); // the death point
    }

    void t_clock_after_kill()
    {
        TAP_ASK(.workers = 1);
        kos::thread::Handle killed;
        ArmHold hold;
        TAP_HOLD(hold.thread(&killed));
        TAP_CHECK(kos_sem_init(&g_slay_park, 0) == 0);
        // Above one kernel core the kill can land before the park, ending the worker at the
        // wait's entry: a staging that did not take.
        g_clock_wait = CLOCK_NOT_WOKEN;
        g_clock_read = 0;
        for (int attempt = 0; attempt < SLAY_STAGE_TRIES and g_clock_wait != -KOS_ECANCELED;
             attempt++)
        {
            killed = kos::thread::create(clock_after_kill_worker, nullptr, "clkk", 10);
            TAP_CHECK(killed.valid());
            TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
            TAP_CHECK(killed.cancel(KOS_CANCEL_KILL) == 0);
            TAP_CHECK(thread_end(&killed) == 0);
        }
        if (g_clock_wait != -KOS_ECANCELED)
        {
            TAP_SKIP_VACUOUS("the park was never reached in %d stagings", SLAY_STAGE_TRIES);
            return;
        }
        TAP_CHECK(g_clock_read == KICKOS_CLOCK_USER);
    }

    // The gate, which is the kill gate unchanged: slay reaches exactly the set kill reaches, the
    // caller's own task, whichever thread of it made the target.
    kos_sem_t g_gate_never = KOS_SEM_INIT(0);
    kos_thread_t g_gate_victim = KOS_THREAD_NONE;
    void slay_gate_victim(void*)
    {
        kos_sem_wait(&g_gate_never, KOS_NEVER);
    }
    void slay_gate_probe(void*)
    {
        char c = 'x';
        if (kos_thread_cancel(g_gate_victim, KOS_CANCEL_SLAY) == 0)
        {
            c = 'S';
        }
        log_put(c);
    }

    void t_thread_slay_gate()
    {
        TAP_ASK(.workers = 2);
        log_reset();
        kos::thread::Handle probe;
        kos::thread::Handle victim;
        kos::thread::Handle s;
        ArmHold hold;
        TAP_HOLD(hold.thread(&probe) and hold.thread(&victim) and hold.thread(&s));
        TAP_CHECK(kos_thread_cancel(KOS_THREAD_NONE, KOS_CANCEL_SLAY) == -KOS_EBADF);
        TAP_CHECK(kos_thread_cancel(0x7fffffffu, KOS_CANCEL_SLAY) == -KOS_EBADF);
        // Not -KOS_EDEADLK as join answers: this call returns to its caller, which a slay lets
        // run no further.
        TAP_CHECK(kos_thread_cancel(g_main, KOS_CANCEL_SLAY) == -KOS_EINVAL);
        // An EXITED-but-unreclaimed slot, which join deliberately ACCEPTS and every cancel
        // deliberately refuses: there is nothing left in it to condemn.
        probe = kos::thread::create(join_probe, nullptr, "slgn", 10);
        TAP_CHECK(probe.valid());
        kos_thread_t const exited = probe.id();
        TAP_CHECK(thread_end(&probe) == 0);
        TAP_CHECK(kos_thread_cancel(exited, KOS_CANCEL_SLAY) == -KOS_EBADF);
        // The init's first thread, slot 0 at generation 0: alive, and of another task.
        TAP_CHECK(kos_thread_cancel(0, KOS_CANCEL_SLAY) == -KOS_EPERM);
        victim = kos::thread::create(slay_gate_victim, nullptr, "slvt", 10);
        TAP_CHECK(victim.valid());
        g_gate_victim = victim.id();
        s = kos::thread::create(slay_gate_probe, nullptr, "slst", 10);
        TAP_CHECK(s.valid());
        int status = 0;
        TAP_CHECK(kos_thread_join(victim.id(), &status, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(status == KOS_EXIT_CANCELLED);
        TAP_CHECK(hold.joined());
        TAP_CHECK(log_eq("S"));
    }

    // --- Slay: the group form ---------------------------------------------------
#if KICKOS_SELFTEST_PEER
    // Announces itself on the notification at 0, then parks on g_slay_park.
    int slay_task()
    {
        (void)kos_notify(child_cap(0));
        kos_sem_wait(&g_slay_park, KOS_NEVER);
        return 1;
    }
#endif
    void t_task_slay_group()
    {
        TAP_ASK(.workers = 1, .tasks = 1, .notifies = 1);
        kos_task_t task = KOS_TASK_NONE;
        kos_cap_t announced = KOS_CAP_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&task) and hold.notify(&announced));
        TAP_CHECK(kos_notify_create(&announced) == 0);
        kos_cap_grant const caps[] = {{announced, KOS_CAP_SIGNAL}};
        TAP_CHECK(PeerRun("tsly").caps(caps, 1).notify(announced).start(&task) == 0);
        uint32_t bits = 0;
        TAP_CHECK(kos_notify_wait(announced, ~0u, after_us(STALL_TOLERANT_US), &bits) == 0);
        kos_task_t const slain = task;
        // Every member is gone once the death watch reports it.
        TAP_CHECK(task_end(&task, STALL_TOLERANT_US, announced) == 0);
        // The hold went with the death, so the handle names nothing: a second call cannot
        // resolve it.
        TAP_CHECK(kos_task_slay(slain) == -KOS_EBADF);
    }

    // --- Slay: condemned is not yet gone ----------------------------------------
    // The cancel answers once raised, and a join bounded below the victim's death times out. It
    // needs a victim that CANNOT be scheduled while the join's deadline runs, so a higher-priority
    // thread holds the CPU across it: the starvation hazard the timeout exists to make visible
    // instead of hiding in an unbounded park.
    constexpr uint32_t SLAY_TIMEOUT_US = 4000;
    constexpr uint64_t SLAY_HOG_NS = 60000000ull; // 15x the deadline
    constexpr uint8_t SLAY_HOG_PRIO = 11;

    // Published so the caller can tell a window it still holds from one it has already
    // spent; 0 until the hog has actually run, which a spawn does not guarantee.
    // The stamp is the low 32 bits of the start, never the 64-bit deadline: a 60 ms window
    // inside the 4.29 s wrap leaves the elapsed arithmetic unambiguous.
    Atomic<uint32_t, Order::RELAXED> g_hog_start_ns{0};

    void slay_hog(void*) // caps: none
    {
        kos_monotonic_t const start = kos_monotonic_now();
        kos_monotonic_t const until = kos_after(start, kos_ns(SLAY_HOG_NS));
        g_hog_start_ns = static_cast<uint32_t>(start.ns);
        while (kos_monotonic_now().ns < until.ns)
        {
        }
    }

    // The hog must have more window left than the deadline the caller is about to arm, or
    // the join measures nothing. Twice the deadline, so the margin is not itself the race.
    bool hog_window_open()
    {
        uint32_t const start = g_hog_start_ns;
        if (start == 0)
        {
            // Not yet run is the healthy case and the opposite of spent: the whole window is still
            // ahead.
            return true;
        }
        uint32_t const window = static_cast<uint32_t>(SLAY_HOG_NS);
        uint32_t const elapsed = static_cast<uint32_t>(kos_monotonic_now().ns) - start;
        if (elapsed >= window)
        {
            return false;
        }
        return (window - elapsed) > (2u * SLAY_TIMEOUT_US * 1000u);
    }

    // Whether the hog had run by `at` and its window had not closed: a host stall can outlast it.
    bool hog_window_held(uint32_t at)
    {
        uint32_t const start = g_hog_start_ns;
        return start != 0 and at - start < static_cast<uint32_t>(SLAY_HOG_NS);
    }

    void t_thread_slay_timeout()
    {
        // The instrument is starvation: one hog outranking the victim denies it THE core, so the
        // join's wait expires while the death stays owed. Above one core the placement of N spinners
        // is the scheduler's to choose.
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.workers = 2);
        kos::thread::Handle victim;
        kos::thread::Handle hog;
        ArmHold hold;
        TAP_HOLD(hold.thread(&victim) and hold.thread(&hog));
        TAP_CHECK(kos_sem_init(&g_slay_park, 0) == 0);
        g_slay_window = 0;
        TAP_CHECK(stage_a_parked_slay_worker(&victim));
        // Spawned AFTER the victim is staged: a spawn is not a barrier and this one would otherwise
        // hog the staging itself. main stays above the hog until the join's wait expires, so the
        // hog runs only once main parks in the join, and main is woken past it at the timeout.
        g_hog_start_ns = 0; // a previous arm's window must not read as this one's
        TAP_CHECK(main_above(SLAY_HOG_PRIO + 1));
        hog = kos::thread::create(slay_hog, nullptr, "shog", SLAY_HOG_PRIO);
        bool const open = hog.valid() and hog_window_open();
        int slain = -99;
        int joined = 0;
        int slay_window = -1;
        bool held = false;
        uint64_t join_ns = 0;
        if (open)
        {
            // Condemned, not gone: the redirect is armed and irrevocable, and the sweep has not
            // run because the victim has not been given the CPU to run it on.
            slain = victim.cancel(KOS_CANCEL_SLAY);
            uint64_t const asked = static_cast<uint64_t>(kos_monotonic_now().ns);
            joined = victim.join_for(std::chrono::microseconds{SLAY_TIMEOUT_US});
            uint64_t const back = static_cast<uint64_t>(kos_monotonic_now().ns);
            held = hog_window_held(static_cast<uint32_t>(back));
            join_ns = back - asked;
            slay_window = g_slay_window;
        }
        TAP_CHECK(main_back());
        TAP_CHECK(hog.valid());
        if (not open)
        {
            TAP_SKIP_VACUOUS("hog window spent before the slay, starvation not established");
            return;
        }
        TAP_CHECK(slain == 0);
        // A timeout this late is a timer fault, not a stall to skip.
        TAP_CHECK(joined != -KOS_ETIMEDOUT
                  or join_ns <= (SLAY_TIMEOUT_US + STALL_TOLERANT_US) * 1000ull);
        if (not held)
        {
            TAP_SKIP_VACUOUS("hog window spent during the join, starvation not established");
            return;
        }
        TAP_CHECK(joined == -KOS_ETIMEDOUT);
        TAP_CHECK(slay_window == 0); // and it never got its window either
        // Irrevocable is the claim, so the same handle must reach GONE with no second
        // request: the timeout gave up on the wait, never on the death.
        TAP_CHECK(kos_thread_join(victim.id(), nullptr, after_us(STALL_TOLERANT_US)) == 0);
        int const slay_window_after_join = g_slay_window;
        TAP_CHECK(slay_window_after_join == 0);
        TAP_CHECK(hold.joined());
    }

    // --- Self-grant, and the region budget that bounds it ----------------------
    // Exercises the REFUSAL at the region-budget ceiling: the call MUST fail loudly
    // (-KOS_ENOMEM) and never truncate the region set. Runs in an unprivileged CHILD: a
    // privileged caller's self-grants are answered "already reachable" without spending a
    // descriptor, so the ceiling would be unreachable. Each descriptor is bought with a
    // one-byte block, the smallest region this backend can describe.
    constexpr int SG_MAX = 12; // > KICKOS_MPU_MAX_REGIONS, so the loop must end refused
    struct SgReport
    {
        int32_t ok;       // descriptors accepted before the ceiling
        int32_t refusal;  // the code that ended the loop
        int32_t badsize;
        int32_t readback;
    };
    // The ceiling is a different one where a backend translates. No descriptor is seated
    // there, so the self-grant spends no region budget; what runs out is the RESERVATION
    // list, which allocation spends one slot of. The child is then a task of its own, whose
    // list its end gives back, and it takes one block more than its space has slots left.
#if KICKOS_HAVE_ASPACE
#define SG_ASK ST_NO_RAM
#if KICKOS_SELFTEST_PEER
    int64_t sg_count(uint32_t which)
    {
        uint32_t n = 0;
        if (kos_mem_count(which, &n) != 0)
        {
            return -1;
        }
        return n;
    }
    int sg_budget()
    {
        int64_t const free_slots = sg_count(KOS_MEM_RANGES_FREE);
        if (free_slots < 0)
        {
            return -1;
        }
        return static_cast<int>(free_slots) + 1;
    }
    // Where no block is left: -KOS_ENOMEM at the reservation ceiling, frames still free.
    int32_t sg_out_of_blocks()
    {
        int64_t const ranges = sg_count(KOS_MEM_RANGES_FREE);
        int64_t const frames = sg_count(KOS_MEM_FRAMES_FREE);
        if (ranges == 0 and frames > 0)
        {
            return -KOS_ENOMEM;
        }
        return -KOS_EINVAL;
    }
#endif
#else
    constexpr RamAsk SG_RAM = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
#define SG_ASK SG_RAM
    static_assert(sizeof(SG_RAM.size) / sizeof(SG_RAM.size[0]) == SG_MAX);
    int sg_budget()
    {
        return SG_MAX;
    }
    int32_t sg_out_of_blocks()
    {
        return -KOS_EINVAL;
    }
#endif
#if KICKOS_SELFTEST_PEER or not KICKOS_HAVE_ASPACE
    void* sg_block(int i)
    {
#if KICKOS_HAVE_ASPACE
        (void)i;
        return st_ram_own(1);
#else
        return st_ram_blocks<SG_RAM>[i];
#endif
    }

    void selfgrant_worker(void*) // caps: E(SIGNAL)@0
    {
        SgReport rep = {0, 0, 0, -1};
        // Size-0 refusal costs no descriptor. The address is a valid stack local, so the
        // refusal is about the SIZE alone.
        int probe = 0;
        rep.badsize = st_self_grant(&probe, 0, 0);
        int const budget = sg_budget();
        if (budget < 0)
        {
            rep.refusal = -KOS_EINVAL;
        }
        for (int i = 0; i < budget; i++)
        {
            void* const p = sg_block(i);
            if (p == nullptr)
            {
                rep.refusal = sg_out_of_blocks();
                break;
            }
            int32_t const rc = st_self_grant(p, 1, 0);
            if (rc != 0)
            {
                rep.refusal = rc;
                break;
            }
            // Touch the block just granted: an ungranted write from an unprivileged
            // thread faults, so reaching the readback is the positive half.
            *static_cast<volatile int*>(p) = 0x5A5A + i;
            rep.readback = *static_cast<volatile int*>(p) - i;
            rep.ok = rep.ok + 1;
        }
        (void)kos_send(handed(0), &rep, sizeof(rep), KOS_NEVER);
    }
#endif
    void t_selfgrant()
    {
#if KICKOS_HAVE_ASPACE
        TAP_ASK(.workers = 1, .tasks = 1, .endpoints = 1);
#else
        TAP_ASK(.workers = 1, .endpoints = 1);
#endif
        kos_cap_t ep = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.task(&t) and hold.thread(&w));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        // A space of its own where each task has one: its reservations are its own.
#if KICKOS_HAVE_ASPACE
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL}};
        TAP_CHECK(PeerRun("sgw").caps(caps, 1).start(&t) == 0);
#else
        hand(ep);
        w = kos::thread::create(selfgrant_worker, nullptr, "sgW", 10);
        TAP_CHECK(w.valid());
#endif
        SgReport rep = {-1, -1, -1, -1};
        TAP_CHECK(report_await(ep, &rep, sizeof(rep)));
        TAP_CHECK(hold.joined());
        if (t != KOS_TASK_NONE)
        {
            TAP_CHECK(peer_dead_status(t) == 0);
            TAP_CHECK(task_end(&t) == 0);
        }
        TAP_CHECK(rep.ok > 0 and rep.refusal == -KOS_ENOMEM);
        TAP_CHECK(rep.readback == 0x5A5A and rep.badsize == -KOS_EINVAL);
    }

    // Self-grant a three-granule block whose base is not four-granule aligned, on backends that
    // allow non-power-of-two regions: an invalid size-minus-one alignment check refuses it.
    // Where every block lands aligned the arm asserts nothing about alignment and says so.
    Atomic<int32_t, Order::RELAXED> g_sgnp_rc{-1};
    Atomic<int, Order::RELAXED> g_sgnp_ran{0};
    constexpr RamAsk SGNP_RAM = {ST_GRANULES(3), ST_GRANULES(3), ST_GRANULES(3),
                                 ST_GRANULES(3)};
    void* sgnp_pick()
    {
        size_t const g = arena_granule();
        void* const all[] = {st_ram<SGNP_RAM, 0>(), st_ram<SGNP_RAM, 1>(),
                             st_ram<SGNP_RAM, 2>(), st_ram<SGNP_RAM, 3>()};
        void* any = nullptr;
        for (void* const b : all)
        {
            if (b == nullptr)
            {
                continue;
            }
            any = b;
            if ((reinterpret_cast<uintptr_t>(b) & (4u * g - 1u)) != 0)
            {
                return b;
            }
        }
        return any;
    }
    void sgnp_worker(void*)
    {
        void* const pick = sgnp_pick();
        if (pick != nullptr)
        {
            g_sgnp_rc = st_self_grant(pick, 3u * arena_granule(), 0);
            g_sgnp_ran = 1;
        }
    }
    // --- Which region-encoding mode is live on this board ----------------------
    // A 3-granule block is recorded at the extent the backend reserved: 3 granules on a
    // base+limit backend, 4 on a pow2 one. A self-grant of 4 granules from its base is owned
    // only in the second case. A self-grant of one granule over a 1-byte block is owned and one
    // byte more is not, whatever the neighbours, which is what checks the granule the selftest
    // assumes against the allocator. The blocks are mem_self_grant_nonpow2's and
    // mem_self_grant's, so the grants here take no region those arms do not. Without enforcement
    // the grant answers "already reachable" for any address. Not registered under translation,
    // whose reservations come out of a first-fit bitmap.
#if not KICKOS_HAVE_ASPACE
#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU
#define RM_ASK SG_RAM
    Atomic<int32_t, Order::RELAXED> g_rm_rc{-1};
    Atomic<int32_t, Order::RELAXED> g_rm_exact_rc{-1};
    Atomic<int32_t, Order::RELAXED> g_rm_over_rc{0};
    Atomic<int, Order::RELAXED> g_rm_ran{0};
    void rm_worker(void*)
    {
        void* const blk = sgnp_pick();
        void* const one = st_ram<SG_RAM, 0>();
        g_rm_over_rc = st_self_grant(one, arena_granule() + 1u, 0);
        g_rm_exact_rc = st_self_grant(one, arena_granule(), 0);
        g_rm_rc = st_self_grant(blk, 4u * arena_granule(), 0);
        g_rm_ran = 1;
    }
#else
#define RM_ASK ST_NO_RAM
#endif
    void t_region_mode()
    {
#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU
        size_t const g = arena_granule();
        void* const one = st_ram<SG_RAM, 0>();
        TAP_CHECK(sgnp_pick() != nullptr and one != nullptr);
        // Unprivileged: a privileged caller is answered "already reachable".
        TAP_ASK(.workers = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(rm_worker, nullptr, "rmW", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        TAP_CHECK(g_rm_ran == 1);
        int32_t const exact = g_rm_exact_rc;
        int32_t const over = g_rm_over_rc;
        TAP_CHECK(exact == 0);
        TAP_CHECK(over == -KOS_EPERM or over == -KOS_EINVAL);
        int32_t const rc = g_rm_rc;
        bool pow2 = false;
        if (rc == 0)
        {
            pow2 = true;
            tap::diag("region shaping: POWER-OF-TWO (granule %lu, 3-granule request reserved %lu)",
                      static_cast<unsigned long>(g), static_cast<unsigned long>(4u * g));
        }
        else
        {
            TAP_CHECK(rc == -KOS_EPERM);
            tap::diag("region shaping: GRANULE-MULTIPLE (granule %lu, 3-granule request reserved %lu)",
                      static_cast<unsigned long>(g), static_cast<unsigned long>(3u * g));
        }
#if defined(KICKOS_MPU_MIN_REGION_CFG) and defined(KICKOS_MPU_REGION_POW2_CFG)
        // The chip file's region rule as the build hands it over; the seams answer that same
        // rule, so this does not check the rule itself.
        bool expect = true;
        if (KICKOS_MPU_MIN_REGION_CFG == 0 or KICKOS_MPU_REGION_POW2_CFG == 0)
        {
            expect = false;
        }
        TAP_CHECK(pow2 == expect);
#else
        (void)pow2;
#endif
#else
        TAP_SKIP_VACUOUS("no enforcement: every self-grant is already reachable");
#endif
    }
#endif

    void t_selfgrant_nonpow2()
    {
        // Unprivileged, like t_selfgrant: a privileged caller is
        // answered "already reachable" before the geometry is ever examined.
#if KICKOS_HAVE_ASPACE
        // From main, which is unprivileged here: a worker's transient stack can share the
        // granted block's leaf table, which the grant keeps.
        sgnp_worker(nullptr);
#else
        TAP_ASK(.workers = 1);
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = kos::thread::create(sgnp_worker, nullptr, "sgNP", 10);
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
#endif
        TAP_CHECK(g_sgnp_ran == 1);
        int32_t const sgnp_rc = g_sgnp_rc;
        TAP_CHECK(sgnp_rc == 0);
#if KICKOS_SELFTEST_FIT
        if (KICKOS_MPU_MIN_REGION_CFG != 0 and KICKOS_MPU_REGION_POW2_CFG == 0)
        {
            size_t const g = arena_granule();
            void* const pick = sgnp_pick();
            if ((reinterpret_cast<uintptr_t>(pick) & (4u * g - 1u)) == 0)
            {
                TAP_SKIP_VACUOUS("every block is 4-granule aligned");
                return;
            }
        }
#endif
    }
}

namespace selftest
{
    // The fill takes the free list whole and gives it back in the order it took it, so an
    // arm's own creates land where they would without the census.
    long cap_census()
    {
        TableFill fill;
        if (fill.stop != -KOS_EMFILE)
        {
            return -1;
        }
        return fill.n;
    }

    int st_self_grant(void* base, size_t size, uint32_t flags)
    {
#if KICKOS_HAVE_ASPACE and not KICKOS_SELFTEST_PEER
        long const before = tables_census();
        int const rc = kos_mem_self_grant(base, size, flags);
        long const after = tables_census();
        if (before >= 0 and after >= 0)
        {
            tap::census_expect(tables_census, after - before);
        }
        return rc;
#else
        return kos_mem_self_grant(base, size, flags);
#endif
    }
}

// --- The program API ----------------------------------------------------------------------
// peer0 to peer3, declared `start: on_request` over stpeer, each run an image of their own:
// argv[1] names what it does, and its exit status reports it.
//   argv hello  raise the first delegated notification, exit once the second is raised
//   hold        park for good
//   mine <v>    write <v> to its global, raise the first delegated notification, and once the
//               second is raised read <v> back
//   own         its statics read as the image states them, then written, so the next start of
//               the task finds them as the image states them again
//   poke <a>    write the word at address <a>, main's, which faults on a region board
//   sys <a>     hand the word at <a> to a system call, which answers -KOS_EFAULT there
//   nop         its errno reads 0 on entry, then is set
//   nonblock    starts blocking, sets O_NONBLOCK, raises the first delegated notification and
//               exits once the second is raised, still non-blocking
namespace
{
    // A .data word and a .bss word every image over this program holds its own copy of.
    constexpr uint32_t PA_DATA = 0x5A5A1234u;
    uint32_t volatile g_pa_data = PA_DATA;
    uint32_t volatile g_pa_bss;
    // A C++ static its image's constructors set, at every start of the task.
    constexpr uint32_t PA_CXX = 0x0C0FFEE5u;
    struct PaCxx
    {
        PaCxx()
        {
            value = PA_CXX;
        }
        uint32_t volatile value;
    };
    PaCxx g_pa_cxx;

    enum PeerExit : int
    {
        PEER_OK = 0,
        PEER_ARGV = 1,
        PEER_DATA = 10,
        PEER_BSS = 11,
        PEER_CXX = 12,
        PEER_STDIO = 13,
        PEER_LIBC = 14,
        PEER_POKED = 20,
        PEER_SYS = 21,
        PEER_ERRNO = 22,
        PEER_NB_LEAKED = 24,
        PEER_NB_LOST = 25
    };

// Where each task's statics are a region of its threads alone.
#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU and not KICKOS_HAVE_ASPACE and not KICKOS_ARCH_SIM
#define PA_REGION_BOARD 1
#else
#define PA_REGION_BOARD 0
#endif

#if KICKOS_SELFTEST_PEER
    // Its thread's libc state is primed from the image's: the streams, and where the state holds
    // it the generator's seed. The image's own state is then written, which no later start of
    // the task may find.
    int peer_libc()
    {
        if (stdin != &__sf[0] or stdout != &__sf[1] or stderr != &__sf[2])
        {
            return PEER_STDIO;
        }
#ifndef _REENT_SMALL
        if (_REENT_RAND_NEXT(_REENT) != 1u)
        {
            return PEER_LIBC;
        }
        _REENT_RAND_NEXT(_GLOBAL_REENT) = 7u;
#endif
        _GLOBAL_REENT->_stdin = nullptr;
        return PEER_OK;
    }

#endif

    bool pa_nonblocking()
    {
        return (fcntl(1, F_GETFL) & O_NONBLOCK) != 0;
    }

    void pa_nonblock_set(bool on)
    {
        int flags = 0;
        if (on)
        {
            flags = O_NONBLOCK;
        }
        (void)fcntl(1, F_SETFL, flags);
    }

#if KICKOS_SELFTEST_PEER
    int peer_own()
    {
        if (g_pa_data != PA_DATA)
        {
            return PEER_DATA;
        }
        if (g_pa_bss != 0u)
        {
            return PEER_BSS;
        }
        if (g_pa_cxx.value != PA_CXX)
        {
            return PEER_CXX;
        }
        int const libc = peer_libc();
        if (libc != PEER_OK)
        {
            return libc;
        }
        g_pa_data = 3u;
        g_pa_bss = 4u;
        g_pa_cxx.value = 5u;
        return PEER_OK;
    }
#endif
}

namespace
{
    // One life of ram_comes_back's task: its two blocks are its whole `ram_bytes` budget
    // (CMakeLists.txt) where the board does not translate.
    constexpr uint32_t RL_BLOCK = 512;
    constexpr int RL_BLOCKS = 2;
    constexpr int RL_STARTS = 600;
    constexpr int RL_REFUSED = 41;
    constexpr int RL_DIRTY = 42;
    constexpr int RL_OVER = 43;
    constexpr uint32_t RL_MARK = 0xA5C3A5C3u;

#if KICKOS_SELFTEST_PEER
    int peer_ram_life()
    {
        for (int b = 0; b < RL_BLOCKS; b++)
        {
            volatile uint32_t* const words = static_cast<volatile uint32_t*>(st_ram_own(RL_BLOCK));
            if (words == nullptr
                or st_self_grant(const_cast<uint32_t*>(words), RL_BLOCK, 0) != 0)
            {
                return RL_REFUSED;
            }
            for (uint32_t i = 0; i < RL_BLOCK / sizeof(uint32_t); i++)
            {
                if (words[i] != 0u)
                {
                    return RL_DIRTY;
                }
                words[i] = RL_MARK;
            }
        }
#if KICKOS_SELFTEST_FIT
        if (st_ram_own(RL_BLOCK) != nullptr)
        {
            return RL_OVER;
        }
#endif
        return PEER_OK;
    }
#endif
}

#if KICKOS_SELFTEST_PEER
namespace
{
    // The roles of the arms before the program API's.
    int peer_roles_arms(int argc, char** argv)
    {
        char const* const role = argv[1];
        char const* const a0 = argv[2];
        void* at = nullptr;
        if (argc >= 3)
        {
            at = reinterpret_cast<void*>(peer_word(a0));
        }
        if (argc == 2 and peer_is(role, "cdest"))
        {
            return capdest_peer();
        }
        if (argc == 4 and peer_is(role, "rpother"))
        {
            return reply_stranger(a0, argv[3]);
        }
        if (argc == 2 and peer_is(role, "hor"))
        {
            return ho_receiver();
        }
        if (argc == 2 and peer_is(role, "clgate"))
        {
            return claimgate_peer();
        }
        if (argc == 2 and peer_is(role, "reclaim"))
        {
            return reclaim_peer();
        }
        if (argc == 2 and peer_is(role, "rbden"))
        {
            return outcome_peer();
        }
        if (argc == 2 and peer_is(role, "auth"))
        {
            return auth_peer();
        }
        if (argc == 3 and peer_is(role, "tauth"))
        {
            return task_auth_peer(a0);
        }
#if KICKOS_HAVE_MPU and not KICKOS_ARCH_SIM and defined(KICKOS_SELFTEST_REGION_BUS_MASTER)
        if (argc == 2 and peer_is(role, "apwm"))
        {
            return apw_master_peer();
        }
#endif
#if KICKOS_HAVE_MPU and not KICKOS_ARCH_SIM
        if (argc == 2 and peer_is(role, "obuf"))
        {
            return outbuf_holder();
        }
#endif
        if (argc == 2 and peer_is(role, "pe"))
        {
            return periph_enable_peer();
        }
        if (argc == 2 and peer_is(role, "prwh"))
        {
            return periph_reg_write_held();
        }
#if KICKOS_ARCH_SIM
        if (argc == 2 and peer_is(role, "pvs"))
        {
            return pvs_holder();
        }
        if (argc == 2 and peer_is(role, "pvsat"))
        {
            return pvs_at();
        }
        if (argc == 2 and peer_is(role, "wlh"))
        {
            return wl_holder();
        }
        if (argc == 2 and peer_is(role, "wls"))
        {
            return wl_server();
        }
#endif
#if KICKOS_HAVE_MPU || defined(KICKOS_SELFTEST_SPARE_DEV)
        if (argc == 3 and peer_is(role, "wg"))
        {
            return wg_peer(a0);
        }
        if (argc == 2 and peer_is(role, "wgh"))
        {
            (void)wg_peer("1");
            while (true)
            {
                kos_sleep_for(kos_s(1));
            }
        }
        if (argc == 2 and peer_is(role, "wt"))
        {
            return wt_peer();
        }
#endif
#if KICKOS_MEMORY_ENFORCED and not KICKOS_HAVE_ASPACE
        if (argc == 2 and peer_is(role, "rsr"))
        {
            return rs_receiver();
        }
        if (argc == 2 and peer_is(role, "rss"))
        {
            return rs_sender();
        }
#if ARCH_USER_STORE_CHECKED
        if (argc == 2 and (peer_is(role, "rsi") or peer_is(role, "rsio")))
        {
            return rs_info_receiver(peer_is(role, "rsio"));
        }
        if (argc == 2 and (peer_is(role, "rsl") or peer_is(role, "rslr")))
        {
            return rs_caller_peer(peer_is(role, "rslr"));
        }
        if (argc == 2 and (peer_is(role, "rsv") or peer_is(role, "rsh")))
        {
            return rs_server(peer_is(role, "rsh"));
        }
#endif
#endif
        if (argc == 2 and peer_is(role, "pdslow"))
        {
            return pd_slow_end();
        }
        if (argc == 2 and peer_is(role, "pdspawn"))
        {
            return pd_spawns();
        }
        if (argc == 2 and peer_is(role, "cstk"))
        {
            caller_stack_worker(nullptr);
            return 0;
        }
#if defined(__arm__) and not KICKOS_HAVE_ASPACE and KICKOS_FAULT_ISOLATION
        if (argc == 2 and peer_is(role, "pfv"))
        {
            return pf_victim();
        }
#endif
        if (argc == 2 and peer_is(role, "pcc"))
        {
            return pc_task();
        }
        if (argc == 2 and peer_is(role, "scself"))
        {
            sc_worker(nullptr);
        }
        if (argc == 2 and peer_is(role, "cself"))
        {
            return cancel_self_entry();
        }
        if (argc == 3 and peer_is(role, "xd"))
        {
            xd_worker(at);
            return 0;
        }
        if (argc == 2 and peer_is(role, "tw"))
        {
            return tw_member();
        }
        if (argc == 2 and peer_is(role, "txret"))
        {
            return tx_entry_returns();
        }
        if (argc == 2 and peer_is(role, "txexit"))
        {
            return tx_entry_exits();
        }
        if (argc == 2 and peer_is(role, "td"))
        {
            return td_entry();
        }
        if (argc == 3 and peer_is(role, "og"))
        {
            return og_stranger(a0);
        }
#if KICKOS_HAVE_MPU || defined(KICKOS_SELFTEST_SPARE_DEV)
        if (argc == 2 and peer_is(role, "eo"))
        {
            return eo_owner();
        }
#endif
        if (argc == 2 and peer_is(role, "tgk"))
        {
            return task_member();
        }
        if (argc == 2 and peer_is(role, "tsly"))
        {
            return slay_task();
        }
#if KICKOS_HAVE_ASPACE
        if (argc == 2 and peer_is(role, "sgw"))
        {
            selfgrant_worker(nullptr);
            return 0;
        }
#endif
        if (argc == 3 and peer_is(role, "jft"))
        {
            return join_foreign_task(a0);
        }
        if (argc == 3 and peer_is(role, "xg"))
        {
            xg_worker(at);
            return 0;
        }
#if KICKOS_FAULT_ISOLATION
        if (argc == 2 and peer_is(role, "txtrap"))
        {
            return tx_trap_task();
        }
#endif
#if KICKOS_MEMORY_ENFORCED && KICKOS_FAULT_ISOLATION
        if (argc == 4 and peer_is(role, "wro"))
        {
            return wro_task(a0, argv[3]);
        }
#if not KICKOS_HAVE_ASPACE
        if (argc == 3 and peer_is(role, "wros"))
        {
            return wro_sys_child(a0);
        }
#endif
        if (argc == 3 and peer_is(role, "txmf"))
        {
            return tx_member_touches(a0);
        }
#if KICKOS_SELFTEST_WILD_SP
        if (argc == 3 and peer_is(role, "txws"))
        {
            return tx_entry_waits(tx_goes_wild_once_spinning);
        }
#endif
        if (argc == 3 and peer_is(role, "txcf"))
        {
            return tx_killed_faults(a0);
        }
        if (argc == 2 and peer_is(role, "txkill"))
        {
            return tx_entry_cancelled(KOS_CANCEL_KILL);
        }
        if (argc == 2 and peer_is(role, "txslay"))
        {
            return tx_entry_cancelled(KOS_CANCEL_SLAY);
        }
#endif
        (void)at;
        return PEER_WHAT;
    }

    // The roles of this file's own arms; PEER_WHAT for any other.
    int peer_roles_main(int argc, char** argv)
    {
#if KICKOS_HAVE_ASPACE
        if (argc == 3 and peer_is(argv[1], "foreign"))
        {
            peer_foreign(argv[2]);
            return PEER_OK;
        }
#endif
        if (argc == 2 and peer_is(argv[1], "own"))
        {
            return peer_own();
        }
        if (argc == 2 and peer_is(argv[1], "ramlife"))
        {
            return peer_ram_life();
        }
        if (argc == 2 and peer_is(argv[1], "nop"))
        {
            if (errno != 0)
            {
                return PEER_ERRNO;
            }
            errno = 1;
            return PEER_OK;
        }
        if (argc == 2 and peer_is(argv[1], "nonblock"))
        {
            if (pa_nonblocking())
            {
                return PEER_NB_LEAKED;
            }
            pa_nonblock_set(true);
            (void)kos_notify(KOS_SPAWN_DELEGATED_CAP0);
            uint32_t bits = 0;
            (void)kos_notify_wait(KOS_SPAWN_DELEGATED_CAP0 + 1, 0xFFFFFFFFu, KOS_NEVER, &bits);
            if (not pa_nonblocking())
            {
                return PEER_NB_LOST;
            }
            return PEER_OK;
        }
        if (argc == 2 and peer_is(argv[1], "hold"))
        {
            while (true)
            {
                kos_sleep_for(kos_s(1));
            }
        }
        if (argc == 3 and peer_is(argv[1], "mine"))
        {
            g_pa_data = static_cast<uint32_t>(peer_word(argv[2]));
            (void)kos_notify(KOS_SPAWN_DELEGATED_CAP0);
            uint32_t bits = 0;
            (void)kos_notify_wait(KOS_SPAWN_DELEGATED_CAP0 + 1, 0xFFFFFFFFu, KOS_NEVER, &bits);
            if (g_pa_data != static_cast<uint32_t>(peer_word(argv[2])))
            {
                return PEER_DATA;
            }
            return PEER_OK;
        }
        if (argc == 3 and peer_is(argv[1], "poke"))
        {
            *reinterpret_cast<uint32_t volatile*>(peer_word(argv[2])) = 1u;
            return PEER_POKED;
        }
        if (argc == 3 and peer_is(argv[1], "sys"))
        {
            int const rc = kos_word_wait(reinterpret_cast<uint32_t*>(peer_word(argv[2])), 0u,
                                         KOS_POLL);
            if (rc != -KOS_EFAULT)
            {
                return PEER_SYS;
            }
            return PEER_OK;
        }
        if (argc == 3 and peer_is(argv[1], "argv"))
        {
            if (not peer_is(argv[0], "peer0") or not peer_is(argv[2], "hello") or argv[3] != nullptr)
            {
                return PEER_ARGV;
            }
            int const libc = peer_libc();
            if (libc != PEER_OK)
            {
                return libc;
            }
            (void)kos_notify(KOS_SPAWN_DELEGATED_CAP0);
            uint32_t bits = 0;
            (void)kos_notify_wait(KOS_SPAWN_DELEGATED_CAP0 + 1, 0xFFFFFFFFu, KOS_NEVER, &bits);
            return PEER_OK;
        }
        return peer_roles_arms(argc, argv);
    }
}
#endif

namespace
{
    // The kernel's create, past the library's checks.
    int raw_create(uint32_t decl, uintptr_t const* args, uint32_t argc, uint32_t size)
    {
        kos_task_params p{};
        kos_task_t t = KOS_TASK_NONE;
        return static_cast<int>(arch_syscall(
            KOS_SYS_TASK_CREATE, decl, reinterpret_cast<uintptr_t>(&p),
            reinterpret_cast<uintptr_t>(&t), reinterpret_cast<uintptr_t>(args),
            kos_task_args_pack(argc, size)));
    }

    void t_program_api()
    {
        TAP_ASK(.tasks = 2, .notifies = 2, .caps = 4);
        kos_cap_t n = KOS_CAP_NONE;
        TAP_CHECK(kos_notify_create(&n) == 0);
        kos_cap_t release = KOS_CAP_NONE;
        TAP_CHECK(kos_notify_create(&release) == 0);

        kos_task_params p{};
        kos_task_t t = KOS_TASK_NONE;
        TAP_CHECK(kos_task_create("no-such-program", &p, &t) == -KOS_ENOENT);
        p.instance = "nosuch";
        TAP_CHECK(kos_task_create(PEER_PROGRAM, &p, &t) == -KOS_ENOENT);
        TAP_CHECK(kos_instance_find(PEER_PROGRAM, "nosuch") == -KOS_ENOENT);
        TAP_CHECK(raw_create(0xFFFFu, nullptr, 0, 0) == -KOS_ENOENT);
        TAP_CHECK(raw_create(0x10000u, nullptr, 0, 0) == -KOS_ENOENT);
        // main is the init's to start, and an instance of main's own program, not stpeer's.
        p.instance = "main";
        TAP_CHECK(kos_task_create("main", &p, &t) == -KOS_EPERM);
        TAP_CHECK(kos_task_create(PEER_PROGRAM, &p, &t) == -KOS_ENOENT);

        // Argument bytes the library would not make: refused, and no task left behind.
        {
            uint32_t const peer0 = static_cast<uint32_t>(kos_instance_find(PEER_PROGRAM, "peer0"));
            uintptr_t words[3] = {2u * sizeof(uintptr_t), 0u, 0u};
            constexpr uint32_t WORD = sizeof(uintptr_t);
            TAP_CHECK(raw_create(peer0, words, 1, WORD) == -KOS_EINVAL); // no room for the words
            TAP_CHECK(raw_create(peer0, words, KICKOS_MAX_ARGC + 1u, 0xFFFFu) == -KOS_EINVAL);
            TAP_CHECK(raw_create(peer0, words, 1, 2u * WORD + KICKOS_ARGV_MAX + 1u) == -KOS_EINVAL);
            words[0] = 3u * WORD;
            TAP_CHECK(raw_create(peer0, words, 1, 3u * WORD) == -KOS_EINVAL); // starts past the end
            words[0] = 2u * WORD;
            words[2] = ~static_cast<uintptr_t>(0);
            TAP_CHECK(raw_create(peer0, words, 1, 3u * WORD) == -KOS_EINVAL); // no NUL at the end
            // The last 128 bytes of the address space: the RX's fixed vectors, no memory elsewhere.
            TAP_CHECK(raw_create(peer0, reinterpret_cast<uintptr_t const*>(~uintptr_t{0x7F}), 0, WORD)
                      == -KOS_EFAULT);
        }

        // The instance field: peer0 starts, its argv and its capability arrive.
        char const* argv[] = {"peer0", "argv", "hello", nullptr};
        kos_cap_grant caps[] = {{n, KOS_CAP_SIGNAL}, {release, KOS_CAP_WAIT}};
        p.instance = "peer0";
        p.argv = argv;
        p.caps = caps;
        p.cap_count = 2;
        TAP_CHECK(kos_task_create(PEER_PROGRAM, &p, &t) == 0);
        uint32_t bits = 0;
        TAP_CHECK(kos_notify_wait(n, 0xFFFFFFFFu, after_us(STALL_TOLERANT_US), &bits) == 0);

        // Live: by name it is busy, and once every other instance is live too none is left to
        // this creator.
        kos_task_t again = KOS_TASK_NONE;
        TAP_CHECK(kos_task_create(PEER_PROGRAM, &p, &again) == -KOS_EBUSY);
        kos_task_t rest[SELFTEST_PEERS] = {};
        char const* hold[] = {"peer", "hold", nullptr};
        kos_task_params q{};
        q.argv = hold;
        for (int i = 1; i < KICKOS_SELFTEST_PEERS; i++)
        {
            TAP_CHECK(kos_task_create(PEER_PROGRAM, &q, &rest[i]) == 0);
        }
        p.instance = nullptr;
        TAP_CHECK(kos_task_create(PEER_PROGRAM, &p, &again) == -KOS_EBUSY);
        TAP_CHECK(again == KOS_TASK_NONE);
        for (int i = 1; i < KICKOS_SELFTEST_PEERS; i++)
        {
            TAP_CHECK(task_end(&rest[i], STALL_TOLERANT_US, n) == 0);
        }

        TAP_CHECK(kos_notify(release) == 0);
        TAP_CHECK(peer_dead_status(t) == 0);
        TAP_CHECK(kos_task_slay(t) == 0);
        TAP_CHECK(kos_handle_close(release) == 0);
        TAP_CHECK(kos_handle_close(n) == 0);
    }

    // peer0 started with argv { "peer0", what, arg }, retried while its last incarnation's
    // members are still dying, into *t; the create's answer.
    int pa_start(char const* what, char const* arg, kos_task_t* t)
    {
        char const* argv[] = {"peer0", what, arg, nullptr};
        kos_task_params p{};
        p.instance = "peer0";
        p.argv = argv;
        return peer_start(p, t);
    }

    // peer0's exit status for `what` and `arg`, or a value no status takes.
    int pa_run(char const* what, char const* arg = nullptr)
    {
        kos_task_t t = KOS_TASK_NONE;
        if (pa_start(what, arg, &t) != 0)
        {
            return PEER_UNDEAD;
        }
        return peer_dead_status(t);
    }

    // Each task runs an image of its own, and each start of it starts from that image: peer0's
    // statics read as the image states them though main wrote its own, and read so again at
    // peer0's next start though peer0 wrote them; main's are its own.
    void t_image_statics()
    {
        TAP_ASK(.tasks = 1);
        g_pa_data = 42u;
        g_pa_bss = 43u;
        g_pa_cxx.value = 44u;
        TAP_CHECK(pa_run("own") == PEER_OK);
        TAP_CHECK(pa_run("own") == PEER_OK);
        TAP_CHECK(g_pa_data == 42u and g_pa_bss == 43u and g_pa_cxx.value == 44u);
#if PA_REGION_BOARD
        // Another task's state is outside a thread's region set: a global, a C++ static, its
        // stdout, the last word of its window, where its heap ends, the lock words of its stdout
        // and its malloc, and its environment. A write faults the writer's task, and a system
        // call handed the address answers -KOS_EFAULT.
        kos_image_header const& own = kickos_image_header;
        uintptr_t const targets[] = {
            reinterpret_cast<uintptr_t>(&g_pa_data),
            reinterpret_cast<uintptr_t>(&g_pa_cxx.value),
            reinterpret_cast<uintptr_t>(stdout),
            own.window_start + own.window_size - sizeof(uint32_t),
            reinterpret_cast<uintptr_t>(kos_libc_file_lock(stdout)),
            reinterpret_cast<uintptr_t>(kos_libc_malloc_lock()),
            reinterpret_cast<uintptr_t>(&environ),
        };
        for (uintptr_t const target : targets)
        {
            PeerHex const at = peer_hex(target);
            TAP_CHECK(pa_run("poke", at.s) == KOS_EXIT_FAULT);
            TAP_CHECK(pa_run("sys", at.s) == PEER_OK);
        }
        TAP_CHECK(g_pa_data == 42u and g_pa_cxx.value == 44u);
#endif
        kos_task_t last = KOS_TASK_NONE;
        TAP_CHECK(pa_start("nop", nullptr, &last) == 0);
        TAP_CHECK(peer_dead_status(last) == PEER_OK);
        TAP_CHECK(kos_task_slay(last) == 0);
    }

    // peer0's entry outranks main, so it has run to its end before the create returns.
    void t_image_preempts_creator()
    {
        TAP_SKIP_ONE_CORE_ORDER();
        TAP_ASK(.tasks = 1);
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.task(&t));
        TAP_CHECK(pa_start("nop", nullptr, &t) == 0);
        int status = 0;
        TAP_CHECK(state_ended(kos_task_state(t, &status)));
        TAP_CHECK(peer_dead_status(t) == PEER_OK);
    }

#if KICKOS_ARCH_SIM
    // The fake register block answers only a holder of its window: a task holding none faults on
    // a store to its first window and to the console's.
    void t_pvreg_unheld()
    {
        TAP_ASK(.tasks = 1, .endpoints = 1);
        kos_cap_t ep = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.task(&t));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        kos_cap_grant const caps[] = {{ep, KOS_CAP_SIGNAL}};
        TAP_CHECK(PeerRun("pvsat").caps(caps, 1).windows(DeviceWindow(PVS_BASE, PVS_WIN).list(), 1)
                      .start(&t)
                  == 0);
        uintptr_t base = 0;
        TAP_CHECK(report_await(ep, &base, sizeof(base)));
        TAP_CHECK(task_end(&t) == 0);
        TAP_CHECK(base != 0);
        if (base == 0)
        {
            return;
        }
        PeerHex const first = peer_hex(base + PVS_REG);
        TAP_CHECK(pa_run("poke", first.s) == KOS_EXIT_FAULT);
        PeerHex const console = peer_hex(base + 2u * PVS_WIN + PVS_REG);
        TAP_CHECK(pa_run("poke", console.s) == KOS_EXIT_FAULT);
    }
#endif

    // Two live instances of one program each hold their own statics: the first writes its
    // global and parks, the second writes its own, and the first reads back what it wrote.
    void t_image_statics_instances()
    {
        TAP_ASK(.tasks = 2, .notifies = 3, .caps = 5);
        kos_cap_t n = KOS_CAP_NONE;
        TAP_CHECK(kos_notify_create(&n) == 0);
        kos_cap_t raised[2] = {KOS_CAP_NONE, KOS_CAP_NONE};
        kos_cap_t release[2] = {KOS_CAP_NONE, KOS_CAP_NONE};
        kos_task_t t[2] = {KOS_TASK_NONE, KOS_TASK_NONE};
        ArmHold hold;
        TAP_HOLD(hold.notify(&n) and hold.cap(&raised[0]) and hold.cap(&raised[1])
                 and hold.cap(&release[0]) and hold.cap(&release[1]) and hold.task(&t[0])
                 and hold.task(&t[1]));
        char const* const values[2] = {"a1", "b2"};
        for (int i = 0; i < 2; i++)
        {
            TAP_CHECK(kos_notify_badge(n, static_cast<uint32_t>(i), &raised[i]) == 0);
            TAP_CHECK(kos_notify_create(&release[i]) == 0);
            char const* argv[] = {"peer", "mine", values[i], nullptr};
            kos_cap_grant caps[] = {{raised[i], KOS_CAP_SIGNAL}, {release[i], KOS_CAP_WAIT}};
            kos_task_params p{};
            p.argv = argv;
            p.caps = caps;
            p.cap_count = 2;
            TAP_CHECK(peer_start(p, &t[i], PEER_PROGRAM, n) == 0);
            uint32_t bits = 0;
            TAP_CHECK(kos_notify_wait(n, 1u << i, after_us(STALL_TOLERANT_US), &bits) == 0);
        }
        int status[2] = {PEER_UNDEAD, PEER_UNDEAD};
        for (int i = 0; i < 2; i++)
        {
            TAP_CHECK(kos_notify(release[i]) == 0);
            status[i] = peer_dead_status(t[i]);
        }
        tap::diag("two instances' own statics: %d, %d", status[0], status[1]);
        TAP_CHECK(status[0] == PEER_OK and status[1] == PEER_OK);
    }

    // O_NONBLOCK is one word of each task's image: main non-blocking leaves peer0 starting
    // blocking, and peer0 non-blocking while main is blocking again leaves both as they set
    // them.
    void t_image_nonblock()
    {
        TAP_ASK(.tasks = 1, .notifies = 2, .caps = 2);
        kos_cap_t n = KOS_CAP_NONE;
        TAP_CHECK(kos_notify_create(&n) == 0);
        kos_cap_t release = KOS_CAP_NONE;
        TAP_CHECK(kos_notify_create(&release) == 0);
        char const* argv[] = {"peer0", "nonblock", nullptr};
        kos_cap_grant caps[] = {{n, KOS_CAP_SIGNAL}, {release, KOS_CAP_WAIT}};
        kos_task_params p{};
        p.instance = "peer0";
        p.argv = argv;
        p.caps = caps;
        p.cap_count = 2;
        pa_nonblock_set(true);
        TAP_CHECK(pa_nonblocking());
        kos_task_t t = KOS_TASK_NONE;
        TAP_CHECK(peer_start(p, &t, PEER_PROGRAM, n) == 0);
        uint32_t bits = 0;
        TAP_CHECK(kos_notify_wait(n, 0xFFFFFFFFu, after_us(STALL_TOLERANT_US), &bits) == 0);
        pa_nonblock_set(false);
        TAP_CHECK(not pa_nonblocking());
        TAP_CHECK(kos_notify(release) == 0);
        TAP_CHECK(peer_dead_status(t) == PEER_OK);
        TAP_CHECK(not pa_nonblocking());
        TAP_CHECK(kos_task_slay(t) == 0);
        TAP_CHECK(kos_handle_close(release) == 0);
        TAP_CHECK(kos_handle_close(n) == 0);
    }

    // A declaration's instance takes its own task record at every start: each start ends the
    // dead incarnation's hold, so the handle its creator kept answers -KOS_EBADF and no start runs
    // out of records, a thousand times over, each incarnation's errno its own.
    void t_image_restart_churn()
    {
        TAP_ASK(.tasks = 1);
        kos_task_t prev = KOS_TASK_NONE;
        int refused = 0;
        int held = 0;
        int failed = 0;
        for (int i = 0; i < 1000; i++)
        {
            kos_task_t t = KOS_TASK_NONE;
            if (pa_start("nop", nullptr, &t) != 0)
            {
                refused++;
                break;
            }
            int status = 0;
            if (prev != KOS_TASK_NONE and kos_task_state(prev, &status) != -KOS_EBADF)
            {
                held++;
            }
            if (peer_dead_status(t) != PEER_OK)
            {
                failed++;
            }
            prev = t;
        }
        TAP_CHECK(refused == 0);
        TAP_CHECK(held == 0);
        TAP_CHECK(failed == 0);
        TAP_CHECK(prev == KOS_TASK_NONE or kos_task_slay(prev) == 0);
    }

    // Memory a task reserved comes back at its end, and holds nothing of it at the next start:
    // the starts take more bytes than the RAM of a board without an MMU.
    void t_ram_comes_back()
    {
        TAP_ASK(.tasks = 1);
        int refused = 0;
        int dirty = 0;
        int other = 0;
        for (int i = 0; i < RL_STARTS and refused + dirty + other == 0; i++)
        {
            kos_task_t t = KOS_TASK_NONE;
            TAP_CHECK(pa_start("ramlife", nullptr, &t) == 0);
            int const status = peer_dead_status(t);
            TAP_CHECK(kos_task_slay(t) == 0);
            if (status == RL_REFUSED)
            {
                refused++;
            }
            else if (status == RL_DIRTY)
            {
                dirty++;
            }
            else if (status != PEER_OK)
            {
                other = status;
            }
            if (status != PEER_OK)
            {
                tap::diag("start %d ended with %d", i, status);
            }
        }
        TAP_CHECK(refused == 0);
        TAP_CHECK(dirty == 0);
        TAP_CHECK(other == 0);
    }
}

namespace
{
    // A failing arm can return with the shared g_ep still open.
    void after_failure()
    {
        (void)kos_handle_close(g_ep);
        g_ep = KOS_CAP_NONE;
        done_drain();
    }
}

#if not KICKOS_SELFTEST_PEER
int main(int, char**)
{
    g_self = kos_self();
    g_main = kos_thread_self();
    tap::set_after_failure(after_failure);
    tap::add_census(cap_census, "main's free capability slots");
#if KICKOS_HAVE_ASPACE
    tap::add_census(spaces_census, "address spaces held");
    tap::add_census(frames_census, "frames free or held as tables");
    tap::add_census(tables_census, "frames held as tables");
    tap::add_census(ranges_census, "main's free range slots");
#endif

// Region 1: everything down to the #undef below. A boundary only ever moves between two
// ADJACENT registrations, so no arm changes place relative to another. One TAP_ADD per line,
// under #if guards alone.
#if KICKOS_SELFTEST_REGION(1)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
    TAP_ADD("svc_roundtrip", t_svc);
#if defined(__ARM_ARCH_6M__) or defined(__RXv3__)
    TAP_ADD("trap_scratch", t_trap_scratch);
#endif
    TAP_ADD("fifo_order", t_fifo);
    TAP_ADD("preempt_on_ready", t_preempt);
#if defined(__riscv)
    TAP_ADD_PINNED("tp_switched_in", t_tp_switched_in);
#endif
#if KICKOS_SELFTEST_U_TRAP_CSRS
    TAP_ADD_PINNED("utrap_cleared", t_utrap_cleared);
#endif
    TAP_ADD("periph_clock_hz", t_periph_clock_hz);
    TAP_ADD("notify_wait_answers", t_notify_wait_answers);
    TAP_ADD_IRQ("notify_waiters_order", t_notify_waiters_order);
    TAP_ADD_IRQ("notify_waiters_leave", t_notify_waiters_leave);
    TAP_ADD_IRQ("notify_waiters_recv", t_notify_waiters_recv);
    TAP_ADD_IRQ("notify_waiters_end", t_notify_waiters_end);
    TAP_ADD("cpu_clock_set", t_cpu_clock_set);
    TAP_ADD("rr_interleave", t_rr);
    TAP_ADD("task_watch_reports", t_task_watch_reports);
#undef TAP_ADD
// Region 2.
#if KICKOS_SELFTEST_REGION(2)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
    TAP_ADD("user_cas_switched_out", t_user_cas_switched_out);
#if defined(__XTENSA__)
    TAP_ADD("user_cas_scompare1", t_user_cas_scompare1);
    TAP_ADD("alloca_after_block", t_alloca_after_block);
#endif
    TAP_ADD("sleep_order", t_sleep);
    TAP_ADD_PINNED("multi_wait", t_multi);
    TAP_ADD_PINNED("sem_timed_wait", t_sem_timed);
    TAP_ADD("mutex_basic", t_mutex_basic);
    TAP_ADD("mutex_pi_donation", t_mutex_pi);
    TAP_ADD("mutex_chain_boost", t_mutex_chain);
    TAP_ADD_PINNED("mutex_owner_died", t_mutex_owner_died);
    TAP_ADD("mutex_deadlock", t_mutex_deadlock);
    TAP_ADD("mutex_multi_held", t_mutex_multi_held);
    TAP_ADD("mutex_unlock_errors", t_mutex_unlock_errors);
    TAP_ADD("mutex_owner_died_nowaiter", t_mutex_owner_died_nowaiter);
    TAP_ADD_PINNED("mutex_static_parks", t_mutex_static_parks);
    TAP_ADD("mutex_kill_pending", t_mutex_kill_pending);
    TAP_ADD_PINNED("sem_killed_poster", t_sem_killed_poster);
    TAP_ADD("mutex_slain_holder", t_mutex_slain_holder);
    TAP_ADD("mutex_dead_told", t_mutex_dead_told);
    TAP_ADD_PINNED("cond_signal_wakes", t_cond_signal_wakes);
    TAP_ADD_PINNED("cond_broadcast_all", t_cond_broadcast_all);
    TAP_ADD("cond_timed_wait", t_cond_timed_wait);
    TAP_ADD_PINNED("cond_killed_waiter", t_cond_killed_waiter);
#if KICKOS_MEMORY_ENFORCED
    TAP_ADD_PINNED("mutex_forged_foreign", t_mutex_forged_foreign, SCRATCH_RAM);
#endif
    TAP_ADD("prio_self_raise_lower", t_prio_self_raise_lower);
    TAP_ADD("prio_self_boosted", t_prio_self_boosted);
    TAP_ADD_PINNED("endpoint_rendezvous", t_endpoint_rendezvous);
    TAP_ADD("endpoint_reject", t_endpoint_reject);
    TAP_ADD("endpoint_rights", t_endpoint_rights);
    TAP_ADD("handle_task_wide", t_handle_task_wide);
    TAP_ADD_IRQ("worker_leaves_objects", t_worker_leaves_objects);
    TAP_ADD_PINNED("recv_ends_with_last_cap", t_recv_ends_with_last_cap);
#undef TAP_ADD
// Region 3.
#if KICKOS_SELFTEST_REGION(3)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
    TAP_ADD_PINNED("endpoint_handout_parked", t_endpoint_handout_parked);
    TAP_ADD("endpoint_zero_accept", t_endpoint_zero_accept);
    TAP_ADD("endpoint_send_timeout", t_endpoint_send_timeout);
    TAP_ADD_PINNED("send_call_deadline_high_word", t_send_call_deadline_high_word);
    TAP_ADD("recv_timeout", t_recv_timeout);
    TAP_ADD("timed_arg_refusals", t_timed_arg_refusals);
    TAP_ADD("call_timeout_pending", t_call_timeout_pending);
    TAP_ADD("call_timeout_revert", t_call_timeout_revert);
    TAP_ADD_PINNED("call_timeout_reply", t_call_timeout_reply);
    TAP_ADD_PINNED("reply_stale_caller", t_reply_stale_caller);
    TAP_ADD_PINNED("reply_abandoned", t_reply_abandoned);
    TAP_ADD_PINNED("reply_slot_reuse", t_reply_slot_reuse);
    TAP_ADD("call_infoless_revert", t_call_infoless_revert);
#undef TAP_ADD
// Region 4.
#if KICKOS_SELFTEST_REGION(4)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
    TAP_ADD_PINNED("reply_recv_loop", t_reply_recv_loop);
    TAP_ADD_PINNED("reply_recv_bad_ep_wakes_caller", t_reply_recv_bad_ep_wakes_caller);
    TAP_ADD_PINNED("service_survives_client_fault", t_service_survives_client_fault);
    TAP_ADD_IRQ("reply_recv_notify_park", t_reply_recv_notify_park);
    TAP_ADD_IRQ("reply_recv_notify", t_reply_recv_notify);
    TAP_ADD_IRQ("irq_wait_timeout", t_irq_wait_timeout);
    TAP_ADD_PINNED("call_reg_fastpath", t_call_reg_fastpath);
    TAP_ADD_PINNED("call_from_root", t_call_from_root);
#undef TAP_ADD
// Region 5.
#if KICKOS_SELFTEST_REGION(5)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
    TAP_ADD_PINNED("call_truncation", t_call_truncation);
    TAP_ADD_PINNED("call_prepop_death", t_call_prepop_death);
    TAP_ADD("call_donation_hold", t_call_donation_hold);
    TAP_ADD("call_donation_slow", t_call_donation_slow);
    TAP_ADD("call_donation_pending", t_call_donation_pending);
    TAP_ADD("narrow_ends_own_loan", t_narrow_ends_own_loan);
    TAP_ADD("endpoint_crossdomain", t_endpoint_crossdomain, XD_RAM);
    TAP_ADD_PINNED("endpoint_handout", t_endpoint_handout);
    TAP_ADD("cap_dest", t_cap_dest);
#if KICKOS_HAVE_MPU
    TAP_ADD("endpoint_bound", t_endpoint_bound, UNREACHED_RAM);
#endif
    TAP_ADD("cap_gen_reuse", t_cap_gen_reuse);
    TAP_ADD("cap_child_width", t_cap_child_width);
    TAP_ADD("reply_any_order", t_reply_any_order);
    TAP_ADD("reply_recv_whole_address", t_reply_recv_whole_address);
    TAP_ADD("reply_server_death", t_reply_server_death);
    TAP_ADD_PINNED("reply_by_sibling", t_reply_by_sibling);
    TAP_ADD_PINNED("reply_recv_by_sibling", t_reply_recv_by_sibling);
    TAP_ADD_PINNED("reply_receiver_ends", t_reply_receiver_ends);
    TAP_ADD("reply_other_task", t_reply_other_task);
    TAP_ADD("reboot_priv", t_reboot_denied);
    TAP_ADD("periph_enable_unheld", t_periph_enable_unheld, PE_RAM);
    TAP_ADD("periph_reg_write_unheld", t_periph_reg_write_unheld);
#if KICKOS_ARCH_SIM
    TAP_ADD("periph_reg_write_mask", t_periph_reg_write_mask);
    TAP_ADD("window_list", t_window_list);
#endif
    TAP_ADD_PINNED("thread_join", t_thread_join);
    TAP_ADD("join_stale_gen", t_join_stale_gen);
    TAP_ADD_PINNED("join_slot_taken", t_join_slot_taken);
    TAP_ADD("join_foreign_task", t_join_foreign_task);
    TAP_ADD_PINNED("join_timeout", t_join_timeout);
#undef TAP_ADD
// Region 6.
#if KICKOS_SELFTEST_REGION(6)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
    TAP_ADD("authority_cap", t_authority_cap);
    TAP_ADD_PINNED("task_exit_entry_return", t_task_exit_entry_return);
    TAP_ADD("task_exit_member_exit", t_task_exit_member_exit);
    TAP_ADD_PINNED("peer_start_waits_out_dying", t_peer_start_waits_out_dying);
    TAP_ADD("prio_ceiling_refused", t_prio_ceiling_refused);
    TAP_ADD("task_dead_after_sweep", t_task_dead_after_sweep);
    TAP_ADD("task_handles", t_task_handles);
    TAP_ADD("task_outlives_its_maker", t_task_outlives_its_maker);
    TAP_ADD_PINNED("task_group_kill", t_task_group_kill);
    TAP_ADD("prio_self_ceiling", t_prio_self_ceiling);
    TAP_ADD("prio_sibling_lowered", t_prio_sibling_lowered);
    TAP_ADD("policy_sibling_sliced", t_policy_sibling_sliced);
    TAP_ADD("sched_sibling_refused", t_sched_sibling_refused);
    TAP_ADD("thread_slay_window", t_thread_slay_window);
    TAP_ADD_PINNED("thread_slay_raise", t_thread_slay_raise);
    TAP_ADD("thread_cancel_self", t_thread_cancel_self);
    TAP_ADD("task_cancel_self_entry", t_task_cancel_self_entry);
    TAP_ADD("thread_self_after_kill", t_thread_self_after_kill);
    TAP_ADD("user_clock_agrees", t_user_clock_agrees);
    TAP_ADD("clock_after_kill", t_clock_after_kill);
    TAP_ADD("thread_slay_gate", t_thread_slay_gate);
    TAP_ADD("thread_slay_timeout", t_thread_slay_timeout);
    TAP_ADD("task_slay_group", t_task_slay_group);
    TAP_ADD_PINNED("arm_hold", t_arm_hold);
    TAP_ADD_IRQ("irq_thread_ctx", t_irq);
    TAP_ADD_IRQ("irq_as_event", t_irqdrv, SCRATCH_RAM);
    TAP_ADD_IRQ("irq_mask_coalesce", t_irq_mask);
    TAP_ADD_IRQ("irq_discard", t_irq_discard);
    TAP_ADD_IRQ("irq_raise_masked", t_irq_raise_masked);
    TAP_ADD_IRQ("irq_autorearm", t_irq_autorearm);
    TAP_ADD_IRQ("irq_phantom_wake", t_irq_phantom);
    TAP_ADD_IRQ("irq_ownership", t_irq_ownership);
    TAP_ADD_IRQ("irq_stale_register", t_irq_stale_register);
    TAP_ADD_IRQ("irq_claim_gate", t_irq_claim_gate);
    TAP_ADD_IRQ("irq_reclaim", t_irq_reclaim);
    TAP_ADD_IRQ("irq_server_handover", t_irq_server_handover);
#if KICKOS_KERNEL_CORES > 1
    TAP_ADD("irq_cross_core_wake", t_irq_cross_core_wake);
    TAP_ADD("irq_reclaim_stale_raise", t_irq_reclaim_stale_raise);
    TAP_ADD("irq_holder_restart", t_irq_holder_restart);
#endif
#undef TAP_ADD
// Region 7.
#if KICKOS_SELFTEST_REGION(7)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
#if KICKOS_HAVE_ASPACE
    TAP_ADD("caller_stack_arena", t_caller_stack_arena);
#endif
    // Before any arm that grants CSTK_RAM's block.
    TAP_ADD("domain_share", t_domain_share, CSTK_RAM);
    TAP_ADD("cross_task_block", t_cross_task_block, CSTK_RAM);
    TAP_ADD("task_owner_gate", t_task_owner_gate);
    TAP_ADD("mmio_grant", t_mmio_grant);
#if KICKOS_FAULT_ISOLATION
    TAP_ADD("task_exit_driver_trap", t_task_exit_driver_trap);
#endif
#if KICKOS_MEMORY_ENFORCED && KICKOS_FAULT_ISOLATION
    TAP_ADD("window_memory_ro", t_window_memory_ro, WRO_RAM);
    TAP_ADD("task_exit_member_fault", t_task_exit_member_fault, TX_RAM);
#if KICKOS_SELFTEST_WILD_SP
    TAP_ADD("task_exit_member_wild_sp", t_task_exit_member_wild_sp, TX_RAM);
#endif
    TAP_ADD("task_exit_entry_killed", t_task_exit_entry_killed);
    TAP_ADD("task_exit_cancelled_fault", t_task_exit_cancelled_fault, TX_RAM);
#endif
#if KICKOS_HAVE_MPU || defined(KICKOS_SELFTEST_SPARE_DEV)
    TAP_ADD("window_get", t_window_get, WG_RAM);
    TAP_ADD("window_task_wide", t_window_task_wide, WG_RAM);
    // Two tasks of two threads, which only the parts that run the arm above have the RAM for.
    TAP_ADD("task_ends_with_its_owner", t_task_ends_with_its_owner);
#endif
#if KICKOS_MEMORY_ENFORCED and not KICKOS_HAVE_ASPACE
    TAP_ADD_PINNED("window_ro_store", t_window_ro_store, RS_RAM);
#endif
#if KICKOS_MEMORY_ENFORCED && KICKOS_FAULT_ISOLATION \
    && (defined(KICKOS_SELFTEST_DEV_BASE) || defined(KICKOS_SELFTEST_SPARE_DEV))
    TAP_ADD("window_take_release", t_window_take_release);
#if KICKOS_HAVE_ASPACE && defined(__x86_64__)
    TAP_ADD("window_take_ports", t_window_take_ports);
#endif
#endif
#undef TAP_ADD
// Region 8.
#if KICKOS_SELFTEST_REGION(8)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
    TAP_ADD("mem_self_grant_nonpow2", t_selfgrant_nonpow2, SGNP_RAM);
#if not KICKOS_HAVE_ASPACE
    TAP_ADD("region_mode", t_region_mode, SGNP_RAM, RM_ASK);
#endif
    TAP_ADD("caller_stack", t_caller_stack, CSTK_RAM);
    TAP_ADD("caller_stack_free", t_caller_stack_free, CSTK_RAM);
    TAP_ADD("reent_stack", t_reent_stack, CSTK_RAM);
#if not KICKOS_HAVE_ASPACE
    TAP_ADD("caller_stack_overlap", t_caller_stack_overlap, CSTK_RAM);
#endif
#if defined(__thumb2__)
    TAP_ADD("svc_in_it_block", t_svc_in_it_block);
#endif
#if defined(__arm__) and not KICKOS_HAVE_ASPACE and KICKOS_FAULT_ISOLATION
    TAP_ADD("parked_frame_exc_return", t_parked_frame_exc_return, CSTK_RAM);
    TAP_ADD("parked_frame_ipsr", t_parked_frame_ipsr, CSTK_RAM);
#endif
#if KICKOS_HAVE_MPU
    TAP_ADD("stackbase_arena", t_stackbase_arena);
    TAP_ADD("grant_reserved", t_grant_reserved);
    TAP_ADD("dev_window_exclusive", t_dev_window_exclusive);
#endif
#if KICKOS_HAVE_MPU and not KICKOS_ARCH_SIM
    TAP_ADD("dev_window_aperture", t_dev_window_aperture);
    TAP_ADD("dev_window_out_buffer", t_dev_window_out_buffer);
#endif
#if KICKOS_HAVE_ASPACE
    TAP_ADD("cap_map", t_cap_map);
    TAP_ADD("cap_map_over_stack", t_cap_map_over_stack);
    TAP_ADD("stack_grant_refused", t_stack_grant_refused);
    TAP_ADD("stack_handoff_refused", t_stack_handoff_refused);
    TAP_ADD("stack_slot_returns", t_stack_slot_returns);
    TAP_ADD("cap_map_pins_run", t_cap_map_pins_run);
    TAP_ADD("cap_share", t_cap_share);
    TAP_ADD("frame_mint_census", t_frame_mint_census);
    TAP_ADD("tables_held", t_tables_held);
    TAP_ADD("space_cap_dies_with_task", t_space_cap_dies_with_task);
    TAP_ADD("aspace_seam", t_aspace_seam, SEAM_RAM);
    TAP_ADD("aspace_churn", t_aspace_churn);
    TAP_ADD("stack_is_frames", t_stack_is_frames);
    TAP_ADD("aspace_two_spaces_same_grant", t_aspace_two_spaces_same_grant, SP_RAM);
    TAP_ADD("process_private_data", t_process_private_data, PW_RAM);
    TAP_ADD("task_siblings_share", t_task_siblings_share, SIB_RAM);
    TAP_ADD("task_handoff_readback", t_task_handoff_readback, HO_RAM);
    TAP_ADD("task_handoff_ends_with_donor", t_task_handoff_ends_with_donor, DX_RAM);
    TAP_ADD("task_handoff_slice", t_task_handoff_slice, SL_RAM);
    TAP_ADD("reservation_teardown", t_reservation_teardown);
    TAP_ADD("frame_scrub_cross_task", t_frame_scrub_cross_task);
    TAP_ADD("spawn_budget_spares_a_create", t_spawn_budget_spares_a_create);
    TAP_ADD("spawn_refusal_frees_donor", t_spawn_refusal_frees_donor);
    TAP_ADD("parked_frame_hostile", t_parked_frame_hostile, PFH_RAM);
    TAP_ADD("process_ipc_same_addr", t_process_ipc_same_addr, PI_RAM);
    TAP_ADD("process_call_reply", t_process_call_reply, PI_RAM);
    TAP_ADD("grant_kernel_word_refused", t_grant_kernel_word_refused, KW_RAM);
    TAP_ADD("uncached_alias_sync", t_uncached_alias_sync, UA_RAM);
    TAP_ADD("app_pointers_relocated", t_app_pointers_relocated);
#if defined(__x86_64__)
    TAP_ADD("image_fixed_base", t_image_fixed_base);
#endif
    TAP_ADD("recv_buf_unmapped", t_recv_buf_unmapped);
    TAP_ADD("frame_run_slot_recycle", t_frame_run_slot_recycle);
    TAP_ADD("call_reply_undisclosed", t_call_reply_undisclosed);
    TAP_ADD("process_data_from_image", t_process_data_from_image, FI_RAM);
    TAP_ADD("image_foreign_unmapped", t_image_foreign_unmapped, IF_RAM);
    TAP_ADD_PINNED("mutex_stack_word", t_mutex_stack_word);
    TAP_ADD_PINNED("mutex_window_shared", t_mutex_window_shared, WWI_RAM);
    TAP_ADD_PINNED("mutex_frame_two_addresses", t_mutex_frame_two_addresses);
    TAP_ADD_PINNED("mutex_window_forged", t_mutex_window_forged, WTW_RAM);
    TAP_ADD_PINNED("mutex_unmap_ends_wait", t_mutex_unmap_ends_wait);
    TAP_ADD_PINNED("task_start_once", t_task_start_once, TS_RAM);
#if KICKOS_FAULT_ISOLATION
    TAP_ADD_PINNED("task_start_dead_starter", t_task_start_dead_starter, DS_RAM);
#endif
#endif
#if KICKOS_MEMORY_ENFORCED
    TAP_ADD_PINNED("mutex_retype_ends_wait", t_mutex_retype_ends_wait, WRT_ASK);
#endif
    TAP_ADD_IRQ("irq_kernel_line_reserved", t_irq_kernel_line_reserved);
#if defined(__XTENSA__)
    TAP_ADD("ibus_buffer_refused", t_ibus_buffer_refused);
#endif
#if KICKOS_KERNEL_CORES > 1
    TAP_ADD("pin_places", t_pin_places);
    TAP_ADD("unpin_restores", t_unpin_restores);
    TAP_ADD("pin_beyond_grant_refused", t_pin_beyond_grant_refused);
    TAP_ADD("affinity_undriven_refused", t_affinity_undriven_refused);
    TAP_ADD("migrate_running", t_migrate_running);
    TAP_ADD("resched_reaches_pinned_caller", t_resched_reaches_pinned_caller);
    TAP_ADD("close_races_use", t_close_races_use);
    TAP_ADD("reply_answered_once", t_reply_answered_once);
    TAP_ADD("reply_loan_across_cores", t_reply_loan_across_cores);
    TAP_ADD("sem_units_across_cores", t_sem_units_across_cores);
    TAP_ADD("cond_turns_across_cores", t_cond_turns_across_cores);
    TAP_ADD("prio_self_lower_moves_waiter", t_prio_self_lower_moves_waiter);
    TAP_ADD("pin_cross_task_refused", t_pin_cross_task_refused);
    TAP_ADD("grant_narrows", t_grant_narrows);
    TAP_ADD("affinity_dead_handle_refused", t_affinity_dead_handle_refused);
    TAP_ADD("isolated_unpinned_never", t_isolated_unpinned_never);
    TAP_ADD("isolated_unpin_excludes", t_isolated_unpin_excludes);
    TAP_ADD("isolated_takes_pinned", t_isolated_takes_pinned);
    TAP_ADD("isolated_mixed_mask_ok", t_isolated_mixed_mask_ok);
    TAP_ADD("slice_preempts_every_core", t_slice_preempts_every_core);
    TAP_ADD("threads_reach_every_core", t_threads_reach_every_core);
    TAP_ADD("reent_per_thread_cores", t_reent_per_thread_cores);
#if defined(__x86_64__)
    TAP_ADD("fp_enabled_every_core", t_fp_enabled_every_core);
#endif
#endif
#if KICKOS_HAVE_ASPACE && KICKOS_FAULT_ISOLATION
    TAP_ADD("kernel_state_unreachable", t_kernel_state_unreachable);
#if defined(KICKOS_SELFTEST_SPARE_DEV)
    TAP_ADD("window_addr", t_window_addr);
#endif
#if defined(__x86_64__)
    TAP_ADD("port_window", t_port_window);
    TAP_ADD("vector_survives_block", t_vector_survives_block);
    TAP_ADD("vector_survives_preempt", t_vector_survives_preempt);
#if KICKOS_KERNEL_CORES > 1
    TAP_ADD("vector_survives_migrate", t_vector_survives_migrate);
#endif
    TAP_ADD("vector_starts_clean", t_vector_starts_clean);
    TAP_ADD("vector_fault_contained", t_vector_fault_contained);
#endif
#if defined(__aarch64__)
    TAP_ADD("el0_control_bits", t_el0_control_bits);
#endif
#endif
#if KICKOS_AMP_NODE
    TAP_ADD("amp_count_reads", t_amp_count_reads);
    TAP_ADD("amp_port_seating", t_amp_port_seating);
    TAP_ADD("amp_port_unnamed", t_amp_port_unnamed);
#if KICKOS_AMP_OWN_IMAGE && KICKOS_MEMORY_ENFORCED && KICKOS_AMP_USER_SHARE_SIZE != 0
    TAP_ADD("amp_share_window", t_amp_share_window, SCRATCH_RAM);
#endif
#if KICKOS_AMP_OWN_IMAGE and KICKOS_HAVE_ASPACE and KICKOS_AMP_USER_SHARE_SIZE != 0
    TAP_ADD_PINNED("amp_share_mutex", t_amp_share_mutex);
#endif
#if not KICKOS_AMP_OWN_IMAGE
    TAP_ADD("amp_far_call_refused", t_amp_far_call_refused);
#endif
#if KICKOS_AMP_OWN_IMAGE
    // Each needs a peer that is running, and skips by name where none answers. On node 0 loaded alone the
    // first checks that its calls are refused.
    TAP_ADD("amp_far_call", t_amp_far_call);
    TAP_ADD("amp_far_call_held", t_amp_far_call_held);
    TAP_ADD("amp_far_call_pool", t_amp_far_call_pool);
    TAP_ADD("amp_far_send_held", t_amp_far_send_held);
    TAP_ADD("amp_share_crossing", t_amp_share_crossing);
#if KICKOS_HAVE_ASPACE
    TAP_ADD("amp_far_reply_unmapped", t_amp_far_reply_unmapped);
#endif
#if KICKOS_AMP_CLOCK_SHARED
    TAP_ADD("amp_far_wall", t_amp_far_wall);
#endif
    TAP_ADD("amp_far_share", t_amp_far_share);
    TAP_ADD("amp_far_server_gone", t_amp_far_server_gone);
#endif
    TAP_ADD("amp_crossing_task_local", t_amp_crossing_task_local, SCRATCH_RAM);
#if KICKOS_AMP_OWN_IMAGE
    // The last to need the peer, whose node it ends.
    TAP_ADD("amp_node_gone", t_amp_node_gone);
#endif
#endif
    TAP_ADD("ipc_one_buffer_both_ends", t_ipc_one_buffer_both_ends);
    TAP_ADD("confused_deputy", t_confused_deputy, CD_RAM);
#undef TAP_ADD
// Region 9.
#if KICKOS_SELFTEST_REGION(9)
#define TAP_ADD(name, ...) TAP_ADD_LIVE(name, __VA_ARGS__)
#else
#define TAP_ADD(name, ...) TAP_ADD_ELIDED(name, __VA_ARGS__)
#endif
#if not KICKOS_HAVE_ASPACE
    TAP_ADD_PINNED("uncached_grant_sync", t_uncached_grant_sync, UG_RAM, SCRATCH_RAM, UG_STACK_ASK);
#if KICKOS_MEMORY_ENFORCED
    // After uncached_grant_sync, whose peers take the block uncached.
    TAP_ADD("self_grant_own_stack", t_self_grant_own_stack, UG_RAM);
#endif
#endif
    TAP_ADD("program_api", t_program_api);
    TAP_ADD("task_authority", t_task_authority);
    TAP_ADD("image_statics", t_image_statics);
#if KICKOS_ARCH_SIM
    TAP_ADD("pvreg_unheld", t_pvreg_unheld);
#endif
    TAP_ADD("image_preempts_creator", t_image_preempts_creator);
    TAP_ADD("image_statics_instances", t_image_statics_instances);
    TAP_ADD("image_restart_churn", t_image_restart_churn);
    TAP_ADD("ram_comes_back", t_ram_comes_back);
    TAP_ADD("image_nonblock", t_image_nonblock);
    // Last: it leaves main's task no region.
    TAP_ADD("mem_self_grant", t_selfgrant, SG_ASK);
#undef TAP_ADD
// A region this file cuts but the build does not know about is elided from EVERY image and
// runs nowhere, which no plan check can see.
#if KICKOS_SELFTEST_REGIONS != 9
#error "this file cuts the registry into nine regions; say so in its CMakeLists"
#endif

    if (not st_ram_seat())
    {
        exit(1);
    }
    // The failure count is the system's exit status.
    exit(tap::run_all());
}
#endif

#if KICKOS_SELFTEST_PEER
// stpeer's main: the role argv[1] names, run by the file that carries it.
int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return PEER_WHAT;
    }
    int status = peer_roles_main(argc, argv);
    if (status == PEER_WHAT)
    {
        status = peer_roles_word(argc, argv);
    }
#if KICKOS_HAVE_ASPACE && KICKOS_FAULT_ISOLATION && defined(__x86_64__) && not KICKOS_ARCH_SIM
    if (status == PEER_WHAT)
    {
        status = peer_roles_vector(argc, argv);
    }
#endif
#if KICKOS_AMP_NODE
    if (status == PEER_WHAT)
    {
        status = peer_roles_amp(argc, argv);
    }
#endif
#if KICKOS_KERNEL_CORES > 1
    if (status == PEER_WHAT)
    {
        status = peer_roles_smp(argc, argv);
    }
#endif
#if KICKOS_SELFTEST_WINDOWS
    if (status == PEER_WHAT)
    {
        status = peer_roles_window(argc, argv);
    }
#endif
#if KICKOS_HAVE_ASPACE
    if (status == PEER_WHAT)
    {
        status = peer_roles_aspace(argc, argv);
    }
#endif
    return status;
}
#endif
