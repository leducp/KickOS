// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The cross-core doorbell protocol shared by every backend: the request and answer cells, the
// raise and the rendezvous wait. A KICKOS_WITNESS_DOORBELL kernel adds the primary's boot check of
// the kernel lock's coupling to the doorbell (tests/integration/check_smp_doorbell.sh).
//
// The controller carries only the wake and the answer travels in the cells: no controller
// reached from here tells a sender that a target serviced a raise. Every cell has exactly one
// writer: a request word is written by the asking core, an answer word by the answering core.
//
// arch_ipi_fence stays out of service_fence.
//
// An own-image AMP node has the raise and the payload service alone, at the end of this file: one
// core runs its kernel, so nothing there waits for an answer.

#include <kickos/arch/doorbell_protocol.h>

#if KICKOS_NUM_CORES > 1

#include <kickos/arch/arch.h>
#include <kickos/arch/klock_owner.h>

#include <kickos/sys/atomic.h>

#include <stddef.h>
#include <stdint.h>

#include <type_traits>

namespace kickos
{
    void kprintf(char const* fmt, ...);
}

extern "C"
{
    void kfault_terminate(void) __attribute__((noreturn));
    void kpanic_enter(void);
    void kpanic_refuse_unlocked_hex(char const* head, unsigned value) __attribute__((noreturn));
}

namespace kickos::doorbell
{
    PartRow g_request[KICKOS_DOORBELL_CORES] = {};
    PartRow g_answer[KICKOS_DOORBELL_CORES] = {};

    namespace
    {
        // Spins between two clock reads in a rendezvous wait. A power of two, so the test is a
        // mask. An answer that lands within this many spins never reads the clock at all.
        constexpr uint32_t CLOCK_CHECK_SPINS = 256u;
        static_assert((CLOCK_CHECK_SPINS & (CLOCK_CHECK_SPINS - 1u)) == 0u, "tested as a mask");

        constexpr char UNANSWERED[]
            = "KickOS: " KICKOS_DOORBELL_TAG " doorbell unanswered by core ";

        // The requests the service answers, one row per core: on the stack they would deepen
        // every trap class that polls the doorbell by a word per core. One row is enough because
        // the service is entered masked and nothing it calls before its answers enters it again.
        struct alignas(KICKOS_DOORBELL_LINE) AskedRow
        {
            uint32_t seq[KICKOS_DOORBELL_CORES];
        };
        AskedRow g_asked[KICKOS_DOORBELL_CORES] = {};

        // An initiator learns the fence ran by reading the answer, so the answer store must be
        // a release.
        static_assert(std::is_same_v<std::remove_extent_t<decltype(PartRow::seq)>,
                                     Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE>>,
                      "an answer is published by a release store");
    }

    class [[nodiscard]] __attribute__((warn_unused)) Drained
    {
        friend class Service;
        Drained()
        {
        }
    };

    class Service
    {
    public:
        static __attribute__((always_inline)) Snapshot snapshot(void)
        {
            uint32_t const me = arch_doorbell_core();
            uint32_t* const asked = g_asked[me].seq;
            bool owed = false;
            for (uint32_t from = 0; from < KICKOS_DOORBELL_CORES; from++)
            {
                asked[from] = g_request[from].seq[me].load();
                if (asked[from] != g_answer[me].seq[from].load())
                {
                    owed = true;
                }
            }
            return Snapshot(owed);
        }

        static Drained drain(Fenced);

        // The core is read again rather than carried across the fence and the drain, which would
        // hold a register over both calls and deepen every chain through the service.
        static __attribute__((always_inline)) void publish_answers(Snapshot, Drained)
        {
            uint32_t const me = arch_doorbell_core();
            uint32_t const* const asked = g_asked[me].seq;
            for (uint32_t from = 0; from < KICKOS_DOORBELL_CORES; from++)
            {
                if (asked[from] != g_answer[me].seq[from].load())
                {
                    g_answer[me].seq[from] = asked[from];
                }
            }
        }
    };

#if KICKOS_KERNEL_CORES > 1
    // Declared after Service, whose other steps cannot name it, and in this namespace, which the
    // global service body reaches only qualified.
    extern "C" void kickos_irq_route_service(void);
#endif

    inline __attribute__((always_inline)) Drained Service::drain(Fenced)
    {
#if KICKOS_KERNEL_CORES > 1
        kickos_irq_route_service();
#endif
        return Drained();
    }

#if KICKOS_KERNEL_CORES > 1
    Seq g_halter = {};
    Seq g_halted[KICKOS_DOORBELL_CORES] = {};
    Seq g_reachable[KICKOS_DOORBELL_CORES] = {};

    constinit uint32_t g_halt_claim = 0u;
#endif

    bool pending(void)
    {
        uint32_t const me = arch_doorbell_core();
        for (uint32_t from = 0; from < KICKOS_DOORBELL_CORES; from++)
        {
            if (g_request[from].seq[me].load() != g_answer[me].seq[from].load())
            {
                return true;
            }
        }
        return false;
    }

#if defined(KICKOS_WITNESS_DOORBELL) && KICKOS_WITNESS_DOORBELL
    Seq g_contend = {};
    PartCell g_held[KICKOS_NUM_CORES] = {};
    PartCell g_spinning[KICKOS_NUM_CORES] = {};

    namespace
    {
        // Rounds with every peer's interrupts open, so the raise reaches the far side through
        // the vector. These are the only rounds in the image that put a peer there.
        constexpr uint32_t VECTOR_ROUNDS = 32u;
        // Rounds with every peer inside the acquire loop under its own mask, where only the
        // loop's poll can answer. Zero at one kernel core: arch_kernel_lock is an empty macro
        // there, so no acquire loop exists.
#if KICKOS_KERNEL_CORES > 1
        constexpr uint32_t POLL_ROUNDS = 32u;
#else
        constexpr uint32_t POLL_ROUNDS = 0u;
#endif
        constexpr uint32_t CHECK_ROUNDS = VECTOR_ROUNDS + POLL_ROUNDS;
        // The round count reaches the console as exactly two hex digits, and a gate parses it.
        static_assert(CHECK_ROUNDS <= 0xFFu, "the round count is printed in two digits");
        static_assert(KICKOS_NUM_CORES <= 0xFu, "a core count is printed in one digit");

        constexpr char CHECK[]
            = "# doorbell: %x core(s) answered, rounds 0x%x%x, unmoved 0x%x\n";

        constexpr char EARLY_WAIT[] = "KickOS: " KICKOS_DOORBELL_TAG
            " doorbell wait returned unanswered, rounds 0x%x%x\n";
        constexpr char NO_CONTEND[]
            = "KickOS: " KICKOS_DOORBELL_TAG " kernel lock uncontended, peers %x\n";
        constexpr char NO_SPIN[] = "KickOS: " KICKOS_DOORBELL_TAG
            " no peer reached the acquire loop, spinning mask 0x%x\n";
        constexpr char STILL_SETTLED[] = "KickOS: " KICKOS_DOORBELL_TAG
            " doorbell round settled a request that never moved, peers %x\n";

        // The sequence each peer owes this core, chosen before the raise and never read back
        // from the request cell afterwards: a send that stored nothing satisfies that readback
        // at 0 == 0.
        void owe_next(uint32_t me, uint32_t peers, uint32_t* owed)
        {
            for (uint32_t to = 0; to < KICKOS_DOORBELL_CORES; to++)
            {
                owed[to] = 0;
                if ((peers & (1u << to)) != 0)
                {
                    owed[to] = g_request[me].seq[to].load() + 1u;
                }
            }
        }

        // How many of `peers` have answered this core up to the sequence owe_next chose.
        uint32_t settled_against(uint32_t me, uint32_t peers, uint32_t const* owed)
        {
            uint32_t settled = 0;
            for (uint32_t to = 0; to < KICKOS_DOORBELL_CORES; to++)
            {
                if ((peers & (1u << to)) != 0 and g_answer[to].seq[me].load() == owed[to])
                {
                    settled++;
                }
            }
            return settled;
        }

        // One round's raise and rendezvous under the caller's lock. The postcondition is read
        // before the release: a peer catching up after arch_ipi_wait returned would satisfy a
        // count taken later.
        bool doorbell_round(uint32_t me, uint32_t peers, uint32_t peer_count)
        {
            uint32_t owed[KICKOS_DOORBELL_CORES] = {};
            owe_next(me, peers, owed);

            arch_ipi_send(peers);
            arch_ipi_wait(peers);

            return settled_against(me, peers, owed) == peer_count;
        }

        // The round's control: arch_ipi_send with its request bump deleted, so every peer takes
        // the raise, finds nothing owed and answers nothing. Returns how many of `peers` the
        // postcondition refused, which must be all of them.
        //
        // Run with every peer's interrupts open and the previous round settled, so an answer
        // cell that moves under it moved for this raise.
        uint32_t unmoved_under_a_still_request(uint32_t me, uint32_t peers, uint32_t peer_count)
        {
            uint32_t owed[KICKOS_DOORBELL_CORES] = {};
            owe_next(me, peers, owed);

            kickos_doorbell_raise(peers);
            arch_ipi_wait(peers);

            return peer_count - settled_against(me, peers, owed);
        }

#if KICKOS_KERNEL_CORES > 1
        // The set of `peers` observed inside the acquire loop under their own mask, waited for
        // until it is all of them or the bound expires.
        //
        // The caller must hold the kernel lock: a peer that has published cannot leave the loop
        // before the release, so the peers accumulate instead of passing through.
        uint32_t await_peers_spinning(uint32_t peers)
        {
            uint64_t const deadline = arch_clock_now() + PEER_WAIT_NS;
            uint32_t seen = 0;
            while (seen != peers)
            {
                seen = 0;
                for (uint32_t core = 0; core < KICKOS_NUM_CORES; core++)
                {
                    if ((peers & (1u << core)) != 0 and g_spinning[core].v.load() != 0u)
                    {
                        seen |= 1u << core;
                    }
                }
                if (seen != peers and arch_clock_now() > deadline)
                {
                    return seen;
                }
                part_spin();
            }
            return seen;
        }

        // How many of `peers` have completed a kernel-lock acquisition, waited for until all have
        // or the bound expires. The caller must not hold the lock.
        uint32_t await_peers_held(uint32_t peers, uint32_t peer_count)
        {
            uint64_t const deadline = arch_clock_now() + PEER_WAIT_NS;
            uint32_t held = 0;
            while (held != peer_count)
            {
                held = 0;
                for (uint32_t core = 0; core < KICKOS_NUM_CORES; core++)
                {
                    if ((peers & (1u << core)) != 0 and g_held[core].v.load() != 0u)
                    {
                        held++;
                    }
                }
                if (held != peer_count and arch_clock_now() > deadline)
                {
                    return held;
                }
                part_spin();
            }
            return held;
        }
#endif
    }
#endif
}

#if KICKOS_KERNEL_CORES > 1 && KICKOS_DEBUG
namespace kickos::klock
{
    uint32_t g_owner[KICKOS_NUM_CORES] = {};
}
#endif

extern "C"
{

// Snapshot, fence, drain, answer, in the only order the step types allow. A fence or a drain run
// before the request is loaded attests to nothing the initiator published ahead of its raise, and
// an answer stored ahead of either reports work this core has not done.
void kickos_doorbell_service(void)
{
    using kickos::doorbell::Service;

#if KICKOS_KERNEL_CORES > 1
    kickos::doorbell::halt_if_asked(arch_doorbell_core());
#endif
    kickos::doorbell::Snapshot const s = Service::snapshot();
    if (s.owed())
    {
        kickos::doorbell::Fenced const f = kickos::doorbell::service_fence(s.observed());
        kickos::doorbell::Drained const d = Service::drain(f);
        Service::publish_answers(s, d);
    }
#if KICKOS_AMP_NODE
    // After the answers: an AMP payload drain may not delay the rendezvous a shared kernel's
    // callers wait on through this same body. Run whether or not a request was owed: a raise
    // that bumped no request cell still wakes the node for its payloads.
    kickos_amp_node_service();
#endif
}

#if KICKOS_KERNEL_CORES > 1
void kickos_doorbell_halt_peers(void)
{
    kickos::doorbell::halt_peers();
}

void kickos_doorbell_reachable(void)
{
    kickos::doorbell::reachable(arch_cpu_id());
}
#endif

// The caller's own bit is serviced here, not raised: a core waiting with interrupts masked would
// wait on a handler it keeps out. Its request cell is still bumped, so the answer cells describe
// the whole mask.
//
// AN AMP NODE RAISES ITS OWN BIT INSTEAD: the service runs kickos_amp_node_service, which sends
// through here, and no stack figure can price that recursion. Its kernel is one core, so no
// rendezvous waits on the answer.
void arch_ipi_send(uint32_t cores)
{
    using namespace kickos::doorbell;

    uint32_t const me = arch_doorbell_core();

    for (uint32_t to = 0; to < KICKOS_DOORBELL_CORES; to++)
    {
        if ((cores & (1u << to)) != 0)
        {
            // Single writer, so a load and a store rather than an increment.
            g_request[me].seq[to] = g_request[me].seq[to].load() + 1u;
        }
    }
#if KICKOS_AMP_NODE
    kickos_doorbell_raise(cores);
#else
    if ((cores & (1u << me)) != 0)
    {
        kickos_doorbell_poll();
    }
    kickos_doorbell_raise(cores & ~(1u << me));
#endif
}

// Spins on the answer cells, skipping the caller's own bit, which the send answered
// synchronously. Services this core's doorbell while spinning, so two initiators can wait on
// each other.
//
// The cells and never the raise: on a part whose wake can be erased by a set racing a clear, a
// raise-watching wait would sit until its bound expired and then kill the machine over a race
// whose whole cost is meant to be latency.
void arch_ipi_wait(uint32_t cores)
{
    using namespace kickos::doorbell;

    uint32_t const me = arch_doorbell_core();
    uint32_t const peers = cores & ~(1u << me);

    // Zero until the first clock read arms it, so the bound runs from when an answer was first
    // missing.
    uint64_t deadline = 0;
    for (uint32_t to = 0; to < KICKOS_DOORBELL_CORES; to++)
    {
        if ((peers & (1u << to)) == 0)
        {
            continue;
        }
        uint32_t const asked = g_request[me].seq[to].load();
        uint32_t spins = 0;
        while (g_answer[to].seq[me].load() != asked)
        {
            spins++;
            if ((spins & (CLOCK_CHECK_SPINS - 1u)) == 0u)
            {
                uint64_t const now = arch_clock_now();
                if (deadline == 0)
                {
                    deadline = now + PEER_WAIT_NS;
                }
                else if (now > deadline)
                {
                    // This core may be inside the kernel lock's acquisition or holding it bare.
                    kpanic_refuse_unlocked_hex(UNANSWERED, to);
                }
            }
            kickos_doorbell_poll();
            part_spin();
        }
    }
}

bool arch_ipi_answered(uint32_t cores)
{
    using namespace kickos::doorbell;

    uint32_t const me = arch_doorbell_core();
    uint32_t const peers = cores & ~(1u << me);

    for (uint32_t to = 0; to < KICKOS_DOORBELL_CORES; to++)
    {
        if ((peers & (1u << to)) != 0
            and g_answer[to].seq[me].load() != g_request[me].seq[to].load())
        {
            return false;
        }
    }
    return true;
}

#if defined(KICKOS_WITNESS_DOORBELL) && KICKOS_WITNESS_DOORBELL
// The primary's boot check of the doorbell, run once with every secondary parked. Every round
// holds the kernel lock across a raise and a rendezvous, so the far side answers while the
// initiator holds what the far side contends for.
//
// No round may depend on winning a race: each phase drives the peers into its state and waits,
// bounded, to observe them there. An expired bound is a mechanism failure and stays fatal.
void kickos_doorbell_boot_check(void)
{
    using namespace kickos::doorbell;

    uint32_t const me = arch_cpu_id();
    uint32_t peers = 0;
    uint32_t peer_count = 0;
    for (uint32_t core = 0; core < KICKOS_NUM_CORES; core++)
    {
        if (core != me)
        {
            peers |= 1u << core;
            peer_count++;
        }
    }

    uint32_t settled_rounds = 0;

    // Phase one, every peer's interrupts open: the raise arrives through the vector while the
    // lock is held, so a far side that took the lock deadlocks here instead of passing.
    g_contend = CONTEND_OPEN;
    for (uint32_t round = 0; round < VECTOR_ROUNDS; round++)
    {
        arch_kernel_lock();
        if (doorbell_round(me, peers, peer_count))
        {
            settled_rounds++;
        }
        arch_kernel_unlock();
    }

    // The control for both phases. It must run here: phase one has settled every cell and the
    // peers are still spinning with interrupts open.
    arch_kernel_lock();
    uint32_t const unmoved = unmoved_under_a_still_request(me, peers, peer_count);
    arch_kernel_unlock();

#if KICKOS_KERNEL_CORES > 1
    // Phase two, every peer inside the acquire loop under its own mask, where only the loop's
    // poll can answer. The overlap is awaited with the lock held, never hoped for across rounds.
    uint32_t spinning_rounds = 0;
    uint32_t spinning_seen = 0;
    g_contend = CONTEND_LOCK;
    for (uint32_t round = 0; round < POLL_ROUNDS; round++)
    {
        arch_kernel_lock();
        spinning_seen = await_peers_spinning(peers);
        if (spinning_seen == peers)
        {
            spinning_rounds++;
            if (doorbell_round(me, peers, peer_count))
            {
                settled_rounds++;
            }
        }
        arch_kernel_unlock();
        if (spinning_seen != peers)
        {
            break;
        }
    }

    // Fail here: the wait below would spend a second bound on a peer that never started an
    // acquisition. Restore the park first so no peer is left contending for the lock.
    if (spinning_rounds != POLL_ROUNDS)
    {
        g_contend = CONTEND_PARK;
        kpanic_enter();
        kickos::kprintf(NO_SPIN, spinning_seen);
        kfault_terminate();
    }

    // Only with the lock free can a contending peer complete its acquisition.
    uint32_t const contended = await_peers_held(peers, peer_count);
#endif
    g_contend = CONTEND_PARK;

    if (settled_rounds != CHECK_ROUNDS)
    {
        kpanic_enter();
        kickos::kprintf(EARLY_WAIT, settled_rounds / 16u, settled_rounds % 16u);
        kfault_terminate();
    }

    // Unless the control refused every peer, the rounds above certify a protocol both sides
    // satisfy by standing still.
    if (unmoved != peer_count)
    {
        kpanic_enter();
        kickos::kprintf(STILL_SETTLED, peer_count - unmoved);
        kfault_terminate();
    }

#if KICKOS_KERNEL_CORES > 1
    if (contended != peer_count)
    {
        kpanic_enter();
        kickos::kprintf(NO_CONTEND, contended);
        kfault_terminate();
    }
#endif

    kickos::kprintf(CHECK, peer_count + 1u, settled_rounds / 16u, settled_rounds % 16u, unmoved);
}
#endif

#if KICKOS_KERNEL_CORES > 1 && KICKOS_DEBUG
int arch_kernel_lock_held(void)
{
    return static_cast<int>(kickos::klock::g_owner[arch_cpu_id()]);
}
#endif

}

#elif KICKOS_AMP_NODE

#include <kickos/arch/arch.h>

extern "C"
{

void kickos_doorbell_service(void)
{
    kickos_amp_node_service();
}

void arch_ipi_send(uint32_t cores)
{
    kickos_doorbell_raise(cores);
}

}

#endif
