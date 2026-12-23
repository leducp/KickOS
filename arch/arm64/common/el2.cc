// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// EL2 under a kernel that runs at EL1. kickos_arm64_el2_open programs every control that would
// send an EL1 or EL0 instruction to EL2, or disable it there, to do neither; called at EL2 by a
// core entered there (el2_drop.S) and at EL3 by a chip's handover. kickos_arm64_el2_trap is
// what a trap to EL2 does all the same, on a core newer than the list below.
//
// Controls are DDI 0487 M.b's, by the register sections cited. A feature's control is written
// only where its ID field says the core has it: elsewhere the bit is RES0.
//
// MPAM2_EL2 and MPAMHCR_EL2 (D24.12.3, D24.12.12) are not written: at EL2 an access traps to
// EL3 while MPAM3_EL3.TRAPLOWER holds its reset value 1 (D24.12.4).
//
// Runs untranslated: every function is in .text.init and every constant in .rodata.init, the
// sections a chip links where they load, and nothing here calls out of this file.

#include <kickos/board_config.h>

#include <stdint.h>

#include "el2.h"
#include "el2_state.h"
#include "vmsa.h"

#define KICKOS_BOOT_TEXT __attribute__((section(".text.init"), noinline, used))
#define KICKOS_BOOT_RODATA __attribute__((section(".rodata.init"), used))

// A system register by its name or its S<op0>_<op1>_C<n>_C<m>_<op2> encoding.
#define KICKOS_MRS(reg)                                                                           \
    __extension__({                                                                               \
        uint64_t mrs_value;                                                                       \
        __asm volatile("mrs %0, " #reg : "=r"(mrs_value));                                        \
        mrs_value;                                                                                \
    })
#define KICKOS_MSR(reg, value)                                                                    \
    __asm volatile("msr " #reg ", %0" ::"r"(static_cast<uint64_t>(value)))

// By encoding: an older assembler lacks the names (D24.2, each register's "Accessing" table).
#define ID_AA64PFR2_EL1 S3_0_C0_C4_2
#define ID_AA64ISAR2_EL1 S3_0_C0_C6_2
#define ID_AA64MMFR3_EL1 S3_0_C0_C7_3
#define ID_AA64MMFR4_EL1 S3_0_C0_C7_4
#define ID_AA64DFR2_EL1 S3_0_C0_C5_2
#define HCRX_EL2 S3_4_C1_C2_2
#define HFGRTR_EL2 S3_4_C1_C1_4
#define HFGWTR_EL2 S3_4_C1_C1_5
#define HFGITR_EL2 S3_4_C1_C1_6
#define HDFGRTR_EL2 S3_4_C3_C1_4
#define HDFGWTR_EL2 S3_4_C3_C1_5
#define HAFGRTR_EL2 S3_4_C3_C1_6
#define HDFGRTR2_EL2 S3_4_C3_C1_0
#define HDFGWTR2_EL2 S3_4_C3_C1_1
#define HFGRTR2_EL2 S3_4_C3_C1_2
#define HFGWTR2_EL2 S3_4_C3_C1_3
#define HFGITR2_EL2 S3_4_C3_C1_7
// EL1's registers as EL2 names them with HCR_EL2.E2H 1, where each _EL1 name reaches the _EL2
// register (C5.2.5, C5.2.20, D24.2.44, D24.2.174, D24.2.213, each register's "Accessing" table).
#define SCTLR_EL12 S3_5_C1_C0_0
#define SPSR_EL12 S3_5_C4_C0_0
#define ELR_EL12 S3_5_C4_C0_1
#define ESR_EL12 S3_5_C5_C2_0
#define VBAR_EL12 S3_5_C12_C0_0

extern "C" char const kickos_arm64_el2_vectors[];

namespace
{
    // The ID registers read (D24.2.79 to D24.2.94).
    enum Id : uint8_t
    {
        PFR0,
        PFR1,
        PFR2,
        ISAR1,
        ISAR2,
        MMFR0,
        MMFR1,
        MMFR3,
        MMFR4,
        DFR0,
        DFR1,
        DFR2,
        ID_COUNT,
    };

    enum Reg : uint8_t
    {
        HCR,    // D24.2.61
        HCRX,   // D24.2.62
        MDCR,   // D24.3.17
        FGR,    // HFGRTR_EL2, D24.2.72
        FGW,    // HFGWTR_EL2, D24.2.74
        FGI,    // HFGITR_EL2, D24.2.70
        DFGR,   // HDFGRTR_EL2, D24.2.66
        DFGW,   // HDFGWTR_EL2, D24.2.68
        FGR2,   // HFGRTR2_EL2, D24.2.71
        FGW2,   // HFGWTR2_EL2, D24.2.73
        FGI2,   // HFGITR2_EL2, D24.2.69
        DFGR2,  // HDFGRTR2_EL2, D24.2.65
        DFGW2,  // HDFGWTR2_EL2, D24.2.67
        REG_COUNT,
    };

    // Sets `count` bits of `reg` from `bit` where the 4-bit ID field at `shift` of `id` is in
    // [min, max]. Each is a bit whose zero traps or disables.
    struct Row
    {
        uint8_t reg;
        uint8_t bit;
        uint8_t count;
        uint8_t id;
        uint8_t shift;
        uint8_t min;
        uint8_t max;
    };

    constexpr uint8_t ANY = 0xF;

    KICKOS_BOOT_RODATA constexpr Row ROWS[] = {
        // HCR_EL2. API and APK, FEAT_PAuth by any of its six ID fields: PACGA has no SCTLR_EL1
        // enable, so with API clear EL0 reaches EL2 with it.
        {HCR, 40, 2, ISAR1, 4, 1, ANY},
        {HCR, 40, 2, ISAR1, 8, 1, ANY},
        {HCR, 40, 2, ISAR1, 24, 1, ANY},
        {HCR, 40, 2, ISAR1, 28, 1, ANY},
        {HCR, 40, 2, ISAR2, 8, 1, ANY},
        {HCR, 40, 2, ISAR2, 12, 1, ANY},
        {HCR, 56, 1, PFR1, 8, 2, ANY},      // ATA, FEAT_MTE2
        {HCR, 53, 1, PFR0, 56, 2, ANY},     // EnSCXT, FEAT_CSV2_2
        {HCR, 53, 1, PFR1, 32, 2, ANY},     // EnSCXT, FEAT_CSV2_1p2
        {HCR, 47, 1, PFR0, 28, 2, ANY},     // FIEN, FEAT_RASv1p1
        {HCR, 47, 1, PFR1, 12, 1, ANY},     // FIEN, FEAT_RASv1p1 by RAS_frac

        // HCRX_EL2, on a core with FEAT_HCX.
        {HCRX, 26, 1, MMFR4, 44, 1, ANY},   // SRMASKEn, FEAT_SRMASK
        {HCRX, 24, 1, ISAR1, 4, 6, ANY},    // PACMEn, FEAT_PAuth_LR
        {HCRX, 24, 1, ISAR1, 8, 6, ANY},
        {HCRX, 24, 1, ISAR2, 12, 6, ANY},
        {HCRX, 23, 1, PFR2, 32, 1, ANY},    // EnFPM, FEAT_FPMR
        {HCRX, 22, 1, PFR1, 44, 1, ANY},    // GCSEn, FEAT_GCS
        {HCRX, 21, 1, ISAR2, 32, 1, ANY},   // EnIDCP128, FEAT_SYSREG128
        {HCRX, 17, 1, MMFR3, 32, 1, ANY},   // D128En, FEAT_D128
        {HCRX, 15, 1, MMFR3, 4, 1, ANY},    // SCTLR2En, FEAT_SCTLR2
        {HCRX, 14, 1, MMFR3, 0, 1, ANY},    // TCR2En, FEAT_TCR2
        {HCRX, 11, 1, ISAR2, 16, 1, ANY},   // MSCEn, FEAT_MOPS
        {HCRX, 2, 1, ISAR1, 60, 2, ANY},    // EnASR, FEAT_LS64_V
        {HCRX, 1, 1, ISAR1, 60, 1, ANY},    // EnALS, FEAT_LS64
        {HCRX, 0, 1, ISAR1, 60, 3, ANY},    // EnAS0, FEAT_LS64_ACCDATA

        // MDCR_EL2.
        {MDCR, 12, 2, DFR0, 32, 1, ANY},    // E2PB 0b11, FEAT_SPE
        {MDCR, 24, 2, DFR0, 44, 1, ANY},    // E2TB 0b11, FEAT_TRBE
        {MDCR, 15, 1, DFR1, 32, 1, ANY},    // EnSPM, FEAT_SPMU
        {MDCR, 43, 1, DFR0, 0, 11, ANY},    // EBWE, FEAT_Debugv8p9
        {MDCR, 40, 1, DFR1, 48, 1, ANY},    // PMEE 0b01, FEAT_EBEP: PMECR_EL1 decides
        {MDCR, 30, 1, DFR0, 16, 1, ANY},    // PMSSE 0b01, FEAT_PMUv3_SS: PMECR_EL1 decides
        {MDCR, 50, 1, DFR2, 0, 1, ANY},     // EnSTEPOP, FEAT_STEP2

        // Fine-grained trap registers, with FEAT_FGT: the n* fields trap at zero. Every other
        // field traps at one and stays zero.
        {FGR, 62, 2, MMFR3, 24, 1, ANY},    // nAMAIR2_EL1, nMAIR2_EL1, FEAT_AIE
        {FGW, 62, 2, MMFR3, 24, 1, ANY},
        {FGR, 61, 1, MMFR3, 20, 1, ANY},    // nS2POR_EL1, FEAT_S2POE
        {FGW, 61, 1, MMFR3, 20, 1, ANY},
        {FGR, 59, 2, MMFR3, 16, 1, ANY},    // nPOR_EL1, nPOR_EL0, FEAT_S1POE
        {FGW, 59, 2, MMFR3, 16, 1, ANY},
        {FGR, 57, 2, MMFR3, 8, 1, ANY},     // nPIR_EL1, nPIRE0_EL1, FEAT_S1PIE
        {FGW, 57, 2, MMFR3, 8, 1, ANY},
        {FGR, 56, 1, PFR1, 48, 1, ANY},     // nRCWMASK_EL1, FEAT_THE
        {FGW, 56, 1, PFR1, 48, 1, ANY},
        {FGR, 54, 2, PFR1, 24, 1, ANY},     // nTPIDR2_EL0, nSMPRI_EL1, FEAT_SME
        {FGW, 54, 2, PFR1, 24, 1, ANY},
        {FGR, 52, 2, PFR1, 44, 1, ANY},     // nGCS_EL1, nGCS_EL0, FEAT_GCS
        {FGW, 52, 2, PFR1, 44, 1, ANY},
        {FGR, 50, 1, ISAR1, 60, 3, ANY},    // nACCDATA_EL1, FEAT_LS64_ACCDATA
        {FGW, 50, 1, ISAR1, 60, 3, ANY},
        {FGI, 57, 3, PFR1, 44, 1, ANY},     // nGCSEPP, nGCSSTR_EL1, nGCSPUSHM_EL1, FEAT_GCS
        {FGI, 55, 2, DFR0, 52, 1, ANY},     // nBRBIALL, nBRBINJ, FEAT_BRBE
        {DFGR, 59, 3, DFR0, 52, 1, ANY},    // nBRBDATA, nBRBCTL, nBRBIDR, FEAT_BRBE
        {DFGW, 60, 2, DFR0, 52, 1, ANY},    // nBRBDATA, nBRBCTL
        // The second set, on a core with FEAT_FGT2.
        {FGR2, 3, 12, MMFR4, 44, 1, ANY},   // the n*MASK_EL1 and n*ALIAS_EL1 fields, FEAT_SRMASK
        {FGW2, 3, 12, MMFR4, 44, 1, ANY},
        {FGR2, 2, 1, PFR1, 48, 1, ANY},     // nRCWSMASK_EL1, FEAT_THE
        {FGW2, 2, 1, PFR1, 48, 1, ANY},
        {FGR2, 1, 1, PFR0, 28, 3, ANY},     // nERXGSR_EL1, FEAT_RASv2
        {FGR2, 0, 1, PFR1, 60, 1, ANY},     // nPFAR_EL1, FEAT_PFAR
        {FGW2, 0, 1, PFR1, 60, 1, ANY},
        {FGI2, 1, 1, MMFR4, 0, 1, ANY},     // nDCCIVAPS, FEAT_PoPS
        {DFGR2, 24, 1, DFR2, 20, 1, ANY},   // nPMBMAR_EL1, FEAT_SPE_nVM
        {DFGW2, 24, 1, DFR2, 20, 1, ANY},
        {DFGR2, 23, 1, DFR2, 0, 1, ANY},    // nMDSTEPOP_EL1, FEAT_STEP2
        {DFGW2, 23, 1, DFR2, 0, 1, ANY},
        {DFGW2, 21, 1, DFR0, 8, 9, 14},     // nPMZR_EL0, FEAT_PMUv3p9
        {DFGR2, 20, 1, DFR1, 44, 1, ANY},   // nTRCITECR_EL1, FEAT_ITE
        {DFGW2, 20, 1, DFR1, 44, 1, ANY},
        {DFGR2, 8, 11, DFR1, 32, 1, ANY},   // the nSPM* fields, FEAT_SPMU
        {DFGW2, 8, 9, DFR1, 32, 1, ANY},
        {DFGR2, 6, 2, DFR0, 16, 1, ANY},    // nPMSSCR_EL1, nPMSSDATA, FEAT_PMUv3_SS
        {DFGW2, 7, 1, DFR0, 16, 1, ANY},
        {DFGR2, 5, 1, DFR0, 0, 11, ANY},    // nMDSELR_EL1, FEAT_Debugv8p9
        {DFGW2, 5, 1, DFR0, 0, 11, ANY},
        {DFGR2, 4, 1, DFR0, 8, 9, 14},      // nPMUACR_EL1, FEAT_PMUv3p9
        {DFGW2, 4, 1, DFR0, 8, 9, 14},
        {DFGR2, 2, 2, DFR1, 36, 1, ANY},    // nPMICFILTR_EL0, nPMICNTR_EL0, FEAT_PMUv3_ICNTR
        {DFGW2, 2, 2, DFR1, 36, 1, ANY},
        {DFGR2, 0, 1, DFR1, 48, 1, ANY},    // nPMECR_EL1, FEAT_EBEP
        {DFGW2, 0, 1, DFR1, 48, 1, ANY},
        {DFGR2, 0, 1, DFR0, 16, 1, ANY},    // nPMECR_EL1, FEAT_PMUv3_SS
        {DFGW2, 0, 1, DFR0, 16, 1, ANY},
    };

    // CurrentEL.EL, bits [3:2] (C5.2.2).
    constexpr uint64_t CURRENTEL_EL2 = 2u << 2;
    constexpr uint64_t CURRENTEL_EL3 = 3u << 2;
    // ICC_SRE_ELx.SRE (IHI 0069H.b, 12.2.23 and 12.2.24).
    constexpr uint64_t ICC_SRE_SRE = 1u << 0;
}

extern "C"
{

// `stack_top` is this core's EL2 stack, physical: at EL2 the caller runs on it already.
KICKOS_BOOT_TEXT void kickos_arm64_el2_open(uint64_t stack_top)
{
    using namespace kickos::arm64::el2;

    uint64_t const level = KICKOS_MRS(CurrentEL);
    if (level == CURRENTEL_EL3)
    {
        KICKOS_MSR(SP_EL2, stack_top);
    }
    KICKOS_MSR(VBAR_EL2, reinterpret_cast<uintptr_t>(kickos_arm64_el2_vectors));
    KICKOS_MSR(SCTLR_EL2, SCTLR_EL2_OFF);
    __asm volatile("isb");
    // What the drop's eret enters EL1 in.
    KICKOS_MSR(SPSR_EL2, KICKOS_ARM64_SPSR_EL1H_MASKED);

    uint64_t id[ID_COUNT];
    id[PFR0] = KICKOS_MRS(ID_AA64PFR0_EL1);
    id[PFR1] = KICKOS_MRS(ID_AA64PFR1_EL1);
    id[PFR2] = KICKOS_MRS(ID_AA64PFR2_EL1);
    id[ISAR1] = KICKOS_MRS(ID_AA64ISAR1_EL1);
    id[ISAR2] = KICKOS_MRS(ID_AA64ISAR2_EL1);
    id[MMFR0] = KICKOS_MRS(ID_AA64MMFR0_EL1);
    id[MMFR1] = KICKOS_MRS(ID_AA64MMFR1_EL1);
    id[MMFR3] = KICKOS_MRS(ID_AA64MMFR3_EL1);
    id[MMFR4] = KICKOS_MRS(ID_AA64MMFR4_EL1);
    id[DFR0] = KICKOS_MRS(ID_AA64DFR0_EL1);
    id[DFR1] = KICKOS_MRS(ID_AA64DFR1_EL1);
    id[DFR2] = KICKOS_MRS(ID_AA64DFR2_EL1);

    uint64_t value[REG_COUNT];
    for (unsigned r = 0; r < REG_COUNT; r++)
    {
        value[r] = 0;
    }
    for (Row const& row : ROWS)
    {
        unsigned const field = id_field(id[row.id], row.shift);
        if (field >= row.min and field <= row.max)
        {
            value[row.reg] |= ((1ull << row.count) - 1) << row.bit;
        }
    }
#if defined(KICKOS_ARM64_EL2_TRAP_WITNESS)
    // The witness image alone (user/apps/common/fault): TDZ, so an EL0 DC ZVA traps to EL2.
    value[HCR] |= 1ull << 28;
#endif

    // E2H first: it selects the layout of CPTR_EL2 and CNTHCTL_EL2 below.
    bool const e2h = e2h_of(id[MMFR1]);
    KICKOS_MSR(HCR_EL2, hcr_of(e2h, value[HCR]));
    __asm volatile("isb");
    if (id_field(id[MMFR1], 40) != 0)
    {
        KICKOS_MSR(HCRX_EL2, value[HCRX]);
    }

    KICKOS_MSR(CPTR_EL2, cptr_of(e2h, id_field(id[PFR0], 32) != 0, id_field(id[PFR1], 24) != 0));
    KICKOS_MSR(HSTR_EL2, 0);
    // IMPLEMENTATION DEFINED traps (D24.2.59).
    KICKOS_MSR(HACR_EL2, 0);

    // Without the two enables every EL1 access to the physical counter and timer traps.
    KICKOS_MSR(CNTHCTL_EL2, cnthctl_of(e2h));
    KICKOS_MSR(CNTVOFF_EL2, 0);

    KICKOS_MSR(VTTBR_EL2, 0);
    KICKOS_MSR(VPIDR_EL2, KICKOS_MRS(MIDR_EL1));
    KICKOS_MSR(VMPIDR_EL2, KICKOS_MRS(MPIDR_EL1));

    // MDCR_EL2.HPMN at PMCR_EL0.N: 0 would hand EL1 no counter. PMCR_EL0 is UNDEFINED without
    // PMUv3, and PMUVer 0xF is an IMPLEMENTATION DEFINED unit.
    uint64_t mdcr = value[MDCR];
    unsigned const pmu = id_field(id[DFR0], 8);
    if (pmu != 0 and pmu != 0xF)
    {
        mdcr |= (KICKOS_MRS(PMCR_EL0) >> 11) & 0x1Fu;
    }
    KICKOS_MSR(MDCR_EL2, mdcr);

    // The ICC_* and ICH_* registers are UNDEFINED where the core has no GIC system-register
    // interface (ID_AA64PFR0_EL1.GIC).
    if (id_field(id[PFR0], 24) != 0)
    {
#if KICKOS_ARM64_GIC_VERSION == 3
        KICKOS_MSR(ICC_SRE_EL2, KICKOS_ARM64_ICC_SRE_ON);
        __asm volatile("isb");
        KICKOS_MSR(ICH_HCR_EL2, 0);
#else
        // The kernel drives the memory-mapped CPU interface. ICC_SRE_EL2.SRE is left as found: 1
        // to 0 is UNPREDICTABLE, and 0 to 1 makes ICC_SRE_EL1.SRE UNKNOWN (IHI 0069H.b 12.2.23,
        // 12.2.24). Where it is set, ICC_SRE_EL1.SRE is cleared here; where it is clear,
        // ICC_SRE_EL1.SRE is RAZ/WI and a write of ICH_HCR_EL2 traps (12.4.5).
        if ((KICKOS_MRS(ICC_SRE_EL2) & ICC_SRE_SRE) != 0)
        {
            KICKOS_MSR(ICH_HCR_EL2, 0);
            KICKOS_MSR(ICC_SRE_EL1, 0);
            __asm volatile("isb");
        }
#endif
    }

    unsigned const fgt = id_field(id[MMFR0], 56);
    if (fgt >= 1)
    {
        KICKOS_MSR(HFGRTR_EL2, value[FGR]);
        KICKOS_MSR(HFGWTR_EL2, value[FGW]);
        KICKOS_MSR(HFGITR_EL2, value[FGI]);
        KICKOS_MSR(HDFGRTR_EL2, value[DFGR]);
        KICKOS_MSR(HDFGWTR_EL2, value[DFGW]);
        // HAFGRTR_EL2 exists with FEAT_AMUv1 alone (D24.2.60).
        if (id_field(id[PFR0], 44) != 0)
        {
            KICKOS_MSR(HAFGRTR_EL2, 0);
        }
    }
    if (fgt >= 2)
    {
        KICKOS_MSR(HFGRTR2_EL2, value[FGR2]);
        KICKOS_MSR(HFGWTR2_EL2, value[FGW2]);
        KICKOS_MSR(HFGITR2_EL2, value[FGI2]);
        KICKOS_MSR(HDFGRTR2_EL2, value[DFGR2]);
        KICKOS_MSR(HDFGWTR2_EL2, value[DFGW2]);
    }

    // EL1's reset state (MMU, caches off) until the kernel writes its own. At EL2 with E2H 1 the
    // name SCTLR_EL1 reaches SCTLR_EL2; at EL3 SCTLR_EL12 is UNDEFINED unless EL2 is enabled.
    if (e2h and level == CURRENTEL_EL2)
    {
        KICKOS_MSR(SCTLR_EL12, SCTLR_EL1_V80);
    }
    else
    {
        KICKOS_MSR(SCTLR_EL1, SCTLR_EL1_V80);
    }
    __asm volatile("isb");
}

// A synchronous exception EL2 took from EL1 or EL0 (el2_drop.S): the vector's eret has EL1 take
// it as an instruction with no definition there, so the kernel ends the thread, or itself.
KICKOS_BOOT_TEXT void kickos_arm64_el2_trap(void)
{
    using namespace kickos::arm64::el2;

    bool const e2h = (KICKOS_MRS(HCR_EL2) & HCR_E2H) != 0;
    uint64_t vbar_el1 = 0;
    if (e2h)
    {
        vbar_el1 = KICKOS_MRS(VBAR_EL12);
    }
    else
    {
        vbar_el1 = KICKOS_MRS(VBAR_EL1);
    }
    uint64_t const esr = KICKOS_MRS(ESR_EL2);
    uint64_t const elr = KICKOS_MRS(ELR_EL2);
#if defined(KICKOS_ARM64_EL2_TRAP_WITNESS)
    // The witness image alone: its DC ZVA on x1 (EC 0x18, Rt [9:5]) resumes past the
    // instruction, so the app reads back the registers the frame around this call carried.
    if (((esr >> 26) & 0x3Fu) == 0x18 and ((esr >> 5) & 0x1Fu) == 1)
    {
        KICKOS_MSR(ELR_EL2, elr + 4);
        return;
    }
#endif
    Reflect const to = reflect_of(esr, elr, KICKOS_MRS(SPSR_EL2), vbar_el1);
    if (e2h)
    {
        KICKOS_MSR(ELR_EL12, to.elr_el1);
        KICKOS_MSR(SPSR_EL12, to.spsr_el1);
        KICKOS_MSR(ESR_EL12, to.esr_el1);
    }
    else
    {
        KICKOS_MSR(ELR_EL1, to.elr_el1);
        KICKOS_MSR(SPSR_EL1, to.spsr_el1);
        KICKOS_MSR(ESR_EL1, to.esr_el1);
    }
    KICKOS_MSR(ELR_EL2, to.elr_el2);
    KICKOS_MSR(SPSR_EL2, to.spsr_el2);
}

}
