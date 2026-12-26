// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The init's own fault with tasks running, one of them a console driver. An object of the init's
// image: its constructor runs in the init's thread before the walk, and creates the tasks the walk
// would have, so the fault below is the init's.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/cap_index.h>
#include <kickos/sys/image.h>
#include <kickos/sys/trap.h>

#include <stdint.h>
#include <string.h>

KOS_IMAGE_INIT_OBJECT()

namespace
{
    void check(int rc, char const* what)
    {
        if (rc < 0)
        {
            kos_panic(what);
        }
    }

    void create(char const* program, char const* instance, kos_cap_t ep, uint8_t rights)
    {
        kos_cap_grant const caps[1] = {{ep, rights}};
        kos_task_params params = {};
        params.instance = instance;
        params.caps = caps;
        params.cap_count = 1;
        kos_task_t task = KOS_TASK_NONE;
        check(kos_task_create(program, &params, &task), "[reclaimwit] init arm: task_create refused");
    }

    struct Fault
    {
        Fault()
        {
            kos::print("[reclaimwit] init arm: the init faults while its tasks run\n");
            kos_cap_t console = KOS_CAP_NONE;
            kos_cap_t parked = KOS_CAP_NONE;
            check(kos_endpoint_create(&console), "[reclaimwit] init arm: endpoint_create refused");
            check(kos_endpoint_create(&parked), "[reclaimwit] init arm: endpoint_create refused");
            check(kos_console_publish(console), "[reclaimwit] init arm: console_publish refused");
            create("appsink", "sink", console, KOS_CAP_WAIT | KOS_CAP_TRANSFER);
            create("main", "main", parked, KOS_CAP_WAIT);

            char const mute[] = "[reclaimwit] MUTE kernel console while the driver holds it\n";
            (void)KICKOS_KCONSOLE_MEASURED(ANSWER, mute, sizeof(mute) - 1u);
            // Each send returns once its task has taken the line. This thread parks in the second, so
            // the driver, above main, is back in its receive when main takes the byte.
            char const served[] = "[reclaimwit] routed through the driver, which discards it\n";
            check(kos_send(KOS_CAP_STDOUT, served, sizeof(served) - 1u, KOS_NEVER),
                  "[reclaimwit] init arm: the driver took no line");
            check(kos_send(parked, "x", 1, KOS_NEVER), "[reclaimwit] init arm: main took no byte");
            KOS_TRAP_ILLEGAL();
        }
    };
    Fault g_fault;
}
