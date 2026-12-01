// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP32-C6 APM's violation records (TRM 16.5, pp.565-566), one per access path, each on its own
// interrupt matrix source.

#ifndef KICKOS_ARCH_RISCV_CHIP_ESP32C6_APM_RECORD_H
#define KICKOS_ARCH_RISCV_CHIP_ESP32C6_APM_RECORD_H

#include <kickos/chip_mmap.h>
#include <kickos/io/mmio.h>

#include <stddef.h>
#include <stdint.h>

#include "mtime_conv.h"
#include "regs/apm.h"
#include "regs/intmtx.h"
#include "regs/pmu.h"

namespace kickos::esp32c6::apm
{
    struct Path
    {
        char const* name;
        uintptr_t gate_base;
        uint32_t n;
        uintptr_t map;          // its interrupt matrix source's map register
        uint32_t status_word;   // which INT_STATUS word carries the source: 0 or 1
        uint32_t status_bit;
        bool lp_cpu; // the LP CPU can be recorded on it
    };

    // HP_APM M1 carries every master but the two CPUs (TRM 16.3.2.3). HP_APM M0 is the CPU_PERI
    // path, which Table 16.1-1 marks N/A for the LP CPU; it is counted, failing closed.
    constexpr Path PATHS[] = {
        {"HP_APM_M0", reg::apm::HP_APM_BASE, 0u, reg::intmtx::HP_APM_M0_MAP, 1u, 1u << 3, true},
        {"HP_APM_M1", reg::apm::HP_APM_BASE, 1u, reg::intmtx::HP_APM_M1_MAP, 1u, 1u << 4, false},
        {"HP_APM_M2", reg::apm::HP_APM_BASE, 2u, reg::intmtx::HP_APM_M2_MAP, 1u, 1u << 5, true},
        {"HP_APM_M3", reg::apm::HP_APM_BASE, 3u, reg::intmtx::HP_APM_M3_MAP, 1u, 1u << 6, true},
        {"LP_APM_M0", reg::apm::LP_APM_BASE, 0u, reg::intmtx::LP_APM_M0_MAP, 0u, 1u << 20, true},
        {"LP_APM_M1", reg::apm::LP_APM_BASE, 1u, reg::intmtx::LP_APM_M1_MAP, 0u, 1u << 21, true},
        {"LP_APM0_M0", reg::apm::LP_APM0_BASE, 0u, reg::intmtx::LP_APM0_MAP, 1u, 1u << 7, true},
    };
    constexpr uint32_t PATH_COUNT = sizeof(PATHS) / sizeof(PATHS[0]);

    struct IntEnable
    {
        uintptr_t at;
        uint32_t bits;
    };
    constexpr IntEnable INT_ENABLES[] = {
        {reg::apm::HP_APM_INT_EN, 0xFu},
        {reg::apm::LP_APM_INT_EN, 0x3u},
        {reg::apm::LP_APM0_INT_EN, 0x1u},
    };

    constexpr uint32_t status_bits(uint32_t word)
    {
        uint32_t bits = 0;
        for (Path const& p : PATHS)
        {
            if (p.status_word == word)
            {
                bits |= p.status_bit;
            }
        }
        return bits;
    }
    constexpr uint32_t STATUS_0_BITS = status_bits(0u);
    constexpr uint32_t STATUS_1_BITS = status_bits(1u);

    constexpr uintptr_t int_en_of(Path const& path)
    {
        if (path.gate_base == reg::apm::LP_APM_BASE)
        {
            return reg::apm::LP_APM_INT_EN;
        }
        if (path.gate_base == reg::apm::LP_APM0_BASE)
        {
            return reg::apm::LP_APM0_INT_EN;
        }
        return reg::apm::HP_APM_INT_EN;
    }

    struct Record
    {
        uint32_t status;
        uint32_t info0;
        uint32_t addr;
    };

    constexpr uint32_t master_of(uint32_t info0)
    {
        return (info0 >> reg::apm::INFO0_ID_SHIFT) & reg::apm::INFO0_ID_MASK;
    }

    constexpr uint32_t mode_of(uint32_t info0)
    {
        return (info0 >> reg::apm::INFO0_MODE_SHIFT) & reg::apm::INFO0_MODE_MASK;
    }

    enum class Outcome : uint8_t
    {
        REPORTED,
        LATCHED_AT_BOOT,
        NODE_STOP_REQUESTED, // the TRM states no register that reports the LP CPU stalled
    };

    constexpr size_t APM_LINE_MAX = 120u;
    static_assert(sizeof("KickOS: APM ") + sizeof("LP_APM0_M0") + sizeof(" refused master ") + sizeof("31")
                          + sizeof(" mode ") + sizeof("3") + sizeof(" at ") + detail::HEX_LEN
                          + sizeof(", status ") + detail::HEX_LEN + sizeof(": node 1 stop requested\n")
                      <= APM_LINE_MAX,
                  "the longest report fits its line");
    static_assert(sizeof("KickOS: APM ") + sizeof("LP_APM0_M0") + sizeof(" keeps refusing: its interrupt is off")
                          + sizeof("; node 1 stop requested: its path is unwatched\n")
                      <= APM_LINE_MAX,
                  "the longest off line fits its line");

    inline size_t line(char* out, Path const& path, Record const& rec, Outcome outcome)
    {
        namespace d = kickos::esp32c6::detail;
        size_t at = d::put_text(out, 0, "KickOS: APM ");
        at = d::put_text(out, at, path.name);
        at = d::put_text(out, at, " refused master ");
        at = d::put_dec(out, at, master_of(rec.info0));
        at = d::put_text(out, at, " mode ");
        at = d::put_dec(out, at, mode_of(rec.info0));
        at = d::put_text(out, at, " at ");
        at = d::put_hex(out, at, rec.addr);
        at = d::put_text(out, at, ", status ");
        at = d::put_hex(out, at, rec.status);
        switch (outcome)
        {
            case Outcome::REPORTED:
            {
                at = d::put_text(out, at, ": reported");
                break;
            }
            case Outcome::LATCHED_AT_BOOT:
            {
                at = d::put_text(out, at, ": latched at boot");
                break;
            }
            case Outcome::NODE_STOP_REQUESTED:
            {
                at = d::put_text(out, at, ": node 1 stop requested");
                break;
            }
        }
        return d::put_text(out, at, "\n");
    }

    inline size_t count_line(char* out, Path const& path, uint32_t count, uint32_t dropped)
    {
        namespace d = kickos::esp32c6::detail;
        size_t at = d::put_text(out, 0, "KickOS: APM ");
        at = d::put_text(out, at, path.name);
        at = d::put_text(out, at, " refused ");
        at = d::put_dec(out, at, count);
        at = d::put_text(out, at, " records");
        if (dropped != 0u)
        {
            at = d::put_text(out, at, "; lines dropped: ");
            at = d::put_dec(out, at, dropped);
        }
        return d::put_text(out, at, "\n");
    }

    inline size_t off_line(char* out, Path const& path, bool node_stopped)
    {
        namespace d = kickos::esp32c6::detail;
        size_t at = d::put_text(out, 0, "KickOS: APM ");
        at = d::put_text(out, at, path.name);
        at = d::put_text(out, at, " keeps refusing: its interrupt is off");
        if (node_stopped)
        {
            at = d::put_text(out, at, "; node 1 stop requested: its path is unwatched");
        }
        return d::put_text(out, at, "\n");
    }

    struct PathState
    {
        uint32_t records;
        uint32_t dropped; // lines the console did not take
        Record first;
        Outcome first_outcome;
        bool told; // the first record's line was taken
        bool off;
    };

    constexpr uint32_t PATH_PASSES = 4u;

    inline void settle()
    {
#if defined(__riscv)
        __asm volatile("fence" ::: "memory");
#endif
    }

    // Asks the PMU to stall and reset the LP CPU (Reg 12.54, 12.55): PWR1 is written whole, so its
    // WAKEUP_EN bits are cleared and no wake source restarts it.
    inline void lp_cpu_stop()
    {
        namespace pmu = reg::pmu;
        r32(pmu::LP_CPU_PWR0) = (r32(pmu::LP_CPU_PWR0) & ~pmu::LP_CPU_SLP_BYPASS_INTR_EN)
                                | pmu::LP_CPU_SLP_STALL_EN | pmu::LP_CPU_SLP_RESET_EN;
        r32(pmu::LP_CPU_PWR1) = pmu::LP_CPU_SLEEP_REQ;
        settle();
    }

    inline Record read_record(Path const& path)
    {
        Record rec{};
        rec.status = r32(reg::apm::path_status(path.gate_base, path.n)) & reg::apm::STATUS_MASK;
        rec.info0 = r32(reg::apm::path_info0(path.gate_base, path.n));
        rec.addr = r32(reg::apm::path_info1(path.gate_base, path.n));
        return rec;
    }

    // Call with MIE clear. A record latched before it is printed, then cleared.
    template <typename Print>
    void interrupts_init(uint32_t cpu_int, Print print)
    {
        // Reset leaves every map 0, unrouted (Reg 10.59, p.392); the ROM's routing is not stated.
        for (uintptr_t at = reg::intmtx::MAP_FIRST; at <= reg::intmtx::MAP_LAST; at += 4u)
        {
            if ((r32(at) & reg::intmtx::MAP_CPU_INT_MASK) == cpu_int)
            {
                r32(at) = 0u;
            }
        }
        char text[APM_LINE_MAX];
        for (Path const& p : PATHS)
        {
            Record const rec = read_record(p);
            if (rec.status != 0u)
            {
                (void)print(text, line(text, p, rec, Outcome::LATCHED_AT_BOOT));
            }
            r32(reg::apm::path_status_clr(p.gate_base, p.n)) = reg::apm::STATUS_CLR;
        }
        for (Path const& p : PATHS)
        {
            r32(p.map) = cpu_int;
        }
        for (IntEnable const& e : INT_ENABLES)
        {
            r32(e.at) = e.bits;
        }
        settle();
    }

    inline bool asserted(Path const& path)
    {
        uintptr_t at = reg::intmtx::INT_STATUS_1;
        if (path.status_word == 0u)
        {
            at = reg::intmtx::INT_STATUS_0;
        }
        return (r32(at) & path.status_bit) != 0u;
    }

    // INT_EN and the maps have one writer after interrupts_init: service, run with MIE clear on
    // the one HP core, so the read-modify-write needs no lock.
    inline void path_off(Path const& path)
    {
        uintptr_t const en = int_en_of(path);
        r32(en) = r32(en) & ~(1u << path.n);
        r32(path.map) = 0u;
        settle();
    }

    // A path is served PATH_PASSES records at most per call; one still latched after them, or
    // asserted with none, is turned off for good. With `node_1`, stop_node_1() runs for each LP
    // CPU record and for each path turned off that the LP CPU can be recorded on. The first
    // record's line is offered at each power-of-two count until the console takes it, the count's
    // line once it has. print(text, n) answers whether the line was taken. True where a node stop
    // was requested.
    template <typename StopNode1, typename Print>
    bool service(uint32_t status_0, uint32_t status_1, PathState (&state)[PATH_COUNT], bool node_1,
                 StopNode1 stop_node_1, Print print)
    {
        char text[APM_LINE_MAX];
        bool stopped = false;
        for (uint32_t i = 0; i < PATH_COUNT; i++)
        {
            Path const& path = PATHS[i];
            uint32_t word = status_1;
            if (path.status_word == 0u)
            {
                word = status_0;
            }
            PathState& st = state[i];
            if ((word & path.status_bit) == 0u or st.off)
            {
                continue;
            }
            uintptr_t const status_at = reg::apm::path_status(path.gate_base, path.n);
            uint32_t status = r32(status_at) & reg::apm::STATUS_MASK;
            bool off = false;
            if (status == 0u)
            {
                // The entry's snapshot may predate the de-assert of the last clear.
                off = asserted(path) and (r32(status_at) & reg::apm::STATUS_MASK) == 0u;
            }
            uint32_t passes = 0;
            while (status != 0u and passes < PATH_PASSES)
            {
                Record rec = {status, r32(reg::apm::path_info0(path.gate_base, path.n)),
                              r32(reg::apm::path_info1(path.gate_base, path.n))};
                // The TRM does not say a latched record's words hold still until the clear.
                if (r32(reg::apm::path_info0(path.gate_base, path.n)) != rec.info0)
                {
                    rec = read_record(path);
                }
                r32(reg::apm::path_status_clr(path.gate_base, path.n)) = reg::apm::STATUS_CLR;
                settle();
                Outcome outcome = Outcome::REPORTED;
                if (node_1 and master_of(rec.info0) == reg::apm::MASTER_LP_CPU)
                {
                    stop_node_1();
                    outcome = Outcome::NODE_STOP_REQUESTED;
                    stopped = true;
                }
                if (st.records != UINT32_MAX)
                {
                    st.records = st.records + 1u;
                }
                if (st.records == 1u)
                {
                    st.first = rec;
                    st.first_outcome = outcome;
                }
                if ((st.records & (st.records - 1u)) == 0u)
                {
                    size_t n = 0;
                    if (st.told)
                    {
                        n = count_line(text, path, st.records, st.dropped);
                    }
                    else
                    {
                        n = line(text, path, st.first, st.first_outcome);
                    }
                    bool const taken = print(text, n);
                    if (not st.told and taken)
                    {
                        st.told = true;
                    }
                    if (not taken)
                    {
                        st.dropped = st.dropped + 1u;
                    }
                }
                passes++;
                status = r32(status_at) & reg::apm::STATUS_MASK;
                off = status != 0u;
            }
            if (off)
            {
                path_off(path);
                st.off = true;
                bool const unwatched = node_1 and path.lp_cpu;
                if (unwatched)
                {
                    stop_node_1();
                    stopped = true;
                }
                if (not print(text, off_line(text, path, unwatched)))
                {
                    st.dropped = st.dropped + 1u;
                }
            }
        }
        return stopped;
    }
}

#endif
