// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The host sim's console driver: the posture the silicon boards ship, where a userspace driver
// owns the console, the kernel chip path drops and the kernel console refuses a user write. It is
// the buffered UART service of the boards over a device that is host fd 1, transmit alone.
//
// fd 1 reaches the console WITHOUT going through kconsole_write, so bytes appear if and only if
// they travelled the endpoint -> driver route. Sim-only by construction (host libc).

#include <kickos/config/priorities.h> // KICKOS_PRIO_MIN
#include <kickos/driver/declared/simcon.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/atomic.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart_service.h>

#include <stdint.h>

// The host write(2), errno, getenv(3) and setenv(3), declared rather than included: this TU is
// built freestanding (kickos_apply_freestanding) and must not pull host headers. fd 1 is "the
// wire". write's long/unsigned long are the libc ABI, and are the only ones in this file.
extern "C" long write(int, void const*, unsigned long);
extern "C" int* __errno_location(void);
extern "C" char* getenv(char const*);
extern "C" int setenv(char const*, char const*, int);

namespace drv = kickos::driver;
namespace uart = kickos::uart;

namespace
{

    [[maybe_unused]] void wire_puts(char const* s)
    {
        unsigned long n = 0;
        while (s[n] != '\0')
        {
            n++;
        }
        (void)write(1, s, n);
    }

#if (defined(KICKOS_SIMCON_WINDOW_THREAD) && KICKOS_SIMCON_WINDOW_THREAD) \
    || (defined(KICKOS_SIMCON_IRQ_WEDGE) && KICKOS_SIMCON_IRQ_WEDGE)
#define SIMCON_HAS_WINDOW_THREAD 1
#endif

// Exactly ONE of the three start bodies is compiled. The precedence lives here rather than at
// the dispatch: a build setting both knobs would otherwise define an unused variant, which
// is -Werror=unused-function.
#if defined(KICKOS_SIMCON_IRQ_WEDGE) && KICKOS_SIMCON_IRQ_WEDGE
#define SIMCON_START_WEDGE 1
#elif defined(KICKOS_SIMCON_WINDOW_THREAD) && KICKOS_SIMCON_WINDOW_THREAD
#define SIMCON_START_WINDOWED 1
#endif

    // The window thread, invalid where this build has none. Defined unconditionally.
    kos::thread::Handle g_win_thread;

#ifdef SIMCON_HAS_WINDOW_THREAD
    // A driver thread owning the console's register window and nothing else.
    //
    // The sim's DEV windows lie in its fake register block, mapped at the first of these
    // candidates the host leaves free. This list and its ORDER must equal
    // arch/sim/sim.cc's SIM_PVREG_BASES, and WIN its SIM_PVREG_WINDOW; a drift shows up as
    // every candidate being refused, never as a pass.
    constexpr uintptr_t SIMCON_WIN_BASES[] = {
        0x40000000u, 0x100000000ull, 0x400000000ull, 0x10000000000ull, 0x100000000000ull,
    };
    constexpr uint32_t SIMCON_WIN = 0x10000u;
    // The block's third window, sim.cc's SIM_PVREG_CONSOLE.
    constexpr uintptr_t SIMCON_WIN_AT = 2u * SIMCON_WIN;

    // The entry's wait for the window thread to reach its park, in 1 ms steps.
    constexpr uint32_t WIN_READY_MAX = 500u;
    constexpr std::chrono::milliseconds WIN_READY_STEP{1};

    kickos::Atomic<uint32_t, kickos::Order::RELAXED> g_win_ready{0};

    // Only the init may end the driver's task, so its entry polls for the release every
    // WIN_READY_STEP. The releasing task runs an image of its own, so the release is a variable of
    // the host process's environment, which every image of the sim shares.
    constexpr char WIN_RELEASE[] = "KICKOS_SIMCON_WINDOW_RELEASE";

    // Creates the object the thread parks on and spawns `entry` into this task on the first
    // candidate window the host leaves free, which a declared window cannot name: the host
    // chooses the block's base at boot. The caller's own capability goes before returning: the
    // spawned thread's BIND holds a reference of its own. An invalid handle leaves nothing to
    // close.
    kos::thread::Handle spawn_window_thread(void (*entry)(void*), uint8_t prio, char const* name)
    {
        kos_cap_t note = KOS_CAP_NONE;
        int const note_rc = kos_notify_create(&note);
        if (note_rc != 0)
        {
            return kos::thread::Handle(KOS_THREAD_NONE, note_rc);
        }
        kos_cap_grant const win_caps[1] = {{note, KOS_CAP_WAIT}};
        kos::thread::Handle t;
        for (uintptr_t b : SIMCON_WIN_BASES)
        {
            kos_window const win = {b + SIMCON_WIN_AT, SIMCON_WIN, KOS_WINDOW_DEVICE, 0};
            t = kos::thread::create(entry, nullptr, name, prio, KOS_POLICY_FIFO,
                                    /*quantum=*/std::chrono::nanoseconds{0},
                                    /*stack=*/nullptr, /*stack_size=*/0, /*windows=*/&win, 1,
                                    win_caps, 1);
            if (t.valid())
            {
                break;
            }
            if (t.error() == -KOS_ENOMEM)
            {
                break; // the pool, not the window: no later candidate can succeed
            }
        }
        kos_handle_close(note);
        return t;
    }

    // Spawns the window thread and waits for it to park: false, having printed why, where it
    // never got there.
    bool window_thread_up(void (*entry)(void*), uint8_t prio, char const* name)
    {
        g_win_thread = spawn_window_thread(entry, prio, name);
        if (not g_win_thread.valid())
        {
            kos::print("[simcon] ERROR: no notification or DEV window for the window thread\n");
            return false;
        }
        for (uint32_t waited = 0; g_win_ready == 0u; waited++)
        {
            if (waited >= WIN_READY_MAX)
            {
                kos::print("[simcon] ERROR: window thread never reached its park\n");
                return false;
            }
            kos::sleep_for(WIN_READY_STEP);
        }
        return true;
    }
#endif

#ifdef SIMCON_START_WINDOWED
    kickos::Atomic<kos_thread_t, kickos::Order::RELAXED> g_service{KOS_THREAD_NONE};

    void simconsole_service(void* ctx)
    {
        g_service = kos_thread_self();
        uart::console_thread(ctx);
    }

    // Ends the receiver alone, then the task once released.
    [[maybe_unused]] void end_of_bounded_serve()
    {
        (void)kos_thread_cancel(g_service, KOS_CANCEL_SLAY);
        while (getenv(WIN_RELEASE) == nullptr)
        {
            kos::sleep_for(WIN_READY_STEP);
        }
        wire_puts("[simcon] task entry released, ending the driver's task\n");
        kos_exit(0);
    }

    // Holds the console registers until the task's end slays it. It runs at the lowest
    // priority, so a client above it runs between that end and this thread's exit.
    void simconsole_window_thread(void*)
    {
        wire_puts("[simcon] window thread holding the console registers\n");
        (void)kos_notify_bind(KOS_SPAWN_DELEGATED_CAP0);
        g_win_ready = 1;
        while (kos::notify_wait(0xFFFFFFFFu) == 0)
        {
        }
        kos_exit(0);
    }
#endif

#ifdef SIMCON_START_WEDGE
    // An IRQ thread that takes the register window and never sets the readiness latch the
    // service waits on. It parks IN kos_notify_wait, the one wedge shape a kill can cancel, so
    // the window is actually released; a thread wedged before its first wait is marked and
    // does not die.
    void simconsole_wedge_thread(void*)
    {
        wire_puts("[simcon] wedge irq thread parked, ready never set\n");
        (void)kos_notify_bind(KOS_SPAWN_DELEGATED_CAP0);
        g_win_ready = 1;
        while (kos::notify_wait(0xFFFFFFFFu) == 0)
        {
        }
        wire_puts("[simcon] wedge irq thread woke from its wait\n");
        kos_exit(0);
    }
#endif

#if defined(KICKOS_SIMCON_EXIT_AFTER) && KICKOS_SIMCON_EXIT_AFTER > 0 \
    && !defined(SIMCON_START_WINDOWED)
    // The IRQ thread is the task's entry, so its exit ends the task.
    void end_of_bounded_serve()
    {
        kos_exit(0);
    }
#endif

    constexpr int HOST_EINTR = 4;

    // Host fd 1 as the device, which the doorbell alone wakes and which receives nothing. Bytes the
    // host refuses to write are lost and counted nowhere: the writer was told they were taken.
    struct SinkUart
    {
        uart::Shared* sh;
        uint32_t lines = 0;

        void service_irq()
        {
            unsigned char seg[uart::KOS_UART_IRQ_SEG];
            while (true)
            {
                uint32_t const n = kos_byte_ring_pop(&sh->tx, seg, sizeof(seg));
                if (n == 0u)
                {
                    return;
                }
                // fd 1 is a pipe under a harness, where a short write is constructible.
                uint32_t done = 0;
                while (done < n)
                {
                    long const put = write(1, seg + done, n - done);
                    // A scheduling signal (no SA_RESTART) can interrupt the write.
                    if (put < 0 and *__errno_location() == HOST_EINTR)
                    {
                        continue;
                    }
                    if (put <= 0)
                    {
                        break;
                    }
                    done += static_cast<uint32_t>(put);
                }
                served(seg, n);
            }
        }

        // The driver's own first line comes ahead of the served ones.
        void served([[maybe_unused]] unsigned char const* seg, [[maybe_unused]] uint32_t n)
        {
#if defined(KICKOS_SIMCON_EXIT_AFTER) && KICKOS_SIMCON_EXIT_AFTER > 0
            for (uint32_t i = 0; i < n; i++)
            {
                if (seg[i] != '\n')
                {
                    continue;
                }
                lines++;
                if (lines > KICKOS_SIMCON_EXIT_AFTER)
                {
                    wire_puts("[simcon] driver exiting (bounded serve)\n");
                    end_of_bounded_serve();
                }
            }
#endif
        }
    };

    void simconsole_irq(void* arg)
    {
        uart::Shared* const sh = &static_cast<uart::Ctx*>(arg)->sh;
        kos::print("[simcon] kernel console diagnostic (refused post-publish)\n");
#if defined(KICKOS_SIMCON_DIE_AT_BRINGUP) && KICKOS_SIMCON_DIE_AT_BRINGUP
        // A driver whose bring-up fails on a real chip: its task ends before it is ready.
        wire_puts("[simcon] driver dying during bring-up\n");
        kos_exit(1);
#endif
#ifdef SIMCON_START_WEDGE
        // The service's readiness timeout ends the task.
        while (true)
        {
            kos::sleep_for(WIN_READY_STEP);
        }
#endif
        SinkUart dev{.sh = sh};
        uart::irq_loop(dev, sh); // never returns
    }

    int block_init(void* blk, struct kos_driver_instance const* in)
    {
        return uart::ctx_init(static_cast<uart::Ctx*>(blk), in, 0u, "[simcon] driver up (host fd 1)\n");
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;

    static_assert(drv::valid(k_desc), "the simcon descriptor is not a well-formed driver shape");
}

extern "C"
{
    // KOS_THREAD_NONE before the bring-up runs, after it failed, and in every build without
    // the window thread.
    kos_thread_t kickos_simcon_window_thread(void)
    {
        return g_win_thread.id();
    }

    // Ends the driver's task in a build that has a window thread, which its entry notices
    // within WIN_READY_STEP.
    void kickos_simcon_window_release(void)
    {
#ifdef SIMCON_HAS_WINDOW_THREAD
        (void)setenv(WIN_RELEASE, "1", 1);
#endif
    }

#ifdef SIMCON_START_WEDGE
    // The READY TIMEOUT: the wedged thread holds the register window and never sets the latch,
    // so the service's wait expires and its trap ends the task, whose end notes the console dead
    // and whose wedged thread's exit releases the window. The reclaim then writes the trap's
    // record, held for the driver.
    static int simconsole_start_wedge(struct kos_driver_start const* start)
    {
        char const wedge[]
            = "[simcon] wedge: post-publish kernel write (must NOT reach the wire)\n";
        (void)kos_kconsole_write(wedge, sizeof(wedge) - 1u, 0u); // its absence is the measurement
        if (not window_thread_up(simconsole_wedge_thread, start->instance->task->ceiling, "simconirq"))
        {
            return -1;
        }
        return drv::bring_up(k_desc, start);
    }
#endif

#ifdef SIMCON_START_WINDOWED
    // The windowed posture: a window thread that outlives the receiver's death holding the console
    // registers, beside the driver's two. The entry's release ends the task with the window still
    // held.
    static int simconsole_start_windowed(struct kos_driver_start const* start)
    {
        if (not window_thread_up(simconsole_window_thread, KICKOS_PRIO_MIN, "simconwin"))
        {
            return -1;
        }
        return drv::bring_up(k_desc, start);
    }
#endif

    int simcon_console_start(struct kos_driver_start const* start)
    {
#ifdef SIMCON_START_WEDGE
        return simconsole_start_wedge(start);
#elif defined(SIMCON_START_WINDOWED)
        return simconsole_start_windowed(start);
#else
        return drv::bring_up(k_desc, start);
#endif
    }
}
