// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Minimal in-kernel debug console: write-only, routed to the arch console bottom edge
// (sim: host stdout). Reserved for panic, early boot and fault reporting.

#include <kickos/ampwindow.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/arch/arch.h>
#if KICKOS_KERNEL_CORES > 1
#include <kickos/arch/atomic_swap.h>
#endif
#include <kickos/cap.h>
#include <kickos/console_tx.h>
#include <kickos/endpoint.h>
#include <kickos/grant.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kruntime.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/sys/abi.h>
#include <kickos/sys/atomic.h>
#include <kickos/sys/errno.h>

#include <stdarg.h>

// Set by the build from KICKOS_CONSOLE. The chip-only default keeps a standalone
// compile printing.
#ifndef KICKOS_CONSOLE_CHIP
#define KICKOS_CONSOLE_CHIP 1
#endif
#ifndef KICKOS_CONSOLE_RTT
#define KICKOS_CONSOLE_RTT 0
#endif
// Lowers '\n' to CR+LF on the chip UART only. Off by default so a standalone/sim
// compile stays raw.
#ifndef KICKOS_CONSOLE_CRLF
#define KICKOS_CONSOLE_CRLF 0
#endif

#if KICKOS_CONSOLE_RTT
#include <kickos/rtt.h>
#endif

#include <kickos/arch/console_retry.h>

// Deliberately NO fallback #define: 0 means the reporter stays on the stack it was called
// from, which is right on ARCH_SIM and wrong everywhere else, so a build that lost the
// generated board config must fail rather than resolve the quiet answer.
#ifndef KICKOS_PANIC_STACK_SIZE
#error "KICKOS_PANIC_STACK_SIZE is missing; the generated board config carries it"
#endif

namespace
{
    using kickos::Atomic;
    using kickos::Order;

    // Who owns the UART TX register: in USER_OWNED the kernel touches the device on no path.
    // Only an undone hand-over goes back to KERNEL_OWNED, only a publish leaves RECLAIMED, and
    // nothing leaves PANICKED.
    enum class ConsoleState : uint8_t
    {
        KERNEL_OWNED, // boot default; buffered ring or polled
        HANDING_OFF,  // from a publish to the start of the driver's task: NEW kernel writers are
                      // refused, the UART is still the kernel's, and a writer already inside
                      // the bracket finishes on it
        USER_OWNED,   // a userspace driver owns the UART; kernel chip path DROPS
        RECLAIMED,    // the kernel took the UART back at a driver's death; polled-only
        PANICKED      // a panic took it back for good; polled-only, its writers uncounted
    };
    constinit kickos::InstanceLocal<Atomic<ConsoleState, Order::RELAXED>> g_console_state = {ConsoleState::KERNEL_OWNED};

    // A publish has begun: the device is the driver's, or will be once the drain ends.
    bool published(ConsoleState state)
    {
        return state == ConsoleState::USER_OWNED or state == ConsoleState::HANDING_OFF;
    }

    // Whether a user write may go to the kernel console: the kernel has the device, no panic having taken it.
    bool user_admitted(ConsoleState state)
    {
        return state == ConsoleState::KERNEL_OWNED or state == ConsoleState::RECLAIMED;
    }

    // The registers arch_console_reclaim writes, size 0 where a chip names none.
    struct ConsoleWindow
    {
        uintptr_t base = 0;
        size_t size = 0;
    };

    ConsoleWindow console_window(void)
    {
        ConsoleWindow w;
        arch_console_reclaim_window(&w.base, &w.size);
        return w;
    }

    // Set by the cap layer when the published console's task ends, and sticky until the reclaim
    // goes through: a refused one, and a hand-off still under way, both leave it for a later
    // step to act on.
    constinit kickos::InstanceLocal<Atomic<bool, Order::RELAXED>> g_console_driver_died = {false};

    // In-flight kernel chip writers. A publish enters HANDING_OFF first and then parks until
    // this is zero, so a writer that raced past a stale device-owning read is off
    // the device before the userspace driver touches it. That argument holds ONLY because
    // nothing increments after that flip, which is what chip_writer_enter enforces.
    constinit kickos::InstanceLocal<Atomic<int, Order::RELAXED>> g_chip_writers = {0};

    // The thread inside its publish, then the task the hand-over belongs to, the driver's own once
    // a create has built it, until the driver starts; and the state the publish found.
    constinit kickos::InstanceLocal<kickos::Thread*> g_publisher = {nullptr};
    constinit kickos::InstanceLocal<kickos::Task const*> g_handover_task = {nullptr};
    constinit kickos::InstanceLocal<ConsoleState> g_before_publish = {ConsoleState::KERNEL_OWNED};

    // An ISR's bracket closes before any switch; a thread's can be ended by a slay, whose exit
    // has to leave it (kconsole_slain). Caller holds IrqLock.
    void chip_writer_mark(bool inside, bool user)
    {
        kickos::Thread* const t = kickos::sched::current();
        if (t != nullptr and arch_in_isr() == 0)
        {
            t->console_writing = inside;
            t->console_user = user;
        }
    }

    // The printing thread's TCB address, truncated: TCBs sit in one pool far narrower than
    // 4 GiB, so two live threads never share a key.
    uint32_t held_key(void)
    {
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(kickos::sched::current()));
    }

#if KICKOS_CONSOLE_CHIP
    // Odd: no thread's key, an aligned TCB address truncated, can equal it.
    constexpr uint32_t HELD_ISR_KEY = 1u;
#endif

    constexpr uint8_t WRITE_RECORD = 1u;  // a line of a fault record
    constexpr uint8_t WRITE_OFFERED = 2u; // offered again where the chip took part of it
    constexpr uint8_t WRITE_USER = 4u;    // the current thread's own write
    constexpr uint8_t WRITE_AGAIN = 8u;   // a record line offered again, RTT already carrying it

    // A record line's wait for ring room ends once this long passes with no byte leaving the
    // ring: the channel is wedged, and the dying thread drops the line rather than stay alive.
    constexpr uint64_t RECORD_STALL_NS = 50000000u;

    // How often a writer a polled line refused offers again: that writer wakes nobody.
    constexpr uint64_t LINE_RETRY_NS = 1000000u;

#if KICKOS_CONSOLE_CHIP
    // Who speaks on a console written outside the ring: the context inside a polled write. A
    // line is one context's until it ends, so no other context writes inside it, a fault record
    // excepted: from its first line to its end it goes ahead of every thread's line, which
    // resumes after it. Under IrqLock.
    struct LineState
    {
        void const* writer = nullptr;
        // A record waits for its line, on no list.
        bool waiting = false;
        // The user writers waiting for the line, and the one it is promised to, which is awake or parked for a
        // line that wakes it: it stays so until it writes its line or gives up (line_release). Only
        // line_wake names one.
        kickos::List waiters;
        kickos::Thread* next = nullptr;
        // The record whose line is on the wire, and the threads inside a record.
        kickos::Thread const* record = nullptr;
        uint16_t records = 0;
        // A byte of a writer that gives way to a record is on the wire.
        bool byte = false;
    };
    constinit kickos::InstanceLocal<LineState> g_line_all;

    LineState& line(void)
    {
        return g_line_all.get();
    }
    // The key of every interrupt context, which never holds a line past its own write.
    constinit char const g_line_isr = 0;

    // Whether the line is promised to a user writer that `t`'s own user write does not go ahead of.
    bool line_promised_away(kickos::Thread const* t)
    {
        return line().next != nullptr and line().next != t and t->prio <= line().next->prio;
    }

    // The line promised to the highest waiter, the first of equals, which is woken with it. noinline:
    // tests/static/trap_redzone_roots.txt cuts the panic class at this node.
    __attribute__((noinline)) void line_wake(kickos::Held held)
    {
        kickos::Thread* const best = kickos::wq_peek_highest(line().waiters);
        if (best != nullptr and (line().next == nullptr or best->prio > line().next->prio))
        {
            line().next = best;
        }
        bool const others = line().waiting;
        line().waiting = false;
        kickos::console_line_give(line().next, line().waiters, others, held);
    }

    // `t` is done with the line, the one it has and the one it was promised: both go to the next in the
    // lock that ends them, so no writer at or below that one takes the line first.
    void line_release(kickos::Thread const* t, kickos::Held held)
    {
        bool const had = line().writer == t or line().record == t or line().next == t;
        if (line().writer == t)
        {
            line().writer = nullptr;
        }
        if (line().record == t)
        {
            line().record = nullptr;
        }
        if (line().next == t)
        {
            line().next = nullptr;
        }
        if (had)
        {
            line_wake(held);
        }
    }

    // The key the calling context writes under. Caller holds IrqLock: unmasked, a thread moved
    // to another core between arch_in_isr's two reads takes that core's ISR depth.
    void const* line_key(void)
    {
        kickos::Thread const* const t = kickos::sched::current();
        if (t != nullptr and arch_in_isr() == 0)
        {
            return t;
        }
        return &g_line_isr;
    }

    // Whether `key` is a thread inside its own fault record.
    bool in_record(void const* key)
    {
        return key != &g_line_isr and static_cast<kickos::Thread const*>(key)->console_record != 0;
    }

    // Whether the line's writer is one whose bytes wait while a record speaks.
    bool writer_gives_way(void)
    {
        return line().writer != &g_line_isr;
    }

    // Whether a context other than `key` speaks now. An ISR is kept off by any write in
    // progress, its own interrupted one included. A record waits out an interrupt's line and
    // another record's. Caller holds IrqLock.
    bool line_taken(void const* key)
    {
        if (in_record(key))
        {
            return (line().writer != nullptr and not writer_gives_way())
                   or (line().record != nullptr and line().record != key);
        }
        if (line().records != 0)
        {
            return true;
        }
        if (line().writer != nullptr and (key == &g_line_isr or line().writer != key))
        {
            return true;
        }
        return false;
    }

    // The thread whose line refused a record, or null where it is an interrupt context, which
    // another core may be running. Caller holds IrqLock.
    kickos::Thread const* line_speaker(void)
    {
        if (line().record != nullptr)
        {
            return line().record;
        }
        if (line().writer == &g_line_isr)
        {
            return nullptr;
        }
        return static_cast<kickos::Thread const*>(line().writer);
    }

    // One byte of a writer that gives way to a record: waits, interrupts open, while a record
    // speaks, then runs `put` masked and answers it.
    template <class Put>
    auto give_way(Put put) -> decltype(put())
    {
        while (true)
        {
            arch_irq_state_t const irq = arch_irq_save();
            bool go = false;
            {
                kickos::IrqLock lock;
                go = line().records == 0;
                line().byte = go;
            }
            if (go)
            {
                auto const stored = put();
                {
                    kickos::IrqLock lock;
                    line().byte = false;
                }
                arch_irq_restore(irq);
                return stored;
            }
            arch_irq_restore(irq);
        }
    }

    // A record's line starts once no byte of a writer giving way to it is on the wire.
    void record_line_open(void)
    {
        while (true)
        {
            kickos::IrqLock lock;
            if (not line().byte)
            {
                return;
            }
        }
    }

#endif

#if KICKOS_CONSOLE_CHIP
    enum class ChipEntry : uint8_t
    {
        KERNEL_OWNED,
        RECLAIMED,
        PANICKED, // no publish can follow, so the writer is not counted
        REFUSED,  // a user write while the kernel has no device for it
        DROPPED
    };

    // The state read and the increment are ONE masked operation, or publish's drain is
    // blind to a writer that read a device-owning state just before the flip: the drain
    // sees 0, the driver starts, and the woken writer then writes a UART it no longer
    // owns. Refuses HANDING_OFF as well as USER_OWNED: a publish that admitted new writers
    // could drain forever. The answer IS the decisive read: a caller must not re-read the
    // state. A record line is held under the same read, so the reclaim, which flips the state
    // and writes the open records under this lock, sends each line to exactly one of the
    // device and the driver.
    ChipEntry chip_writer_enter(char const* buf, size_t n, uint8_t flags)
    {
        kickos::IrqLock lock;
        ConsoleState const state = g_console_state.get();
        if ((flags & WRITE_USER) != 0 and not user_admitted(state))
        {
            return ChipEntry::REFUSED;
        }
        if (state == ConsoleState::PANICKED)
        {
            return ChipEntry::PANICKED;
        }
        if (published(state))
        {
            if ((flags & WRITE_RECORD) != 0)
            {
                (void)console_held_append(held_key(), buf, static_cast<uint32_t>(n),
                                          KDIAG_FAULT_RECORD_MAX);
            }
            return ChipEntry::DROPPED;
        }
        g_chip_writers.get() = g_chip_writers.get() + 1;
        chip_writer_mark(true, (flags & WRITE_USER) != 0);
        if (state == ConsoleState::RECLAIMED)
        {
            return ChipEntry::RECLAIMED;
        }
        return ChipEntry::KERNEL_OWNED;
    }
#endif
}

extern "C" int console_owner_is_kernel(void)
{
    return static_cast<int>(g_console_state.get() == ConsoleState::KERNEL_OWNED);
}

extern "C" int console_users_admitted(void)
{
    return static_cast<int>(user_admitted(g_console_state.get()));
}

// A publish already handing the console over, or a panic, refuses a new one. Caller holds
// IrqLock across this and console_handover_begin.
extern "C" int console_handover_refused(void)
{
    ConsoleState const state = g_console_state.get();
    return static_cast<int>(state == ConsoleState::HANDING_OFF or state == ConsoleState::PANICKED);
}

// Publish's first half. Leaves the UART kernel-owned so a writer already inside the bracket
// can finish on it. The caller MUST drain console_chip_writers to zero before it returns
// (console_publish_drain), else that writer lands on the driver's UART, and the drain ends only
// because of the refusal installed here. A driver whose death was noted is reclaimed first: its
// registers were released, and its exit has yet to come back for the reclaim.
extern "C" void console_handover_begin(void)
{
    kickos::IrqLock lock;
    KICKOS_ASSERT(console_handover_refused() == 0);
    console_on_driver_death();
    g_before_publish.get() = g_console_state.get();
    g_console_state.get() = ConsoleState::HANDING_OFF;
    g_publisher.get() = kickos::sched::current();
    console_tx_deinit();
}

// The driver's task starts: the device is its own. A writer still counted here is one the drain
// was meant to wait for, and it would finish its message on the driver's UART. A panic since the
// publish keeps the device. A death noted before this is the last driver's, never this task's.
// The writers waiting on the console are the caller's to wake (console_wake).
extern "C" void console_owner_set_user(void)
{
    KICKOS_ASSERT(console_chip_writers() == 0);
    kickos::IrqLock lock;
    g_handover_task.get() = nullptr;
    if (g_console_state.get() != ConsoleState::HANDING_OFF)
    {
        return;
    }
    g_console_driver_died.get() = false;
    g_console_state.get() = ConsoleState::USER_OWNED;
}

// Every access to the chip-writer count, mutators and reader alike, MUST run under IrqLock:
// console_emit can run in ISR/fault context, so an unlocked read-modify-write tears against
// a thread producer's and an unlocked reader can observe the intermediate. The last writer wakes
// a publisher draining, whatever a panic made of the state meanwhile.
extern "C" void console_chip_writer_leave(void)
{
    kickos::IrqLock lock;
    chip_writer_mark(false, false);
    g_chip_writers.get() = g_chip_writers.get() - 1;
    if (g_chip_writers.get() == 0 and g_publisher.get() != nullptr)
    {
        kickos::console_wake(lock);
    }
}

extern "C" void console_note_driver_death(void)
{
    g_console_driver_died.get() = true;
}

// The kernel has the device back: what no driver took goes out polled, the open records'
// lines so far included, and those records' later lines then reach the device directly. The
// lock keeps another core's change of the store out. always_inline: a frame of its own deepens
// the exit chains the trap red-zone gate measures.
__attribute__((always_inline)) static inline void console_held_flush_sync(void)
{
    kickos::IrqLock lock;
    console_held_write_sync();
    console_held_clear();
}

// A chip's reclaim reprograms the device and destroys in-flight TX, and arch_console_write_sync
// hands bytes to a FIFO rather than the wire, so the flush comes first. It stays out of the chip
// body: arch.h scopes arch_console_reclaim to straight-line absolute stores, since it may run in
// a partial nested-fault state. The held records go out after, on the device the reclaim reset.
// Once per reclaim: a second run could truncate the byte in the shift register.
static void console_flush_then_reclaim(void)
{
    arch_console_flush_sync();
    arch_console_reclaim();
    console_held_flush_sync();
}

// The kernel's own line on its console driver's death, after the records the reclaim wrote.
static void console_reclaimed_line(void)
{
    constexpr size_t n = sizeof(kickos::diag::kConsoleReclaimed) - 1u;
    (void)n;
#if KICKOS_CONSOLE_CHIP
    console_write_line_sync(kickos::diag::kConsoleReclaimed, n);
#endif
#if KICKOS_CONSOLE_RTT
    kickos::IrqLock lock;
    kickos_rtt_write(kickos::diag::kConsoleReclaimed, n);
#endif
}

void console_on_driver_death(void)
{
    if (not g_console_driver_died.get() or g_console_state.get() == ConsoleState::HANDING_OFF)
    {
        return;
    }
    // The note fires when the task ENDS, and its members are only slain then: the thread
    // holding the registers may still be running. Reclaiming on the note alone would
    // reprogram the UART under it. So the precondition is asked of the DEVICE: nobody may
    // still hold the window arch_console_reclaim is about to write. A slain member is still a
    // holder until its own exit releases its windows, so the note stays set across the
    // refusal and the LAST holder's exit_current reclaims.
    ConsoleWindow const w = console_window();
    if (w.size != 0 and not kickos::dev_window_free(w.base, w.size))
    {
        return;
    }
    g_console_driver_died.get() = false;
    // Any other state means a panic reclaimed first. RECLAIMED is stored before the body so a
    // fault inside that body cannot recurse.
    if (g_console_state.get() != ConsoleState::USER_OWNED)
    {
        return;
    }
    g_console_state.get() = ConsoleState::RECLAIMED;
    console_flush_then_reclaim();
    console_reclaimed_line();
}

extern "C" void console_tx_room_freed(void)
{
#if KICKOS_AMP_NODE
    // Ahead of the writers woken below, which would take the room.
    kickos::endpoint_far_stopped_say();
#endif
    kickos::IrqLock lock;
    kickos::console_wake(lock);
}

// Whether a thread of `t`'s own task holds the console's registers. A window has one holder.
static bool console_window_own(kickos::Thread const* t)
{
    ConsoleWindow const w = console_window();
    kickos::IrqLock lock;
    return w.size != 0 and kickos::dev_window_held_by(w.base, w.size, t->task);
}

// A stale zero here makes the handover's drain give the UART to a userspace driver
// while a kernel writer is still on the device, hence the lock.
extern "C" int console_chip_writers(void)
{
    kickos::IrqLock lock;
    return g_chip_writers.get();
}

// CR+LF goes out as its own segment: a cooked buffer here would stand on a descent the trap
// red-zone gate measures (kickos/diag.h). The first stalled segment ends the line, so a wedged
// channel costs one stall per line.
__attribute__((always_inline)) static inline void write_line_polled(char const* buf, size_t n)
{
#if KICKOS_CONSOLE_CRLF
    static char const CRLF[2] = { '\r', '\n' };
    size_t start = 0;
    for (size_t i = 0; i < n; i++)
    {
        if (buf[i] != '\n')
        {
            continue;
        }
        if (i > start and not arch_console_write_sync(buf + start, i - start))
        {
            return;
        }
        if (not arch_console_write_sync(CRLF, sizeof(CRLF)))
        {
            return;
        }
        start = i + 1;
    }
    if (n > start)
    {
        (void)arch_console_write_sync(buf + start, n - start);
    }
#else
    (void)arch_console_write_sync(buf, n);
#endif
}

// The line writer of last resort. IrqLock spans the whole transmission, which is the masked
// window the ring exists to avoid, and is what keeps the line atomic without one.
extern "C" void console_write_line_sync(char const* buf, size_t n)
{
    kickos::IrqLock lock;
    write_line_polled(buf, n);
}

#if KICKOS_CONSOLE_CHIP
namespace
{
    // One wire byte of a line console_write_line_owned took. noinline: inlined, the byte's slot
    // joins the take's frame under the exit red zone check_trap_redzone.sh measures.
    __attribute__((noinline)) bool line_owned_put(char c)
    {
        return arch_console_write_sync(&c, 1);
    }
}

// Each wire byte its own masked span, the line this context's until it is written, except that
// a fault record goes ahead of a thread's line. A stalled channel drops the rest. It wakes
// nobody, or the scheduler would sit under every line this path writes: a user writer keeps the line until
// it is out of here (line_release), and who waits for any other line offers again (console_line_wait).
extern "C" int console_write_line_owned(char const* buf, size_t n)
{
    void const* key = nullptr;
    bool record = false;
    {
        kickos::IrqLock lock;
        key = line_key();
        record = in_record(key);
        if (line_taken(key))
        {
            return 0;
        }
        if (record)
        {
            line().record = static_cast<kickos::Thread const*>(key);
        }
        else
        {
            if (key != &g_line_isr)
            {
                // A kernel line refused is lost, so it heeds no promise and ends none.
                kickos::Thread const* const t = static_cast<kickos::Thread const*>(key);
                if (t->console_user != 0 and line_promised_away(t))
                {
                    return 0;
                }
                if (t->console_user != 0 and line().next == t)
                {
                    line().next = nullptr;
                }
            }
            line().writer = key;
        }
    }
    if (record or key == &g_line_isr)
    {
        if (record)
        {
            record_line_open();
        }
        (void)kickos::console_retry::write_masked(
            buf, n, [](char c) { return line_owned_put(c); });
    }
    else
    {
        (void)kickos::console_retry::write(buf, n, [](char c) {
            return give_way([c]() { return arch_console_write_sync(&c, 1); });
        });
    }
    kickos::IrqLock lock;
    if (record)
    {
        line().record = nullptr;
    }
    else if (key == &g_line_isr or static_cast<kickos::Thread const*>(key)->console_user == 0)
    {
        line().writer = nullptr;
    }
    return static_cast<int>(n);
}
#else
extern "C" int console_write_line_owned(char const*, size_t n)
{
    return static_cast<int>(n);
}
#endif

namespace kickos
{
#if KICKOS_CONSOLE_CHIP
    // The count is taken under the same masked read that selects the transport, so publish
    // either drains this writer or the writer never reaches the device. RECLAIMED needs the
    // bracket as much as KERNEL_OWNED does: a console published again after a reclaim flips
    // straight out of it.
    static int console_emit(char const* buf, size_t n, uint8_t flags)
    {
        // A panic's lines take no lock: a core may hold it bare and never release it. Lines of
        // two failing cores can then interleave byte by byte.
        if (g_console_state.get() == ConsoleState::PANICKED and (flags & WRITE_USER) == 0)
        {
            write_line_polled(buf, n);
            return static_cast<int>(n);
        }
        ChipEntry const entry = chip_writer_enter(buf, n, flags);
        if (entry == ChipEntry::REFUSED)
        {
            return -KOS_EBUSY;
        }
        if (entry == ChipEntry::KERNEL_OWNED or entry == ChipEntry::RECLAIMED)
        {
            // A line the ring refuses does not go out. A reclaimed console's ring is disarmed, so
            // its line is written polled (console_write_line_owned).
            int const took = console_tx_insert_line(buf, n, KICKOS_CONSOLE_CRLF);
            console_chip_writer_leave();
            return took;
        }
        if (entry == ChipEntry::PANICKED)
        {
            write_line_polled(buf, n);
            return static_cast<int>(n);
        }
        // The driver owns the UART: reported as taken, since no retry of this route can win. A
        // fault record's line was held for the driver instead.
        return static_cast<int>(n);
    }
#endif

#if KICKOS_CONSOLE_RTT
    // A panic's lines take no lock, as on the chip: a core may hold it bare and never release it.
    static void rtt_write_line(char const* buf, size_t n)
    {
        if (g_console_state.get() == ConsoleState::PANICKED)
        {
            kickos_rtt_write(buf, n);
            return;
        }
        IrqLock lock;
        kickos_rtt_write(buf, n);
    }
#endif

    // Locking is PER BACKEND. RTT's WrOff RMW is written from thread, ISR and fault
    // context, so it takes the crit section for the few microseconds it needs. The chip
    // transport masks the ring COPY.
    //
    // An offered line goes to RTT only as far as the chip took it: offers repeat. A record line
    // offered again went to RTT on its first offer.
    static int kconsole_write_impl(char const* buf, size_t n, uint8_t flags = 0)
    {
        (void)flags;
#if !KICKOS_CONSOLE_CHIP && !KICKOS_CONSOLE_RTT
        // KICKOS_CONSOLE=none: the writer is a sink. Panic, fault and boot still run their
        // full paths and terminate the same way.
        (void)buf;
        (void)n;
#endif
#if KICKOS_CONSOLE_RTT
        if ((flags & (WRITE_OFFERED | WRITE_AGAIN)) == 0)
        {
            rtt_write_line(buf, n);
        }
#endif
#if KICKOS_CONSOLE_CHIP
        // RAW: the '\n' lowering happens at the device end of the path, where one line stays
        // one emit. RTT stays raw either way, its viewer cooking.
        int const took = console_emit(buf, n, flags);
#else
        int const took = static_cast<int>(n);
#endif
#if KICKOS_CONSOLE_RTT
        if ((flags & WRITE_OFFERED) != 0 and took > 0)
        {
            rtt_write_line(buf, static_cast<size_t>(took));
        }
#endif
        return took;
    }

    // The bytes of buf that went out or were queued. A ring takes a line whole or refuses it,
    // and a refused line does not go out at all. Do not grow a retry here: a caller that can
    // afford to wait offers the line again itself (kprintf_record).
    int kconsole_write(char const* buf, size_t n)
    {
        return kconsole_write_impl(buf, n);
    }

    static int write_user(char const* buf, size_t n, bool wait)
    {
        Thread* const t = sched::current();
        while (true)
        {
#if !KICKOS_CONSOLE_CHIP
            // No chip gate refuses here: the state is the whole answer.
            if (not user_admitted(g_console_state.get()))
            {
                return -KOS_EBUSY;
            }
#endif
            int const took = kconsole_write_impl(buf, n, WRITE_USER | WRITE_OFFERED);
            if (took != 0 or n == 0)
            {
                return took;
            }
            if (not wait)
            {
                return -KOS_EAGAIN;
            }
            // A drain this writer's own task can stop never comes.
            if (console_window_own(t))
            {
                return static_cast<int>(n);
            }
            int const woke = console_room_wait(
                console_tx_line_needed(buf, n, KICKOS_CONSOLE_CRLF), KOS_LIMIT_NONE);
            if (woke < 0)
            {
                return woke;
            }
        }
    }

    int kconsole_write_user(char const* buf, size_t n, bool wait)
    {
        int const took = write_user(buf, n, wait);
#if KICKOS_CONSOLE_CHIP
        IrqLock lock;
        line_release(sched::current(), lock);
#endif
        return took;
    }

    void kputs(char const* s)
    {
        kconsole_write(s, kstrlen(s));
    }

    namespace
    {
        // The buffer belongs to the CALLER, and that is the whole reason this is not one
        // function with one array: kvprintf_fault descends under a trap red zone measured by
        // tests/static/check_trap_redzone.sh and cannot spend what kprintf spends.
        void kvprintf_route(char* buf, size_t cap, char const* fmt, va_list ap, uint8_t flags)
        {
            kfmt_vsnprintf(buf, cap, fmt, ap);
            (void)kconsole_write_impl(buf, kstrlen(buf), flags);
        }

        // Opens the current thread's fault record at its first line. noinline: inlined, its
        // frame joins kvprintf_fault's under the exit red zone check_trap_redzone.sh measures.
        __attribute__((noinline)) void record_begin(void)
        {
            Thread* const t = sched::current();
            IrqLock lock;
            if (t == nullptr or arch_in_isr() != 0)
            {
                return;
            }
            if (t->console_record != 0)
            {
                return;
            }
            t->console_record = 1;
#if KICKOS_CONSOLE_CHIP
            line().records = static_cast<uint16_t>(line().records + 1u);
#endif
        }

        // KDIAG_FAULT_LINE_MAX and not 256: this runs on the dying thread's block below the
        // exit red zone, where the array is the largest term of the whole descent. A line past
        // the bound is truncated, and tests/unit/faultline proves every record of the catalogue
        // fits at its worst case. 0 once the console took the line, else the room its refusal
        // waits for. noinline: tests/static/console_reach_roots.txt names this node.
        __attribute__((noinline)) uint32_t kvprintf_fault(bool again, char const* fmt,
                                                           va_list ap)
        {
            char buf[KDIAG_FAULT_LINE_MAX];
            kfmt_vsnprintf(buf, sizeof(buf), fmt, ap);
            // After the format: ahead of it, fmt and ap stay live across the call and the
            // frame grows.
            record_begin();
            size_t const n = kstrlen(buf);
            uint8_t flags = WRITE_RECORD;
            if (again)
            {
                flags = WRITE_RECORD | WRITE_AGAIN;
            }
            if (n == 0 or kconsole_write_impl(buf, n, flags) != 0)
            {
                return 0;
            }
            return console_tx_line_needed(buf, n, KICKOS_CONSOLE_CRLF);
        }

        // A record goes ahead of another thread's line wherever that line stands.
        static_assert(KDIAG_F_THREAD_FAULT[0] == '\n' and KDIAG_F_TASK_PANIC[0] == '\n',
                      "a fault record starts with a line ending");

        void record_end(Thread* t, Held held)
        {
            if (t == nullptr or t->console_record == 0)
            {
                return;
            }
            t->console_record = 0;
#if KICKOS_CONSOLE_CHIP
            line().records = static_cast<uint16_t>(line().records - 1u);
            line_wake(held);
#else
            (void)held;
#endif
        }
    }

    void kprintf(char const* fmt, ...)
    {
        char buf[KICKOS_DIAG_LINE_MAX];
        va_list ap;
        va_start(ap, fmt);
        kvprintf_route(buf, sizeof(buf), fmt, ap, 0);
        va_end(ap);
    }

    uint32_t kprintf_fault(char const* fmt, ...)
    {
        va_list ap;
        va_start(ap, fmt);
        uint32_t const need = kvprintf_fault(false, fmt, ap);
        va_end(ap);
        return need;
    }

    // The wait stays out of the console route: a park reaches the panic terminal that
    // tests/static/console_reach_roots.txt forbids there.
    void kprintf_record(char const* fmt, ...)
    {
        va_list ap;
        va_start(ap, fmt);
        va_list line;
        va_copy(line, ap);
        uint32_t need = kvprintf_fault(false, fmt, line);
        va_end(line);
        while (need != 0 and kconsole_record_wait(need))
        {
            va_copy(line, ap);
            need = kvprintf_fault(true, fmt, line);
            va_end(line);
        }
        va_end(ap);
    }

    bool kconsole_record_wait(uint32_t need)
    {
        Thread* const t = sched::current();
        // A drain or a line the faulting thread's own task can hold off would wait on itself.
        if (t == nullptr or console_window_own(t))
        {
            return false;
        }
#if KICKOS_CONSOLE_CHIP
        {
            IrqLock lock;
            if (line_taken(t) and t->task != nullptr)
            {
                Thread const* const speaker = line_speaker();
                if (speaker != nullptr and speaker->task == t->task)
                {
                    return false;
                }
            }
        }
#endif
        return console_room_wait(need, RECORD_STALL_NS) == 0;
    }

#if KICKOS_CONSOLE_CHIP
    uint64_t console_line_wait(Thread const* t, List** queue, Held)
    {
        *queue = nullptr;
        if (in_record(t))
        {
            // An interrupt's line and another record's end waking nobody.
            if (not line_taken(t))
            {
                return 0;
            }
            line().waiting = true;
            return LINE_RETRY_NS;
        }
        bool const promised = line_promised_away(t);
        if (not line_taken(t) and not promised)
        {
            return 0;
        }
        *queue = &line().waiters;
        // Each of these ends with line_wake. A user writer past its bracket is none: it offers again.
        if (promised or line().records != 0
            or (writer_gives_way() and line().writer != nullptr
                and static_cast<Thread const*>(line().writer)->console_user != 0))
        {
            return KOS_LIMIT_NONE;
        }
        return LINE_RETRY_NS;
    }
#else
    uint64_t console_line_wait(Thread const*, List** queue, Held)
    {
        *queue = nullptr;
        return 0;
    }
#endif

    void krecord_close(void)
    {
        IrqLock lock;
        Thread* const t = sched::current();
        record_end(t, lock);
        if (t != nullptr)
        {
            t->console_kept = 1;
        }
    }

    void krecord_end(Task const* ending)
    {
        IrqLock lock;
        record_end(sched::current(), lock);
        ConsoleState const state = g_console_state.get();
        if (console_held_commit(held_key()) != 0 and state != ConsoleState::RECLAIMED
            and state != ConsoleState::PANICKED and not task_console_ending(ending))
        {
            cap_console_deliver(lock);
        }
    }

    int kconsole_isr_record(char const* buf, size_t n, bool again)
    {
        (void)again;
#if KICKOS_CONSOLE_RTT
        if (not again)
        {
            rtt_write_line(buf, n);
        }
#endif
#if KICKOS_CONSOLE_CHIP
        IrqLock lock;
        ConsoleState const state = g_console_state.get();
        if (published(state))
        {
            // Not held_key(): the interrupted thread may have its own record open under it.
            if (console_held_append(HELD_ISR_KEY, buf, static_cast<uint32_t>(n), KDIAG_FAULT_RECORD_MAX) == 0)
            {
                console_held_abandon(HELD_ISR_KEY);
                return 0;
            }
            (void)console_held_commit(HELD_ISR_KEY);
            cap_console_deliver(lock);
            return static_cast<int>(n);
        }
        if (state != ConsoleState::KERNEL_OWNED)
        {
            return 0;
        }
        return console_tx_insert_isr(buf, n, KICKOS_CONSOLE_CRLF);
#else
        (void)buf;
        return static_cast<int>(n);
#endif
    }

    void kconsole_slain(void)
    {
        IrqLock lock;
        Thread* const t = sched::current();
        // A closed record stays, for the exit this slay runs to hand on.
        if (t->console_record != 0)
        {
            record_end(t, lock);
            console_held_abandon(held_key());
        }
        if (t->console_writing != 0)
        {
            console_chip_writer_leave();
        }
#if KICKOS_CONSOLE_CHIP
        line_release(t, lock);
#endif
    }

    void console_publish_settle(Thread const* t)
    {
        IrqLock lock;
        if (g_publisher.get() == t)
        {
            g_publisher.get() = nullptr;
            g_handover_task.get() = t->task;
        }
    }

    bool console_handed_over_by(Task const* t)
    {
        return t != nullptr and g_handover_task.get() == t
               and g_console_state.get() == ConsoleState::HANDING_OFF;
    }

    void console_handover_pass(Task const* from, Task const* to)
    {
        if (console_handed_over_by(from))
        {
            g_handover_task.get() = to;
        }
    }

    void console_handover_keep(Task const* from, Thread* to)
    {
        if (console_handed_over_by(from))
        {
            g_handover_task.get() = nullptr;
            g_publisher.get() = to;
        }
    }

    bool console_handover_undo(Thread const* publisher, Task const* t)
    {
        IrqLock lock;
        bool const publishing = publisher != nullptr and g_publisher.get() == publisher
                                and g_console_state.get() == ConsoleState::HANDING_OFF;
        if (not publishing and not console_handed_over_by(t))
        {
            return false;
        }
        g_publisher.get() = nullptr;
        g_handover_task.get() = nullptr;
        g_console_state.get() = g_before_publish.get();
        bool const served = g_before_publish.get() == ConsoleState::USER_OWNED and not g_console_driver_died.get();
        if (g_before_publish.get() != ConsoleState::USER_OWNED)
        {
            // What the hand-over held goes out now. A driver takes it in its receives.
            console_held_flush_sync();
        }
        // A driver that ended during the hand-over.
        console_on_driver_death();
        // One switch, last: a caller slain while switched out runs nothing past it.
        console_wake(lock, cap_stdout_restore(served, lock));
        sched::resched_after_lend(nullptr, lock);
        return true;
    }

    bool console_window_held(void)
    {
        ConsoleWindow const w = console_window();
        return w.size != 0 and not dev_window_free(w.base, w.size);
    }

    static bool console_window_overlaps(uintptr_t base, size_t size)
    {
        ConsoleWindow const w = console_window();
        return w.size != 0
               and grant_ranges_overlap(base, base + size - 1u, w.base, w.base + w.size - 1u);
    }

    bool console_window_withheld(uintptr_t base, size_t size, Task const* t)
    {
        ConsoleState const state = g_console_state.get();
        if (not published(state))
        {
            return false;
        }
        bool taker = task_serves_console(t);
        if (state == ConsoleState::HANDING_OFF)
        {
            // The task a create builds for it, and not the one that handed it over.
            taker = t != sched::current()->task and console_handed_over_by(t);
        }
        return not taker and console_window_overlaps(base, size);
    }

    bool console_window_served(uintptr_t base, size_t size, Task const* t)
    {
        return published(g_console_state.get()) and task_serves_console(t)
               and console_window_overlaps(base, size);
    }

#if defined(KICKOS_WITNESS_KSTACK) && KICKOS_WITNESS_KSTACK
    struct UsableText
    {
        char s[12];
    };

    constexpr UsableText usable_text()
    {
        UsableText t = {};
        size_t v = KICKOS_KERNEL_STACK_SIZE - sizeof(uint32_t);
        size_t n = sizeof(t.s) - 1;
        do
        {
            n = n - 1;
            t.s[n] = static_cast<char>('0' + (v % 10));
            v = v / 10;
        } while (v != 0 and n != 0);
        size_t j = 0;
        while (n < sizeof(t.s) - 1)
        {
            t.s[j] = t.s[n];
            j++;
            n++;
        }
        t.s[j] = '\0';
        return t;
    }

    constexpr UsableText kUsableText = usable_text();

    // Filled here and emitted by the panic tail. Nothing in this reporter may descend to the
    // console: a frame between kpanic and kputs is charged to the trap red zone.
    char g_kstack_report[96];

    size_t report_append(size_t j, char const* src)
    {
        while (*src != '\0' and j < sizeof(g_kstack_report) - 1)
        {
            g_kstack_report[j] = *src;
            j++;
            src++;
        }
        return j;
    }

    // Called after the banner, so the fill boundary already carries the console tail this
    // panic descended. Answers an empty string when no thread is current.
    char const* kstack_report_text()
    {
        Thread const* const c = kernel().current(kickos_kernel_core());
        if (c == nullptr)
        {
            return "";
        }
        size_t used = kstack_high_water(kernel().threads.index_of(c));
        char digits[12];
        size_t n = sizeof(digits) - 1;
        digits[n] = '\0';
        do
        {
            n = n - 1;
            digits[n] = static_cast<char>('0' + (used % 10));
            used = used / 10;
        } while (used != 0 and n != 0);
        size_t j = report_append(0, "KSTACK HIGH WATER: ");
        j = report_append(j, &digits[n]);
        j = report_append(j, " of ");
        j = report_append(j, kUsableText.s);
        j = report_append(j, " bytes reached on this slot\n");
        g_kstack_report[j] = '\0';
        return g_kstack_report;
    }
#endif

    namespace
    {
#if KICKOS_PANIC_STACK_SIZE > 0
        // ONE PER CORE ONE KERNEL SCHEDULES, and per core is not spare generosity: nothing
        // stops two cores of a shared kernel panicking together, and each has to descend the
        // console somewhere the other is not writing. It is not per thread SLOT, the reporter
        // being terminal, so a core runs it once.
        alignas(KICKOS_STACK_ALIGN) uint8_t g_panic_stack[KICKOS_KERNEL_CORES]
                                                         [KICKOS_PANIC_STACK_SIZE];
        static_assert(KICKOS_PANIC_STACK_SIZE % KICKOS_STACK_ALIGN == 0,
                      "the panic stack top must land on the alignment a call boundary needs");
#endif

        // always_inline: at -Os this would otherwise be a call, and its frame would stand on
        // the stack the switch below exists to leave.
        __attribute__((always_inline)) inline uintptr_t panic_stack_top(void)
        {
#if KICKOS_PANIC_STACK_SIZE > 0
            return reinterpret_cast<uintptr_t>(
                &g_panic_stack[kickos_kernel_core()][KICKOS_PANIC_STACK_SIZE]);
#else
            return 0;
#endif
        }
    }

    // The seat and the message go in REGISTERS, never in .bss: a shared cell for either would
    // let a second core panicking concurrently decide where this one lands.
    void kpanic(char const* msg)
    {
        kickos_panic_stack_enter(msg, nullptr, 0, panic_stack_top());
    }
}

// Entered by kickos_panic_stack_enter with the stack already moved, so it starts at the top of
// this core's slice whatever depth the assertion fired at. Its console descent is measured as
// the PANIC class of check_trap_redzone.sh and reaches no trap red zone; the FAULT reporter is
// a different chain and still ends several of them.
namespace
{
    // kickos_panic_report's `file` for a refusal under no lock: a line, or a head and a value.
    constinit char const g_refusal_line[1] = {};
    constinit char const g_refusal_hex[1] = {};

    // noinline: its frame stays off the panic report's own, which every panic descends from.
    [[noreturn]] __attribute__((noinline)) void refusal_report(char const* msg, bool with_value,
                                                               unsigned value)
    {
        kpanic_enter_unlocked();
        kpanic_write_unlocked(msg, kstrlen(msg));
        if (with_value)
        {
            char digits[9];
            size_t n = sizeof(digits) - 1;
            digits[n] = '\n';
            do
            {
                n = n - 1;
                digits[n] = "0123456789abcdef"[value & 0xFu];
                value = value >> 4;
            } while (value != 0);
            kpanic_write_unlocked(&digits[n], sizeof(digits) - n);
        }
        kfault_terminate();
    }
}

// See kernel.h. On the panic stack, so its descent is the PANIC class's and not the trap
// class's of the wait that refused.
extern "C" void kpanic_refuse_unlocked(char const* line)
{
    kickos_panic_stack_enter(line, g_refusal_line, 0, kickos::panic_stack_top());
}

extern "C" void kpanic_refuse_unlocked_hex(char const* head, unsigned value)
{
    kickos_panic_stack_enter(head, g_refusal_hex, value, kickos::panic_stack_top());
}

extern "C" void kickos_panic_report(char const* msg, char const* file, unsigned line)
{
    if (file == g_refusal_line or file == g_refusal_hex)
    {
        refusal_report(msg, file == g_refusal_hex, line);
    }
    kpanic_enter();
#if KICKOS_PANIC_STACK_SIZE > 0
    uintptr_t const sp = reinterpret_cast<uintptr_t>(__builtin_stack_address());
    uintptr_t const top = kickos::panic_stack_top();
    if (sp < top - KICKOS_PANIC_STACK_SIZE or sp > top)
    {
        kickos::kputs("\nPANIC STACK NOT SEATED\n");
    }
#endif
    kickos::kputs("\nKERNEL PANIC: ");
    kickos::kputs(msg);
    kickos::kputs("\n");
#if defined(KICKOS_WITNESS_KSTACK) && KICKOS_WITNESS_KSTACK
    kickos::kputs(kickos::kstack_report_text());
#endif
    kfault_terminate();
}

namespace
{
    // Taken once, by whichever panic reclaims the device.
    constinit kickos::InstanceLocal<uint32_t> g_panic_claim = {0u};

    // Masked caller. True for the first claimant only.
    bool panic_claim(void)
    {
#if KICKOS_KERNEL_CORES > 1
        return arch_swap_u32(&g_panic_claim.get(), 1u) == 0u;
#else
        bool const first = g_panic_claim.get() == 0u;
        g_panic_claim.get() = 1u;
        return first;
#endif
    }
}

// See kernel.h. The order below is load-bearing: mask FIRST so no ISR can enqueue after, then
// reclaim, flush what is already queued, disarm the ring and store PANICKED last, under one lock:
// until that store another core's line waits on the lock instead of writing under this flush.
extern "C" void kpanic_enter(void)
{
    (void)arch_irq_save(); // never restored: the panic/fault path does not return
#if KICKOS_AMP_NODE
    kickos::amp::stop_tell();
#endif
    // Both paths disarm before they store PANICKED, so a panic that reads it returns without the
    // lock another core may hold bare.
    ConsoleState const seen = g_console_state.get();
#if KICKOS_KERNEL_CORES > 1
    std::atomic_thread_fence(std::memory_order_acquire);
#endif
    if (seen == ConsoleState::PANICKED and console_tx_armed() == 0)
    {
        return;
    }
    kickos::IrqLock lock;
    // Reclaims from ANY prior state, not only USER_OWNED: the ownership state tracks a
    // PUBLISH, never whether the device is garbled, and a thread granted the console window can
    // wreck the channel with no publish at all; a driver death's reclaim already ran. The claim
    // comes BEFORE the call so a synchronous fault inside the reclaim body re-enters here and
    // stops instead of recursing, and so the body runs exactly once: a second run could
    // truncate the byte in the shift register. Every chip body is idempotent absolute stores
    // (arch.h), safe on a device no driver ever touched. Only a TERMINAL fault exit may
    // reclaim: a kill-and-resume path must gate this on "this fault terminates the system".
    if (panic_claim() and g_console_state.get() != ConsoleState::RECLAIMED)
    {
        console_flush_then_reclaim();
    }
    console_tx_flush_sync();
    console_tx_disarm();
#if KICKOS_KERNEL_CORES > 1
    // A line written polled on reading PANICKED must follow this flush on the device.
    kickos::fence_release();
#endif
    g_console_state.get() = ConsoleState::PANICKED;
    kickos::kputs(KDIAG_FATAL);
}

extern "C" void kickos_fault_report_begin(void)
{
    // Never cleared: the report ends in a terminal outcome, which never returns. A third arrival
    // is a fault inside that outcome itself, which can only stop.
    static constinit kickos::InstanceLocal<uint8_t[KICKOS_KERNEL_CORES]> arrivals = {};
    uint8_t& mine = arrivals.get()[kickos_kernel_core()];
    if (mine >= 2u)
    {
        while (true)
        {
        }
    }
    mine = static_cast<uint8_t>(mine + 1u);
    if (mine == 2u)
    {
        kfault_terminate();
    }
}

// See kernel.h.
extern "C" void kpanic_enter_unlocked(void)
{
    (void)arch_irq_save();
#if KICKOS_AMP_NODE
    kickos::amp::stop_tell();
#endif
    console_tx_disarm();
#if KICKOS_KERNEL_CORES > 1
    kickos::fence_release();
#endif
    ConsoleState const state = g_console_state.get();
    g_console_state.get() = ConsoleState::PANICKED;
    if (panic_claim() and state != ConsoleState::RECLAIMED)
    {
        arch_console_flush_sync();
        arch_console_reclaim();
    }
    kpanic_write_unlocked(KDIAG_FATAL, sizeof(KDIAG_FATAL) - 1);
}

extern "C" void kpanic_write_unlocked(char const* buf, size_t n)
{
    (void)buf;
    (void)n;
#if KICKOS_CONSOLE_RTT
    // kickos_rtt_write takes no lock of its own: unbracketed, it can tear another core's line.
    kickos_rtt_write(buf, n);
#endif
#if KICKOS_CONSOLE_CHIP
    write_line_polled(buf, n);
#endif
}

// The system ends with records no driver has written: the kernel takes the device from it, as a panic
// does, and writes them. Interrupts then stay masked, or the driver could write beside the end.
static void console_write_unwritten(void)
{
    arch_irq_state_t const s = arch_irq_save();
    {
        kickos::IrqLock lock;
        if (published(g_console_state.get()) and console_held_any() != 0)
        {
            g_console_state.get() = ConsoleState::RECLAIMED;
            console_flush_then_reclaim();
            return;
        }
    }
    arch_irq_restore(s);
}

// See kernel.h.
extern "C" void kickos_terminate(int status)
{
    console_write_unwritten();
    console_tx_flush_sync();
    // The RING being empty is not the DEVICE being idle: arch_shutdown can stop the core with
    // a byte still in the UART FIFO or shift register, truncating the last line.
    arch_console_flush_sync();
#if KICKOS_AMP_NODE
    // Masked for good: the notice is the last thing this node publishes.
    (void)arch_irq_save();
    kickos::amp::stop_tell();
#endif
    arch_shutdown(status);
}

extern "C" void kickos_isr_fault(uintptr_t addr, int is_write)
{
    // Must run FIRST: a terminal fault in USER_OWNED has to reclaim the UART, the likeliest
    // post-handover faulter being the console driver itself, else the report prints to a
    // device the kernel no longer owns and the system halts silently. kpanic_enter is
    // idempotent and subsumes the flush.
    kpanic_enter();
    ::kickos::Thread* c = ::kickos::sched::current();
    char const* who = "?";
    if (c != nullptr)
    {
        who = c->name;
    }
    char const* dir = "read";
    if (is_write)
    {
        dir = "write";
    }
    ::kickos::kprintf(KDIAG_F_MPU_FAULT, who, dir, reinterpret_cast<void*>(addr));
    // The bounds are what separate a thread running off its own stack from a wild write,
    // which is the difference between a provisioning bug in the image and one thread
    // misbehaving.
    if (c != nullptr and c->stack_base != nullptr)
    {
        uintptr_t const lo = reinterpret_cast<uintptr_t>(c->stack_base);
        ::kickos::kprintf(KDIAG_F_MPU_FAULT_STACK, reinterpret_cast<void*>(lo),
                          reinterpret_cast<void*>(lo + c->stack_size));
    }
    console_tx_flush_sync();
    kfault_terminate();
}
