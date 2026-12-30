// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// mpu_overlap_expressible under each backend's stated rule, over the shapes a spawn and a
// self-grant can build, against what each backend's real encoder has its hardware decide, and
// MpuSet's two set-level answers over it.

#include <kickos/mpuset.h>

#include <kickos/sys/abi.h>

#include "hw.h"

#include <gtest/gtest.h>

#include <algorithm>

int mpu_overlap_rule_armv6m_pmsav7();
int mpu_overlap_rule_armv7m_pmsav7();
int mpu_overlap_rule_armv7m_pmsav8();
int mpu_overlap_rule_armv7m_sysmpu();
int mpu_overlap_rule_rv32imac();
int mpu_overlap_rule_rxv3();
int mpu_overlap_rule_sim();
int mpu_stack_slot_armv7m_pmsav7();
int mpu_stack_slot_armv7m_pmsav8();
int mpu_stack_slot_armv7m_sysmpu();
int mpu_stack_slot_rv32imac();
int mpu_stack_slot_rxv3();
int mpu_stack_slot_sim();

// A region based here gets no descriptor from the encoder below.
constexpr uintptr_t UNSEATED = 0x20004100u;

// Every region seated but one based at UNSEATED.
extern "C" uint32_t arch_mpu_encode(struct arch_mpu_region const* regions, size_t n,
                                    struct arch_mpu_encoded* out)
{
    out->seated = 0;
    for (size_t i = 0; i < n; i++)
    {
        if (regions[i].base != UNSEATED)
        {
            out->seated |= static_cast<uint32_t>(1) << i;
        }
    }
    return out->seated;
}

extern "C" void arch_mpu_encode_stack(uintptr_t base, size_t size, struct arch_mpu_slot* out)
{
    out->base = base;
    out->size = size;
}

extern "C" bool arch_mpu_region_encodable(uintptr_t base, size_t size)
{
    return base != UNSEATED and size != 0;
}

namespace
{
    using kickos::mpu_overlap_expressible;

    constexpr uint32_t RW = ARCH_MPU_R | ARCH_MPU_W;
    constexpr uint32_t RO = ARCH_MPU_R;
    constexpr uintptr_t BLOCK = 0x20004000u;
    constexpr size_t SIZE = 0x800u;

    arch_mpu_region region(uintptr_t base, size_t size, uint32_t attr)
    {
        arch_mpu_region r = {};
        r.base = base;
        r.size = size;
        r.attr = attr;
        return r;
    }

    struct Backend
    {
        char const* name;
        int (*rule)();
        int want;
    };

    Backend const BACKENDS[] = {
        {"armv6m PMSAv7", mpu_overlap_rule_armv6m_pmsav7, ARCH_MPU_OVERLAP_HIGHER},
        {"armv7m PMSAv7", mpu_overlap_rule_armv7m_pmsav7, ARCH_MPU_OVERLAP_HIGHER},
        {"armv7m PMSAv8", mpu_overlap_rule_armv7m_pmsav8, ARCH_MPU_OVERLAP_FAULTS},
        {"armv7m SYSMPU", mpu_overlap_rule_armv7m_sysmpu, ARCH_MPU_OVERLAP_UNION},
        {"rv32imac PMP", mpu_overlap_rule_rv32imac, ARCH_MPU_OVERLAP_LOWER},
        {"rxv3 MPU", mpu_overlap_rule_rxv3, ARCH_MPU_OVERLAP_UNION},
        {"sim mprotect", mpu_overlap_rule_sim, ARCH_MPU_OVERLAP_HIGHER},
    };

    TEST(MpuOverlap, EachBackendStatesItsHardwareRule)
    {
        for (Backend const& b : BACKENDS)
        {
            EXPECT_EQ(b.rule(), b.want) << b.name;
        }
    }

    // The shapes a task create orders as data, then windows, so the first named is the lower.
    TEST(MpuOverlap, SpawnShapesOnEachBackend)
    {
        arch_mpu_region const data = region(BLOCK, SIZE, RW);
        arch_mpu_region const stack = region(BLOCK, SIZE, RW);
        arch_mpu_region const window_ro = region(BLOCK, SIZE, RO);
        arch_mpu_region const window_rw = region(BLOCK, SIZE, RW);
        for (Backend const& b : BACKENDS)
        {
            int const r = b.rule();
            bool const faults = (r == ARCH_MPU_OVERLAP_FAULTS);
            // Equal rights decide the same everywhere but where any overlap faults.
            EXPECT_EQ(mpu_overlap_expressible(r, data, stack), not faults) << b.name;
            EXPECT_EQ(mpu_overlap_expressible(r, window_rw, stack), not faults) << b.name;
            // A read-only window over the data: only a higher-numbered window decides it.
            EXPECT_EQ(mpu_overlap_expressible(r, data, window_ro), r == ARCH_MPU_OVERLAP_HIGHER)
                << b.name;
            // A read-only window under the stack: only a lower-numbered window decides it.
            EXPECT_EQ(mpu_overlap_expressible(r, window_ro, stack), r == ARCH_MPU_OVERLAP_LOWER)
                << b.name;
        }
    }

    TEST(MpuOverlap, DisjointAndAdjacentRegionsAreExpressibleEverywhere)
    {
        arch_mpu_region const below = region(BLOCK, SIZE, RW);
        arch_mpu_region const flush = region(BLOCK + SIZE, SIZE, RO);
        arch_mpu_region const apart = region(BLOCK + 4u * SIZE, SIZE, ARCH_MPU_R | ARCH_MPU_X);
        for (int r = ARCH_MPU_OVERLAP_FAULTS; r <= ARCH_MPU_OVERLAP_UNION; r++)
        {
            EXPECT_TRUE(mpu_overlap_expressible(r, below, flush)) << r;
            EXPECT_TRUE(mpu_overlap_expressible(r, flush, below)) << r;
            EXPECT_TRUE(mpu_overlap_expressible(r, below, apart)) << r;
            EXPECT_TRUE(mpu_overlap_expressible(r, region(BLOCK, 0, RO), below)) << r;
        }
    }

    TEST(MpuOverlap, OneSharedByteIsAnOverlap)
    {
        arch_mpu_region const low = region(BLOCK, SIZE, RW);
        arch_mpu_region const high = region(BLOCK + SIZE - 1u, SIZE, RW);
        EXPECT_FALSE(mpu_overlap_expressible(ARCH_MPU_OVERLAP_FAULTS, low, high));
        EXPECT_FALSE(mpu_overlap_expressible(ARCH_MPU_OVERLAP_FAULTS, high, low));
    }

    TEST(MpuOverlap, TheTopOfTheAddressSpaceDoesNotWrap)
    {
        uintptr_t const top = ~static_cast<uintptr_t>(0) - (SIZE - 1u);
        arch_mpu_region const last = region(top, SIZE, RW);
        arch_mpu_region const low = region(BLOCK, SIZE, RW);
        EXPECT_TRUE(mpu_overlap_expressible(ARCH_MPU_OVERLAP_FAULTS, low, last));
        EXPECT_FALSE(mpu_overlap_expressible(ARCH_MPU_OVERLAP_FAULTS, last, last));
    }

    TEST(MpuOverlap, AnUnknownRuleRefusesEveryOverlap)
    {
        arch_mpu_region const r = region(BLOCK, SIZE, RW);
        EXPECT_FALSE(mpu_overlap_expressible(ARCH_MPU_OVERLAP_UNION + 1, r, r));
    }

    // One task's set holds one memory type per byte, under every rule.
    TEST(MpuOverlap, TwoMemoryTypesNeverShareAByte)
    {
        arch_mpu_region const cached = region(BLOCK, SIZE, RW);
        arch_mpu_region const uncached = region(BLOCK, SIZE, RW | ARCH_MPU_NOCACHE);
        arch_mpu_region const device = region(BLOCK, SIZE, RW | ARCH_MPU_DEV);
        for (int r = ARCH_MPU_OVERLAP_FAULTS; r <= ARCH_MPU_OVERLAP_UNION; r++)
        {
            EXPECT_FALSE(mpu_overlap_expressible(r, cached, uncached)) << r;
            EXPECT_FALSE(mpu_overlap_expressible(r, uncached, cached)) << r;
            EXPECT_FALSE(mpu_overlap_expressible(r, cached, device)) << r;
        }
    }

    // An ARMv6-M MPU names no region under 256 bytes: a smaller window is eighths of one.
    TEST(MpuOverlap, AWindowUnderTheSmallestRegionReachesItsOwnBytesAlone)
    {
        constexpr uintptr_t REGS = 0xD0000000u;
        constexpr uintptr_t PAST = 0x200u;
        for (uintptr_t base : {REGS, REGS + 0x20u, REGS + 0xC0u})
        {
            arch_mpu_region const window = region(base, 0x40u, RW | ARCH_MPU_DEV);
            for (uintptr_t at = REGS - PAST; at < REGS + PAST; at += 4u)
            {
                uint32_t seated = 0;
                HwAccess const got = hw_armv6m_pmsav7(&window, 1u, at, &seated);
                bool const inside = at >= base and at < base + 0x40u;
                EXPECT_EQ(seated, 1u);
                EXPECT_EQ(got.read, inside) << std::hex << at;
                EXPECT_EQ(got.write, inside) << std::hex << at;
            }
        }
        for (uintptr_t base : {REGS + 0x10u, REGS + 0xE0u})
        {
            arch_mpu_region const window = region(base, 0x40u, RW | ARCH_MPU_DEV);
            uint32_t seated = 1;
            (void)hw_armv6m_pmsav7(&window, 1u, base, &seated);
            EXPECT_EQ(seated, 0u) << std::hex << base;
        }
    }

    struct HwBackend
    {
        char const* name;
        int (*rule)();
        HwRun run;
        int (*stack_slot)();
    };

    HwBackend const HW[] = {
        {"armv7m PMSAv7", mpu_overlap_rule_armv7m_pmsav7, hw_armv7m_pmsav7,
         mpu_stack_slot_armv7m_pmsav7},
        {"armv7m PMSAv8", mpu_overlap_rule_armv7m_pmsav8, hw_armv7m_pmsav8,
         mpu_stack_slot_armv7m_pmsav8},
        {"armv7m SYSMPU", mpu_overlap_rule_armv7m_sysmpu, hw_armv7m_sysmpu,
         mpu_stack_slot_armv7m_sysmpu},
        {"rv32imac PMP", mpu_overlap_rule_rv32imac, hw_rv32imac,
         mpu_stack_slot_rv32imac},
        {"rxv3 MPU", mpu_overlap_rule_rxv3, hw_rxv3,
         mpu_stack_slot_rxv3},
        {"sim mprotect", mpu_overlap_rule_sim, hw_sim,
         mpu_stack_slot_sim},
    };

    // The attributes a thread's region carries.
    constexpr uint32_t ATTRS[] = {
        RO,
        RW,
        ARCH_MPU_R | ARCH_MPU_X,
        RO | ARCH_MPU_NOCACHE,
        RW | ARCH_MPU_NOCACHE,
        RW | ARCH_MPU_DEV,
    };

    // Lower slot first. The last pair's lower region is one no encoder here can name.
    struct Shape
    {
        uintptr_t base[2];
        size_t size[2];
    };
    constexpr Shape SHAPES[] = {
        {{BLOCK, BLOCK}, {SIZE, SIZE}},
        {{BLOCK, BLOCK + SIZE / 2u}, {SIZE, SIZE / 4u}},
        {{BLOCK + SIZE / 4u, BLOCK}, {SIZE / 4u, SIZE}},
        {{BLOCK + 0x40u, BLOCK}, {0x60u, SIZE}},
    };

    // Each backend's real encoder, the image decoded as its hardware reads it, over every
    // attribute pair the predicate admits: each shared byte is granted exactly what the kernel's
    // checks grant it, readable through any region granting R and writable only where every
    // region grants W.
    TEST(MpuOverlap, EachEncoderDecidesAnAdmittedOverlapAsTheKernel)
    {
        for (HwBackend const& b : HW)
        {
            int const rule = b.rule();
            uint32_t admitted = 0;
            uint32_t unseated = 0;
            for (Shape const& shape : SHAPES)
            {
                for (uint32_t lo : ATTRS)
                {
                    for (uint32_t hi : ATTRS)
                    {
                        arch_mpu_region const set[2] = {
                            region(shape.base[0], shape.size[0], lo),
                            region(shape.base[1], shape.size[1], hi)};
                        uintptr_t const first = std::max(shape.base[0], shape.base[1]);
                        uintptr_t const last = std::min(shape.base[0] + shape.size[0],
                                                        shape.base[1] + shape.size[1]) - 1u;
                        uint32_t seated = 0;
                        (void)b.run(set, 2, first, &seated, nullptr);
                        if (not mpu_overlap_expressible(rule, set[0], (seated & 1u) != 0, set[1],
                                                        (seated & 2u) != 0))
                        {
                            continue;
                        }
                        admitted++;
                        if (seated != 3u)
                        {
                            unseated++;
                        }
                        bool const read = ((lo | hi) & ARCH_MPU_R) != 0;
                        bool const write = (lo & hi & ARCH_MPU_W) != 0;
                        for (uintptr_t const at : {first, (first + last) / 2u, last})
                        {
                            HwAccess const got = b.run(set, 2, at, &seated, nullptr);
                            EXPECT_EQ(got.read, read)
                                << b.name << " lower " << lo << " higher " << hi << " at 0x"
                                << std::hex << at;
                            EXPECT_EQ(got.write, write)
                                << b.name << " lower " << lo << " higher " << hi << " at 0x"
                                << std::hex << at;
                        }
                    }
                }
            }
            EXPECT_NE(unseated, 0u) << b.name << ": no admitted pair had an unseated region";
            if (rule != ARCH_MPU_OVERLAP_FAULTS)
            {
                EXPECT_GT(admitted, unseated) << b.name << ": no seated pair was admitted";
            }
        }
    }

    // The stack in each unit's own slot, under a region of its task over all or a part of it: where
    // the predicate admits the pair, each byte of the stack is granted what the kernel's checks grant.
    TEST(MpuOverlap, EachEncoderDecidesAStackUnderATaskRegionAsTheKernel)
    {
        arch_mpu_region const stack = region(BLOCK, SIZE, RW);
        arch_mpu_region const elsewhere = region(BLOCK + 8u * SIZE, SIZE, RW);
        arch_mpu_region const overs[] = {
            region(BLOCK, SIZE, RO), region(BLOCK, SIZE, RW),
            region(BLOCK + SIZE / 2u, SIZE / 4u, RO), region(BLOCK + SIZE / 2u, SIZE / 4u, RW),
            region(BLOCK, 2u * SIZE, RO)};
        for (HwBackend const& b : HW)
        {
            int const rule = b.rule();
            // Whatever part of the stack a region of the task covers, that region decides it, where
            // one of the two does.
            if (rule == ARCH_MPU_OVERLAP_HIGHER)
            {
                EXPECT_EQ(b.stack_slot(), 0) << b.name;
            }
            if (rule == ARCH_MPU_OVERLAP_LOWER)
            {
                EXPECT_EQ(b.stack_slot(), 7) << b.name;
            }
            uint32_t seated = 0;
            HwAccess const alone = b.run(nullptr, 0, BLOCK, &seated, &stack);
            EXPECT_TRUE(alone.read and alone.write) << b.name;
            for (arch_mpu_region const& over : overs)
            {
                bool admitted = mpu_overlap_expressible(rule, over, stack);
                if (b.stack_slot() == 0)
                {
                    admitted = mpu_overlap_expressible(rule, stack, over);
                }
                bool const one_decides
                    = rule == ARCH_MPU_OVERLAP_HIGHER or rule == ARCH_MPU_OVERLAP_LOWER;
                bool const same = rule == ARCH_MPU_OVERLAP_UNION and over.attr == RW;
                EXPECT_EQ(admitted, one_decides or same) << b.name << " attr " << over.attr;
                if (not admitted)
                {
                    continue;
                }
                arch_mpu_region const set[2] = {elsewhere, over};
                for (uintptr_t at = BLOCK; at < BLOCK + SIZE; at += SIZE / 8u)
                {
                    bool const covered = at >= over.base and at - over.base < over.size;
                    HwAccess const got = b.run(set, 2, at, &seated, &stack);
                    EXPECT_TRUE(got.read) << b.name << " at 0x" << std::hex << at;
                    EXPECT_EQ(got.write, not covered or over.attr == RW)
                        << b.name << " attr " << over.attr << " at 0x" << std::hex << at;
                }
            }
        }
    }

    // The RV32 code window is a TOR pair that ends where the code ends, not on a power of two:
    // its first and last words are read and fetched, the word before it (the kernel's text) and
    // the word past it are neither, and nothing in it is writable.
    TEST(MpuOverlap, ThePmpCodeWindowIsATorPairEndingWhereTheCodeEnds)
    {
        constexpr uintptr_t KERNEL_END = 0x80030000u;
        constexpr uintptr_t CODE_END = KERNEL_END + 0x5A5Cu;
        arch_mpu_region const data = region(BLOCK, SIZE, RW);
        for (arch_mpu_region const* set : {static_cast<arch_mpu_region const*>(nullptr), &data})
        {
            size_t n = 0;
            if (set != nullptr)
            {
                n = 1;
            }
            bool exec = false;
            HwAccess got = hw_rv32imac_code_window(set, n, KERNEL_END, CODE_END, KERNEL_END, &exec);
            EXPECT_TRUE(got.read);
            EXPECT_FALSE(got.write);
            EXPECT_TRUE(exec);
            got = hw_rv32imac_code_window(set, n, KERNEL_END, CODE_END, CODE_END - 4u, &exec);
            EXPECT_TRUE(got.read);
            EXPECT_TRUE(exec);
            got = hw_rv32imac_code_window(set, n, KERNEL_END, CODE_END, CODE_END, &exec);
            EXPECT_FALSE(got.read);
            EXPECT_FALSE(exec);
            got = hw_rv32imac_code_window(set, n, KERNEL_END, CODE_END, KERNEL_END - 4u, &exec);
            EXPECT_FALSE(got.read);
            EXPECT_FALSE(exec);
            // The next power of two above the code is not granted.
            got = hw_rv32imac_code_window(set, n, KERNEL_END, CODE_END, KERNEL_END + 0x8000u,
                                          &exec);
            EXPECT_FALSE(got.read);
        }
        // A thread's own region wins over the window and keeps its rights.
        bool exec = true;
        HwAccess const got
            = hw_rv32imac_code_window(&data, 1, KERNEL_END, CODE_END, BLOCK, &exec);
        EXPECT_TRUE(got.write);
        EXPECT_FALSE(exec);
    }

    // A region with no descriptor decides nothing in the hardware.
    TEST(MpuOverlap, AnUnseatedRegionDecidesNothing)
    {
        arch_mpu_region const data = region(BLOCK, SIZE, RW);
        arch_mpu_region const window_ro = region(BLOCK, SIZE, RO);
        for (int r = ARCH_MPU_OVERLAP_FAULTS; r <= ARCH_MPU_OVERLAP_UNION; r++)
        {
            EXPECT_FALSE(mpu_overlap_expressible(r, data, true, window_ro, false)) << r;
            EXPECT_TRUE(mpu_overlap_expressible(r, window_ro, true, data, false)) << r;
            EXPECT_TRUE(mpu_overlap_expressible(r, data, false, data, true)) << r;
            EXPECT_FALSE(mpu_overlap_expressible(r, data, false, data, false)) << r;
        }
    }

    // On a union MPU that is exactly equal W bits.
    TEST(MpuOverlap, AUnionMpuAdmitsExactlyEqualWriteRights)
    {
        for (uint32_t lo = 0; lo < 8u; lo++)
        {
            for (uint32_t hi = 0; hi < 8u; hi++)
            {
                EXPECT_EQ(mpu_overlap_expressible(ARCH_MPU_OVERLAP_UNION, region(BLOCK, SIZE, lo),
                                                  region(BLOCK, SIZE, hi)),
                          ((lo ^ hi) & ARCH_MPU_W) == 0)
                    << "lower " << lo << " higher " << hi;
            }
        }
    }

    // This build's own rule, which the set answers by.
    TEST(MpuOverlap, TheSetAnswersEveryPairInSlotOrder)
    {
        ASSERT_EQ(ARCH_MPU_OVERLAP, ARCH_MPU_OVERLAP_HIGHER);
        kickos::MpuSet s;
        s.clear();
        ASSERT_TRUE(s.add(BLOCK, SIZE, RW));
        ASSERT_TRUE(s.add(BLOCK + 4u * SIZE, SIZE, RO));
        EXPECT_TRUE(s.overlaps_expressible());
        // A read-only window above the data decides it as the kernel does.
        ASSERT_TRUE(s.add(BLOCK, SIZE, RO));
        EXPECT_TRUE(s.overlaps_expressible());
        // A writable region above the read-only one does not.
        ASSERT_TRUE(s.add(BLOCK + 4u * SIZE, SIZE / 2u, RW));
        EXPECT_FALSE(s.overlaps_expressible());
    }

    // The set asks the image which regions it seated: a read-only region with no descriptor over
    // writable data leaves the data's descriptor deciding the shared bytes writable.
    TEST(MpuOverlap, TheSetJudgesTheDescriptorsItSeated)
    {
        kickos::MpuSet s;
        s.clear();
        ASSERT_TRUE(s.add(BLOCK, SIZE, RW));
        ASSERT_TRUE(s.add(UNSEATED, SIZE / 4u, RO));
        EXPECT_FALSE(s.overlaps_expressible());
        // Retyped in place, the region is one the add that follows seats or refuses.
        EXPECT_TRUE(s.retyping_expressible(UNSEATED, SIZE / 4u, RW));
    }

    TEST(MpuOverlap, ARetypeIsAskedAtTheSlotItWouldTake)
    {
        kickos::MpuSet s;
        s.clear();
        ASSERT_TRUE(s.add(BLOCK, SIZE, RW));
        ASSERT_TRUE(s.add(BLOCK, SIZE / 2u, RO));
        ASSERT_TRUE(s.overlaps_expressible());
        // Appended above the read-only region, a writable superset would decide it writable.
        EXPECT_FALSE(s.retyping_expressible(BLOCK, 2u * SIZE, RW));
        // Retyped in place, a region is never a second region over itself.
        EXPECT_TRUE(s.retyping_expressible(BLOCK, SIZE / 2u, RW));
        EXPECT_TRUE(s.retyping_expressible(BLOCK, SIZE, RO));
        // Retyped in place BELOW a writable region over it, a read-only one would be decided
        // writable by the region above.
        kickos::MpuSet t;
        t.clear();
        ASSERT_TRUE(t.add(BLOCK, SIZE, RW));
        ASSERT_TRUE(t.add(BLOCK, SIZE / 2u, RW));
        EXPECT_FALSE(t.retyping_expressible(BLOCK, SIZE, RO));
        EXPECT_TRUE(t.retyping_expressible(BLOCK, SIZE / 2u, RO));
    }

    // A stack its task's own region covers is encoded with no size, which must seat nothing.
    TEST(MpuOverlap, AStackOfNoSizeSeatsNoDescriptorOnEachBackend)
    {
        struct Encoder
        {
            char const* name;
            HwStackSeated seated;
        };
        Encoder const encoders[] = {{"armv6m PMSAv7", hw_armv6m_pmsav7_stack_seated},
                                    {"armv7m PMSAv7", hw_armv7m_pmsav7_stack_seated},
                                    {"armv7m PMSAv8", hw_armv7m_pmsav8_stack_seated},
                                    {"armv7m SYSMPU", hw_armv7m_sysmpu_stack_seated},
                                    {"rv32imac PMP", hw_rv32imac_stack_seated},
                                    {"rxv3 MPU", hw_rxv3_stack_seated}};
        for (Encoder const& e : encoders)
        {
            EXPECT_TRUE(e.seated(BLOCK, SIZE)) << e.name;
            EXPECT_FALSE(e.seated(BLOCK, 0)) << e.name;
            EXPECT_FALSE(e.seated(0, 0)) << e.name;
        }
    }

    // A later grant of the same block changes what the task reaches, not what its create named.
    TEST(MpuOverlap, ARetypeLeavesTheFlagsOfTheWindow)
    {
        constexpr uint8_t PLACE = 2;
        kickos::MpuSet s;
        s.clear();
        ASSERT_TRUE(s.add(BLOCK + 4u * SIZE, SIZE, RW));
        ASSERT_TRUE(s.add_window(BLOCK, SIZE, RO, PLACE, KOS_WINDOW_RO));
        ASSERT_TRUE(s.add_enforced_retyping(BLOCK, SIZE, RW));
        uint8_t flags = 0;
        arch_mpu_region const* const r = s.window(PLACE, &flags);
        ASSERT_NE(r, nullptr);
        EXPECT_EQ(r->base, BLOCK);
        EXPECT_EQ(r->attr, RW);
        EXPECT_EQ(flags, KOS_WINDOW_RO);
        EXPECT_EQ(s.end() - s.begin(), 2);
    }

    // A stack takes a descriptor of its own unless one seated region of its task reads and writes all
    // of it.
    TEST(MpuOverlap, AStackInsideABlockOfItsTaskTakesNoDescriptor)
    {
        kickos::MpuSet s;
        s.clear();
        ASSERT_TRUE(s.add(BLOCK, SIZE, RW));
        ASSERT_TRUE(s.add(BLOCK + 2u * SIZE, SIZE, RO));
        ASSERT_TRUE(s.add(BLOCK + 4u * SIZE, SIZE, RW | ARCH_MPU_NOCACHE));
        ASSERT_TRUE(s.add(UNSEATED, SIZE, RW));
        struct Stack
        {
            uintptr_t base;
            size_t size;
            bool own;
        };
        Stack const stacks[] = {{BLOCK, SIZE, false},
                                {BLOCK + SIZE / 2u, SIZE / 2u, false},
                                {BLOCK + SIZE - SIZE / 4u, SIZE / 2u, true},
                                {BLOCK + 2u * SIZE, SIZE / 2u, true},
                                {BLOCK + 4u * SIZE, SIZE / 2u, true},
                                {BLOCK + SIZE, 0x80u, true}}; // in the region with no descriptor
        for (Stack const& k : stacks)
        {
            arch_mpu_slot slot = {};
            s.encode_stack(k.base, k.size, &slot);
            EXPECT_EQ(arch_mpu_slot_seated(&slot), k.own) << std::hex << k.base;
        }
        // Another type under a stack is refused, by any rule.
        EXPECT_FALSE(s.admits_stack(BLOCK + 4u * SIZE, SIZE / 2u));
        EXPECT_TRUE(s.admits_stack(BLOCK, SIZE / 2u));
        EXPECT_TRUE(s.admits_stack(BLOCK + 6u * SIZE, SIZE / 2u));
        EXPECT_TRUE(s.admits_stack_beside(BLOCK + 6u * SIZE, SIZE / 2u,
                                          region(BLOCK + 6u * SIZE, SIZE, RW)));
        EXPECT_FALSE(s.admits_stack_beside(BLOCK + 6u * SIZE, SIZE / 2u,
                                           region(BLOCK + 6u * SIZE, SIZE, RW | ARCH_MPU_NOCACHE)));
    }

    // A read-only window over the writable block is a set of its own, but no thread can run on it.
    TEST(MpuOverlap, AStackUnderAReadOnlyWindowIsRefusedThoughABlockCoversIt)
    {
        kickos::MpuSet s;
        s.clear();
        ASSERT_TRUE(s.add(BLOCK, SIZE, RW));
        ASSERT_TRUE(s.add(BLOCK + SIZE / 2u, SIZE / 4u, RO));
        ASSERT_TRUE(s.overlaps_expressible());
        EXPECT_FALSE(s.admits_stack(BLOCK + SIZE / 2u, SIZE / 4u));
        EXPECT_FALSE(s.admits_stack(BLOCK, SIZE));
        EXPECT_FALSE(s.admits_stack(BLOCK + SIZE / 4u, SIZE / 2u));
        EXPECT_TRUE(s.admits_stack(BLOCK, SIZE / 2u));
        EXPECT_TRUE(s.admits_stack(BLOCK + SIZE - SIZE / 4u, SIZE / 4u));
    }
}
