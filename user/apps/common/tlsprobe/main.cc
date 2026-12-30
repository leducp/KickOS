// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The thread_local witness: each thread reads back what IT wrote, the storage is at a DIFFERENT
// address per thread, and a .tdata initialiser arrives. Each thread's libc state lies below its
// thread-local storage and keeps the thread's own errno. A thread_local's destructor runs once at
// its own thread's end, and exit() runs only main's. Where the board holds a second task, main
// creates its peer twice, the program tlsprobe_peer in an image of its own whose thread-local
// storage is another span of the link's one thread-local segment (peer.cc).

#include <kickos/apps/peer_run.h>
#include <kickos/board_config.h> // KICKOS_USER_STACK_SIZE
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys/atomic.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reent.h>

namespace
{
    // The last worker runs on a stack its caller supplies, of a size of its own.
    constexpr int WORKERS = 3;
    constexpr uint32_t CALLER_STACK = TLSPROBE_CALLER_STACK;
    static_assert(CALLER_STACK >= KICKOS_MIN_STACK_SIZE, "below the per-arch stack floor");

    // .tdata (a non-zero initialiser) and .tbss (no initialiser).
    //
    // VOLATILE ON THE SEEDED ONE OR THE CHECK IS VACUOUS: a thread_local that is only ever read
    // is constant-folded at -Os, .tdata comes out EMPTY, and comparing the read against the
    // initialiser then proves nothing about any template.
    thread_local volatile unsigned g_seeded = 0xA5A5A5A5u;
    thread_local unsigned g_written = 0;

    // A thread's first use of any thread_local below registers the destructors of both, in this
    // order, so at main's exit() main's t_named is destroyed before its t_verdict, which prints
    // the verdict once main arms it. Nothing atexit registered has run yet.
    struct Verdict
    {
        int bad = -1;
        ~Verdict();
    };
    thread_local Verdict t_verdict;

    // Counts its destructor's runs on the thread it names, and returns its name to the heap.
    struct Named
    {
        char* name = nullptr;
        int slot = -1;
        void set(char const* what, int which);
        ~Named();
    };
    thread_local Named t_named;

    // Zero-initialised. Sized with the two above so each task image's block fits a 512-byte idle
    // stack and the images' blocks together overflow it: the link holds idle to the init's block
    // alone.
    constexpr unsigned PAD_WORDS
        = 35u - (sizeof(Named) + sizeof(Verdict) + sizeof(void*)) / sizeof(unsigned);
    thread_local volatile unsigned g_main_pad[PAD_WORDS];

    // `done` PUBLISHES the fields above it: the worker stores it last, main reads it first.
    struct Report
    {
        uintptr_t addr;
        uintptr_t sp;
        unsigned seeded;
        unsigned read_back;
        unsigned zeroed;
        uintptr_t state;
        uintptr_t seeded_at;
        int err;
        kickos::Atomic<unsigned, kickos::Order::ACQUIRE | kickos::Order::RELEASE> done;
    };

    uintptr_t read_sp()
    {
        uintptr_t sp = 0;
#if defined(__arm__) or defined(__aarch64__)
        __asm__ volatile("mov %0, sp" : "=r"(sp));
#elif defined(__x86_64__)
        __asm__ volatile("movq %%rsp, %0" : "=r"(sp));
#elif defined(__riscv)
        __asm__ volatile("mv %0, sp" : "=r"(sp));
#elif defined(__XTENSA__)
        __asm__ volatile("mov %0, a1" : "=r"(sp));
#elif defined(__RX__)
        __asm__ volatile("mov.l r0, %0" : "=r"(sp));
#endif
        return sp;
    }

    Report g_report[WORKERS] = {};

    // Set once main has read every report: each worker then ends by returning.
    kickos::Atomic<unsigned, kickos::Order::ACQUIRE | kickos::Order::RELEASE> g_release{0};
    // Each worker's, then main's.
    kickos::Atomic<unsigned, kickos::Order::ACQUIRE | kickos::Order::RELEASE>
        g_dtor_runs[WORKERS + 1] = {};

    void Named::set(char const* what, int which)
    {
        name = static_cast<char*>(malloc(strlen(what) + 1u));
        if (name != nullptr)
        {
            strcpy(name, what);
        }
        slot = which;
    }

    Named::~Named()
    {
        free(name);
        if (slot >= 0)
        {
            g_dtor_runs[slot] = g_dtor_runs[slot] + 1u;
        }
    }

    Verdict::~Verdict()
    {
        if (bad < 0)
        {
            return;
        }
        int b = bad;
        char d[96];
        for (int k = 0; k < WORKERS; k++)
        {
            if (g_dtor_runs[k] != 1u)
            {
                ksnprintf(d, sizeof(d),
                          "[tlsprobe] at exit() w%d's thread_local destructor ran %u times\n", k,
                          static_cast<unsigned>(g_dtor_runs[k]));
                kos::print(d);
                b++;
            }
        }
        if (g_dtor_runs[WORKERS] != 1u)
        {
            kos::print("[tlsprobe] exit() did not run main's thread_local destructor\n");
            b++;
        }
        if (b == 0)
        {
            kos::print("[tlsprobe] PASS\n");
        }
        else
        {
            kos::print("[tlsprobe] FAIL\n");
        }
    }
}

namespace
{
    int want_err(int k)
    {
        if ((k & 1) == 0)
        {
            return EINVAL;
        }
        return ERANGE;
    }

    // The lowest of the worker's thread_locals as it saw them.
    uintptr_t tls_lo(Report const& r)
    {
        uintptr_t lo = r.addr;
        if (r.seeded_at < lo)
        {
            lo = r.seeded_at;
        }
        return lo;
    }

    uint32_t stack_of(int k)
    {
        if (k == WORKERS - 1)
        {
            return CALLER_STACK;
        }
        return KICKOS_USER_STACK_SIZE;
    }

    void worker(void* arg)
    {
        int const k = static_cast<int>(reinterpret_cast<uintptr_t>(arg));
        unsigned const mine = 0xC0DE0000u + static_cast<unsigned>(k);
        // Read BEFORE the write, so a template that never arrived is visible as a wrong seed
        // rather than as a zero nobody can attribute.
        unsigned const seeded = g_seeded;
        unsigned const zeroed = g_main_pad[0] | g_main_pad[PAD_WORDS - 1u];
        t_named.set("tlsprobe worker thread", k);
        g_seeded = 0;
        g_written = mine;
        g_main_pad[0] = mine;
        char* end = nullptr;
        if ((k & 1) == 0)
        {
            (void)strtol("10", &end, 99);
        }
        else
        {
            (void)strtol("99999999999999999999999999", &end, 10);
        }
        // A round trip through the scheduler: on an arch whose thread pointer is a register,
        // this is where a switch that forgot to restore it shows up.
        kos::sleep_for(std::chrono::milliseconds{50});
        g_report[k].err = errno;
        g_report[k].state = reinterpret_cast<uintptr_t>(_REENT);
        g_report[k].seeded_at = reinterpret_cast<uintptr_t>(&g_seeded);
        g_report[k].addr = reinterpret_cast<uintptr_t>(&g_written);
        g_report[k].sp = read_sp();
        g_report[k].seeded = seeded;
        g_report[k].read_back = g_written;
        g_report[k].zeroed = zeroed;
        g_report[k].done = 1;
        while (g_release == 0)
        {
            kos::sleep_for(std::chrono::milliseconds{10});
        }
    }
}

namespace
{
    // The peer's exit status, started once its last incarnation's members are dead, or a value no
    // status takes. Main writes its own thread-local storage while the peer runs.
    int run_peer()
    {
        kos_task_params p{};
        p.instance = "peer";
        kos_task_t t = KOS_TASK_NONE;
        int const rc = kickos::apps::create_when_startable(
            "tlsprobe_peer", p, kos::after(std::chrono::milliseconds{100}), &t);
        if (rc != 0)
        {
            return -1000 + rc;
        }
        for (unsigned i = 0; i < 1000u; i++)
        {
            g_written = 0x3A3A0000u + i;
            int status = 0;
            int const state = kos_task_state(t, &status);
            if (state >= 0 and (state & KOS_TASK_DEAD) != 0)
            {
                return status;
            }
            kos::sleep_for(std::chrono::milliseconds{1});
        }
        return -2000;
    }
}

int main(int, char**)
{
    kos::print("[tlsprobe] start\n");
    int bad = 0;
    char b[96];
    {
        int const first = run_peer();
        int const second = run_peer();
        if (first == 0 and second == 0)
        {
            kos::print("[tlsprobe] peer PASS\n");
        }
        else
        {
            ksnprintf(b, sizeof(b), "[tlsprobe] peer FAIL %d then %d\n", first, second);
            kos::print(b);
            bad++;
        }
    }

    uintptr_t const main_addr = reinterpret_cast<uintptr_t>(&g_written);
    {
        char d[72];
        ksnprintf(d, sizeof(d), "[tlsprobe] main tp %x sp %x\n",
                  static_cast<unsigned>(main_addr), static_cast<unsigned>(read_sp()));
        kos::print(d);
    }
    g_written = 0x4F4F5400u;

    for (int k = 0; k < 2; k++)
    {
        kos::thread::create(worker, reinterpret_cast<void*>(static_cast<uintptr_t>(k)),
                            "tlsw", 10);
    }
    {
        // Allocation grants nothing, and where a backend translates the block is not mapped.
        void* const stack = kos_ram_alloc(CALLER_STACK);
        int rc = -1;
        if (stack != nullptr and kos_mem_self_grant(stack, CALLER_STACK, 0) == 0)
        {
            rc = kos::thread::create(worker, reinterpret_cast<void*>(static_cast<uintptr_t>(2)),
                                     "tlsc", 10, KOS_POLICY_FIFO, std::chrono::nanoseconds{0},
                                     stack, CALLER_STACK)
                     .error();
        }
        char d[72];
        ksnprintf(d, sizeof(d), "[tlsprobe] w2 caller stack %x size %x spawn %d\n",
                  static_cast<unsigned>(reinterpret_cast<uintptr_t>(stack)),
                  static_cast<unsigned>(CALLER_STACK), rc);
        kos::print(d);
    }

    for (int spin = 0; spin < 200; spin++)
    {
        int ready = 0;
        for (int k = 0; k < WORKERS; k++)
        {
            ready += static_cast<int>(g_report[k].done);
        }
        if (ready == WORKERS)
        {
            break;
        }
        kos::sleep_for(std::chrono::milliseconds{20});
    }

    for (int k = 0; k < WORKERS; k++)
    {
        unsigned const want = 0xC0DE0000u + static_cast<unsigned>(k);
        char const* verdict = "ok";
        if (g_report[k].done == 0)
        {
            verdict = "NEVER RAN";
            bad++;
        }
        else if (g_report[k].read_back != want)
        {
            verdict = "READ BACK WRONG";
            bad++;
        }
        else if (g_report[k].seeded != 0xA5A5A5A5u)
        {
            verdict = "TEMPLATE MISSING";
            bad++;
        }
        else if (g_report[k].zeroed != 0u)
        {
            verdict = "ZERO-INITIALISED NOT ZERO";
            bad++;
        }
        else if (g_report[k].addr == main_addr)
        {
            verdict = "SHARED WITH MAIN";
            bad++;
        }
        else if (g_report[k].err != want_err(k))
        {
            verdict = "ERRNO NOT ITS OWN";
            bad++;
        }
        // The state sits below the thread pointer, so no part of it is a thread_local.
        else if (g_report[k].state + KICKOS_REENT_CARVE > tls_lo(g_report[k]))
        {
            verdict = "STATE OVERLAPS THREAD_LOCAL";
            bad++;
        }
        else if (tls_lo(g_report[k]) - g_report[k].state >= stack_of(k))
        {
            verdict = "STATE NOT IN THE THREAD'S BLOCK";
            bad++;
        }
        // The block is the one of the stack this thread stands on.
        else if (g_report[k].addr > g_report[k].sp)
        {
            verdict = "BLOCK ABOVE SP";
            bad++;
        }
        else if (g_report[k].sp - g_report[k].addr >= stack_of(k))
        {
            verdict = "BLOCK IN ANOTHER STACK";
            bad++;
        }
        ksnprintf(b, sizeof(b), "[tlsprobe] w%d tp %x sp %x seed %x read %x state %x %s\n",
                  k, static_cast<unsigned>(g_report[k].addr),
                  static_cast<unsigned>(g_report[k].sp), g_report[k].seeded,
                  g_report[k].read_back, static_cast<unsigned>(g_report[k].state), verdict);
        kos::print(b);
    }
    for (int i = 0; i < WORKERS; i++)
    {
        for (int j = i + 1; j < WORKERS; j++)
        {
            if (g_report[i].done != 0 and g_report[j].done != 0
                and g_report[i].addr == g_report[j].addr)
            {
                ksnprintf(b, sizeof(b), "[tlsprobe] w%d and w%d SHARE ONE BLOCK\n", i, j);
                kos::print(b);
                bad++;
            }
        }
    }
#if defined(__arm__)
    {
        // The compiler keeps r1-r3 live across __aeabi_read_tp, whose ABI spares them.
        unsigned r[3] = {0x11111111u, 0x22222222u, 0x33333333u};
        unsigned* at = &r[0];
        __asm__ volatile(".syntax unified\n\t"
                         "ldmia %0!, {r1, r2, r3}\n\t"
                         "bl    __aeabi_read_tp\n\t"
                         "subs  %0, #12\n\t"
                         "stmia %0!, {r1, r2, r3}\n\t"
                         "subs  %0, #12"
                         : "+l"(at)
                         :
                         : "r0", "r1", "r2", "r3", "ip", "lr", "cc", "memory");
        if (r[0] != 0x11111111u or r[1] != 0x22222222u or r[2] != 0x33333333u)
        {
            kos::print("[tlsprobe] __aeabi_read_tp CLOBBERED R1-R3\n");
            bad++;
        }
    }
#endif
    if (g_written != 0x4F4F5400u)
    {
        kos::print("[tlsprobe] MAIN COPY CLOBBERED\n");
        bad++;
    }
    ksnprintf(b, sizeof(b), "[tlsprobe] main addr %x read %x\n",
              static_cast<unsigned>(main_addr), g_written);
    kos::print(b);

    g_release = 1;
    for (int spin = 0; spin < 200; spin++)
    {
        int ended = 0;
        for (int k = 0; k < WORKERS; k++)
        {
            ended += static_cast<int>(g_dtor_runs[k] != 0u);
        }
        if (ended == WORKERS)
        {
            break;
        }
        kos::sleep_for(std::chrono::milliseconds{20});
    }
    for (int k = 0; k < WORKERS; k++)
    {
        char const* verdict = "ok";
        if (g_dtor_runs[k] != 1u)
        {
            verdict = "NOT ONCE AT ITS END";
            bad++;
        }
        ksnprintf(b, sizeof(b), "[tlsprobe] w%d thread_local destructor runs %u %s\n", k,
                  static_cast<unsigned>(g_dtor_runs[k]), verdict);
        kos::print(b);
    }

    t_named.set("tlsprobe main thread", WORKERS);
    t_verdict.bad = bad;
    // Returning from main is a kos_shutdown(0), which is what ends the qemu run.
    return 0;
}
