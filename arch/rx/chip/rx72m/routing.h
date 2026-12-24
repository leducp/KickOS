// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_ARCH_RX_CHIP_RX72M_ROUTING_H
#define KICKOS_ARCH_RX_CHIP_RX72M_ROUTING_H

#include <kickos/arch/rx_group.h> // GROUP_LINE_BASE: the core/chip line-space split

namespace kickos::rx::irq
{
    // TEI6 has no vector of its own: Table 15.7 (p.530) assigns it to GRPBL0.IS12, reaching the
    // CPU through the GROUPBL0 vector 110. line = GROUP_LINE_BASE + group_index *
    // GROUP_LINE_STRIDE + bit, group_index 0 = GROUPBL0 (the group table in chip_rx72m.cc). The
    // group lines a device declares, ERI6's among them, are the chip file's.
    //
    // It is a LEVEL source, so a claimer must bind it KOS_IRQ_LEVEL and must clear TEND itself, by
    // a TDR write or SCR.TEIE, before the rearm, or the source re-asserts at once.
    enum group_line
    {
        SCI6_TEI = kickos::rxv3::GROUP_LINE_BASE + 12, // 268: GRPBL0.IS12 / GENBL0.EN12
    };
}

#endif
