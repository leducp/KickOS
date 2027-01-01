// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_USER_APPS_COMMON_SELFTEST_SELFTEST_H
#define KICKOS_USER_APPS_COMMON_SELFTEST_SELFTEST_H

#include <kickos/amp.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/config/cap_width.h>
#include <kickos/sys/bus.h> // compile-checks the wire-ABI struct-size static_asserts
#include <kickos/sys/atomic.h>
#include <kickos/sys/cap_index.h>
#include <kickos/sys/irq_free.h>
#include <kickos/sys/table.h>
#include <kickos/sys/errno.h>
#include <kickos/libc/string.h>

#include "tap.h"

#include <kickos/chip_limits.h>

// The registration list in main.cc is cut into KICKOS_SELFTEST_REGIONS contiguous regions,
// and this image carries the run [KICKOS_SELFTEST_FIRST_REGION, KICKOS_SELFTEST_LAST_REGION].
// TAP_ADD is REDEFINED at every boundary, so an arm belongs to the region its line sits in.
// All three come from user/apps/common/selftest/CMakeLists.txt: an image built without them
// would register no arm at all and still plan and pass, so they are required rather than
// defaulted.
#if not defined(KICKOS_SELFTEST_REGIONS) or not defined(KICKOS_SELFTEST_FIRST_REGION)         \
    or not defined(KICKOS_SELFTEST_LAST_REGION)
#error "the selftest region bounds are missing; build this app through its own CMakeLists"
#endif
#define KICKOS_SELFTEST_REGION(n)                                                             \
    ((n) >= KICKOS_SELFTEST_FIRST_REGION and (n) <= KICKOS_SELFTEST_LAST_REGION)

// Unevaluated operand: counts as a use for -Wunused-function without emitting the body. The
// cast gives a template-id such as main_pinned<f> the type that names its one specialization.
#define TAP_ELIDE(fn) ((void)sizeof(static_cast<void (*)()>(&(fn))))
// What a region's TAP_ADD expands to where this image carries the region, and where it does not.
// The asks after the function are the RamAsks the arm takes its arena blocks from.
#define TAP_ADD_LIVE(name, fn, ...)                                                         \
    do                                                                                      \
    {                                                                                       \
        ST_ARM_RECORD(name __VA_OPT__(, ) __VA_ARGS__);                                     \
        ::selftest::st_add<__VA_ARGS__>(name, fn);                                          \
    } while (0)
#define TAP_ADD_ELIDED(name, fn, ...) TAP_ELIDE(fn)

#ifndef KICKOS_KERNEL_CORES
#define KICKOS_KERNEL_CORES 1
#endif

// A cross-thread progress order is a single-core claim: priority orders which runnable thread
// gets a core, and above one core a thread with a core of its own proceeds whatever its
// priority. An arm reading the interleaving of two threads, or resting on one of them being
// denied the CPU, therefore asserts what a shared kernel on several cores does not promise.
// Place this first in such an arm, ahead of any pooled object it would have to give back.
#if KICKOS_KERNEL_CORES > 1
#define TAP_SKIP_ONE_CORE_ORDER()                                                          \
    do                                                                                     \
    {                                                                                      \
        tap::skip("a cross-thread progress order is not a property of %u kernel cores",     \
                  static_cast<unsigned>(KICKOS_KERNEL_CORES));                              \
        return;                                                                            \
    } while (0)
#else
#define TAP_SKIP_ONE_CORE_ORDER() \
    do                            \
    {                             \
    } while (0)
#endif

// A name this app resolves across its own translation units. Hidden keeps the reference
// PC-relative, which tools/check-x86_64-no-got.sh refuses a survivor of before every link.
#define KICKOS_SELFTEST_LOCAL __attribute__((visibility("hidden")))

namespace selftest
{
    using kickos::Atomic;
    using kickos::Order;

    // The run's completion counter and the event log's binary semaphore, which every thread of
    // main's task reaches.
    extern KICKOS_SELFTEST_LOCAL kos_sem_t g_done;
    extern KICKOS_SELFTEST_LOCAL kos_sem_t g_lock;
    // main's own row of the system table: its declared priority, ceiling and authority.
    extern KICKOS_SELFTEST_LOCAL kos_self_t const* g_self;
    extern KICKOS_SELFTEST_LOCAL kos_thread_t g_main; // main's own thread

    constexpr uint8_t CH_FULL =
        KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER;
    // What a peer's create gave it: a fresh table has cap-gen 0, so delegated cap i lands at
    // KOS_SPAWN_DELEGATED_CAP0 + i.
    using kos::child_cap;
    // The handles an arm hands the workers of its own task, written before one that reads them
    // exists. In a peer, what its create gave it until a role hands its workers others. A worker
    // comment's `name@i` is its handed(i), which it leaves open: the arm that made it closes it.
    extern KICKOS_SELFTEST_LOCAL kos_cap_t g_handed[3];
    inline kos_cap_t handed(int i)
    {
        return g_handed[i];
    }
    inline void hand(kos_cap_t a, kos_cap_t b = KOS_CAP_NONE, kos_cap_t c = KOS_CAP_NONE)
    {
        g_handed[0] = a;
        g_handed[1] = b;
        g_handed[2] = c;
    }
    // The slots of the calling task's capability table.
    inline uint32_t table_width()
    {
        return kos_self()->cap_slots;
    }
    // The most capabilities TableFill holds: a table past it is no selftest task's.
    constexpr uint32_t TABLE_FILL_MAX = 32;

    // The semaphores main shares with a thread of another task. On a translating board they lie
    // in a granule main holds for the run, which the child reaches through the window
    // xsem_window() describes, passed at its spawn; elsewhere they are main's statics, which every
    // task of the image reaches. An arm initialises each one it takes.
    constexpr int XSEM_SLOTS = 8;
    KICKOS_SELFTEST_LOCAL kos_sem_t* xsem(int i);
    // Nothing to pass, size 0, where the statics serve; xsem_windows() is then 0, else 1.
    KICKOS_SELFTEST_LOCAL kos_window xsem_window();
    constexpr uint16_t xsem_windows()
    {
#if KICKOS_HAVE_ASPACE
        return 1;
#else
        return 0;
#endif
    }
    // The child's side of xsem(i), through its window `window` on a translating board.
    KICKOS_SELFTEST_LOCAL kos_sem_t* xsem_child(int i, uint16_t window = 0);
#if KICKOS_HAVE_ASPACE && defined(__x86_64__)
    // A COM port that is not the board's console.
    constexpr uint16_t other_com()
    {
        if (KICKOS_BOARD_CONSOLE_BASE == 0x2f8u)
        {
            return 0x3f8u;
        }
        return 0x2f8u;
    }
#endif

// Whether this build has the arms of a window taken and given back (selftest_window.cc).
#if KICKOS_MEMORY_ENFORCED && KICKOS_FAULT_ISOLATION \
    && (defined(KICKOS_SELFTEST_DEV_BASE) || defined(KICKOS_SELFTEST_SPARE_DEV))
#define KICKOS_SELFTEST_WINDOWS 1
#else
#define KICKOS_SELFTEST_WINDOWS 0
#endif

    KICKOS_SELFTEST_LOCAL void t_window_take_release();
    KICKOS_SELFTEST_LOCAL void t_window_take_ports();

#if KICKOS_AMP_NODE && KICKOS_AMP_OWN_IMAGE
    constexpr bool SELFTEST_OWNS_RESET = KICKOS_AMP_NODE_ID == KICKOS_AMP_RESET_OWNER;
#else
    constexpr bool SELFTEST_OWNS_RESET = true;
#endif

    // main's `authority` in system*.yaml, console.yaml.in and systems/: `bootloader` only on the
    // node owning the chip's reset, the partition refusing it elsewhere. Never KOS_AUTH_PSTATE:
    // a retune would retime every deadline the timing arms assert.
    constexpr uint32_t selftest_authority(void)
    {
        uint32_t authority = KOS_AUTH_MEMORY | KOS_AUTH_SYSTEM | KOS_AUTH_IRQ
                             | KOS_AUTH_CONSOLE | KOS_AUTH_TASKS | KOS_AUTH_BUS_MASTER;
        if (SELFTEST_OWNS_RESET)
        {
            authority = authority | KOS_AUTH_BOOTLOADER;
        }
        return authority;
    }
    constexpr uint32_t SELFTEST_AUTHORITY = selftest_authority();

    // main's region set is [app code RX, app static data RW, its own stack], and
    // kos_ram_alloc grants the caller nothing: a test that must touch its own allocation
    // asks with kos_mem_self_grant.

    // Pin both test threads to core 0 when priority must determine execution order.
    // A lower-priority thread then runs only after the higher one blocks.
    // Core 0 cannot be isolated and belongs to every default task mask.
    // Spawn both participants.
    constexpr uint32_t TAP_PIN_CORE = 0x1u;
    // The two ranks inside that domain: PARKS is the party whose park is the precondition,
    // AFTER the party whose first instruction must not run until it has parked. AFTER is below
    // main's own KICKOS_PRIO_MIN + 1, so it also waits on main reaching its wait.
    constexpr uint8_t TAP_PRIO_PARKS = 10;
    constexpr uint8_t TAP_PRIO_AFTER = 1;

    // Bounds an event the kernel will deliver, not how soon: an emulated core the host
    // deschedules holds it back by hundreds of milliseconds, a dying thread's teardown most.
    constexpr uint32_t STALL_TOLERANT_US = 5000000;
    // What an ArmHold gives one slay to finish a teardown.
    constexpr uint32_t ARM_SLAY_US = 500000;

    using namespace std::chrono_literals;

    // The deadline `us` microseconds from now.
    inline kos_monotonic_t after_us(uint64_t us)
    {
        return kos_after(kos_monotonic_now(), kos_us(static_cast<int64_t>(us)));
    }

    // A kos_task_state answer naming a task that has ended.
    inline bool state_ended(int state)
    {
        return state >= 0 and (state & KOS_TASK_ENDED) != 0;
    }

    // --- stpeer ---------------------------------------------------------------------------
    // The program of the instances peer0 to peer<KICKOS_SELFTEST_PEERS - 1>, the composition's
    // `start: on_request` tasks, built from these sources with KICKOS_SELFTEST_PEER: its main
    // runs the role argv[1] names, a function of the file whose arm starts it, and its exit
    // status is the task's. The arm passes the objects and the block its role uses in its
    // kos_task_params, and any word in argv (peer_hex).
    constexpr int PEER_WHAT = 23; // no file carries the role argv[1] names
    // The instances a composition declares at most, and their ceiling.
    constexpr int SELFTEST_PEERS = 4;
    constexpr uint8_t PEER_CEILING = 12;
    // The authority a thread creating a peer holds: every bit the declarations name.
    constexpr uint32_t PEER_CREATOR = KOS_AUTH_MEMORY | KOS_AUTH_TASKS | KOS_AUTH_IRQ;
    static_assert(KICKOS_SELFTEST_PEERS >= 0 and KICKOS_SELFTEST_PEERS <= SELFTEST_PEERS);
    constexpr char const* PEER_PROGRAM = "stpeer";
    // The bit a peer start's instance watch, or a slay's death watch (slay_dead), raises on the
    // notification its caller passes: an arm raises nothing else on that bit of it.
    constexpr uint32_t PEER_START_BIT = 31;
    // Starts the lowest-numbered of peer0 to peer3 not live with `p`, of `program`, waiting out
    // one whose last incarnation is still dying instead of passing it, or p.instance, or for a
    // program declaring no peer0 its lowest-numbered instance not live; the create's answer,
    // -KOS_EBUSY where every peer is live, with *t. A wait goes through `note`, unbadged, or for
    // KOS_CAP_NONE through a notification of its own.
    KICKOS_SELFTEST_LOCAL int peer_start(kos_task_params const& p, kos_task_t* t,
                                         char const* program = PEER_PROGRAM,
                                         kos_cap_t note = KOS_CAP_NONE);
    // The task's end status once it is dead, or PEER_UNDEAD past `bound_us`.
    constexpr int PEER_UNDEAD = -1000;
    KICKOS_SELFTEST_LOCAL int peer_dead_status(kos_task_t t, uint32_t bound_us = STALL_TOLERANT_US);
    // A word as argv carries it: lowercase hexadecimal, NUL-terminated.
    struct PeerHex
    {
        char s[2 * sizeof(uintptr_t) + 1];
    };
    KICKOS_SELFTEST_LOCAL PeerHex peer_hex(uintptr_t v);
    KICKOS_SELFTEST_LOCAL uintptr_t peer_word(char const* s);
    KICKOS_SELFTEST_LOCAL bool peer_is(char const* got, char const* want);
    // An arm's start of a peer: argv { "peer", role, args... } and the parameters it sets. Each
    // string is read at start().
    struct PeerRun
    {
        explicit PeerRun(char const* role, char const* a0 = nullptr, char const* a1 = nullptr,
                         char const* a2 = nullptr)
            : argv{"peer", role, a0, a1, a2, nullptr}
        {
        }
        PeerRun& caps(kos_cap_grant const* c, uint8_t n)
        {
            p.caps = c;
            p.cap_count = n;
            return *this;
        }
        PeerRun& windows(kos_window const* w, uint16_t n)
        {
            p.windows = w;
            p.window_count = n;
            return *this;
        }
        PeerRun& block(void* b, uint32_t size, uint32_t flags = 0)
        {
            p.block = b;
            p.size = size;
            p.flags = flags;
            return *this;
        }
        PeerRun& stack(void* base, uint32_t size)
        {
            p.stack = base;
            p.stack_size = size;
            return *this;
        }
        // The notification a start waits on (peer_start).
        PeerRun& notify(kos_cap_t n)
        {
            note = n;
            return *this;
        }
        int start(kos_task_t* t, char const* program = PEER_PROGRAM)
        {
            p.argv = argv;
            return peer_start(p, t, program, note);
        }
        // The create of `instance` alone.
        int try_start(char const* instance, kos_task_t* t, char const* program = PEER_PROGRAM)
        {
            kos_task_params named = p;
            named.argv = argv;
            named.instance = instance;
            return kos_task_create(program, &named, t);
        }
        char const* argv[6];
        kos_task_params p{};
        kos_cap_t note = KOS_CAP_NONE;
    };
#if KICKOS_SELFTEST_PEER
    // The entry of a peer as the arm's spawn of its worker ran it: at `prio`, on `core_mask`
    // (0: the declaration's cores).
    KICKOS_SELFTEST_LOCAL void peer_seat(uint8_t prio, uint32_t core_mask = 0);
    // Waits until the notification at `n` is raised.
    KICKOS_SELFTEST_LOCAL void peer_park(kos_cap_t n);
    // Each file's roles: the exit status of the one argv[1] names, or PEER_WHAT.
    KICKOS_SELFTEST_LOCAL int peer_roles_word(int argc, char** argv);
#if KICKOS_HAVE_ASPACE && KICKOS_FAULT_ISOLATION && defined(__x86_64__) && not KICKOS_ARCH_SIM
    KICKOS_SELFTEST_LOCAL int peer_roles_vector(int argc, char** argv);
#endif
#if KICKOS_AMP_NODE
    KICKOS_SELFTEST_LOCAL int peer_roles_amp(int argc, char** argv);
#endif
#if KICKOS_KERNEL_CORES > 1
    KICKOS_SELFTEST_LOCAL int peer_roles_smp(int argc, char** argv);
#endif
#if KICKOS_SELFTEST_WINDOWS
    KICKOS_SELFTEST_LOCAL int peer_roles_window(int argc, char** argv);
#endif
#if KICKOS_HAVE_ASPACE
    KICKOS_SELFTEST_LOCAL int peer_roles_aspace(int argc, char** argv);
#endif
#endif

    // A thread handling a line does not migrate: above one kernel core a claim, and a wait, ack
    // or discard on a claimed line, is refused to a thread whose mask is not exactly the claim
    // core. irq_spawn makes such a thread pinned to TAP_PIN_CORE, and TAP_ADD_IRQ runs an arm
    // whose main claims or waits with main pinned there. TAP_ADD_PINNED runs an arm with main
    // pinned there too, so a thread it spawns on TAP_PIN_CORE is ordered against main by
    // priority alone. One kernel core carries no placement.
#if KICKOS_KERNEL_CORES > 1
    inline kos::thread::Handle irq_spawn(void (*entry)(void*), void* arg, char const* name,
                                         uint8_t prio, kos::thread::Options options = {})
    {
        options.core_mask = TAP_PIN_CORE;
        return kos::thread::create(entry, arg, name, prio, options);
    }

    template <void (*Arm)()>
    void main_pinned()
    {
        kos_thread_t const self = kos_thread_self();
        int const rc = kos_thread_affinity(self, TAP_PIN_CORE);
        if (rc < 0)
        {
            tap::fail("main could not pin itself to TAP_PIN_CORE: %d", rc);
            return;
        }
        Arm();
        (void)kos_thread_affinity(self, 0);
    }
#define TAP_ADD_IRQ(name, fn, ...) TAP_ADD(name, main_pinned<fn> __VA_OPT__(, ) __VA_ARGS__)
#define TAP_ADD_PINNED(name, fn, ...) TAP_ADD(name, main_pinned<fn> __VA_OPT__(, ) __VA_ARGS__)
#else
#define irq_spawn kos::thread::create
#define TAP_ADD_IRQ(name, ...) TAP_ADD(name, __VA_ARGS__)
#define TAP_ADD_PINNED(name, ...) TAP_ADD(name, __VA_ARGS__)
#endif

    // Releases what an arm holds however it returns, a failing TAP_CHECK included: unlocks, slays
    // tasks, joins threads, slays the ones the joins left, unmaps, and closes capabilities last:
    // a close can end a wait of a thread still there, and an unmap under a live thread of main's
    // task faults the whole task. The joins share one bound, each slay waits at most
    // ARM_SLAY_US for its end, and one that does not end is reported.
    // Declare it after every variable it holds, and register through TAP_HOLD.
    // A crowd of one thread per kernel core and one more, beside a capability.
    constexpr int arm_hold_max()
    {
        if (KICKOS_KERNEL_CORES + 2 > 12)
        {
            return KICKOS_KERNEL_CORES + 2;
        }
        return 12;
    }

    class ArmHold
    {
    public:
        static constexpr int MAX = arm_hold_max();

        explicit ArmHold(uint32_t bound_us = STALL_TOLERANT_US)
            : bound_us_(bound_us)
        {
        }
        ArmHold(ArmHold const&) = delete;
        ArmHold& operator=(ArmHold const&) = delete;
        ~ArmHold() { release(); }

        [[nodiscard]] bool cap(kos_cap_t* c) { return add(Kind::CAP, c) != nullptr; }
        // Unlocked first, so a thread parked on it can be joined.
        [[nodiscard]] bool owned(kos_mutex_t* m)
        {
            Held* const h = add(Kind::OWNED, nullptr);
            if (h == nullptr)
            {
                return false;
            }
            h->mutex = m;
            return true;
        }
        // The notification its death waits go through.
        [[nodiscard]] bool notify(kos_cap_t* n) { return add(Kind::NOTIFY, n) != nullptr; }
        [[nodiscard]] bool thread(kos::thread::Handle const* t)
        {
            Held* const h = add(Kind::THREAD, nullptr);
            if (h == nullptr)
            {
                return false;
            }
            h->thread = t;
            return true;
        }
        [[nodiscard]] bool task(kos_task_t* t)
        {
            Held* const h = add(Kind::TASK, nullptr);
            if (h == nullptr)
            {
                return false;
            }
            h->task = t;
            return true;
        }
#if KICKOS_HAVE_ASPACE
        // Unmapped at *va unless it is 0, then both capabilities closed: hold neither as cap()
        // too, or the unmap finds the run's capability already gone.
        [[nodiscard]] bool mapped(kos_cap_t* frame, kos_cap_t* space, uintptr_t const* va)
        {
            Held* const h = add(Kind::MAPPED, frame);
            if (h == nullptr)
            {
                return false;
            }
            h->space = space;
            h->va = va;
            return true;
        }
#endif

        int close(kos_cap_t* c)
        {
            int const rc = kos_handle_close(*c);
            *c = KOS_CAP_NONE;
            return rc;
        }
        // main's last wait: every thread joined, all within the hold's one bound. A thread that
        // exited and whose slot a later spawn took counts as joined.
        KICKOS_SELFTEST_LOCAL bool joined();
        // main's last wait on round players, each storing its count in rounds[i] every round:
        // every thread joined, however long, while the sum of rounds[0..n) moves within each
        // STALL_TOLERANT_US. A whole bound without a round prints every player's rounds, and its
        // stalls[i] where `stalls` is given, and answers false.
        KICKOS_SELFTEST_LOCAL bool joined_rounds(Atomic<uint32_t, Order::RELAXED> const* rounds,
                                                 int n,
                                                 Atomic<uint32_t, Order::RELAXED> const* stalls
                                                 = nullptr);

    private:
        enum class Kind : uint8_t
        {
            CAP,
            OWNED,
            NOTIFY,
            THREAD,
            TASK,
            MAPPED
        };
        struct Held
        {
            union
            {
                kos_cap_t* cap;
                kos::thread::Handle const* thread;
                kos_task_t* task;
                kos_mutex_t* mutex;
            };
            kos_cap_t* space;
            uintptr_t const* va;
            Kind kind;
        };
        KICKOS_SELFTEST_LOCAL Held* add(Kind kind, kos_cap_t* c);
        KICKOS_SELFTEST_LOCAL bool joined_until(kos_monotonic_t deadline);
        KICKOS_SELFTEST_LOCAL void release();

        Held held_[MAX];
        int n_ = 0;
        uint32_t bound_us_;
    };

// Returns from the arm when a registration found its ArmHold full, which has failed the arm.
#define TAP_HOLD(registered)  \
    do                        \
    {                         \
        if (not(registered))  \
        {                     \
            return;           \
        }                     \
    } while (0)

#if KICKOS_HAVE_ASPACE
    // The map granule of every translating port; aspace_seam holds the build to it.
    constexpr size_t ASPACE_GRANULE = 4096;

    // kos_frame_map at an address the arm chose.
    inline int map_at(kos_cap_t frame, kos_cap_t space, uintptr_t va, uint32_t flags)
    {
        uintptr_t at = va;
        return kos_frame_map(frame, space, &at, flags);
    }
#endif

    // A bounded POSITIVE edge, STALL_TOLERANT_US at most. A helper waiting on one reports whether
    // the state was REACHED and never that it was not: an absence has no event to wait on, so no
    // arm may read a refusal that outlived the bound as a verdict about ordering.
    constexpr uint64_t IRQ_EDGE_POLL_NS = 100000ull;

    // A receive on `ep` until `until`, accepting no bit.
    inline struct kos_recv recv_on(kos_cap_t ep, kos_monotonic_t until)
    {
        struct kos_recv r = {};
        r.until = until;
        r.ep = ep;
        return r;
    }
    // kos_reply_recv answering as a send does: the bytes of the message that came, 0 for bits
    // alone, or -KOS_E*. A 0 that brought neither is INT32_MIN, which no arm expects.
    KICKOS_SELFTEST_LOCAL int32_t reply_recv_bytes(kos_reply_t reply_to, void* buf, size_t reply_len,
                                                   size_t recv_cap, struct kos_recv* r);
    inline int32_t recv_bytes(void* buf, size_t cap, struct kos_recv* r)
    {
        return reply_recv_bytes(KOS_REPLY_NONE, buf, 0u, cap, r);
    }
    // One message of exactly `len` bytes off `ep`, STALL_TOLERANT_US at most.
    KICKOS_SELFTEST_LOCAL bool report_await(kos_cap_t ep, void* rep, size_t len);
    // Polls `cell`, sleeping between reads, until it reads `want` / anything but `from`, for
    // STALL_TOLERANT_US at most. False when that ran out.
    KICKOS_SELFTEST_LOCAL bool flag_await(Atomic<uint32_t, Order::RELAXED> const& cell,
                                          uint32_t want);
    KICKOS_SELFTEST_LOCAL bool flag_await_change(Atomic<uint32_t, Order::RELAXED> const& cell,
                                                 uint32_t from);
    // Drops main to KICKOS_PRIO_MIN, yields and takes main's priority back, so it returns only
    // once no thread above KICKOS_PRIO_MIN is ready on main's core, including one an interrupt
    // readied meanwhile. An absence check after it holds only for threads above that floor.
    // False when a priority change was refused.
    KICKOS_SELFTEST_LOCAL bool others_parked();
    // Seats main at `prio`: a thread or task main creates below it runs only once main parks or
    // main_back gives main its own priority again. False when the change was refused.
    KICKOS_SELFTEST_LOCAL bool main_above(uint8_t prio);
    KICKOS_SELFTEST_LOCAL bool main_back();
    // Joins *h within `bound_us` and slays it past that, joining it again; answers the first join.
    // The handle is dropped once the thread is gone, and kept for the arm's ArmHold after a slay
    // that does not end it, which fails the arm.
    KICKOS_SELFTEST_LOCAL int thread_end(kos::thread::Handle* h,
                                         uint32_t bound_us = STALL_TOLERANT_US);
    // kos_task_slay of `t`, then its death waited until `until` through a KOS_WATCH_TASK watch:
    // on PEER_START_BIT of `note`, or for KOS_CAP_NONE of a notification of its own
    // (kickos::apps::slay_until_dead).
    KICKOS_SELFTEST_LOCAL int slay_dead(kos_task_t t, kos_monotonic_t until,
                                        kos_cap_t note = KOS_CAP_NONE);
    // slay_dead of *t within `bound_us`, after which *t names no task; any answer but 0 fails the
    // arm.
    KICKOS_SELFTEST_LOCAL int task_end(kos_task_t* t, uint32_t bound_us = STALL_TOLERANT_US,
                                       kos_cap_t note = KOS_CAP_NONE);
    // main's free capability slots, or -1 where an object pool ran out before the table did.
    KICKOS_SELFTEST_LOCAL long cap_census();
    // kos_mem_self_grant. In main's task, the tables it builds outlive the arm and are added to
    // what the tables census expects. Nothing else in the arm may build or free a table during
    // the call: the count it reads is machine-wide. The expectation holds where the caller's
    // stack outlives the arm: a leaf table a worker's stack brought in is one the grant keeps
    // past the worker, and the call builds nothing.
    KICKOS_SELFTEST_LOCAL int st_self_grant(void* base, size_t size, uint32_t flags);
    // What an arm holds at once: workers beside main, tasks out of the task pool, objects out of
    // main's task budgets, capability slots beyond those objects', the IRQ lines it holds at
    // once, and the one of them the ask claims and hands over. The slots are probed as badged
    // copies of a notification, so an ask stating no notification also holds one for the probe.
    // A line count is weighed against main's task's binding budget, which main spends on no line
    // between arms.
    // tests/static/selftest_demands.py reads each field off TAP_ASK, so every field is a literal
    // or a named constant.
    struct ObjectDemand
    {
        int workers = 0;
        int tasks = 0;
        int endpoints = 0;
        int notifies = 0;
        int caps = 0;
        int irqs = 0;
        int irq_line = -1;
        // Threads each task the arm creates spawns beside its entry, which sizes the peers.
        int peer_workers = 0;
    };
    // Everything probed is given back except the line, which is handed over in *line. True once the
    // arm is skipped, naming the supply that ran out, or failed, for a refusal that is not a supply
    // running out.
    KICKOS_SELFTEST_LOCAL bool objects_refused(ObjectDemand want, kos_cap_t* line = nullptr);
// The one ask, before the arm creates anything; returns from the arm when it is refused.
#define TAP_ASK(...)                                       \
    do                                                     \
    {                                                      \
        if (::selftest::objects_refused({__VA_ARGS__}))    \
        {                                                  \
            return;                                        \
        }                                                  \
    } while (0)
// TAP_ASK claiming the demand's irq_line into *line.
#define TAP_ASK_LINE(line, ...)                                    \
    do                                                             \
    {                                                              \
        if (::selftest::objects_refused({__VA_ARGS__}, (line)))    \
        {                                                          \
            return;                                                \
        }                                                          \
    } while (0)
    // --- The arena, reserved once at image start ------------------------------------------
    // An arm states the arena blocks it uses as a RamAsk and names it on its TAP_ADD line, after
    // the function; arms sharing blocks name the same ask. st_ram_seat reserves every ask this
    // image registers before the first arm runs, and an arm takes block I as st_ram<ASK, I>():
    // null when its ask is not registered. A size is in bytes, or ST_GRANULES(n).
    template <int N>
    struct RamAsk
    {
        uint32_t size[N];
    };
    template <class... T>
    RamAsk(T...) -> RamAsk<sizeof...(T)>;
    constexpr uint32_t ST_GRANULE_UNIT = 0x80000000u;
    constexpr uint32_t ST_GRANULES(uint32_t n)
    {
        return ST_GRANULE_UNIT | n;
    }

    // An arm that names no block on a posture where it names one elsewhere names this.
    struct NoRam
    {
    };
    inline constexpr NoRam ST_NO_RAM = {};
    template <int N>
    constexpr int ram_ask_blocks(RamAsk<N> const&)
    {
        return N;
    }
    constexpr int ram_ask_blocks(NoRam const&)
    {
        return 0;
    }

    // KICKOS_SELFTEST_FIT, from this directory's CMakeLists: a region board, where each image is
    // sized by a first link (arena_fit.py).
#if KICKOS_SELFTEST_FIT
    // arch_ram_region_size and arch_ram_region_align over the chip file's region rule, as the build
    // hands it over.
    constexpr size_t st_region_size(size_t want)
    {
        size_t const min = KICKOS_MPU_MIN_REGION_CFG;
        if (min == 0)
        {
            return (want + 15u) & ~static_cast<size_t>(15u);
        }
        if (want < min)
        {
            want = min;
        }
        if (KICKOS_MPU_REGION_POW2_CFG == 0)
        {
            return (want + (min - 1u)) & ~(min - 1u);
        }
        size_t p = 1;
        while (p < want)
        {
            p = p << 1;
        }
        return p;
    }
    constexpr size_t st_region_align(size_t want)
    {
        size_t geometry = 16u;
        if (KICKOS_MPU_MIN_REGION_CFG != 0)
        {
            geometry = KICKOS_MPU_MIN_REGION_CFG;
            if (KICKOS_MPU_REGION_POW2_CFG != 0)
            {
                geometry = st_region_size(want);
            }
        }
        return geometry;
    }
    constexpr size_t ST_ARENA_GRANULE = st_region_size(1);
    constexpr size_t st_bytes_at_link(uint32_t size)
    {
        if ((size & ST_GRANULE_UNIT) != 0)
        {
            return (size & ~ST_GRANULE_UNIT) * ST_ARENA_GRANULE;
        }
        return size;
    }
    template <int N>
    constexpr size_t ram_ask_bytes(RamAsk<N> const& a)
    {
        size_t sum = 0;
        for (int i = 0; i < N; i++)
        {
            sum += st_region_size(st_bytes_at_link(a.size[i]));
        }
        return sum;
    }
    constexpr size_t ram_ask_bytes(NoRam const&)
    {
        return 0;
    }
    constexpr size_t ram_ask_align(NoRam const&)
    {
        return 1;
    }
    template <int N>
    constexpr size_t ram_ask_align(RamAsk<N> const& a)
    {
        size_t most = 1;
        for (int i = 0; i < N; i++)
        {
            size_t const align = st_region_align(st_bytes_at_link(a.size[i]));
            if (align > most)
            {
                most = align;
            }
        }
        return most;
    }
#if defined(__riscv)
#define ST_ASM_INT(n) "%" #n
#else
#define ST_ASM_INT(n) "%c" #n
#endif
    // An arm's record, read off the image's sizing link by arena_fit.py: its name, then each
    // ask's name, region bytes and largest alignment. The fit walks them in registration order.
#define ST_ARM_RECORD0(name)                                                                \
    asm volatile(".pushsection .kickos_arena_arm,\"\",%%progbits\n\t.asciz " #name          \
                 "\n\t.byte 0\n\t.popsection" ::)
#define ST_ARM_RECORD1(name, A)                                                             \
    asm volatile(".pushsection .kickos_arena_arm,\"\",%%progbits\n\t.asciz " #name          \
                 "\n\t.byte 1\n\t.asciz \"" #A "\"\n\t.4byte " ST_ASM_INT(0)                 \
                 "\n\t.4byte " ST_ASM_INT(1) "\n\t.popsection"                              \
                 :                                                                          \
                 : "i"(ram_ask_bytes(A)), "i"(ram_ask_align(A)))
#define ST_ARM_RECORD2(name, A, B)                                                          \
    asm volatile(".pushsection .kickos_arena_arm,\"\",%%progbits\n\t.asciz " #name          \
                 "\n\t.byte 2\n\t.asciz \"" #A "\"\n\t.4byte " ST_ASM_INT(0)                 \
                 "\n\t.4byte " ST_ASM_INT(1) "\n\t.asciz \"" #B "\"\n\t.4byte " ST_ASM_INT(2) \
                 "\n\t.4byte " ST_ASM_INT(3) "\n\t.popsection"                              \
                 :                                                                          \
                 : "i"(ram_ask_bytes(A)), "i"(ram_ask_align(A)), "i"(ram_ask_bytes(B)),      \
                   "i"(ram_ask_align(B)))
#define ST_ARM_RECORD3(name, A, B, C)                                                       \
    asm volatile(".pushsection .kickos_arena_arm,\"\",%%progbits\n\t.asciz " #name          \
                 "\n\t.byte 3\n\t.asciz \"" #A "\"\n\t.4byte " ST_ASM_INT(0)                 \
                 "\n\t.4byte " ST_ASM_INT(1) "\n\t.asciz \"" #B "\"\n\t.4byte " ST_ASM_INT(2) \
                 "\n\t.4byte " ST_ASM_INT(3) "\n\t.asciz \"" #C "\"\n\t.4byte " ST_ASM_INT(4) \
                 "\n\t.4byte " ST_ASM_INT(5) "\n\t.popsection"                              \
                 :                                                                          \
                 : "i"(ram_ask_bytes(A)), "i"(ram_ask_align(A)), "i"(ram_ask_bytes(B)),      \
                   "i"(ram_ask_align(B)), "i"(ram_ask_bytes(C)), "i"(ram_ask_align(C)))
#define ST_ARM_RECORD_WIDER(...)                                                            \
    static_assert(sizeof(#__VA_ARGS__) == 0, "an arm names at most three asks")
#define ST_ARM_PICK(a, b, c, d, e, pick, ...) pick
#define ST_ARM_RECORD(...)                                                                  \
    ST_ARM_PICK(__VA_ARGS__, ST_ARM_RECORD_WIDER, ST_ARM_RECORD3, ST_ARM_RECORD2,           \
                ST_ARM_RECORD1, ST_ARM_RECORD0, )(__VA_ARGS__)
#else
#define ST_ARM_RECORD(...) ((void)0)
#endif

    // The arena's allocation granule: the stride of two one-byte reservations.
    KICKOS_SELFTEST_LOCAL size_t arena_granule();

    struct RamNode
    {
        uint32_t const* size;
        int count;
        void** block;
        char const* arm;
        RamNode* next;
    };
    // Links `node` into the image's reservation once, whatever number of arms name its ask; `arm`
    // is the first to.
    KICKOS_SELFTEST_LOCAL void st_ram_link(RamNode* node, char const* arm);
    // Reserves every linked ask's blocks; false, the image running no arm, when the arena could
    // not back one.
    KICKOS_SELFTEST_LOCAL bool st_ram_seat();

    template <auto const& A>
    constexpr int ram_ask_count = ram_ask_blocks(A);
    template <auto const& A>
    KICKOS_SELFTEST_LOCAL void* st_ram_blocks[ram_ask_count<A>] = {};
    template <auto const& A>
    KICKOS_SELFTEST_LOCAL RamNode st_ram_node = {A.size, ram_ask_count<A>, st_ram_blocks<A>,
                                                 nullptr, nullptr};
    template <auto const& A, int I>
    void* st_ram()
    {
        static_assert(I >= 0 and I < ram_ask_count<A>, "the ask states no such block");
        return st_ram_blocks<A>[I];
    }

    template <auto const& A>
    KICKOS_SELFTEST_LOCAL void st_ram_note(char const* arm)
    {
        if constexpr (ram_ask_count<A> > 0)
        {
            st_ram_link(&st_ram_node<A>, arm);
        }
    }

    // A bit per registration, in order, set where arena_fit.py left the arm out, and the worker
    // stacks the image seats at start. The bitmap is one size in the sizing link and the image.
    extern KICKOS_SELFTEST_LOCAL unsigned char const st_left_out[];
    extern KICKOS_SELFTEST_LOCAL int const st_seat_workers;
    // Whether the next registration is one arena_fit.py left out.
    KICKOS_SELFTEST_LOCAL bool st_next_left_out();

    template <auto const&... A, size_t N>
    void st_add(char const (&name)[N], tap::TestFn fn)
    {
        static_assert(N - 1 <= tap::NAME_CHARS_MAX,
                      "a TAP name past NAME_CHARS_MAX voids REASON_CHARS_MAX for every arm");
        static_assert(sizeof...(A) <= 3, "an arm names at most three asks");
        if (st_next_left_out())
        {
            return;
        }
        tap::add_named(name, fn);
        (st_ram_note<A>(name), ...);
    }

    // The block main's task grants itself for each arm that needs a small one: a grant stays to
    // the end of the run, and a region unit has about five for all of main's.
    constexpr uint32_t SCRATCH_BLK = 64;
    inline constexpr RamAsk SCRATCH_RAM = {SCRATCH_BLK};
    // The block, granted cacheable, or null. It holds what the last arm left.
    KICKOS_SELFTEST_LOCAL void* scratch_block();

    // A reservation in a task of the arm's own, which that task's end gives back. A peer the
    // CMakeLists gives no `ram_bytes` holds none where the board does not translate.
    inline void* st_ram_own(size_t size)
    {
        return kos_ram_alloc(size);
    }

    // A member of ANOTHER task gets its own copy of this image's static data, so every report
    // from one crosses on an ENDPOINT and every release crosses on a semaphore. A global
    // would be written in the member's copy and read in main's.
    // main's report endpoint, delegated as child_cap(0)
    extern KICKOS_SELFTEST_LOCAL kos_cap_t g_pl_ep;

#if KICKOS_HAVE_ASPACE
    inline constexpr RamAsk SEAM_RAM = {256u};
    inline constexpr RamAsk SP_RAM = {256u};
    inline constexpr RamAsk PW_RAM = {256u, 256u};
    inline constexpr RamAsk SIB_RAM = {256u};
    inline constexpr RamAsk HO_RAM = {256u, 256u};
    inline constexpr RamAsk SL_RAM = {ST_GRANULES(2)};
    inline constexpr RamAsk DX_RAM = {64u};
    inline constexpr RamAsk PFH_RAM = {3u * 8192u};
    inline constexpr RamAsk PI_RAM = {256u, 256u};
    inline constexpr RamAsk KW_RAM = {64u};
    inline constexpr RamAsk UA_RAM = {128u, 128u, ST_GRANULES(32)};
    inline constexpr RamAsk FI_RAM = {24u};
    inline constexpr RamAsk TS_RAM = {32u};
    inline constexpr RamAsk DS_RAM = {24u};
    inline constexpr RamAsk IF_RAM = {80u};
    KICKOS_SELFTEST_LOCAL void t_cap_map();
    KICKOS_SELFTEST_LOCAL void t_stack_slot_returns();
    KICKOS_SELFTEST_LOCAL void t_cap_map_over_stack();
    KICKOS_SELFTEST_LOCAL void t_stack_grant_refused();
    KICKOS_SELFTEST_LOCAL void t_stack_handoff_refused();
    KICKOS_SELFTEST_LOCAL void t_cap_map_pins_run();
    KICKOS_SELFTEST_LOCAL void t_cap_share();
    KICKOS_SELFTEST_LOCAL void t_frame_mint_census();
    KICKOS_SELFTEST_LOCAL void t_tables_held();
    KICKOS_SELFTEST_LOCAL void t_space_cap_dies_with_task();
    KICKOS_SELFTEST_LOCAL void t_aspace_seam();
    KICKOS_SELFTEST_LOCAL void t_aspace_churn();
    KICKOS_SELFTEST_LOCAL void t_stack_is_frames();
    KICKOS_SELFTEST_LOCAL void t_aspace_two_spaces_same_grant();
    KICKOS_SELFTEST_LOCAL void t_process_private_data();
    KICKOS_SELFTEST_LOCAL void t_task_siblings_share();
    KICKOS_SELFTEST_LOCAL void t_task_handoff_readback();
    KICKOS_SELFTEST_LOCAL void t_task_handoff_slice();
    KICKOS_SELFTEST_LOCAL void t_task_handoff_ends_with_donor();
    KICKOS_SELFTEST_LOCAL void t_reservation_teardown();
    KICKOS_SELFTEST_LOCAL void t_frame_scrub_cross_task();
    KICKOS_SELFTEST_LOCAL void t_spawn_budget_spares_a_create();
    KICKOS_SELFTEST_LOCAL void t_spawn_refusal_frees_donor();
    KICKOS_SELFTEST_LOCAL void t_parked_frame_hostile();
    KICKOS_SELFTEST_LOCAL void t_process_ipc_same_addr();
    KICKOS_SELFTEST_LOCAL void t_process_call_reply();
    KICKOS_SELFTEST_LOCAL void t_kernel_state_unreachable();
    KICKOS_SELFTEST_LOCAL void t_window_addr();
    KICKOS_SELFTEST_LOCAL void t_port_window();
    KICKOS_SELFTEST_LOCAL void t_vector_survives_block();
    KICKOS_SELFTEST_LOCAL void t_vector_survives_preempt();
    KICKOS_SELFTEST_LOCAL void t_vector_starts_clean();
    KICKOS_SELFTEST_LOCAL void t_vector_fault_contained();
    KICKOS_SELFTEST_LOCAL void t_el0_control_bits();
    KICKOS_SELFTEST_LOCAL void t_vector_survives_migrate();
    KICKOS_SELFTEST_LOCAL void t_grant_kernel_word_refused();
    KICKOS_SELFTEST_LOCAL void t_uncached_alias_sync();
    KICKOS_SELFTEST_LOCAL void t_recv_buf_unmapped();
    KICKOS_SELFTEST_LOCAL void t_frame_run_slot_recycle();
    KICKOS_SELFTEST_LOCAL void t_call_reply_undisclosed();
    KICKOS_SELFTEST_LOCAL void t_process_data_from_image();
    KICKOS_SELFTEST_LOCAL void t_image_foreign_unmapped();
    // peer0's half of t_image_foreign_unmapped, which its argv names.
    KICKOS_SELFTEST_LOCAL void peer_foreign(char const* block_hex);
    KICKOS_SELFTEST_LOCAL void t_task_start_once();
#if KICKOS_FAULT_ISOLATION
    KICKOS_SELFTEST_LOCAL void t_task_start_dead_starter();
#endif
    KICKOS_SELFTEST_LOCAL void t_app_pointers_relocated();
#if defined(__x86_64__)
    KICKOS_SELFTEST_LOCAL void t_image_fixed_base();
#endif
#endif

    // selftest_word.cc
    KICKOS_SELFTEST_LOCAL void t_mutex_static_parks();
    KICKOS_SELFTEST_LOCAL void t_mutex_kill_pending();
    KICKOS_SELFTEST_LOCAL void t_sem_killed_poster();
    KICKOS_SELFTEST_LOCAL void t_mutex_slain_holder();
    KICKOS_SELFTEST_LOCAL void t_mutex_dead_told();
    KICKOS_SELFTEST_LOCAL void t_cond_signal_wakes();
    KICKOS_SELFTEST_LOCAL void t_cond_broadcast_all();
    KICKOS_SELFTEST_LOCAL void t_cond_timed_wait();
    KICKOS_SELFTEST_LOCAL void t_cond_killed_waiter();
#if KICKOS_MEMORY_ENFORCED
    KICKOS_SELFTEST_LOCAL void t_mutex_forged_foreign();
#endif
#if KICKOS_HAVE_ASPACE
    inline constexpr RamAsk WWI_RAM = {ST_GRANULES(1)};
    inline constexpr RamAsk WTW_RAM = {ST_GRANULES(1), ST_GRANULES(1)};
    inline constexpr RamAsk WRT_RAM = {ST_GRANULES(1)};
    KICKOS_SELFTEST_LOCAL void t_mutex_stack_word();
    KICKOS_SELFTEST_LOCAL void t_mutex_window_shared();
    KICKOS_SELFTEST_LOCAL void t_mutex_frame_two_addresses();
    KICKOS_SELFTEST_LOCAL void t_mutex_window_forged();
    KICKOS_SELFTEST_LOCAL void t_mutex_unmap_ends_wait();
#endif
#if KICKOS_MEMORY_ENFORCED
#if KICKOS_HAVE_ASPACE
#define WRT_ASK WRT_RAM
#else
#define WRT_ASK SCRATCH_RAM
#endif
    KICKOS_SELFTEST_LOCAL void t_mutex_retype_ends_wait();
#endif

#if KICKOS_AMP_NODE
    KICKOS_SELFTEST_LOCAL void t_amp_count_reads();
    KICKOS_SELFTEST_LOCAL void t_amp_far_call();
#if not KICKOS_AMP_OWN_IMAGE
    KICKOS_SELFTEST_LOCAL void t_amp_far_call_refused();
#endif
    KICKOS_SELFTEST_LOCAL void t_amp_port_seating();
    KICKOS_SELFTEST_LOCAL void t_amp_port_unnamed();
    KICKOS_SELFTEST_LOCAL void t_amp_crossing_task_local();
#if KICKOS_AMP_OWN_IMAGE
    KICKOS_SELFTEST_LOCAL void t_amp_share_crossing();
    KICKOS_SELFTEST_LOCAL void t_amp_far_call_held();
    KICKOS_SELFTEST_LOCAL void t_amp_far_call_pool();
    KICKOS_SELFTEST_LOCAL void t_amp_far_send_held();
#if KICKOS_HAVE_ASPACE
    KICKOS_SELFTEST_LOCAL void t_amp_far_reply_unmapped();
#endif
#if KICKOS_AMP_CLOCK_SHARED
    KICKOS_SELFTEST_LOCAL void t_amp_far_wall();
#endif
    KICKOS_SELFTEST_LOCAL void t_amp_far_share();
    KICKOS_SELFTEST_LOCAL void t_amp_far_server_gone();
    KICKOS_SELFTEST_LOCAL void t_amp_node_gone();
#if KICKOS_MEMORY_ENFORCED && KICKOS_AMP_USER_SHARE_SIZE != 0
    KICKOS_SELFTEST_LOCAL void t_amp_share_window();
#endif
#if KICKOS_HAVE_ASPACE and KICKOS_AMP_USER_SHARE_SIZE != 0
    KICKOS_SELFTEST_LOCAL void t_amp_share_mutex();
#endif
#endif
#endif

#if KICKOS_KERNEL_CORES > 1
    KICKOS_SELFTEST_LOCAL void t_pin_places();
    KICKOS_SELFTEST_LOCAL void t_unpin_restores();
    KICKOS_SELFTEST_LOCAL void t_pin_beyond_grant_refused();
    KICKOS_SELFTEST_LOCAL void t_affinity_undriven_refused();
    KICKOS_SELFTEST_LOCAL void t_migrate_running();
    KICKOS_SELFTEST_LOCAL void t_resched_reaches_pinned_caller();
    KICKOS_SELFTEST_LOCAL void t_close_races_use();
    KICKOS_SELFTEST_LOCAL void t_reply_answered_once();
    KICKOS_SELFTEST_LOCAL void t_reply_loan_across_cores();
    KICKOS_SELFTEST_LOCAL void t_sem_units_across_cores();
    KICKOS_SELFTEST_LOCAL void t_cond_turns_across_cores();
    KICKOS_SELFTEST_LOCAL void t_prio_self_lower_moves_waiter();
    KICKOS_SELFTEST_LOCAL void t_pin_cross_task_refused();
    KICKOS_SELFTEST_LOCAL void t_grant_narrows();
    KICKOS_SELFTEST_LOCAL void t_affinity_dead_handle_refused();
    KICKOS_SELFTEST_LOCAL void t_isolated_unpinned_never();
    KICKOS_SELFTEST_LOCAL void t_isolated_unpin_excludes();
    KICKOS_SELFTEST_LOCAL void t_isolated_takes_pinned();
    KICKOS_SELFTEST_LOCAL void t_isolated_mixed_mask_ok();
    KICKOS_SELFTEST_LOCAL void t_slice_preempts_every_core();
    KICKOS_SELFTEST_LOCAL void t_threads_reach_every_core();
    KICKOS_SELFTEST_LOCAL void t_irq_cross_core_wake();
    KICKOS_SELFTEST_LOCAL void t_irq_reclaim_stale_raise();
    KICKOS_SELFTEST_LOCAL void t_irq_holder_restart();
    KICKOS_SELFTEST_LOCAL void t_reent_per_thread_cores();
#if defined(__x86_64__)
    KICKOS_SELFTEST_LOCAL void t_fp_enabled_every_core();
#endif
#endif

}

// Every block an arm uses is reserved at image start (st_ram_seat): a reservation made mid-run
// does not build.
#ifndef KICKOS_SELFTEST_RAM_SEAT
#pragma GCC poison kos_ram_alloc ram_alloc
#endif

#endif
