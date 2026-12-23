// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What el2.cc computes from the registers it reads. No instruction and no data, so each function
// also runs on a host. Fields are DDI 0487 M.b's, by section.

#ifndef KICKOS_ARCH_ARM64_COMMON_EL2_STATE_H
#define KICKOS_ARCH_ARM64_COMMON_EL2_STATE_H

#include <stdint.h>

#include "el2.h"

// Folded into its caller at any optimisation level: el2.cc runs untranslated and may call
// nothing linked in the high half.
#define KICKOS_EL2_FOLDED [[gnu::always_inline]] constexpr

namespace kickos::arm64::el2
{
    KICKOS_EL2_FOLDED unsigned id_field(uint64_t value, unsigned shift)
    {
        return static_cast<unsigned>(value >> shift) & 0xFu;
    }

    // SCTLR_EL2 with the stage 1 MMU and caches off (M, C, I clear) and EE clear (D24.2.175).
    // The fields RES1 where their feature is absent or E2H is 0 are set, as ARMv8.0 has them:
    // LSMAOE [29], nTLSMD [28], SPAN [23], EIS [22], nTWE [18], nTWI [16], EOS [11], CP15BEN [5],
    // SA0 [4].
    constexpr uint64_t SCTLR_EL2_OFF = (1u << 29) | (1u << 28) | (1u << 23) | (1u << 22)
                                       | (1u << 18) | (1u << 16) | (1u << 11) | (1u << 5)
                                       | (1u << 4);

    // HCR_EL2 (D24.2.61).
    constexpr uint64_t HCR_RW = 1ull << 31;
    constexpr uint64_t HCR_E2H = 1ull << 34;

    // E2H 0 is deprecated, and the bit is RES1 on a core with FEAT_VHE and no FEAT_E2H0
    // (D8.13.1, D24.2.91): E2H goes by ID_AA64MMFR1_EL1.VH [11:8].
    KICKOS_EL2_FOLDED bool e2h_of(uint64_t mmfr1)
    {
        return id_field(mmfr1, 8) != 0;
    }

    // Every trap and routing bit clear. Without RW the eret to EL1h is an illegal return.
    KICKOS_EL2_FOLDED uint64_t hcr_of(bool e2h, uint64_t opened)
    {
        uint64_t hcr = opened | HCR_RW;
        if (e2h)
        {
            hcr |= HCR_E2H;
        }
        return hcr;
    }

    // CPTR_EL2 with nothing trapped (D24.2.37). With E2H 1 it has CPACR_EL1's shape: FPEN
    // [21:20], ZEN [17:16], SMEN [25:24] at 0b11 (RES0 where the feature is absent); TCPAC [31],
    // TAM [30], TTA [28] clear. With E2H 0, [13], [9] and [7:0] are RES1, TCPAC [31], TAM [30],
    // TTA [20] and TFP [10] clear, and TSM [12] and TZ [8] are RES1 where SME and SVE are absent.
    KICKOS_EL2_FOLDED uint64_t cptr_of(bool e2h, bool sve, bool sme)
    {
        if (e2h)
        {
            uint64_t cptr = 3u << 20;
            if (sve)
            {
                cptr |= 3u << 16;
            }
            if (sme)
            {
                cptr |= 3u << 24;
            }
            return cptr;
        }
        uint64_t cptr = (1u << 13) | (1u << 9) | 0xFFu;
        if (not sve)
        {
            cptr |= 1u << 8;
        }
        if (not sme)
        {
            cptr |= 1u << 12;
        }
        return cptr;
    }

    // CNTHCTL_EL2 with EL1's physical counter and timer untrapped (D24.10.2): EL1PCTEN [0] and
    // EL1PCEN [1] with E2H 0, EL1PCTEN [10] and EL1PTEN [11] with E2H 1.
    KICKOS_EL2_FOLDED uint64_t cnthctl_of(bool e2h)
    {
        if (e2h)
        {
            return (1u << 10) | (1u << 11);
        }
        return (1u << 0) | (1u << 1);
    }

    // ESR_ELx (D24.2.45): EC [31:26], 0 an unknown reason and 0x16 an HVC that executed; IL [25],
    // which EC 0 reports set.
    constexpr unsigned EC_HVC64 = 0x16;
    constexpr uint64_t ESR_UNKNOWN = 1u << 25;

    // SPSR_ELx (C5.2.21): M[4] is the Execution state, M[3:2] the level, M[0] the stack.
    constexpr uint64_t SPSR_SPX = 1u << 0;
    constexpr uint64_t SPSR_LEVEL = 3u << 2;
    constexpr uint64_t SPSR_AARCH32 = 1u << 4;

    // Offset of the synchronous slot EL1 takes an exception from `spsr`'s context in (D1.4.1.6).
    KICKOS_EL2_FOLDED uint64_t el1_vector_of(uint64_t spsr)
    {
        if ((spsr & SPSR_AARCH32) != 0)
        {
            return 0x600;
        }
        if ((spsr & SPSR_LEVEL) == 0)
        {
            return 0x400;
        }
        if ((spsr & SPSR_SPX) != 0)
        {
            return 0x200;
        }
        return 0x000;
    }

    // What EL2 writes so that its eret has EL1 take, in place of the synchronous exception EL2
    // took from EL1 or EL0, one of an instruction with no definition there.
    struct Reflect
    {
        uint64_t elr_el1;   // C5.2.5
        uint64_t spsr_el1;  // C5.2.20
        uint64_t esr_el1;   // D24.2.44
        uint64_t elr_el2;   // C5.2.6
        uint64_t spsr_el2;  // C5.2.21
    };

    // An HVC that executed left ELR_EL2 past it, where a trapped instruction leaves its own
    // address (D1.4.1.5). EL1 is entered at EL1h with DAIF masked and every other PSTATE bit
    // clear, where AArch64_TakeException (J1.2.2.38) also sets PAN, SSBS, TCO, ALLINT and PM by
    // feature: the kernel uses none of them.
    KICKOS_EL2_FOLDED Reflect reflect_of(uint64_t esr_el2, uint64_t elr_el2, uint64_t spsr_el2,
                                         uint64_t vbar_el1)
    {
        Reflect to{};
        to.elr_el1 = elr_el2;
        if ((static_cast<unsigned>(esr_el2 >> 26) & 0x3Fu) == EC_HVC64)
        {
            to.elr_el1 = elr_el2 - 4;
        }
        to.spsr_el1 = spsr_el2;
        to.esr_el1 = ESR_UNKNOWN;
        to.elr_el2 = vbar_el1 + el1_vector_of(spsr_el2);
        to.spsr_el2 = KICKOS_ARM64_SPSR_EL1H_MASKED;
        return to;
    }
}

#endif
