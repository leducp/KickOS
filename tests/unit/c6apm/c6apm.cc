// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP32-C6 partition gate's rows, programmed into a fake HP_APM, LP_APM and LP_APM0 register
// file that starts at the TRM's reset values (Reg 16.1-16.5, 16.25-16.29, 16.41-16.45), and read
// back.

#include "arch/riscv/chip/esp32c6/apm_record.h"
#include "arch/riscv/chip/esp32c6/apm_rows.h"
#include "arch/riscv/chip/esp32c6/regs/pmu.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace
{
    namespace apm = kickos::esp32c6::apm;
    namespace reg = kickos::esp32c6::reg::apm;
    namespace mmap = kickos::esp32c6::mmap;
    namespace pmu = kickos::esp32c6::reg::pmu;

    constexpr uint8_t RW = KICKOS_GATE_R | KICKOS_GATE_W;
    constexpr uint8_t RWX = KICKOS_GATE_R | KICKOS_GATE_W | KICKOS_GATE_X;

    // Emitted by `kickos_compose gate` for esp32c6-wroom-amp2-n0 with no composition.
    kickos_gate_row const NO_COMPOSITION[] = {
        {0x40878000ull, 0x8000ull, 0, 0, 1, RW, 0},
        {0x4083C000ull, 0x3C000ull, 0, 0, 1, RWX, 0},
        {0x600B0170ull, 0x18ull, 1, 0, 1, RW, 0},
        {0x600B0C00ull, 0x400ull, 1, 0, 1, RW, 0},
        {0x70000000ull, 0x400ull, 1, 0, 1, RWX, 0},
    };

    // Emitted for the ampping partition (user/apps/common/ampping/systems/esp32c6-wroom/amp2),
    // node 0 granted /dev/timg0 and node 1 /dev/timg1: <build>/kickos_compose/ampping_system/gate.c.
    kickos_gate_row const AMPPING[] = {
        {0x60008000ull, 0x1000ull, 0, 0, 0, RW, 0},
        {0x40878000ull, 0x8000ull, 0, 0, 1, RW, 0},
        {0x60009000ull, 0x1000ull, 0, 0, 1, RW, 0},
        {0x4083C000ull, 0x3C000ull, 0, 0, 1, RWX, 0},
        {0x600B0170ull, 0x18ull, 1, 0, 1, RW, 0},
        {0x600B0C00ull, 0x400ull, 1, 0, 1, RW, 0},
        {0x70000000ull, 0x400ull, 1, 0, 1, RWX, 0},
    };

    // The ampping rows when REE0 was opened over every HP range the kernel and node 1 did not hold.
    kickos_gate_row const AMPPING_OPEN[] = {
        {0x60000000ull, 0x6000ull, 0, 0, 0, RW, 0},
        {0x60007000ull, 0x2000ull, 0, 0, 0, RW, 0},
        {0x6000A000ull, 0x6000ull, 0, 0, 0, RW, 0},
        {0x60011000ull, 0x7F000ull, 0, 0, 0, RW, 0},
        {0x60091000ull, 0x5000ull, 0, 0, 0, RW, 0},
        {0x60097000ull, 0x1000ull, 0, 0, 0, RW, 0},
        {0x6009A000ull, 0x16000ull, 0, 0, 0, RW, 0},
        {0x40878000ull, 0x8000ull, 0, 0, 1, RW, 0},
        {0x60009000ull, 0x1000ull, 0, 0, 1, RW, 0},
        {0x4083C000ull, 0x3C000ull, 0, 0, 1, RWX, 0},
        {0x600B0170ull, 0x18ull, 1, 0, 1, RW, 0},
        {0x600B0C00ull, 0x400ull, 1, 0, 1, RW, 0},
        {0x70000000ull, 0x400ull, 1, 0, 1, RWX, 0},
    };

    struct Window
    {
        uint32_t base;
        uint32_t size;
    };

    // What node 0's composition grants: ampping's /dev/timg0 (platform/esp32c6/chip.yaml).
    Window const AMPPING_NODE0[] = {{0x60008000u, 0x1000u}};

    template <size_t N>
    constexpr uint16_t count_of(kickos_gate_row const (&)[N])
    {
        return static_cast<uint16_t>(N);
    }

    // Each controller's block as the TRM describes it: its base, regions, the bits FILTER_EN
    // and FUNC_CTRL implement, and where DATE sits (Reg 16.1-16.5 and 16.24, 16.25-16.29 and
    // 16.40, 16.41-16.45 and 16.52).
    struct Apm
    {
        uintptr_t base;
        uint32_t regions;
        uint32_t filter;
        uint32_t paths;
        uintptr_t date;
    };
    Apm const APMS[] = {
        {0x60099000u, 16u, 0xFFFFu, 0xFu, 0x7FCu},
        {0x600B3800u, 4u, 0xFu, 0x3u, 0xFCu},
        {0x60099800u, 4u, 0xFu, 0x1u, 0x7FCu},
    };
    constexpr uint32_t DATE = 0x2205240u; // Reg 16.24, 16.40, 16.52

    // A register file that keeps only the bits each register implements: an address's low two
    // bits are 0 (16.3.2.2), ATTR is bits 10:0 less 3 and 7 (Reg 16.4, 16.28, 16.44), a mode is
    // bits 1:0 (Reg 16.53, 16.56) and the bypass bit 0 (Reg 16.58). FILTER_EN starts at
    // `filter`, the reset value unless a test stales it, and a write to `stuck` is dropped.
    struct FakeBus
    {
        std::map<uintptr_t, uint32_t> regs;
        uint32_t filter = 0x1u;
        uintptr_t stuck = 0u;

        static uint32_t writable(uintptr_t a)
        {
            if (a == 0x60098000u or a == 0x600B3400u)
            {
                return 0x3u;
            }
            if (a == 0x600B3490u)
            {
                return 0x1u;
            }
            for (Apm const& b : APMS)
            {
                if (a == b.base)
                {
                    return b.filter;
                }
                if (a == b.base + 0xC4u)
                {
                    return b.paths;
                }
                for (uint32_t n = 0; n < b.regions; n++)
                {
                    if (a == b.base + 0x04u + 0x0Cu * n or a == b.base + 0x08u + 0x0Cu * n)
                    {
                        return ~3u;
                    }
                    if (a == b.base + 0x0Cu + 0x0Cu * n)
                    {
                        return 0x777u;
                    }
                }
            }
            return 0xFFFFFFFFu;
        }

        uint32_t read(uintptr_t a) const
        {
            auto const it = regs.find(a);
            if (it != regs.end())
            {
                return it->second;
            }
            for (Apm const& b : APMS)
            {
                if (a == b.base)
                {
                    return filter;
                }
                if (a == b.base + 0x08u)
                {
                    return 0xFFFFFFFFu;
                }
                if (a == b.base + b.date)
                {
                    return DATE;
                }
            }
            return 0u;
        }
    };

    FakeBus* g_bus = nullptr;

    void fake_write(uintptr_t a, uint32_t v)
    {
        if (a != g_bus->stuck)
        {
            g_bus->regs[a] = v & FakeBus::writable(a);
        }
    }

    uint32_t fake_read(uintptr_t a)
    {
        return g_bus->read(a);
    }

    struct Programmed
    {
        uint32_t gate;
        uint32_t n;
        uint32_t start;
        uint32_t end;
        uint32_t attr;
    };

    // Every enabled region past the catch-all, as the bus holds it.
    std::vector<Programmed> regions_of(FakeBus const& bus)
    {
        std::vector<Programmed> out;
        for (uint32_t g = 0; g < apm::GATES; g++)
        {
            uintptr_t const base = apm::CONTROLLER[g].base;
            uint32_t const filter = bus.read(reg::filter_en(base));
            for (uint32_t n = 1u; n < apm::CONTROLLER[g].regions; n++)
            {
                if ((filter & reg::region_en(n)) != 0u)
                {
                    out.push_back({g, n, bus.read(reg::region_start(base, n)), bus.read(reg::region_end(base, n)),
                                   bus.read(reg::region_attr_of(base, n))});
                }
            }
        }
        return out;
    }

    FakeBus programmed(kickos_gate_row const* rows, uint16_t count, uint32_t const* modes, uint32_t filter = 0x1u)
    {
        apm::Image image;
        EXPECT_EQ(apm::image_of(rows, count, modes, apm::NODE_MODES, image), apm::Refusal::NONE);
        FakeBus bus;
        bus.filter = filter;
        g_bus = &bus;
        EXPECT_EQ(apm::program(image, fake_write, fake_read), 0u);
        g_bus = nullptr;
        return bus;
    }

    struct Block
    {
        char const* name;
        uint32_t base;
        uint32_t size;
    };

    // Kept from REE0: the kernel-owned HP blocks of platform/esp32c6/chip.yaml and HP SRAM.
    Block const KERNEL_BLOCKS[] = {
        {"INTMTX", mmap::INTMTX_BASE, mmap::INTMTX_SIZE},
        {"IO_MUX", mmap::IO_MUX_BASE, mmap::IO_MUX_SIZE},
        {"GPIO_MATRIX", mmap::GPIO_MATRIX_BASE, mmap::GPIO_MATRIX_SIZE},
        {"PCR", mmap::PCR_BASE, mmap::PCR_SIZE},
        {"HP_TEE", mmap::HP_TEE_BASE, mmap::HP_TEE_SIZE},
        {"HP_APM", mmap::HP_APM_BASE, mmap::HP_APM_SIZE},
        {"LP_APM0", mmap::LP_APM0_BASE, mmap::LP_APM0_SIZE},
        {"INTPRI", mmap::INTPRI_BASE, mmap::INTPRI_SIZE},
        {"HP SRAM", mmap::HP_SRAM_BASE, 0x80000u},
    };

    constexpr uint32_t REE0_BITS = reg::ATTR_MODE_MASK << reg::attr_shift(reg::MODE_REE0);
    constexpr uint32_t REE1_BITS = reg::ATTR_MODE_MASK << reg::attr_shift(reg::MODE_REE1);
    constexpr uint32_t REE2_BITS = reg::ATTR_MODE_MASK << reg::attr_shift(reg::MODE_REE2);

    // What the C6 partition must hold, one line per breach.
    std::vector<std::string> breaches(FakeBus const& bus, kickos_gate_row const* rows, uint16_t count,
                                      Window const* granted, size_t granted_count)
    {
        std::vector<std::string> out;
        std::vector<Programmed> const regions = regions_of(bus);
        uint32_t want_filter[apm::GATES];
        uint32_t seen[apm::GATES];
        for (uint32_t g = 0; g < apm::GATES; g++)
        {
            want_filter[g] = 0x1u;
            seen[g] = 0u;
        }
        bool vector_row = false;
        for (uint16_t i = 0; i < count; i++)
        {
            uint32_t const g = rows[i].gate;
            seen[g]++;
            want_filter[g] |= reg::region_en(seen[g]);
        }
        for (uint32_t g = 0; g < apm::GATES; g++)
        {
            uint32_t const filter = bus.read(reg::filter_en(apm::CONTROLLER[g].base));
            if (filter != want_filter[g])
            {
                out.push_back("gate " + std::to_string(g) + " FILTER_EN " + std::to_string(filter));
            }
        }
        for (Programmed const& r : regions)
        {
            std::string const at = "gate " + std::to_string(r.gate) + " region " + std::to_string(r.n);
            if ((r.attr & REE2_BITS) != 0u)
            {
                out.push_back(at + " carries a REE2 bit");
            }
            if ((r.attr & REE0_BITS) != 0u)
            {
                bool inside = false;
                for (size_t i = 0; i < granted_count; i++)
                {
                    if (granted[i].base <= r.start and r.end <= granted[i].base + (granted[i].size - 1u))
                    {
                        inside = true;
                    }
                }
                if (not inside)
                {
                    out.push_back(at + " opens REE0 past every device node 0's composition grants");
                }
                for (Block const& b : KERNEL_BLOCKS)
                {
                    if (r.start <= b.base + (b.size - 1u) and b.base <= r.end)
                    {
                        out.push_back(at + " opens " + b.name + " to REE0");
                    }
                }
            }
            if ((r.attr & REE1_BITS) != 0u and r.start <= mmap::PMU_BASE + (mmap::PMU_SIZE - 1u)
                and mmap::PMU_BASE <= r.end and (r.start < pmu::LP_KERNEL_FIRST or r.end > pmu::LP_KERNEL_LAST))
            {
                out.push_back(at + " opens PMU words past the LP kernel's to REE1");
            }
            if (r.gate == 1u and r.start == 0x70000000u and r.end == 0x700003FCu and r.attr == REE1_BITS)
            {
                vector_row = true;
            }
        }
        // Each row is its gate's next region, at its node's mode.
        uint32_t next[apm::GATES] = {};
        for (uint16_t i = 0; i < count; i++)
        {
            kickos_gate_row const& row = rows[i];
            next[row.gate]++;
            uintptr_t const base = apm::CONTROLLER[row.gate].base;
            uint32_t const attr = bus.read(reg::region_attr_of(base, next[row.gate]));
            uint32_t want = static_cast<uint32_t>(row.access);
            if (row.node == 1u)
            {
                want = want << reg::attr_shift(reg::MODE_REE1);
            }
            if (bus.read(reg::region_start(base, next[row.gate])) != row.base
                or bus.read(reg::region_end(base, next[row.gate])) != ((row.base + row.size - 1u) & ~3u) or attr != want)
            {
                out.push_back("row " + std::to_string(i) + " is not its region");
            }
        }
        if (not vector_row)
        {
            out.push_back("no LP_APM region grants REE1 rwx over 0x7000_0000..0x7000_03FF");
        }
        constexpr uint32_t REE1_RW = (reg::ATTR_R | reg::ATTR_W) << reg::attr_shift(reg::MODE_REE1);
        for (uintptr_t const word : {pmu::LP_INT_ST, pmu::LP_INT_CLR, pmu::HP_LP_CPU_COMM})
        {
            bool covered = false;
            for (Programmed const& r : regions)
            {
                if (r.gate == 1u and (r.attr & REE1_RW) == REE1_RW and r.start <= word and word + 3u <= (r.end | 3u))
                {
                    covered = true;
                }
            }
            if (not covered)
            {
                out.push_back("no LP_APM region opens the LP kernel's PMU word " + std::to_string(word) + " to REE1");
            }
        }
        return out;
    }

    void expect_holds(kickos_gate_row const* rows, uint16_t count, Window const* granted, size_t granted_count)
    {
        FakeBus const bus = programmed(rows, count, apm::NODE_MODE);
        for (std::string const& b : breaches(bus, rows, count, granted, granted_count))
        {
            ADD_FAILURE() << b;
        }
        for (apm::Controller const& c : apm::CONTROLLER)
        {
            EXPECT_EQ(bus.read(reg::region_start(c.base, 0u)), 0u);
            EXPECT_EQ(bus.read(reg::region_end(c.base, 0u)), 0xFFFFFFFCu);
            EXPECT_EQ(bus.read(reg::region_attr_of(c.base, 0u)), 0u);
        }
    }

    apm::Refusal refusal_of(kickos_gate_row const* rows, uint16_t count)
    {
        apm::Image image;
        return apm::image_of(rows, count, image);
    }
}

TEST(C6Apm, NoCompositionRegisterImage)
{
    FakeBus const bus = programmed(NO_COMPOSITION, count_of(NO_COMPOSITION), apm::NODE_MODE);
    struct Want
    {
        uintptr_t gate;
        uint32_t n;
        uint32_t start;
        uint32_t end;
        uint32_t attr;
    };
    Want const want[] = {
        {0x60099000u, 1u, 0x40878000u, 0x4087FFFFu, 0x60u}, {0x60099000u, 2u, 0x4083C000u, 0x40877FFFu, 0x70u},
        {0x600B3800u, 1u, 0x600B0170u, 0x600B0187u, 0x60u}, {0x600B3800u, 2u, 0x600B0C00u, 0x600B0FFFu, 0x60u},
        {0x600B3800u, 3u, 0x70000000u, 0x700003FFu, 0x70u},
    };
    for (Want const& w : want)
    {
        EXPECT_EQ(bus.read(w.gate + 0x04u + 0x0Cu * w.n), w.start) << w.gate << " region " << w.n;
        EXPECT_EQ(bus.read(w.gate + 0x08u + 0x0Cu * w.n), w.end & ~3u) << w.gate << " region " << w.n;
        EXPECT_EQ(bus.read(w.gate + 0x0Cu + 0x0Cu * w.n), w.attr) << w.gate << " region " << w.n;
    }
    EXPECT_EQ(bus.read(0x60099000u), 0x7u);
    EXPECT_EQ(bus.read(0x600B3800u), 0xFu);
    EXPECT_EQ(bus.read(0x60099800u), 0x1u);
    EXPECT_EQ(bus.regs.size(), 2u + 3u * 5u + 3u * 5u);
}

// Nothing the partition rests on is left at its reset value: every controller's catch-all, filter
// and path enables, the HP CPU's security mode and the LP CPU's bypass of HP SRAM's gate.
TEST(C6Apm, ProgramWritesTheResetPostureItRestsOn)
{
    FakeBus const bus = programmed(NO_COMPOSITION, count_of(NO_COMPOSITION), apm::NODE_MODE);
    std::vector<uintptr_t> want = {reg::HP_TEE_M0_MODE_CTRL, mmap::LP_TEE_BASE + 0x90u};
    for (uintptr_t const base : {uintptr_t{0x60099000u}, uintptr_t{0x600B3800u}, uintptr_t{0x60099800u}})
    {
        for (uintptr_t const at : {base + 0x00u, base + 0x04u, base + 0x08u, base + 0x0Cu, base + 0xC4u})
        {
            want.push_back(at);
        }
    }
    for (uintptr_t const at : want)
    {
        EXPECT_EQ(bus.regs.count(at), 1u) << std::hex << at << " is never written";
    }
    EXPECT_EQ(bus.read(reg::HP_TEE_M0_MODE_CTRL), reg::MODE_TEE);
    EXPECT_EQ(bus.read(reg::LP_TEE_FORCE_ACC_HP), 0u);
    EXPECT_EQ(bus.read(0x600990C4u), 0xFu);
    EXPECT_EQ(bus.read(0x600B38C4u), 0x3u);
    EXPECT_EQ(bus.read(0x600998C4u), 0x1u);
}

// A word that does not hold what was written refuses the program, the first such word named: the
// HP CPU's mode, HP_APM's catch-all end, LP_APM's catch-all start and LP_APM0's path enable.
TEST(C6Apm, AWordThatDoesNotHoldIsNamed)
{
    struct Stuck
    {
        uintptr_t at;
        uint32_t held;
    };
    Stuck const stuck[] = {{reg::HP_TEE_M0_MODE_CTRL, 0x2u},
                           {0x60099008u, 0xFFFFFFF0u},
                           {0x600B3804u, 0x600B0000u},
                           {0x600998C4u, 0x0u}};
    apm::Image image;
    ASSERT_EQ(apm::image_of(AMPPING, count_of(AMPPING), image), apm::Refusal::NONE);
    for (Stuck const& word : stuck)
    {
        FakeBus bus;
        bus.stuck = word.at;
        bus.regs[word.at] = word.held;
        g_bus = &bus;
        EXPECT_EQ(apm::program(image, fake_write, fake_read), word.at) << std::hex << word.at;
        g_bus = nullptr;
    }
}

// TRM 16.6.3 puts LP_APM0 at HP_APM + 0x1000, where Table 5.3-2 has a reserved block; the tree
// takes +0x800. A DATE that does not read Reg 16.52's value there refuses the program before it
// writes anything to LP_APM0.
TEST(C6Apm, NoLp_Apm0WhereItsDateShouldBeIsRefused)
{
    apm::Image image;
    ASSERT_EQ(apm::image_of(AMPPING, count_of(AMPPING), image), apm::Refusal::NONE);
    FakeBus bus;
    bus.regs[0x60099FFCu] = 0u;
    g_bus = &bus;
    EXPECT_EQ(apm::program(image, fake_write, fake_read), 0x60099FFCu);
    g_bus = nullptr;
    for (auto const& [at, value] : bus.regs)
    {
        EXPECT_FALSE(at >= 0x60099800u and at < 0x60099FFCu) << std::hex << at << " written";
    }
}

TEST(C6Apm, NoCompositionHoldsThePartition)
{
    expect_holds(NO_COMPOSITION, count_of(NO_COMPOSITION), nullptr, 0u);
}

TEST(C6Apm, AmppingHoldsThePartition)
{
    expect_holds(AMPPING, count_of(AMPPING), AMPPING_NODE0, 1u);
}

TEST(C6Apm, NoRowsLeaveEveryRegionOff)
{
    FakeBus const bus = programmed(nullptr, 0u, apm::NODE_MODE, 0xFFFFu);
    EXPECT_EQ(bus.read(0x60099000u), 0x1u);
    EXPECT_EQ(bus.read(0x600B3800u), 0x1u);
    EXPECT_EQ(bus.read(0x60099800u), 0x1u);
    EXPECT_EQ(bus.regs.size(), 2u + 3u * 5u);
}

TEST(C6Apm, AStaleRegionEnableIsCleared)
{
    FakeBus const bus = programmed(AMPPING, count_of(AMPPING), apm::NODE_MODE, 0x1u | reg::region_en(9u));
    EXPECT_EQ(bus.read(0x60099000u), 0x1Fu);
    EXPECT_EQ(bus.read(0x600B3800u), 0xFu);
}

TEST(C6Apm, Ree0PastNode0sGrantsIsCaught)
{
    FakeBus const bus = programmed(AMPPING_OPEN, count_of(AMPPING_OPEN), apm::NODE_MODE);
    size_t past = 0;
    std::vector<std::string> kernel;
    for (std::string const& b : breaches(bus, AMPPING_OPEN, count_of(AMPPING_OPEN), AMPPING_NODE0, 1u))
    {
        if (b.find("past every device") != std::string::npos)
        {
            past++;
        }
        else if (b.find(" to REE0") != std::string::npos)
        {
            kernel.push_back(b);
        }
    }
    EXPECT_EQ(past, 7u);
    // Each open row stops at a kernel block's edge but the GPIO row, which runs over the matrix.
    EXPECT_EQ(kernel, std::vector<std::string>{"gate 0 region 5 opens GPIO_MATRIX to REE0"});
}

TEST(C6Apm, ALpKernelPmuWordLeftOutIsCaught)
{
    kickos_gate_row rows[count_of(NO_COMPOSITION)];
    for (uint16_t i = 0; i < count_of(NO_COMPOSITION); i++)
    {
        rows[i] = NO_COMPOSITION[i];
        if (rows[i].base == pmu::LP_KERNEL_FIRST)
        {
            rows[i].size = pmu::HP_LP_CPU_COMM - pmu::LP_KERNEL_FIRST;
        }
    }
    FakeBus const bus = programmed(rows, count_of(NO_COMPOSITION), apm::NODE_MODE);
    std::vector<std::string> const found = breaches(bus, rows, count_of(NO_COMPOSITION), nullptr, 0u);
    EXPECT_EQ(found, std::vector<std::string>{"no LP_APM region opens the LP kernel's PMU word "
                                              + std::to_string(pmu::HP_LP_CPU_COMM) + " to REE1"});
}

TEST(C6Apm, AmppingGivesTimg1ToTheLpOnly)
{
    FakeBus const bus = programmed(AMPPING, count_of(AMPPING), apm::NODE_MODE);
    uint32_t timg0 = 0;
    uint32_t timg1 = 0;
    for (Programmed const& r : regions_of(bus))
    {
        if (r.start <= 0x60008000u and 0x60008000u <= r.end)
        {
            timg0 |= r.attr;
        }
        if (r.start <= 0x60009000u and 0x60009000u <= r.end)
        {
            timg1 |= r.attr;
        }
    }
    EXPECT_EQ(timg0, REE0_BITS & ~reg::ATTR_X);
    EXPECT_EQ(timg1, REE1_BITS & ~(reg::ATTR_X << reg::attr_shift(reg::MODE_REE1)));
}

TEST(C6Apm, LpAtRee2IsCaught)
{
    uint32_t const ree2[apm::NODE_MODES] = {reg::MODE_REE0, reg::MODE_REE2};
    FakeBus const bus = programmed(AMPPING, count_of(AMPPING), ree2);
    std::vector<std::string> const found = breaches(bus, AMPPING, count_of(AMPPING), AMPPING_NODE0, 1u);
    bool ree2_bit = false;
    for (std::string const& b : found)
    {
        if (b.find("REE2") != std::string::npos)
        {
            ree2_bit = true;
        }
    }
    EXPECT_TRUE(ree2_bit);
}

TEST(C6Apm, RefusesWhatTheApmCannotHold)
{
    kickos_gate_row hp[16];
    for (uint16_t i = 0; i < 16u; i++)
    {
        hp[i] = {0x60000000ull + 0x1000ull * i, 0x1000ull, 0, 0, 0, RW, 0};
    }
    EXPECT_EQ(refusal_of(hp, 15u), apm::Refusal::NONE);
    EXPECT_EQ(refusal_of(hp, 16u), apm::Refusal::BUDGET);

    kickos_gate_row lp[4];
    for (uint16_t i = 0; i < 4u; i++)
    {
        lp[i] = {0x600B0000ull + 0x400ull * i, 0x400ull, 1, 0, 1, RW, 0};
    }
    EXPECT_EQ(refusal_of(lp, 3u), apm::Refusal::NONE);
    EXPECT_EQ(refusal_of(lp, 4u), apm::Refusal::BUDGET);

    kickos_gate_row bad = {0x60000000ull, 0x1000ull, 3, 0, 0, RW, 0};
    EXPECT_EQ(refusal_of(&bad, 1u), apm::Refusal::GATE);
    bad = {0x60000000ull, 0x1000ull, 0, 0, 2, RW, 0};
    EXPECT_EQ(refusal_of(&bad, 1u), apm::Refusal::NODE);
    bad = {0x60000002ull, 0x1000ull, 0, 0, 0, RW, 0};
    EXPECT_EQ(refusal_of(&bad, 1u), apm::Refusal::RANGE);
    bad = {0xFFFFF000ull, 0x2000ull, 0, 0, 0, RW, 0};
    EXPECT_EQ(refusal_of(&bad, 1u), apm::Refusal::RANGE);
    bad = {0x60000000ull, 0ull, 0, 0, 0, RW, 0};
    EXPECT_EQ(refusal_of(&bad, 1u), apm::Refusal::RANGE);
    bad = {0x60000000ull, 0x1000ull, 0, 0, 0, 0, 0};
    EXPECT_EQ(refusal_of(&bad, 1u), apm::Refusal::ACCESS);
    bad = {0x60000000ull, 0x1000ull, 0, 0, 0, 8, 0};
    EXPECT_EQ(refusal_of(&bad, 1u), apm::Refusal::ACCESS);
}

TEST(C6Apm, TheModeRegistersLieInTheChipFilesTees)
{
    EXPECT_LT(reg::HP_TEE_M0_MODE_CTRL - mmap::HP_TEE_BASE, mmap::HP_TEE_SIZE);
    EXPECT_LT(reg::LP_TEE_M0_MODE_CTRL - mmap::LP_TEE_BASE, mmap::LP_TEE_SIZE);
    EXPECT_LT(reg::LP_TEE_FORCE_ACC_HP - mmap::LP_TEE_BASE, mmap::LP_TEE_SIZE);
}

// Every register a gate programs, the filter and each region's last word, at the TRM's bases
// (Table 5.3-2, p.176) and inside the chip file's windows.
TEST(C6Apm, TheRegionControllersLieInTheChipFilesApms)
{
    EXPECT_EQ(reg::HP_APM_BASE, 0x60099000u);
    EXPECT_EQ(reg::LP_APM_BASE, 0x600B3800u);
    // Past HP_APM's last register, DATE at 0x7FC (Reg 16.24).
    EXPECT_EQ(reg::LP_APM0_BASE, 0x60099800u);
    for (uintptr_t const gate : {reg::HP_APM_BASE, reg::LP_APM_BASE, reg::LP_APM0_BASE})
    {
        uintptr_t base = mmap::HP_APM_BASE;
        uintptr_t size = mmap::HP_APM_SIZE;
        if (gate == reg::LP_APM_BASE)
        {
            base = mmap::LP_APM_BASE;
            size = mmap::LP_APM_SIZE;
        }
        else if (gate == reg::LP_APM0_BASE)
        {
            base = mmap::LP_APM0_BASE;
            size = mmap::LP_APM0_SIZE;
        }
        EXPECT_LT(reg::filter_en(gate) - base, size);
        EXPECT_LT(reg::region_attr_of(gate, apm::MAX_REGIONS - 1u) + 3u - base, size);
        EXPECT_LT(reg::func_ctrl(gate) + 3u - base, size);
    }
}

// A device window is admitted only where one row of the HP node opens all of it for reads and
// writes: never by node 1's rows, by part of a row, or by a row that does not write.
TEST(C6Apm, OnlyAnHpNodeRowOpensAWindow)
{
    EXPECT_TRUE(apm::opens(AMPPING, count_of(AMPPING), apm::HP_NODE, 0x60008000u, 0x1000u));
    EXPECT_TRUE(apm::opens(AMPPING, count_of(AMPPING), apm::HP_NODE, 0x60008100u, 0x100u));
    EXPECT_FALSE(apm::opens(AMPPING, count_of(AMPPING), apm::HP_NODE, 0x60009000u, 0x1000u));
    EXPECT_FALSE(apm::opens(AMPPING, count_of(AMPPING), apm::HP_NODE, 0x60008800u, 0x1000u));
    EXPECT_FALSE(apm::opens(AMPPING, count_of(AMPPING), apm::HP_NODE, 0x60001000u, 0x1000u));
    EXPECT_FALSE(apm::opens(AMPPING, count_of(AMPPING), apm::HP_NODE, 0x60008000u, 0u));
    EXPECT_FALSE(apm::opens(AMPPING, count_of(AMPPING), apm::HP_NODE, 0xFFFFFFFFFFFFFFF0ull, 0x20u))
        << "a window that wraps";
    kickos_gate_row const EMPTY[] = {{0ull, 0ull, 0, 0, 0, RW, 0}};
    EXPECT_FALSE(apm::opens(EMPTY, count_of(EMPTY), apm::HP_NODE, 0x60001000u, 0x100u))
        << "a row of no bytes opens nothing";
    EXPECT_FALSE(apm::opens(NO_COMPOSITION, count_of(NO_COMPOSITION), apm::HP_NODE, 0x40878000u, 0x100u));
    kickos_gate_row const READ_ONLY[] = {{0x60001000ull, 0x1000ull, 0, 0, 0, KICKOS_GATE_R, 0}};
    EXPECT_FALSE(apm::opens(READ_ONLY, count_of(READ_ONLY), apm::HP_NODE, 0x60001000u, 0x1000u));
}

namespace
{
    // Each path's interrupt matrix source (Table 10.3-1, pp.381-382), its map register at 4 bytes a
    // source (Reg 10.59, p.392).
    constexpr uint32_t TRM_SOURCE[apm::PATH_COUNT] = {35u, 36u, 37u, 38u, 20u, 21u, 39u};

    uintptr_t trm_map(uint32_t path)
    {
        return mmap::INTMTX_BASE + 4u * TRM_SOURCE[path];
    }
}

// Each path's record and interrupt enable at the TRM's offsets: HP_APM Reg 16.6-16.22, LP_APM Reg
// 16.30-16.38, LP_APM0 Reg 16.46-16.50, and its source at its Table 10.3-1 map register (4 bytes
// a source) and status bit.
TEST(C6Apm, EachPathsRecordAndSourceAreTheTrms)
{
    struct Expect
    {
        uintptr_t status;
        uintptr_t clr;
        uintptr_t info0;
        uintptr_t info1;
    };
    Expect const expect[apm::PATH_COUNT] = {
        {reg::HP_APM_BASE + 0xC8u, reg::HP_APM_BASE + 0xCCu, reg::HP_APM_BASE + 0xD0u, reg::HP_APM_BASE + 0xD4u},
        {reg::HP_APM_BASE + 0xD8u, reg::HP_APM_BASE + 0xDCu, reg::HP_APM_BASE + 0xE0u, reg::HP_APM_BASE + 0xE4u},
        {reg::HP_APM_BASE + 0xE8u, reg::HP_APM_BASE + 0xECu, reg::HP_APM_BASE + 0xF0u, reg::HP_APM_BASE + 0xF4u},
        {reg::HP_APM_BASE + 0xF8u, reg::HP_APM_BASE + 0xFCu, reg::HP_APM_BASE + 0x100u, reg::HP_APM_BASE + 0x104u},
        {reg::LP_APM_BASE + 0xC8u, reg::LP_APM_BASE + 0xCCu, reg::LP_APM_BASE + 0xD0u, reg::LP_APM_BASE + 0xD4u},
        {reg::LP_APM_BASE + 0xD8u, reg::LP_APM_BASE + 0xDCu, reg::LP_APM_BASE + 0xE0u, reg::LP_APM_BASE + 0xE4u},
        {reg::LP_APM0_BASE + 0xC8u, reg::LP_APM0_BASE + 0xCCu, reg::LP_APM0_BASE + 0xD0u, reg::LP_APM0_BASE + 0xD4u},
    };
    for (uint32_t i = 0; i < apm::PATH_COUNT; i++)
    {
        apm::Path const& p = apm::PATHS[i];
        EXPECT_EQ(reg::path_status(p.gate_base, p.n), expect[i].status) << p.name;
        EXPECT_EQ(reg::path_status_clr(p.gate_base, p.n), expect[i].clr) << p.name;
        EXPECT_EQ(reg::path_info0(p.gate_base, p.n), expect[i].info0) << p.name;
        EXPECT_EQ(reg::path_info1(p.gate_base, p.n), expect[i].info1) << p.name;
        EXPECT_EQ(p.map, trm_map(i)) << p.name;
        EXPECT_EQ(p.status_word, TRM_SOURCE[i] / 32u) << p.name;
        EXPECT_EQ(p.status_bit, 1u << (TRM_SOURCE[i] % 32u)) << p.name;
    }
    EXPECT_EQ(reg::HP_APM_INT_EN, reg::HP_APM_BASE + 0x108u);
    EXPECT_EQ(reg::LP_APM_INT_EN, reg::LP_APM_BASE + 0xE8u);
    EXPECT_EQ(reg::LP_APM0_INT_EN, reg::LP_APM0_BASE + 0xD8u);
    EXPECT_EQ(apm::status_bits(0u), (1u << 20) | (1u << 21));
    EXPECT_EQ(apm::status_bits(1u), 0xF8u);
}

// INFO0's master ID and mode (Reg 16.8).
TEST(C6Apm, ARecordNamesItsMasterAndMode)
{
    uint32_t const info0 = (17u << 18) | (3u << 16) | 0x1u;
    EXPECT_EQ(apm::master_of(info0), 17u);
    EXPECT_EQ(apm::mode_of(info0), 3u);
}

// A window over a bus master is refused whatever the rows open; past the masters, what node 0's
// rows open is admitted, whatever the build enforces: its threads are REE0 in every build.
TEST(C6Apm, ABusMastersWindowIsNeverAdmitted)
{
    struct Block
    {
        uint64_t base;
        uint64_t size;
    };
    Block const masters[] = {{mmap::GDMA_BASE, mmap::GDMA_SIZE}, {mmap::TRACE_BASE, mmap::TRACE_SIZE}};
    kickos_gate_row const rows[] = {{0x60001000ull, 0x1000ull, 0, 0, 0, RW, 0},
                                    {mmap::GDMA_BASE, mmap::GDMA_SIZE, 0, 0, 0, RW, 0}};
    EXPECT_FALSE(apm::admits(rows, count_of(rows), masters, apm::HP_NODE, mmap::GDMA_BASE, 0x100u));
    EXPECT_FALSE(apm::admits(rows, count_of(rows), masters, apm::HP_NODE, mmap::GDMA_BASE + 0xF00u, 0x200u));
    EXPECT_FALSE(apm::admits(rows, count_of(rows), masters, apm::HP_NODE, mmap::TRACE_BASE, 0x1000u));
    EXPECT_TRUE(apm::admits(rows, count_of(rows), masters, apm::HP_NODE, 0x60001000u, 0x100u));
    EXPECT_FALSE(apm::admits(rows, count_of(rows), masters, apm::HP_NODE, 0x60006000u, 0x1000u)) << "no row opens it";
}

// A master block ending at 4 GiB does not wrap to meet a window below it.
TEST(C6Apm, AMasterBlockAtTheTopOfTheMapMeetsNothingBelowIt)
{
    struct Block
    {
        uint32_t base;
        uint32_t size;
    };
    Block const masters[] = {{0xFFFFF000u, 0x1000u}};
    EXPECT_FALSE(apm::meets_master(masters, 0x60001000u, 0x100u));
    EXPECT_TRUE(apm::meets_master(masters, 0xFFFFFF00u, 0x100u));
}

// The line a record prints, which tests/integration/check_c6_amp_capture.py reads.
TEST(C6Apm, ARecordPrintsOneLine)
{
    char out[apm::APM_LINE_MAX];
    apm::Record const rec = {0x1u, (1u << 18) | (2u << 16), 0x408163b8u};
    size_t n = apm::line(out, apm::PATHS[2], rec, apm::Outcome::NODE_STOP_REQUESTED);
    EXPECT_EQ(std::string(out, n), "KickOS: APM HP_APM_M2 refused master 1 mode 2 at 0x408163b8, status 0x00000001: "
                                   "node 1 stop requested\n");
    n = apm::line(out, apm::PATHS[6], {0x3u, (31u << 18) | (3u << 16), 0xFFFFFFFCu}, apm::Outcome::NODE_STOP_REQUESTED);
    EXPECT_LE(n, apm::APM_LINE_MAX);
    n = apm::line(out, apm::PATHS[1], {0x1u, 16u << 18, 0x40810000u}, apm::Outcome::REPORTED);
    EXPECT_EQ(std::string(out, n),
              "KickOS: APM HP_APM_M1 refused master 16 mode 0 at 0x40810000, status 0x00000001: reported\n");
}

namespace
{
// A fake APM whose every path holds the records queued on it, the head one latched: STATUS_CLR
// drops it and latches the next, except on a path that never clears. r32 hands each access a
// slot primed with the register's value, stored back at the next access, so `log` holds every
// access in order with the value it left.
struct FakeApm
{
    struct Rec
    {
        uint32_t status;
        uint32_t info0;
        uint32_t addr;
    };
    std::map<uintptr_t, std::vector<Rec>> queued; // by STATUS register
    std::map<uintptr_t, bool> stuck;
    // By STATUS register: the record that replaces the head once its INFO0 has been read.
    std::map<uintptr_t, Rec> moves;
    std::map<uintptr_t, uint32_t> words;
    // Sources the matrix reports asserted with no record latched, by INT_STATUS word.
    uint32_t raw[2] = {0u, 0u};
    std::vector<std::pair<uintptr_t, uint32_t>> log;
    // The amp2 HP node's view; false is a single-node build's.
    bool node_1 = true;
    uint32_t stops = 0;
    std::vector<std::string> printed;
    // The console drops the first `drops` lines printed and takes every one after.
    size_t drops = 0;
    apm::PathState state[apm::PATH_COUNT] = {};
    std::vector<uint32_t> slots = std::vector<uint32_t>(4096);
    bool pending = false;
    uintptr_t pending_at = 0;

    uint32_t asserted(uint32_t word)
    {
        uint32_t bits = raw[word];
        for (apm::Path const& p : apm::PATHS)
        {
            if (p.status_word == word and not queued[reg::path_status(p.gate_base, p.n)].empty())
            {
                bits |= p.status_bit;
            }
        }
        return bits;
    }

    uint32_t read(uintptr_t at)
    {
        if (at == mmap::INTMTX_BASE + 0x134u)
        {
            return asserted(0u);
        }
        if (at == mmap::INTMTX_BASE + 0x138u)
        {
            return asserted(1u);
        }
        for (apm::Path const& p : apm::PATHS)
        {
            uintptr_t const status = reg::path_status(p.gate_base, p.n);
            std::vector<Rec>& q = queued[status];
            Rec head = {0u, 0u, 0u};
            if (not q.empty())
            {
                head = q.front();
            }
            if (at == reg::path_status(p.gate_base, p.n))
            {
                return head.status;
            }
            if (at == reg::path_info0(p.gate_base, p.n))
            {
                if (moves.count(status) != 0u and not q.empty())
                {
                    q.front() = moves[status];
                    moves.erase(status);
                }
                return head.info0;
            }
            if (at == reg::path_info1(p.gate_base, p.n))
            {
                return head.addr;
            }
        }
        return words[at];
    }

    void store(uintptr_t at, uint32_t value)
    {
        for (apm::Path const& p : apm::PATHS)
        {
            uintptr_t const status = reg::path_status(p.gate_base, p.n);
            if (at == reg::path_status_clr(p.gate_base, p.n))
            {
                if (value == reg::STATUS_CLR and not stuck[status] and not queued[status].empty())
                {
                    queued[status].erase(queued[status].begin());
                }
                return;
            }
        }
        words[at] = value;
    }

    void settle()
    {
        if (pending)
        {
            uint32_t const value = slots[log.size()];
            log.emplace_back(pending_at, value);
            store(pending_at, value);
            pending = false;
        }
    }

    volatile uint32_t& access(uintptr_t at)
    {
        settle();
        size_t const index = log.size();
        slots.at(index) = read(at);
        pending = true;
        pending_at = at;
        return slots[index];
    }

    bool print(char const* text, size_t n)
    {
        bool const taken = printed.size() >= drops;
        printed.push_back(std::string(text, n));
        return taken;
    }

    // One interrupt: the sources are each path with a record latched, or `asserted`. True where a
    // node stop was requested.
    bool interrupt(uint32_t asserted_0 = 0u, uint32_t asserted_1 = 0u);
    void init(uint32_t cpu_int);
};

FakeApm* g_apm = nullptr;

bool FakeApm::interrupt(uint32_t asserted_0, uint32_t asserted_1)
{
    uint32_t s0 = asserted_0;
    uint32_t s1 = asserted_1;
    for (apm::Path const& p : apm::PATHS)
    {
        if (not queued[reg::path_status(p.gate_base, p.n)].empty())
        {
            if (p.status_word == 0u)
            {
                s0 |= p.status_bit;
            }
            else
            {
                s1 |= p.status_bit;
            }
        }
    }
    g_apm = this;
    bool const stopped = apm::service(
        s0, s1, state, node_1, [this]() { stops = stops + 1u; },
        [this](char const* text, size_t n) { return print(text, n); });
    settle();
    g_apm = nullptr;
    return stopped;
}

void FakeApm::init(uint32_t cpu_int)
{
    g_apm = this;
    apm::interrupts_init(cpu_int, [this](char const* text, size_t n) { return print(text, n); });
    settle();
    g_apm = nullptr;
}

constexpr uint32_t PATH_M1 = 1u;
constexpr uint32_t PATH_M2 = 2u;
constexpr uint32_t PATH_LP_APM0 = 6u;

uintptr_t status_of(uint32_t path)
{
    return reg::path_status(apm::PATHS[path].gate_base, apm::PATHS[path].n);
}
}

// A master that keeps hitting a refused word prints its first record whole, then only its count.
TEST(C6Apm, APathPrintsItsFirstRecordThenOnlyItsCount)
{
    FakeApm f;
    for (uint32_t k = 0; k < 8u; k++)
    {
        f.queued[status_of(PATH_M1)].push_back({0x1u, 16u << 18, 0x40810000u + 4u * k});
        f.interrupt();
    }
    ASSERT_EQ(f.state[PATH_M1].records, 8u);
    EXPECT_EQ(f.printed, (std::vector<std::string>{
                             "KickOS: APM HP_APM_M1 refused master 16 mode 0 at 0x40810000, status 0x00000001: reported\n",
                             "KickOS: APM HP_APM_M1 refused 2 records\n",
                             "KickOS: APM HP_APM_M1 refused 4 records\n",
                             "KickOS: APM HP_APM_M1 refused 8 records\n"}));
}

// A record STATUS_CLR does not clear turns its path's interrupt off, and the path is left alone.
TEST(C6Apm, ARecordThatDoesNotClearTurnsItsPathOff)
{
    FakeApm f;
    f.words[reg::HP_APM_INT_EN] = 0xFu;
    f.words[trm_map(PATH_M1)] = 30u;
    f.queued[status_of(PATH_M1)].push_back({0x1u, 16u << 18, 0x40810000u});
    f.stuck[status_of(PATH_M1)] = true;
    f.interrupt();
    EXPECT_EQ(f.state[PATH_M1].records, apm::PATH_PASSES);
    EXPECT_EQ(f.words[reg::HP_APM_INT_EN], 0xFu & ~(1u << 1));
    EXPECT_EQ(f.words[trm_map(PATH_M1)], 0u) << "the path's source is still routed";
    ASSERT_FALSE(f.printed.empty());
    EXPECT_EQ(f.printed.back(), "KickOS: APM HP_APM_M1 keeps refusing: its interrupt is off\n");
    f.interrupt();
    EXPECT_EQ(f.state[PATH_M1].records, apm::PATH_PASSES) << "a path turned off was served again";
    EXPECT_EQ(f.stops, 0u) << "the LP CPU is never recorded on HP_APM M1";
}

// A source asserted with no record latched turns its path off rather than re-entering forever.
TEST(C6Apm, ASourceWithNoRecordTurnsItsPathOff)
{
    FakeApm f;
    f.words[reg::HP_APM_INT_EN] = 0xFu;
    f.words[trm_map(PATH_M2)] = 30u;
    f.raw[1] = apm::PATHS[PATH_M2].status_bit;
    f.interrupt(0u, apm::PATHS[PATH_M2].status_bit);
    EXPECT_EQ(f.state[PATH_M2].records, 0u);
    EXPECT_EQ(f.words[reg::HP_APM_INT_EN], 0xFu & ~(1u << 2));
    EXPECT_EQ(f.words[trm_map(PATH_M2)], 0u) << "the path's source is still routed";
}

// A source the entry's snapshot saw but the matrix no longer asserts leaves its path on.
TEST(C6Apm, AStaleSnapshotLeavesItsPathOn)
{
    FakeApm f;
    f.words[reg::HP_APM_INT_EN] = 0xFu;
    f.words[trm_map(PATH_M2)] = 30u;
    f.interrupt(0u, apm::PATHS[PATH_M2].status_bit);
    EXPECT_FALSE(f.state[PATH_M2].off);
    EXPECT_EQ(f.words[reg::HP_APM_INT_EN], 0xFu);
    EXPECT_EQ(f.words[trm_map(PATH_M2)], 30u);
    EXPECT_TRUE(f.printed.empty());
}

// A record whose INFO0 moves between its reads is printed, and acted on, from one read of its
// three words.
TEST(C6Apm, ARecordThatMovesIsPrintedWhole)
{
    FakeApm f;
    f.queued[status_of(PATH_M1)].push_back({0x1u, 16u << 18, 0x40810000u});
    f.moves[status_of(PATH_M1)] = {0x2u, (1u << 18) | (2u << 16), 0x408163b8u};
    f.interrupt();
    ASSERT_FALSE(f.printed.empty());
    EXPECT_EQ(f.printed[0],
              "KickOS: APM HP_APM_M1 refused master 1 mode 2 at 0x408163b8, status 0x00000002: node 1 stop "
              "requested\n");
    EXPECT_EQ(f.stops, 1u);
}

// The count stops at its largest value rather than wrapping to 0.
TEST(C6Apm, ThePathsCountSaturates)
{
    FakeApm f;
    f.state[PATH_M1].records = UINT32_MAX;
    f.state[PATH_M1].told = true;
    f.queued[status_of(PATH_M1)].push_back({0x1u, 16u << 18, 0x40810000u});
    f.interrupt();
    EXPECT_EQ(f.state[PATH_M1].records, UINT32_MAX);
    EXPECT_TRUE(f.printed.empty());
}

// The CPU interrupt is freed of every other source, a record latched before boot is printed and
// cleared, then each path is routed (Table 10.3-1) and enabled (INT_EN: HP_APM 0x108, LP_APM
// 0xE8, LP_APM0 0xD8; Reg 16.22, 16.38, 16.50).
TEST(C6Apm, TheInterruptsAreArmedOverClearedRecords)
{
    FakeApm f;
    uintptr_t const uart0_map = mmap::INTMTX_BASE + 0xACu; // source 43
    uintptr_t const uart1_map = mmap::INTMTX_BASE + 0xB0u; // source 44
    uintptr_t const ecc_map = mmap::INTMTX_BASE + 0x130u;  // source 76, the last
    f.words[uart0_map] = 30u;
    f.words[uart1_map] = 5u;
    f.words[ecc_map] = 30u;
    f.queued[status_of(PATH_M2)].push_back({0x1u, (1u << 18) | (2u << 16), 0x408163b8u});
    f.init(30u);
    EXPECT_EQ(f.words[uart0_map], 0u) << "another source is left on the CPU interrupt";
    EXPECT_EQ(f.words[ecc_map], 0u) << "another source is left on the CPU interrupt";
    EXPECT_EQ(f.words[uart1_map], 5u);
    EXPECT_EQ(f.printed, (std::vector<std::string>{"KickOS: APM HP_APM_M2 refused master 1 mode 2 at 0x408163b8, "
                                                   "status 0x00000001: latched at boot\n"}));
    EXPECT_TRUE(f.queued[status_of(PATH_M2)].empty());
    EXPECT_EQ(f.state[PATH_M2].records, 0u);
    size_t first_route = f.log.size();
    for (size_t k = 0; k < f.log.size(); k++)
    {
        if (f.log[k].first == trm_map(0u) and f.log[k].second == 30u)
        {
            first_route = k;
            break;
        }
    }
    ASSERT_LT(first_route, f.log.size());
    for (size_t k = first_route; k < f.log.size(); k++)
    {
        EXPECT_NE(f.log[k].first, uart0_map) << "a map was cleared after the paths were routed";
    }
    for (uint32_t i = 0; i < apm::PATH_COUNT; i++)
    {
        apm::Path const& p = apm::PATHS[i];
        EXPECT_EQ(f.words[trm_map(i)], 30u) << p.name;
        bool cleared = false;
        for (size_t k = 0; k < first_route; k++)
        {
            cleared = cleared or (f.log[k].first == reg::path_status(p.gate_base, p.n) + 4u and f.log[k].second == 1u);
        }
        EXPECT_TRUE(cleared) << p.name << "'s record is not cleared before the routes";
    }
    EXPECT_EQ(f.words[reg::HP_APM_BASE + 0x108u], 0xFu);
    EXPECT_EQ(f.words[reg::LP_APM_BASE + 0xE8u], 0x3u);
    EXPECT_EQ(f.words[reg::LP_APM0_BASE + 0xD8u], 0x1u);
}

// The LP CPU's record latched behind another master's is read in the same pass, not dropped.
TEST(C6Apm, AnLpRecordLatchedBehindAnothersIsActedOn)
{
    FakeApm f;
    f.queued[status_of(PATH_M2)].push_back({0x1u, 16u << 18, 0x40810000u});
    f.queued[status_of(PATH_M2)].push_back({0x1u, (1u << 18) | (2u << 16), 0x408163b8u});
    f.interrupt();
    EXPECT_EQ(f.state[PATH_M2].records, 2u);
    EXPECT_EQ(f.stops, 1u);
    EXPECT_TRUE(f.queued[status_of(PATH_M2)].empty());
}

// A first record the console did not take is offered whole again at the next power of two, and the
// count's lines then say how many lines were dropped.
TEST(C6Apm, AFirstRecordTheConsoleDroppedIsOfferedAgain)
{
    FakeApm f;
    f.drops = 1u;
    for (uint32_t k = 0; k < 8u; k++)
    {
        f.queued[status_of(PATH_M1)].push_back({0x1u, 16u << 18, 0x40810000u + 4u * k});
        f.interrupt();
    }
    std::string const first =
        "KickOS: APM HP_APM_M1 refused master 16 mode 0 at 0x40810000, status 0x00000001: reported\n";
    EXPECT_EQ(f.printed, (std::vector<std::string>{first, first,
                                                   "KickOS: APM HP_APM_M1 refused 4 records; lines dropped: 1\n",
                                                   "KickOS: APM HP_APM_M1 refused 8 records; lines dropped: 1\n"}));
}

// A path the LP CPU can be recorded on, turned off by a record that never clears, stops node 1
// on the amp2 HP node, whatever master the record names: its refusals go unwatched after.
TEST(C6Apm, AnUnwatchedLpPathStopsNode1)
{
    FakeApm f;
    f.words[reg::LP_APM0_INT_EN] = 0x1u;
    f.queued[status_of(PATH_LP_APM0)].push_back({0x1u, 0u, 0x50000000u});
    f.stuck[status_of(PATH_LP_APM0)] = true;
    EXPECT_TRUE(f.interrupt());
    EXPECT_EQ(f.stops, 1u);
    EXPECT_EQ(f.words[reg::LP_APM0_INT_EN], 0u);
    ASSERT_FALSE(f.printed.empty());
    EXPECT_EQ(f.printed.back(), "KickOS: APM LP_APM0_M0 keeps refusing: its interrupt is off; node 1 stop requested: "
                                "its path is unwatched\n");
}

// A single-node build has no node 1: the path is turned off and nothing is stopped.
TEST(C6Apm, AnUnwatchedLpPathStopsNothingOnASingleNode)
{
    FakeApm f;
    f.node_1 = false;
    f.words[reg::LP_APM0_INT_EN] = 0x1u;
    f.queued[status_of(PATH_LP_APM0)].push_back({0x1u, 0u, 0x50000000u});
    f.stuck[status_of(PATH_LP_APM0)] = true;
    EXPECT_FALSE(f.interrupt());
    EXPECT_EQ(f.stops, 0u);
    EXPECT_EQ(f.words[reg::LP_APM0_INT_EN], 0u);
    ASSERT_FALSE(f.printed.empty());
    EXPECT_EQ(f.printed.back(), "KickOS: APM LP_APM0_M0 keeps refusing: its interrupt is off\n");
    f.queued[status_of(PATH_M2)].push_back({0x1u, (1u << 18) | (2u << 16), 0x408163b8u});
    EXPECT_FALSE(f.interrupt());
    EXPECT_EQ(f.stops, 0u) << "an LP CPU record stopped a node a single-node build does not have";
}

// The service says where it requested a node stop, and only there.
TEST(C6Apm, TheServiceSaysWhereANodeStopWasRequested)
{
    FakeApm f;
    f.queued[status_of(PATH_M2)].push_back({0x1u, 16u << 18, 0x40810000u});
    EXPECT_FALSE(f.interrupt());
    f.queued[status_of(PATH_M2)].push_back({0x1u, (1u << 18) | (2u << 16), 0x408163b8u});
    EXPECT_TRUE(f.interrupt());
}

// The LP stop sets PWR0's stall and reset and clears its bypass, keeping its other bits, then
// writes PWR1 whole: SLEEP_REQ set and every WAKEUP_EN bit cleared.
TEST(C6Apm, TheLpStopWritesPwr0ThenPwr1)
{
    FakeApm f;
    constexpr uint32_t PWR0_OTHER = 0x0000A5A5u;
    constexpr uint32_t WAKE_ALL = 0xFFFFu;
    f.words[pmu::LP_CPU_PWR0] = PWR0_OTHER | pmu::LP_CPU_SLP_BYPASS_INTR_EN;
    f.words[pmu::LP_CPU_PWR1] = WAKE_ALL;
    g_apm = &f;
    apm::lp_cpu_stop();
    f.settle();
    g_apm = nullptr;
    EXPECT_EQ(f.words[pmu::LP_CPU_PWR0], PWR0_OTHER | pmu::LP_CPU_SLP_STALL_EN | pmu::LP_CPU_SLP_RESET_EN);
    EXPECT_EQ(f.words[pmu::LP_CPU_PWR1], pmu::LP_CPU_SLEEP_REQ);
    size_t pwr0 = f.log.size();
    size_t pwr1 = f.log.size();
    for (size_t i = 0; i < f.log.size(); i++)
    {
        if (f.log[i].first == pmu::LP_CPU_PWR0 and f.log[i].second != (PWR0_OTHER | pmu::LP_CPU_SLP_BYPASS_INTR_EN))
        {
            pwr0 = i;
        }
        if (f.log[i].first == pmu::LP_CPU_PWR1 and f.log[i].second == pmu::LP_CPU_SLEEP_REQ)
        {
            pwr1 = i;
        }
    }
    ASSERT_LT(pwr0, f.log.size());
    ASSERT_LT(pwr1, f.log.size());
    EXPECT_LT(pwr0, pwr1) << "SLEEP_REQ was written before PWR0 set the stall";
}

volatile uint32_t& kickos::testfix::c6mmio::word(uintptr_t address)
{
    if (g_apm == nullptr)
    {
        ADD_FAILURE() << "an APM register was reached outside a fake";
        static uint32_t sink = 0;
        return sink;
    }
    return g_apm->access(address);
}
