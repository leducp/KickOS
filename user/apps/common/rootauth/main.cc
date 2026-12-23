// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Asserts the init spawned main with exactly the authority its composition declares,
// [memory, system, irq].
//
// The board's default composition lacks KOS_AUTH_IRQ. Asserting a MISSING bit is refused
// would also pass with the declaration ignored, so arm 1 asserts a bit only the declaration
// can supply.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/cap_index.h>
#include <kickos/sys/errno.h>

#include <kickos/apps/arm_count.h>

namespace
{
    // No line of any chip, so the claim is refused past the authority gate and binds nothing.
    constexpr int BAD_LINE = 0xFFFF;

    kickos::apps::ArmCount harness("rootauth");
}

int main(int, char**)
{
    // -KOS_EPERM here means the declaration did not reach the spawn. Any other rc is the
    // backend answering past the authority gate.
    kos_cap_t line = KOS_CAP_NONE;
    int rc = kos_irq_claim(BAD_LINE, KOS_IRQ_EDGE, &line);
    harness.note_rc("irq_claim (declared bit)", rc);
    harness.check(rc != -KOS_EPERM, "declared KOS_AUTH_IRQ reached the spawn");

    // Must precede the narrow below, which drops KOS_AUTH_MEMORY. Leaks one block of
    // arch_ram_region_size(1); kos_ram_alloc never frees.
    void* mem = kos_ram_alloc(1);
    harness.check(mem != nullptr, "declared KOS_AUTH_MEMORY reached kos_ram_alloc");

    rc = kos_cap_narrow(KOS_CAP_AUTHORITY, KOS_AUTH_SYSTEM);
    harness.note_rc("cap_narrow to KOS_AUTH_SYSTEM", rc);
    harness.check(rc == 0, "main narrowed its own cap further");

    // Separates a narrow that took effect from one that returned 0 and changed nothing.
    rc = kos_irq_claim(BAD_LINE, KOS_IRQ_EDGE, &line);
    harness.note_rc("irq_claim after dropping it", rc);
    harness.check(rc == -KOS_EPERM, "the just-dropped KOS_AUTH_IRQ is now refused");

    return harness.verdict();
}
