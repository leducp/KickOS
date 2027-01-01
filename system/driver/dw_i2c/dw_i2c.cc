// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DW_apb_i2c master behind <kickos/driver/i2c.h>; see dw_i2c.h.
//
// Worst cases, the calling thread's preemption apart:
//   bus_open   no wait: kos_periph_disable, kos_periph_enable, two kos_pinmux_set and register stores.
//   bus_close  none either: register stores, two kos_pinmux_set and kos_periph_disable.
//   transfer   cleanup_ns of the device's reported rate past `until`, parked on the notification but
//              for the controller going idle.
//
// What the class leaves to a controller:
//   - It can neither clock SCL alone nor read a line, so bus_open runs no recovery and answers 0 on a
//     held bus. A transfer sees one by its START not going out in START_PERIODS, and is -KOS_EBUSY.
//   - It cannot send an address alone. A list of one zero-length write, the presence probe, goes out
//     as a read of one byte that is dropped; any other zero-length segment is -KOS_ENOTSUP.
//   - A NACK empties the FIFO with no count of what was in it, so `xferred` is a lower bound then.
//
//   1. A command is one byte of the list, so a place in the list counts both.
//   2. An abort empties both FIFOs (DW 4.3.17, IC_RAW_INTR_STAT.TX_ABRT). A level, or a byte, read
//      ahead of the abort's flag may be what it left: neither counts until the flag reads clear.
//   3. With its FIFO empty and no STOP given, the controller holds SCL low (DW 4.3.7.1), and a disable
//      then does not end (DW 4.3.10.3). So an abandoned transaction gets its next command, with a STOP.
//   4. The configuration registers take a write only while the controller is disabled, which is how it
//      rests between two transfers.

#include "dw_i2c.h"

#include <kickos/board_config.h> // KICKOS_CLOCK_USER
#include <kickos/driver/board_lookup.h>
#include <kickos/driver/window.h> // kos_device_block_regs
#include <kickos/io/mmio.h> // r32
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <board_devices.h>
#include <regs/dw_i2c.h>

#include <stdint.h>

namespace kickos::i2c::dw
{
namespace
{
    namespace reg = kickos::dw_i2c;
    namespace board = KICKOS_CHIP_NAMESPACE::board;
    using kickos::driver::board_text_starts;
    using timing::counts_for;

    constexpr char CLASS_NAME[] = "/dev/i2c";
    constexpr uint32_t BUS_PINS = 2u;

    static_assert(KICKOS_CLOCK_USER != 0, "a cancelled thread ends at a clock read that is a system call");

    // The engine takes no receive interrupt: a byte waits for the commands' refill or the STOP, so
    // the receive FIFO holds a whole queue and what was already on the wire.
    static_assert(QUEUE + UNPROVEN <= reg::FIFO_DEPTH);
    constexpr uint32_t REFILL_AT = QUEUE / 2u;

    // kos_i2c_device.prog slots. The clock word is HCNT in 15:0 and LCNT in 31:16; the mode word is
    // SPKLEN in 7:0, SDA_HOLD in 23:8 and IC_CON's speed in 25:24.
    constexpr unsigned PROG_CLOCK = 0u;
    constexpr unsigned PROG_MODE = 1u;

    // UM10204 Rev.7, Table 11: the spike to suppress (tSP), and its note 3, the hold of SDA over SCL's
    // falling edge.
    constexpr uint32_t SPIKE_NS = 50u;
    constexpr uint32_t SDA_HOLD_NS = 300u;

    // DW 4.3.17, IC_SS_SCL_HCNT: a 16-bit counter must reach HCNT + 10 for the bus to be idle.
    constexpr uint32_t HCNT_MAX = 65525u;
    constexpr uint32_t LCNT_MAX = 65535u;

    // What a wait found, where it is no kos_errno of its own.
    constexpr int32_t FOUND = 0;
    constexpr int32_t ABORTED = 1;

    // A byte of the list: its offset, its segment, and how many of the segment remain with it.
    struct Place
    {
        uint32_t at;
        uint32_t seg;
        uint32_t remain;
    };

    // One transfer's view of the controller. The transaction in hand is bytes `first` to `end`.
    // `parks` falls when kos_event_wait refuses this thread, and every later wait polls the clock;
    // `settling` is the cleanup, which outlives that refusal. `cancelled`: any system call ends the
    // thread.
    struct Run
    {
        uintptr_t win;
        struct kos_event event;
        kos_monotonic_t until;
        int64_t period_ns;
        struct kos_bus_seg const* seg;
        uint32_t nseg;
        unsigned char* buf;
        uint32_t len;
        uint32_t first;
        uint32_t end;
        Place next;      // the next command to hand over
        Place store;     // the next byte a read stores, `len` past the last
        uint32_t proven; // the bytes known to be over
        bool parks;
        bool settling;
        bool cancelled;
    };

    uint32_t rd(uintptr_t win, uintptr_t reg)
    {
        return r32(win + reg);
    }

    void wr(uintptr_t win, uintptr_t reg, uint32_t value)
    {
        r32(win + reg) = value;
    }

    kos_monotonic_t periods_from_now(uint32_t periods, int64_t period_ns)
    {
        return kos_after(kos_monotonic_now(), kos_ns(static_cast<int64_t>(periods) * period_ns));
    }

    // Whether `mask` of `reg` clears inside IDLE_PERIODS.
    bool clears(uintptr_t win, uintptr_t reg, uint32_t mask, int64_t period_ns)
    {
        if ((rd(win, reg) & mask) == 0u)
        {
            return true;
        }
        kos_monotonic_t const limit = periods_from_now(IDLE_PERIODS, period_ns);
        bool expired = false;
        while ((rd(win, reg) & mask) != 0u)
        {
            if (expired)
            {
                return false;
            }
            expired = kos_monotonic_now().ns >= limit.ns;
        }
        return true;
    }

    // The fastest setting that does not exceed `hz` with SCL's rise and fall taken as nothing, and
    // whose sides are no shorter than the minima of the mode `hz` asks for. SCL is high for
    // HCNT + SPKLEN + 7 counts and low for LCNT + 1, HCNT being over SPKLEN + 5 and LCNT over
    // SPKLEN + 7 (DW 4.3.14.1).
    int32_t derive_rate(uint32_t clock_hz, uint32_t hz, uint32_t prog[KOS_I2C_PROG_WORDS], uint32_t* reported)
    {
        timing::Scl const min = timing::scl_minima(hz);
        uint32_t const spike = counts_for(clock_hz, SPIKE_NS);
        uint32_t low = counts_for(clock_hz, min.low_ns);
        if (low < spike + 9u)
        {
            low = spike + 9u;
        }
        uint32_t high = counts_for(clock_hz, min.high_ns);
        if (high < 2u * spike + 13u)
        {
            high = 2u * spike + 13u;
        }
        uint32_t const under = static_cast<uint32_t>((static_cast<uint64_t>(clock_hz) + hz - 1u) / hz);
        if (under > low + high)
        {
            // What the minima leave over goes to both sides in their own proportion.
            uint32_t const spare = under - low - high;
            low += static_cast<uint32_t>(static_cast<uint64_t>(spare) * min.low_ns / (min.low_ns + min.high_ns));
            if (low > LCNT_MAX + 1u)
            {
                low = LCNT_MAX + 1u;
            }
            high = under - low;
        }
        if (high - spike - 7u > HCNT_MAX)
        {
            return -KOS_ENOTSUP;
        }

        uint32_t speed = reg::SPEED_STANDARD;
        if (hz > timing::STANDARD_MAX_HZ)
        {
            speed = reg::SPEED_FAST;
        }
        prog[PROG_CLOCK] = (high - spike - 7u) | ((low - 1u) << 16);
        prog[PROG_MODE] = spike | (counts_for(clock_hz, SDA_HOLD_NS) << 8) | (speed << 24);
        *reported = (clock_hz + low + high - 1u) / (low + high);
        return 0;
    }

    // The block through its reset, which lets go of the bus and leaves sources unmasked.
    int32_t reset(uintptr_t win, uint32_t window)
    {
        int32_t rc = kos_periph_disable(window);
        if (rc == 0)
        {
            rc = kos_periph_enable(window);
        }
        if (rc == 0)
        {
            wr(win, reg::REG_INTR_MASK, 0u);
        }
        return rc;
    }

    // Disables the controller. False where a held bus keeps it on, which only its reset ends.
    bool rests(uintptr_t win, int64_t period_ns)
    {
        wr(win, reg::REG_ENABLE, 0u);
        return clears(win, reg::REG_ENABLE_STATUS, reg::ENABLE_STATUS_IC_EN, period_ns);
    }

    void program(uintptr_t win, struct kos_i2c_device const* d)
    {
        uint32_t const mode = d->prog[PROG_MODE];
        uint32_t const speed = (mode >> 24) & 3u;
        uint32_t con = reg::CON_MASTER | reg::CON_SLAVE_DISABLE | reg::CON_RESTART_EN
                       | (speed << reg::CON_SPEED_SHIFT);
        if ((d->mode & KOS_BUS_ADDR_10BIT) != 0u)
        {
            con |= reg::CON_10BIT_MASTER;
        }
        wr(win, reg::REG_CON, con);
        wr(win, reg::REG_TAR, d->addr);
        uintptr_t hcnt = reg::REG_SS_SCL_HCNT;
        uintptr_t lcnt = reg::REG_SS_SCL_LCNT;
        if (speed == reg::SPEED_FAST)
        {
            hcnt = reg::REG_FS_SCL_HCNT;
            lcnt = reg::REG_FS_SCL_LCNT;
        }
        wr(win, hcnt, d->prog[PROG_CLOCK] & 0xFFFFu);
        wr(win, lcnt, d->prog[PROG_CLOCK] >> 16);
        wr(win, reg::REG_FS_SPKLEN, mode & 0xFFu);
        wr(win, reg::REG_SDA_HOLD, (mode >> 8) & 0xFFFFu);
        wr(win, reg::REG_TX_TL, REFILL_AT);
        wr(win, reg::REG_ENABLE, reg::ENABLE_ENABLE);
    }

    // Park until a source of `want` or the abort stands, or `until` passes. The line is a level, so a
    // source raised ahead of its unmasking still interrupts.
    int32_t wait(Run& run, uint32_t want, kos_monotonic_t until)
    {
        bool expired = false;
        while (true)
        {
            uint32_t const raw = rd(run.win, reg::REG_RAW_INTR_STAT);
            if ((raw & reg::INTR_TX_ABRT) != 0u)
            {
                return ABORTED;
            }
            if ((raw & want) != 0u)
            {
                return FOUND;
            }
            if (expired)
            {
                return -KOS_ETIMEDOUT;
            }
            if (not run.parks)
            {
                expired = kos_monotonic_now().ns >= until.ns;
                continue;
            }
            wr(run.win, reg::REG_INTR_MASK, want | reg::INTR_TX_ABRT);
            int const waited = kos_event_wait(run.event, until, nullptr);
            wr(run.win, reg::REG_INTR_MASK, 0u);
            if (waited == -KOS_ETIMEDOUT)
            {
                expired = true;
            }
            else if (waited != 0)
            {
                run.parks = false;
                run.cancelled = waited == -KOS_ECANCELED;
                if (not run.settling)
                {
                    if (waited == -KOS_ECANCELED)
                    {
                        return -KOS_ECANCELED;
                    }
                    return -KOS_EPERM;
                }
            }
        }
    }

    bool reads(Run const& run, uint32_t seg)
    {
        return (run.seg[seg].flags & KOS_BUS_SEG_RD) != 0u;
    }

    // `bytes` further, inside the segment or to the start of the next.
    void step(Run const& run, Place& p, uint32_t bytes)
    {
        p.at += bytes;
        p.remain -= bytes;
        if (p.remain == 0u and p.seg + 1u < run.nseg)
        {
            p.seg++;
            p.remain = run.seg[p.seg].len;
        }
    }

    void to_read(Run const& run, Place& p)
    {
        while (p.at != run.len and not reads(run, p.seg))
        {
            step(run, p, p.remain);
        }
    }

    uint32_t command(Run const& run)
    {
        struct kos_bus_seg const& s = run.seg[run.next.seg];
        uint32_t word = reg::DATA_CMD_READ;
        if (not reads(run, run.next.seg))
        {
            word = run.buf[run.next.at];
        }
        if (run.next.remain == s.len and run.next.at != run.first)
        {
            word |= reg::DATA_CMD_RESTART;
        }
        if (run.next.remain == 1u and (s.flags & KOS_BUS_SEG_STOP) != 0u)
        {
            word |= reg::DATA_CMD_STOP;
        }
        return word;
    }

    // Take what came in, and count what is over. `*level` is how many commands the controller still
    // holds.
    int32_t collect(Run& run, uint32_t* level)
    {
        uint32_t const queued = rd(run.win, reg::REG_TXFLR);
        uint32_t const received = rd(run.win, reg::REG_RXFLR);
        Place store = run.store;
        uint32_t stored = run.proven;
        for (uint32_t i = 0u; i < received and store.at < run.next.at; i++)
        {
            run.buf[store.at] = static_cast<unsigned char>(rd(run.win, reg::REG_DATA_CMD) & reg::DATA_CMD_BYTE);
            stored = store.at + 1u;
            step(run, store, 1u);
            to_read(run, store);
        }
        if ((rd(run.win, reg::REG_RAW_INTR_STAT) & reg::INTR_TX_ABRT) != 0u)
        {
            return ABORTED;
        }
        run.store = store;
        uint32_t proven = run.next.at - queued;
        if (proven < run.first + UNPROVEN)
        {
            proven = run.first;
        }
        else
        {
            proven -= UNPROVEN;
        }
        if (proven < stored)
        {
            proven = stored;
        }
        run.proven = proven;
        *level = queued;
        return FOUND;
    }

    // Collect, and hand over what the queue has room for.
    int32_t serve(Run& run)
    {
        uint32_t queued = 0u;
        int32_t const rc = collect(run, &queued);
        if (rc != FOUND)
        {
            return rc;
        }
        for (uint32_t i = queued; i < QUEUE and run.next.at != run.end; i++)
        {
            wr(run.win, reg::REG_DATA_CMD, command(run));
            step(run, run.next, 1u);
        }
        return FOUND;
    }

    // After a STOP on the wire. False for another master's, seen ahead of this one's START: the
    // controller is still at work, and its own STOP raises the flag again.
    bool stopped(Run& run)
    {
        (void)rd(run.win, reg::REG_CLR_STOP_DET);
        return clears(run.win, reg::REG_STATUS, reg::STATUS_MST_ACTIVITY, run.period_ns);
    }

    // One transaction, from its START to its STOP.
    int32_t transact(Run& run)
    {
        run.first = run.next.at;
        run.proven = run.first;
        run.end = run.first;
        for (uint32_t i = run.next.seg; i < run.nseg; i++)
        {
            run.end += run.seg[i].len;
            if ((run.seg[i].flags & KOS_BUS_SEG_STOP) != 0u)
            {
                break;
            }
        }
        (void)rd(run.win, reg::REG_CLR_INTR);
        int32_t rc = serve(run);
        if (rc == FOUND)
        {
            kos_monotonic_t limit = periods_from_now(START_PERIODS, run.period_ns);
            if (limit.ns > run.until.ns)
            {
                limit = run.until;
            }
            rc = wait(run, reg::INTR_START_DET, limit);
            if (rc == -KOS_ETIMEDOUT and limit.ns < run.until.ns)
            {
                rc = -KOS_EBUSY;
            }
        }
        while (rc == FOUND)
        {
            bool const last = run.next.at == run.end;
            uint32_t want = reg::INTR_TX_EMPTY;
            if (last)
            {
                want = reg::INTR_STOP_DET;
            }
            rc = wait(run, want, run.until);
            if (rc == FOUND)
            {
                rc = serve(run);
            }
            if (rc == FOUND and last and stopped(run))
            {
                if (run.store.at < run.end)
                {
                    return -KOS_EIO; // a read ended with a byte missing
                }
                return FOUND;
            }
        }
        return rc;
    }

    // Wait for this transaction's STOP, through an abort, which ends in one of its own.
    void see_stop(Run& run, kos_monotonic_t limit)
    {
        while (true)
        {
            int32_t const rc = wait(run, reg::INTR_STOP_DET, limit);
            if (rc == ABORTED)
            {
                (void)rd(run.win, reg::REG_CLR_TX_ABRT);
            }
            else if (rc != FOUND or stopped(run))
            {
                return;
            }
        }
    }

    // The SCL periods of the commands handed over and not known to be over.
    uint32_t periods_left(Run const& run, bool ten_bit)
    {
        uint32_t periods = (run.next.at - run.proven) * BYTE_PERIODS + STOP_PERIODS;
        uint32_t start = 0u;
        for (uint32_t i = 0u; i < run.nseg; i++)
        {
            if (start >= run.proven and start < run.next.at)
            {
                periods += address_periods(ten_bit);
            }
            start += run.seg[i].len;
        }
        return periods;
    }

    // The code an abort owes, once the bus is out of it.
    int32_t aborted(Run& run)
    {
        uint32_t const source = rd(run.win, reg::REG_TX_ABRT_SOURCE);
        (void)rd(run.win, reg::REG_CLR_TX_ABRT);
        if ((source & reg::ABRT_ARB_LOST) != 0u)
        {
            // Lost with no START seen: the bus was held.
            if ((rd(run.win, reg::REG_RAW_INTR_STAT) & reg::INTR_START_DET) == 0u)
            {
                return -KOS_EBUSY;
            }
            return -KOS_EAGAIN;
        }
        see_stop(run, periods_from_now(STOP_PERIODS, run.period_ns));
        if ((source & (reg::ABRT_7B_ADDR_NOACK | reg::ABRT_10ADDR1_NOACK | reg::ABRT_10ADDR2_NOACK)) == 0u)
        {
            return -KOS_EIO;
        }
        // An address opens a segment, and every byte ahead of it is over.
        uint32_t start = 0u;
        for (uint32_t i = 0u; i < run.nseg and start < run.proven; i++)
        {
            start += run.seg[i].len;
        }
        run.proven = start;
        return -KOS_ENXIO;
    }

    // End a transaction in the middle. One whose START never went out is withdrawn by the disable.
    void abandon(Run& run, bool ten_bit)
    {
        if ((rd(run.win, reg::REG_RAW_INTR_STAT) & reg::INTR_START_DET) == 0u)
        {
            return;
        }
        uint32_t queued = 0u;
        if (collect(run, &queued) == FOUND and run.next.at != run.end)
        {
            wr(run.win, reg::REG_DATA_CMD, command(run) | reg::DATA_CMD_STOP);
            step(run, run.next, 1u);
        }
        see_stop(run, periods_from_now(periods_left(run, ten_bit), run.period_ns));
    }

    // What a failed open and a close both leave: the pins at their release word, and the block in
    // reset.
    int32_t shut(uintptr_t win, uint32_t window, board::device const* row)
    {
        int32_t result = 0;
        wr(win, reg::REG_INTR_MASK, 0u);
        wr(win, reg::REG_ENABLE, 0u);
        for (uint32_t i = 0u; i < BUS_PINS; i++)
        {
            int32_t const rc = kos_pinmux_set(row->pins[i].pin, row->pins[i].release);
            if (rc != 0 and result == 0)
            {
                result = rc;
            }
        }
        int32_t const gated = kos_periph_disable(window);
        if (result == 0)
        {
            result = gated;
        }
        return result;
    }

    int32_t bring_up(uintptr_t win, uint32_t window, board::device const* row)
    {
        if (kos_periph_clock_hz(window) == 0u)
        {
            return -KOS_ENOTSUP;
        }
        // A block with no clock or still in reset reads back something else.
        wr(win, reg::REG_TX_TL, REFILL_AT);
        if (rd(win, reg::REG_TX_TL) != REFILL_AT or rd(win, reg::REG_INTR_MASK) != 0u)
        {
            return -KOS_EIO;
        }
        for (uint32_t i = 0u; i < BUS_PINS; i++)
        {
            int32_t const rc = kos_pinmux_set(row->pins[i].pin, row->pins[i].select);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }
}

int32_t bus_open_window(struct kos_i2c_bus* b, uint32_t window, char const* device,
                        struct kos_i2c_bus_config const* cfg)
{
    if (cfg->event.bits == 0u)
    {
        return -KOS_EACCES;
    }
    board::device const* const row =
        kickos::driver::board_device_over(board::devices, board::device_count, device);
    if (row == nullptr or row->pin_count != BUS_PINS or not board_text_starts(row->name, CLASS_NAME))
    {
        return -KOS_ENOENT;
    }
    uintptr_t const win = kos_device_block_regs(window, reg::SPAN);
    if (win == 0u)
    {
        return -KOS_EBADF;
    }
    // Whatever ran before may have left it in the middle of a transfer.
    int32_t const started = reset(win, window);
    if (started != 0)
    {
        return started;
    }
    int32_t const failed = bring_up(win, window, row);
    if (failed != 0)
    {
        (void)shut(win, window, row);
        return failed;
    }

    b->regs = win;
    b->window = static_cast<uint16_t>(window);
    b->event = cfg->event;
    b->board = row;
    return 0;
}

int32_t device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                    struct kos_i2c_device_config const* cfg)
{
    uint32_t const clock_hz = kos_periph_clock_hz(b->window);
    if (clock_hz == 0u)
    {
        return -KOS_ENOTSUP;
    }
    uint32_t hz = cfg->hz;
    if (hz > reg::RATE_MAX_HZ)
    {
        hz = reg::RATE_MAX_HZ;
    }
    int32_t const bad = derive_rate(clock_hz, hz, d->prog, &d->hz);
    if (bad != 0)
    {
        return bad;
    }
    d->bus = b;
    d->addr = cfg->addr;
    d->mode = cfg->mode;
    return static_cast<int32_t>(d->hz);
}

int32_t transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                 unsigned char* buf, uint32_t len, kos_monotonic_t until, uint32_t* xferred)
{
    uintptr_t const win = d->bus->regs;
    struct kos_bus_seg const probe = {1u, KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP, 0u};
    unsigned char dropped = 0u;
    Run run = {};
    run.win = win;
    run.event = d->bus->event;
    run.until = until;
    run.period_ns = timing::period_max_ns(d->hz);
    run.seg = seg;
    run.nseg = nseg;
    run.buf = buf;
    run.len = len;
    run.parks = true;
    if (nseg == 1u and len == 0u)
    {
        run.seg = &probe;
        run.buf = &dropped;
        run.len = 1u;
    }
    for (uint32_t i = 0u; i < nseg; i++)
    {
        if (run.seg[i].len == 0u)
        {
            return -KOS_ENOTSUP;
        }
    }
    run.next = {0u, 0u, run.seg[0].len};
    run.store = run.next;
    to_read(run, run.store);

    // Still on, it takes no configuration and would send this list to the device of the last one. A thread
    // cancelled on a held bus leaves it so, and one that ended in the middle of a transfer.
    if ((rd(win, reg::REG_ENABLE_STATUS) & reg::ENABLE_STATUS_IC_EN) != 0u)
    {
        if (not rests(win, run.period_ns))
        {
            int32_t const refused = reset(win, d->bus->window);
            if (refused != 0)
            {
                return refused;
            }
        }
    }
    program(win, d);
    int32_t rc = FOUND;
    while (rc == FOUND and run.next.at != run.len)
    {
        rc = transact(run);
    }
    run.settling = true;
    if (rc == ABORTED)
    {
        rc = aborted(run);
    }
    else if (rc != FOUND and rc != -KOS_EBUSY)
    {
        abandon(run, (d->mode & KOS_BUS_ADDR_10BIT) != 0u);
    }
    // A controller left on here is the next transfer's to reset.
    if (not rests(win, run.period_ns) and not run.cancelled)
    {
        (void)reset(win, d->bus->window);
    }
    if (rc != FOUND)
    {
        if (len != 0u)
        {
            *xferred = run.proven;
        }
        return rc;
    }
    *xferred = len;
    return static_cast<int32_t>(len);
}

int32_t bus_close(struct kos_i2c_bus* b)
{
    return shut(b->regs, b->window, static_cast<board::device const*>(b->board));
}
}
