// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A device's DMA memory outlives its driver. A driver is killed with a transfer under way, which its
// device writes to memory with nobody left to stop it: a virtio disk seconds later, the CV1800B's DMA
// controller without end. Meanwhile another task takes every free frame and finds none of them touched. The driver's next life, then another
// task given the device's window, each find the same block at the same device address, cleared.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/apps/arm_count.h>
#include <kickos/apps/peer_run.h>

#include <string.h>

#include "report.h"

namespace
{
    constexpr size_t PAGE = 4096u;
    constexpr std::chrono::seconds BOUND{60};
    // What the page tables of the last grants may leave free.
    constexpr uint32_t SPARE_FRAMES = 8u;

    kickos::apps::ArmCount harness("dmawit");
    void* g_page = nullptr;

    // Creates `instance` of `program` with the report page, and the device's window where `device`,
    // and waits for what it reports.
    int run(char const* program, char const* instance, char const* what, bool device, kos_task_t* h,
            dmawit::Report* out)
    {
        memset(g_page, 0, sizeof(dmawit::Report));
        char const* const argv[] = {instance, what, nullptr};
        kos_window windows[2] = {
            {reinterpret_cast<void*>(DMAWIT_DEVICE_BASE), DMAWIT_DEVICE_BYTES, 0u, KOS_WINDOW_DEVICE, 0},
            {g_page, PAGE, 0u, KOS_WINDOW_MEMORY, 0},
        };
        kos_task_params p = {};
        p.argv = argv;
        p.instance = instance;
        p.windows = windows;
        p.window_count = 2;
        if (not device)
        {
            p.windows = &windows[1];
            p.window_count = 1;
        }
        int const rc = kickos::apps::create_when_startable(program, p, kos::after(BOUND), h);
        if (rc != 0)
        {
            return rc;
        }
        dmawit::Report* const report = dmawit::report_of(g_page);
        kos_monotonic_t const until = kos::after(BOUND);
        while (__atomic_load_n(&report->done, __ATOMIC_ACQUIRE) == 0u)
        {
            if (kos_monotonic_now().ns >= until.ns)
            {
                return -KOS_ETIMEDOUT;
            }
            kos::sleep_for(std::chrono::milliseconds{1});
        }
        *out = *report;
        return report->rc;
    }

    bool told(char const* what, int rc)
    {
        if (rc != 0)
        {
            harness.note_rc(what, rc);
        }
        return rc == 0;
    }
}

int main(int, char**)
{
    g_page = kos_ram_alloc(PAGE);
    harness.check(g_page != nullptr and kos_mem_self_grant(g_page, PAGE, 0) == 0, "the report page");

    kos_task_t driver = KOS_TASK_NONE;
    dmawit::Report first = {};
    harness.check(told("driver", run("dmawit_driver", "driver", "arm", true, &driver, &first))
                      and first.dirty == 0u and first.size >= PAGE,
                  "a driver gets its device's block, clear");
    harness.check(told("slay", kickos::apps::slay_until_dead(driver, kos::after(BOUND))),
                  "it is killed with a read under way");

    kos_task_t hog = KOS_TASK_NONE;
    dmawit::Report taken = {};
    harness.check(told("hog", run("dmawit_hog", "hog", "", false, &hog, &taken))
                      and taken.free <= SPARE_FRAMES,
                  "another task takes every free frame");
    if (taken.free > SPARE_FRAMES)
    {
        harness.note_rc("frames left free", taken.free);
    }
    harness.check(taken.filled_ns < first.asked_ns + dmawit::PERIOD_NS, "before the device answers the read");
    harness.check(taken.broken == 0u and taken.held != 0u, "and the device writes to none of them");
    harness.check(told("hog", kickos::apps::slay_until_dead(hog, kos::after(BOUND))), "that task ends");

    dmawit::Report next = {};
    harness.check(told("driver", run("dmawit_driver", "driver", "look", true, &driver, &next))
                      and next.late == 1u,
                  "the device answered the read after its driver's death");
    harness.check(next.device == first.device and next.size == first.size, "the next life gets the same block");
    harness.check(next.dirty == 0u, "clear again");
    harness.check(told("slay", kickos::apps::slay_until_dead(driver, kos::after(BOUND))), "it is killed");

    kos_task_t other = KOS_TASK_NONE;
    dmawit::Report moved = {};
    harness.check(told("other", run("dmawit_driver", "other", "look", true, &other, &moved))
                      and moved.device == first.device and moved.dirty == 0u,
                  "another task given the window gets that block, clear");
    return harness.verdict();
}
