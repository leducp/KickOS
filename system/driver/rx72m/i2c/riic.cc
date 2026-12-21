// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RX72M RIICa engine of the I2C class <kickos/driver/i2c.h>: one channel's bring-up and an
// interrupt-paced master. It serves any of the three channels, as the board device names it.
//
// Register facts are from the RX72M Group User's Manual: Hardware (R01UH0804EJ0120, Rev.1.20)
// sec.43. The register file is byte-mapped, 8-bit access only.
//
// Worst cases, the calling thread's preemption apart:
//   bus_open   OPEN_WAIT_NS, spent polling the clock: no interrupt marks the end of an
//              additional SCL or times a step of the hand-driven STOP. Beside it
//              kos_periph_enable, two kos_pinmux_set and the register stores.
//   bus_close  no wait: register stores, two kos_pinmux_set and kos_periph_disable.
//   transfer   cleanup_ns of the device's reported rate past `until`: the bytes the
//              controller already holds, the STOP and the bus free time of an abandoned
//              transaction, parked on the notification but for the last.
//
// A NACK is placed exactly: ICFER.NACKE suspends the transfer on it (sec.43.2.10, NACKF and
// TDRE notes), so ICDRT keeps the byte it held and `xferred` is the refused byte's position.
//
// PCLKB is set once at boot on this chip, so a handle's words stay true and no transfer
// compares the clock.
//
// A STOP is followed by its bus free time, polling the clock for one SCL period at most:
// ICCR2.BBSY falls one ICBRL count after the STOP (sec.43.2.2, Fig.43.37) and nothing signals it.
//
//   1. ICFER.TMOE stays 0. The controller's own timeout would end a stretched clock with a
//      flag the class gives no code, so `until` is the one bound on it.
//   2. ICMR3.ACKBT takes a write only when ICMR3.ACKWP was already 1 in an earlier store
//      (sec.43.2.5 Note 1). ACKWP is raised at the top of a transaction and carried by every
//      ICMR3 store after it.
//   3. With ICMR3.WAIT 0 a receiver shifts the next byte in as soon as one is delivered, and
//      holds SCL before that byte's acknowledge until ICDRR is read (sec.43.2.16, sec.43.8.3,
//      Fig.43.31). So the NACK ending a read is armed before the read of the byte ahead of the
//      last, and WAIT, which stops the clock after the last byte, one read before that
//      (sec.43.3.4(5), Fig.43.10).
//   4. A whole-register write of 0 to ICCR1 pulls both bus lines low: it clears SOWP in the
//      same store that clears SCLO and SDAO (sec.43.2.1). Every store here starts from
//      ICCR1_IDLE, which keeps SOWP set, except the four of manual_stop.

#include "riic.h"

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/window.h> // kos_device_block_regs
#include <kickos/io/mmio.h> // r8
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <board_devices.h>
#include <regs/riic.h>

#include <stdint.h>

namespace kickos::i2c::riic
{
namespace
{
    namespace rr = kickos::rx::reg::riic;
    namespace board = kickos::rx::board;
    using kickos::driver::board_text_starts;

    // kos_i2c_device.prog slots. The rate word packs CKS in bits 2:0, ICBRH in 12:8, ICBRL in
    // 20:16 and ICFER.FMPE in bit 24.
    constexpr unsigned PROG_RATE = 0u;
    constexpr uint32_t RATE_FMP = 1u << 24;

    constexpr char CLASS_NAME[] = "/dev/i2c";
    constexpr char BLOCK[] = "/raw/riic";
    constexpr char FMP_CHANNEL[] = "/raw/riic0";

    constexpr uint32_t BUS_PINS = 2u;
    constexpr uint32_t PORT_PINS = 8u;

    // NALE and SALE are 0: with MALE down too, as the line recovery needs, no arbitration-lost
    // source is live. NACKE suspends a transfer on a NACK.
    constexpr uint8_t FUNCTION_ENABLE =
        rr::ICFER_SCLE | rr::ICFER_NFE | rr::ICFER_NACKE | rr::ICFER_MALE;

    constexpr uint8_t ALL_FLAGS = rr::ICSR2_NACKF | rr::ICSR2_STOP | rr::ICSR2_START | rr::ICSR2_AL
                                  | rr::ICSR2_TMOF;

    constexpr unsigned RECOVER_PULSES = 9u;
    // One additional SCL takes one period (sec.43.11.2).
    constexpr uint32_t PULSE_WAIT_PERIODS = 2u;
    // A STOP attempt that fails leaves SDA low, so a pulse separates any two of them.
    constexpr unsigned STOP_ATTEMPTS = RECOVER_PULSES + 1u;
    constexpr unsigned STOP_STEPS = 4u;
    static_assert(RECOVER_PULSES * PULSE_WAIT_PERIODS + STOP_ATTEMPTS * (STOP_STEPS / 2u)
                  == OPEN_WAIT_PERIODS);

    // An abandoned transmitter still sends the byte in ICDRS and the one in ICDRT.
    constexpr uint32_t BYTE_PERIODS = 9u;
    constexpr uint32_t DRAIN_PERIODS = 2u * BYTE_PERIODS;
    // Fig.43.37: an ICBRL count, an ICBRH count and the setup time from the request to the STOP.
    constexpr uint32_t STOP_PERIODS = 3u;
    constexpr uint32_t FREE_PERIODS = 1u;
    static_assert(DRAIN_PERIODS + STOP_PERIODS + FREE_PERIODS == CLEANUP_PERIODS);

    // SCL low and high minima, in nanoseconds (NXP UM10204 Rev.7 sec.6.1, Table 11, tLOW and
    // tHIGH).
    constexpr uint32_t LOW_STANDARD_NS = 4700u;
    constexpr uint32_t HIGH_STANDARD_NS = 4000u;
    constexpr uint32_t LOW_FAST_NS = 1300u;
    constexpr uint32_t HIGH_FAST_NS = 600u;
    constexpr uint32_t LOW_FMP_NS = 500u;
    constexpr uint32_t HIGH_FMP_NS = 260u;

    // sec.43.2.13 and sec.43.2.14 both require a value at least one above the noise filter's
    // stage count, and FUNCTION_ENABLE keeps NFE set with ICMR3.NF at its one-stage reset.
    constexpr uint32_t ICBR_MIN = 2u;
    constexpr uint32_t ICBR_MAX = 31u;
    constexpr uint32_t SIDE_MIN = ICBR_MIN + 1u;
    constexpr uint32_t SIDE_MAX = ICBR_MAX + 1u;

    constexpr int64_t NS_PER_S = 1000000000;

    // What a wait found, where it is no kos_errno of its own.
    constexpr int32_t FOUND = 0;
    constexpr int32_t NACK = 1;

    // One transaction's view of the channel. `issued` counts the bytes handed to ICDRT since the
    // last START or restart, `address` how many of them are address bytes. `parks` falls when
    // kos_notify_wait refuses this thread, and every later wait polls the clock; `settling` is
    // the cleanup, which outlives that refusal.
    struct Run
    {
        uintptr_t win;
        uint32_t note;
        kos_monotonic_t until;
        uint32_t issued;
        uint32_t address;
        uint8_t status; // ICSR2 as the last wait read it
        bool parks;
        bool settling;
    };

    constexpr uint32_t rate_word(uint32_t cks, uint32_t brh, uint32_t brl)
    {
        return cks | (brh << 8) | (brl << 16);
    }

    uint32_t live_rate_word(uintptr_t win)
    {
        uint32_t const cks =
            static_cast<uint32_t>(r8(win + rr::ICMR1) & rr::ICMR1_CKS_MASK) >> rr::ICMR1_CKS_SHIFT;
        uint32_t word = rate_word(cks, r8(win + rr::ICBRH) & rr::ICBR_MASK,
                                  r8(win + rr::ICBRL) & rr::ICBR_MASK);
        if ((r8(win + rr::ICFER) & rr::ICFER_FMPE) != 0u)
        {
            word |= RATE_FMP;
        }
        return word;
    }

    // A flag is cleared by writing 0 to a bit that read 1; writing 1 to one that read 0 does
    // not set it (sec.43.2.10).
    void status_clear(uintptr_t win, uint8_t mask)
    {
        uint8_t const s = r8(win + rr::ICSR2);
        r8(win + rr::ICSR2) = static_cast<uint8_t>(s & ~mask);
    }

    void icmr3_update(uintptr_t win, uint8_t set, uint8_t clear)
    {
        uint8_t const v = r8(win + rr::ICMR3);
        r8(win + rr::ICMR3) = static_cast<uint8_t>((v | set | rr::ICMR3_ACKWP) & ~clear);
    }

    void divider_store(uintptr_t win, uint32_t rate)
    {
        r8(win + rr::ICMR1) =
            static_cast<uint8_t>(((rate & 0x07u) << rr::ICMR1_CKS_SHIFT) | rr::ICMR1_BCWP);
        r8(win + rr::ICBRH) = static_cast<uint8_t>(rr::ICBR_RESERVED | ((rate >> 8) & rr::ICBR_MASK));
        r8(win + rr::ICBRL) = static_cast<uint8_t>(rr::ICBR_RESERVED | ((rate >> 16) & rr::ICBR_MASK));
        // sec.43.2.6: FMPE is 1 for a Fast-mode Plus rate and 0 for every other.
        uint8_t function = FUNCTION_ENABLE;
        if ((rate & RATE_FMP) != 0u)
        {
            function |= rr::ICFER_FMPE;
        }
        r8(win + rr::ICFER) = function;
    }

    // Fig.43.4 fixes the order and which step is last: ICE=0, IICRST=1, ICE=1, every setting,
    // IICRST=0. The first two are an RIIC reset, which clears BBSY with every register.
    void program(uintptr_t win, uint32_t rate)
    {
        r8(win + rr::ICCR1) = rr::ICCR1_IDLE;
        r8(win + rr::ICCR1) = static_cast<uint8_t>(rr::ICCR1_IDLE | rr::ICCR1_IICRST);
        r8(win + rr::ICCR1) =
            static_cast<uint8_t>(rr::ICCR1_IDLE | rr::ICCR1_IICRST | rr::ICCR1_ICE);

        // ICSER resets to 0x09, the general call and own address 0 enabled: a master that never
        // writes it answers as a slave at address 0x00.
        r8(win + rr::ICSER) = 0u;
        divider_store(win, rate);
        r8(win + rr::ICIER) = rr::ICIER_NONE;

        r8(win + rr::ICCR1) = static_cast<uint8_t>(rr::ICCR1_IDLE | rr::ICCR1_ICE);
    }

    // Counts of `phi` that last `ns` at least.
    uint32_t counts_for(uint32_t phi, uint32_t ns)
    {
        uint64_t const scaled = static_cast<uint64_t>(phi) * ns + static_cast<uint64_t>(NS_PER_S - 1);
        return static_cast<uint32_t>(scaled / static_cast<uint64_t>(NS_PER_S));
    }

    // The fastest setting that does not exceed `hz` with SCL's rise and fall taken as nothing,
    // and whose counted low and high periods are no shorter than the I2C-bus minima of the
    // mode `hz` asks for, as every row of Table 43.5 is. The rate formula (sec.43.2.14) adds the
    // two edges to the counted period, so a bus only ever runs under `*reported`.
    int32_t derive_rate(uint32_t pclkb, uint32_t hz, uint32_t* word, uint32_t* reported)
    {
        uint32_t low_ns = LOW_FMP_NS;
        uint32_t high_ns = HIGH_FMP_NS;
        uint32_t mode = RATE_FMP;
        if (hz <= STANDARD_MAX_HZ)
        {
            low_ns = LOW_STANDARD_NS;
            high_ns = HIGH_STANDARD_NS;
            mode = 0u;
        }
        else if (hz <= FAST_MAX_HZ)
        {
            low_ns = LOW_FAST_NS;
            high_ns = HIGH_FAST_NS;
            mode = 0u;
        }

        bool found = false;
        uint32_t best_phi = 0u;
        uint32_t best_n = 1u;
        for (uint32_t cks = 0u; cks < 8u; cks++)
        {
            uint32_t const phi = pclkb >> cks;
            if (phi == 0u)
            {
                break;
            }
            uint32_t low_min = counts_for(phi, low_ns);
            if (low_min < SIDE_MIN)
            {
                low_min = SIDE_MIN;
            }
            uint32_t high_min = counts_for(phi, high_ns);
            if (high_min < SIDE_MIN)
            {
                high_min = SIDE_MIN;
            }
            if (low_min > SIDE_MAX or high_min > SIDE_MAX)
            {
                continue;
            }
            uint32_t n = low_min + high_min;
            uint32_t const under = static_cast<uint32_t>(
                (static_cast<uint64_t>(phi) + hz - 1u) / hz);
            if (n < under)
            {
                n = under;
            }
            if (n > 2u * SIDE_MAX)
            {
                continue;
            }
            // phi / n against best_phi / best_n.
            if (found
                and static_cast<uint64_t>(phi) * best_n <= static_cast<uint64_t>(best_phi) * n)
            {
                continue;
            }

            // What the minima leave over goes to both sides in their own proportion.
            uint32_t const spare = n - low_min - high_min;
            uint32_t low = low_min
                           + static_cast<uint32_t>((static_cast<uint64_t>(spare) * low_ns)
                                                   / (low_ns + high_ns));
            if (low > SIDE_MAX)
            {
                low = SIDE_MAX;
            }
            uint32_t high = n - low;
            if (high > SIDE_MAX)
            {
                high = SIDE_MAX;
                low = n - high;
            }
            found = true;
            best_phi = phi;
            best_n = n;
            *word = rate_word(cks, high - 1u, low - 1u) | mode;
        }
        if (not found)
        {
            return -KOS_ENOTSUP;
        }
        *reported = static_cast<uint32_t>((static_cast<uint64_t>(best_phi) + best_n - 1u) / best_n);
        return 0;
    }

    bool lines_free(uintptr_t win)
    {
        uint8_t const both = rr::ICCR1_SCLI | rr::ICCR1_SDAI;
        return (r8(win + rr::ICCR1) & both) == both;
    }

    bool bus_busy(uintptr_t win)
    {
        return (r8(win + rr::ICCR2) & rr::ICCR2_BBSY) != 0u;
    }

    void spin_until(kos_monotonic_t t)
    {
        while (kos_monotonic_now().ns < t.ns)
        {
        }
    }

    kos_monotonic_t periods_from_now(uint32_t periods, int64_t period_ns)
    {
        return kos_after(kos_monotonic_now(), kos_ns(static_cast<int64_t>(periods) * period_ns));
    }

    // sec.43.2.2, BBSY: it stays 1 for the bus free time after a STOP, and a START asked for
    // meanwhile is refused as a held bus.
    void bus_free_wait(uintptr_t win, int64_t period_ns)
    {
        kos_monotonic_t const limit = periods_from_now(FREE_PERIODS, period_ns);
        while (bus_busy(win))
        {
            if (kos_monotonic_now().ns >= limit.ns)
            {
                break;
            }
        }
    }

    // The board row numbers a pin by its bit along the port register row, the port index
    // times 8 plus the pin.
    int32_t route(board::device_pin const& pin, uint32_t word)
    {
        return kos_pinmux_set(pin.bit / PORT_PINS, pin.bit % PORT_PINS, word);
    }

    // sec.43.11.2: one extra SCL per write, the bit clears itself.
    void clock_pulse(uintptr_t win, int64_t period_ns)
    {
        r8(win + rr::ICCR1) = static_cast<uint8_t>(rr::ICCR1_IDLE | rr::ICCR1_ICE | rr::ICCR1_CLO);
        kos_monotonic_t const limit = periods_from_now(PULSE_WAIT_PERIODS, period_ns);
        while ((r8(win + rr::ICCR1) & rr::ICCR1_CLO) != 0u)
        {
            if (kos_monotonic_now().ns >= limit.ns)
            {
                break;
            }
        }
    }

    // A STOP driven on the pins through SCLO and SDAO, which a store reaches only with SOWP 0
    // in it (sec.43.2.1). The request bit ICCR2.SP cannot serve: it needs this node to master
    // a busy bus (sec.43.2.2). SDA falls while SCL is low, so no START goes out first.
    void manual_stop(uintptr_t win, int64_t period_ns)
    {
        uint8_t const steps[STOP_STEPS] = {
            static_cast<uint8_t>(rr::ICCR1_ICE | rr::ICCR1_SDAO),                  // SCL low
            rr::ICCR1_ICE,                                                         // SDA low
            static_cast<uint8_t>(rr::ICCR1_ICE | rr::ICCR1_SCLO),                  // SCL high
            static_cast<uint8_t>(rr::ICCR1_ICE | rr::ICCR1_SCLO | rr::ICCR1_SDAO), // SDA high
        };
        for (unsigned i = 0u; i < STOP_STEPS; i++)
        {
            r8(win + rr::ICCR1) = steps[i];
            spin_until(kos_after(kos_monotonic_now(), kos_ns((period_ns + 1) / 2)));
        }
        r8(win + rr::ICCR1) = static_cast<uint8_t>(rr::ICCR1_IDLE | rr::ICCR1_ICE);
    }

    // The line recovery: an additional SCL while SDA reads low, RECOVER_PULSES at most, and a
    // STOP each time SDA reads high, until one leaves both lines released. A device stopped in
    // the middle of a byte it sends can take SDA back on the STOP's own clock.
    //
    // sec.43.11.2 gives CLO two conditions outside master mode: BBSY 0, and no device holding
    // SCL low. It asks for MALE down as well.
    void recover(uintptr_t win, int64_t period_ns)
    {
        uint8_t const fer = r8(win + rr::ICFER);
        r8(win + rr::ICFER) = static_cast<uint8_t>(fer & ~rr::ICFER_MALE);
        unsigned pulses = 0u;
        unsigned stops = 0u;
        while (true)
        {
            uint8_t const lines = r8(win + rr::ICCR1);
            if ((lines & rr::ICCR1_SCLI) == 0u or bus_busy(win))
            {
                break;
            }
            if ((lines & rr::ICCR1_SDAI) != 0u)
            {
                if (stops == STOP_ATTEMPTS)
                {
                    break;
                }
                manual_stop(win, period_ns);
                stops++;
                if (lines_free(win))
                {
                    break;
                }
            }
            else
            {
                if (pulses == RECOVER_PULSES)
                {
                    break;
                }
                clock_pulse(win, period_ns);
                pulses++;
            }
        }
        r8(win + rr::ICFER) = fer;
    }

    // What a failed open and a close both leave: the pins at their release word, the channel in
    // its reset state and the block in module stop. The pins go first: sec.43.2.1 asks that
    // none be assigned to the RIIC while ICE is 0.
    int32_t shut(uintptr_t win, uint32_t window, board::device const* row)
    {
        int32_t result = 0;
        r8(win + rr::ICIER) = rr::ICIER_NONE;
        for (uint32_t i = 0u; i < BUS_PINS; i++)
        {
            int32_t const rc = route(row->pins[i], row->pins[i].release);
            if (rc != 0 and result == 0)
            {
                result = rc;
            }
        }
        r8(win + rr::ICCR1) = static_cast<uint8_t>(rr::ICCR1_IDLE | rr::ICCR1_IICRST);
        r8(win + rr::ICCR1) = rr::ICCR1_IDLE;
        int32_t const gated = kos_periph_disable(window);
        if (result == 0)
        {
            result = gated;
        }
        return result;
    }

    // Park until a flag of `want` or `fail` stands, or `until` passes. Each enable sits at its
    // flag's bit, so the mask is the ICIER word.
    //
    // The enables are stored and the flags read once more before the park: TXI and RXI are
    // edge-detected (Table 43.6), and a flag that rose before its enable may raise no edge.
    // They are cleared after every wake, which withdraws the level requests TEI and EEI and
    // drops a TXI or RXI request retained inside the module (sec.43.13.1).
    int32_t wait_flags(Run& run, uint8_t want, uint8_t fail, kos_monotonic_t until)
    {
        uintptr_t const win = run.win;
        bool expired = false;
        while (true)
        {
            uint8_t const s = r8(win + rr::ICSR2);
            run.status = s;
            if ((s & fail & rr::ICSR2_AL) != 0u)
            {
                return -KOS_EAGAIN;
            }
            if ((s & fail & rr::ICSR2_NACKF) != 0u)
            {
                return NACK;
            }
            if ((s & want) != 0u)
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
            r8(win + rr::ICIER) = static_cast<uint8_t>(want | fail);
            int waited = 0;
            if ((r8(win + rr::ICSR2) & (want | fail)) == 0u)
            {
                waited = kos_notify_wait(run.note, until, nullptr);
            }
            r8(win + rr::ICIER) = rr::ICIER_NONE;
            if (waited == -KOS_ETIMEDOUT)
            {
                expired = true;
            }
            else if (waited != 0)
            {
                run.parks = false;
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

    // How many of the bytes handed to ICDRT the device is known to have acknowledged. The byte
    // in the shift register is unproven, and so is one still in ICDRT: TDRE clear says the
    // last byte written never left it (sec.43.2.10, TDRE note). After a NACK this is the
    // refused byte's position.
    uint32_t confirmed(Run const& run)
    {
        uint32_t count = run.issued;
        if (count != 0u)
        {
            count--;
        }
        if ((run.status & rr::ICSR2_TDRE) == 0u and count != 0u)
        {
            count--;
        }
        return count;
    }

    // The code a failed write owes, and the payload bytes of its segment it proved.
    int32_t write_failure(Run const& run, int32_t rc, uint32_t* moved)
    {
        uint32_t const proven = confirmed(run);
        *moved = 0u;
        if (proven > run.address)
        {
            *moved = proven - run.address;
        }
        if (rc != NACK)
        {
            return rc;
        }
        if (proven < run.address)
        {
            return -KOS_ENXIO;
        }
        return -KOS_EIO;
    }

    int32_t put_byte(Run& run, uint8_t v, uint8_t fail)
    {
        int32_t const rc = wait_flags(run, rr::ICSR2_TDRE, fail, run.until);
        if (rc != FOUND)
        {
            return rc;
        }
        r8(run.win + rr::ICDRT) = v;
        run.issued++;
        return FOUND;
    }

    // sec.43.2.2: RS is honoured with BBSY and MST both set, in either direction. Its caller
    // has just seen TEND or holds the last read byte, so no stop is in flight.
    int32_t restart_request(Run& run)
    {
        uint8_t const c = r8(run.win + rr::ICCR2);
        uint8_t const need = rr::ICCR2_BBSY | rr::ICCR2_MST;
        if ((c & need) != need)
        {
            return -KOS_EIO; // mastership went with no arbitration-lost flag
        }
        status_clear(run.win, rr::ICSR2_START);
        r8(run.win + rr::ICCR2) = rr::ICCR2_RS;
        run.issued = 0u;
        return FOUND;
    }

    // TDRE already stands from the byte before the restart, so the address waits on the START
    // flag, which the condition raises once it is on the wire (sec.43.2.10).
    int32_t restart_wait(Run& run)
    {
        return wait_flags(run, rr::ICSR2_START, rr::ICSR2_AL, run.until);
    }

    int32_t restart_condition(Run& run)
    {
        int32_t const rc = restart_request(run);
        if (rc != FOUND)
        {
            return rc;
        }
        return restart_wait(run);
    }

    // sec.43.3.3(2): ST needs BBSY clear, and raising it with BBSY set is itself an
    // arbitration-lost source. Hardware sets BBSY, START, MST and TRS and clears ST.
    int32_t start_condition(Run& run)
    {
        if (bus_busy(run.win) or not lines_free(run.win))
        {
            return -KOS_EBUSY;
        }
        status_clear(run.win, rr::ICSR2_START | rr::ICSR2_STOP | rr::ICSR2_NACKF);
        r8(run.win + rr::ICCR2) = rr::ICCR2_ST;
        run.issued = 0u;
        return FOUND;
    }

    // Hardware peels R/W# out of bit 0 and drives TRS itself at the ninth rising edge
    // (sec.43.3.3(3)).
    //
    // A 10-bit read has no addressing byte of its own (sec.43.3.4(3)): the full address goes
    // out in the write direction first, and only a restart then makes 11110xx1 select for
    // reading. So an unlatched read segment issues a restart the segment list did not ask
    // for; `latched` records that an earlier write in this transaction already did it.
    //
    // Every NACK this returns is an address NACK. A write's address NACK can also show at its
    // first data byte or at TEND, where write_failure places it.
    int32_t address_phase(Run& run, struct kos_i2c_device const* d, bool rd, bool* latched)
    {
        uint8_t const fail = rr::ICSR2_NACKF | rr::ICSR2_AL;
        uint8_t rw = 0u;
        if (rd)
        {
            rw = 1u;
        }

        if ((d->mode & KOS_BUS_ADDR_10BIT) == 0u)
        {
            run.address = 1u;
            int32_t const rc = put_byte(run, static_cast<uint8_t>((d->addr << 1) | rw), rr::ICSR2_AL);
            if (rc != FOUND or not rd)
            {
                return rc;
            }
            return wait_flags(run, rr::ICSR2_RDRF, fail, run.until);
        }

        uint8_t const head = static_cast<uint8_t>(0xF0u | ((d->addr >> 7) & 0x06u));
        uint8_t const low = static_cast<uint8_t>(d->addr & 0xFFu);
        run.address = 2u;
        if (not rd)
        {
            int32_t rc = put_byte(run, head, rr::ICSR2_AL);
            if (rc == FOUND)
            {
                rc = put_byte(run, low, fail);
            }
            if (rc == FOUND)
            {
                *latched = true;
            }
            return rc;
        }

        if (not *latched)
        {
            int32_t rc = put_byte(run, head, rr::ICSR2_AL);
            if (rc == FOUND)
            {
                rc = put_byte(run, low, fail);
            }
            if (rc == FOUND)
            {
                rc = wait_flags(run, rr::ICSR2_TEND, fail, run.until);
            }
            if (rc == FOUND)
            {
                rc = restart_condition(run);
            }
            if (rc != FOUND)
            {
                return rc;
            }
            *latched = true;
        }
        run.address = 1u;
        int32_t const rc = put_byte(run, static_cast<uint8_t>(head | 1u), rr::ICSR2_AL);
        if (rc != FOUND)
        {
            return rc;
        }
        return wait_flags(run, rr::ICSR2_RDRF, fail, run.until);
    }

    int32_t stop_condition(Run& run, int64_t period_ns)
    {
        int32_t const rc = wait_flags(run, rr::ICSR2_STOP, 0u, run.until);
        if (rc != FOUND)
        {
            return rc;
        }
        // sec.43.3.3(7): a NACKF left standing blocks the data path of the next transfer.
        status_clear(run.win, rr::ICSR2_STOP | rr::ICSR2_NACKF);
        bus_free_wait(run.win, period_ns);
        return FOUND;
    }

    int32_t write_segment(Run& run, unsigned char const* p, uint32_t n, bool stop, int64_t period_ns,
                          uint32_t* moved)
    {
        uint8_t const fail = rr::ICSR2_NACKF | rr::ICSR2_AL;
        *moved = 0u;
        for (uint32_t k = 0u; k < n; k++)
        {
            int32_t const rc = put_byte(run, p[k], fail);
            if (rc != FOUND)
            {
                return write_failure(run, rc, moved);
            }
        }
        // TEND, not TDRE: the last byte has left the shift register with its acknowledge over,
        // the manual's precondition for both SP and RS (sec.43.3.3(5)).
        int32_t const rc = wait_flags(run, rr::ICSR2_TEND, fail, run.until);
        if (rc != FOUND)
        {
            return write_failure(run, rc, moved);
        }
        *moved = n;
        if (not stop)
        {
            return FOUND;
        }
        status_clear(run.win, rr::ICSR2_STOP);
        r8(run.win + rr::ICCR2) = rr::ICCR2_SP;
        return stop_condition(run, period_ns);
    }

    // sec.43.3.4 with Fig.43.9 and Fig.43.10. There are n+1 reads of ICDRR: read 0 is the
    // dummy that starts reception, read k yields byte k. WAIT goes up before read n-2 and
    // ACKBT before read n-1, fact 3 above; for n == 1 both land on the dummy read, Fig.43.9's
    // one-byte branch.
    //
    // A segment that continues asks for its restart where sec.43.3.4(7) asks for the stop, under
    // the low-hold the last byte ends in and before the read that releases it. The manual
    // draws no restart out of receive mode; sec.43.2.2 gives RS the same two conditions in
    // both directions, BBSY and MST, and sec.43.10.2 starts it from SCL low.
    int32_t read_segment(Run& run, unsigned char* p, uint32_t n, bool stop, int64_t period_ns,
                         uint32_t* moved)
    {
        uintptr_t const win = run.win;
        *moved = 0u;
        uint32_t wait_at = 0u;
        if (n >= 2u)
        {
            wait_at = n - 2u;
        }
        uint32_t const nack_at = n - 1u;

        for (uint32_t k = 0u; k <= n; k++)
        {
            // This master's own NACK goes out through ACKBT and, with NALE clear, raises no
            // flag.
            int32_t rc = wait_flags(run, rr::ICSR2_RDRF, rr::ICSR2_AL, run.until);
            if (rc != FOUND)
            {
                return rc;
            }
            if (k == wait_at)
            {
                icmr3_update(win, rr::ICMR3_WAIT, 0u);
            }
            if (k == nack_at)
            {
                icmr3_update(win, rr::ICMR3_ACKBT, 0u);
            }
            if (k == n)
            {
                if (stop)
                {
                    status_clear(win, rr::ICSR2_STOP);
                    r8(win + rr::ICCR2) = rr::ICCR2_SP;
                }
                else
                {
                    rc = restart_request(run);
                }
                if (rc != FOUND)
                {
                    return rc;
                }
            }
            uint8_t const v = r8(win + rr::ICDRR); // releases the low-hold and clears RDRF
            if (k != 0u)
            {
                p[k - 1u] = v;
                *moved = k;
            }
        }
        if (stop)
        {
            icmr3_update(win, 0u, rr::ICMR3_WAIT);
            return stop_condition(run, period_ns);
        }
        // Table 43.7: a restart retains ACKBT, which would refuse the first byte of a read
        // that follows.
        icmr3_update(win, 0u, rr::ICMR3_WAIT | rr::ICMR3_ACKBT);
        return restart_wait(run);
    }

    // End an abandoned transaction: a STOP where this node still masters the bus, and the
    // channel's reset where the STOP does not show inside the cleanup. No SCL pulse.
    void abandon(Run& run, struct kos_i2c_device const* d)
    {
        uintptr_t const win = run.win;
        int64_t const period_ns = period_max_ns(d->hz);
        uint8_t const c = r8(win + rr::ICCR2);
        uint8_t const owned = rr::ICCR2_BBSY | rr::ICCR2_MST;
        bool settled = false;
        run.settling = true;
        if ((c & owned) != owned)
        {
            r8(win + rr::ICCR2) = 0u; // a START request the bus never granted (sec.43.2.2, ST)
            settled = true;
        }
        else if ((c & rr::ICCR2_RS) == 0u) // sec.43.2.2: no SP while a restart is generated
        {
            bool const sends = (c & rr::ICCR2_TRS) != 0u;
            int32_t ready = FOUND;
            uint32_t stop_periods = STOP_PERIODS;
            if (sends)
            {
                // SP is for a transmitter whose last byte is over (sec.43.3.3(5)).
                ready = wait_flags(run, rr::ICSR2_TEND | rr::ICSR2_NACKF, rr::ICSR2_AL,
                                   periods_from_now(DRAIN_PERIODS, period_ns));
            }
            else
            {
                stop_periods += BYTE_PERIODS;
            }
            if (ready == FOUND)
            {
                status_clear(win, rr::ICSR2_STOP);
                r8(win + rr::ICCR2) = rr::ICCR2_SP;
                if (not sends)
                {
                    // A receiver holds SCL low on a full ICDRR, and the read is what lets the
                    // STOP out (sec.43.3.4(7)). ACKBT ends the device's turn, and with WAIT
                    // down the byte in flight ends in no low-hold (sec.43.8.3 (1)).
                    icmr3_update(win, rr::ICMR3_ACKBT, rr::ICMR3_WAIT);
                    (void)static_cast<uint8_t>(r8(win + rr::ICDRR));
                }
                if (wait_flags(run, rr::ICSR2_STOP, 0u, periods_from_now(stop_periods, period_ns))
                    == FOUND)
                {
                    bus_free_wait(win, period_ns);
                    settled = true;
                }
            }
            else if (ready == -KOS_EAGAIN)
            {
                settled = true; // the bus is the winner's
            }
        }
        if (not settled)
        {
            program(win, d->prog[PROG_RATE]);
        }
        status_clear(win, ALL_FLAGS);
        icmr3_update(win, 0u, rr::ICMR3_ACKBT | rr::ICMR3_WAIT);
    }

    // Put the device's profile in the divider, under the internal reset: it keeps ICE, the
    // pins and BBSY, where the RIIC reset drops all three (sec.43.11.3, Table 43.7).
    int32_t apply_rate(uintptr_t win, uint32_t rate)
    {
        if (live_rate_word(win) == rate)
        {
            return 0;
        }
        if (bus_busy(win))
        {
            return -KOS_EBUSY;
        }
        r8(win + rr::ICCR1) =
            static_cast<uint8_t>(rr::ICCR1_IDLE | rr::ICCR1_ICE | rr::ICCR1_IICRST);
        divider_store(win, rate);
        r8(win + rr::ICCR1) = static_cast<uint8_t>(rr::ICCR1_IDLE | rr::ICCR1_ICE);
        return 0;
    }

    // The channel started on the recovery profile, its pins routed and the line recovery run.
    // sec.43.16.2: a TXI or RXI request the ICU still holds is dropped with ICE 0 and the
    // enables read back 0, before the channel starts.
    int32_t bring_up(uintptr_t win, uint32_t window, board::device const* row,
                     struct kos_i2c_bus_config const* cfg)
    {
        uint32_t const pclkb = kos_periph_clock_hz(window);
        if (pclkb == 0u)
        {
            return -KOS_ENOTSUP;
        }
        uint32_t rate = 0u;
        uint32_t hz = 0u;
        int32_t rc = derive_rate(pclkb, RECOVERY_HZ, &rate, &hz);
        if (rc != 0)
        {
            return rc;
        }
        int64_t const period_ns = NS_PER_S / static_cast<int64_t>(hz) + 1;
        if (static_cast<int64_t>(OPEN_WAIT_PERIODS) * period_ns > OPEN_WAIT_NS)
        {
            return -KOS_ENOTSUP;
        }

        r8(win + rr::ICCR1) = rr::ICCR1_IDLE;
        r8(win + rr::ICIER) = rr::ICIER_NONE;
        if (r8(win + rr::ICIER) != rr::ICIER_NONE)
        {
            return -KOS_EIO;
        }
        if (kos_irq_discard(cfg->irq[LINE_RXI]) != 0 or kos_irq_discard(cfg->irq[LINE_TXI]) != 0)
        {
            return -KOS_EINVAL;
        }
        (void)kos_notify_wait(1u << cfg->notify_bit, KOS_POLL, nullptr);

        program(win, rate);
        for (uint32_t i = 0u; i < BUS_PINS; i++)
        {
            rc = route(row->pins[i], row->pins[i].select);
            if (rc != 0)
            {
                return rc;
            }
        }
        // A pin routed onto a line a device holds low can read as a START (sec.43.2.2, BBSY),
        // and only the RIIC reset takes BBSY back down.
        if (bus_busy(win))
        {
            program(win, rate);
        }

        recover(win, period_ns);
        status_clear(win, ALL_FLAGS);
        if (bus_busy(win) or not lines_free(win))
        {
            return -KOS_EBUSY;
        }
        return 0;
    }

    bool lines_handed(struct kos_i2c_bus_config const* cfg)
    {
        if (cfg->notify == KOS_CAP_NONE)
        {
            return false;
        }
        for (unsigned i = 0u; i < LINE_COUNT; i++)
        {
            if (cfg->irq[i] == KOS_CAP_NONE)
            {
                return false;
            }
        }
        return true;
    }

    bool wired(board::device const* row)
    {
        return row != nullptr and row->pin_count == BUS_PINS
               and board_text_starts(row->device, BLOCK);
    }
}

int32_t bus_open_window(struct kos_i2c_bus* b, uint32_t window, char const* device,
                        struct kos_i2c_bus_config const* cfg)
{
    if (not lines_handed(cfg))
    {
        return -KOS_EINVAL;
    }
    board::device const* const row =
        kickos::driver::board_device_over(board::devices, board::device_count, device);
    if (not wired(row) or not board_text_starts(row->name, CLASS_NAME))
    {
        return -KOS_ENOENT;
    }
    uintptr_t const win = kos_device_block_regs(window, rr::SPAN);
    if (win == 0u)
    {
        return -KOS_EBADF;
    }
    if (kos_notify_bind(cfg->notify) != 0)
    {
        return -KOS_EINVAL;
    }

    // Until this returns the channel is in module stop: every register reads its reset value
    // and every store is dropped (sec.43.16.1).
    int32_t const enabled = kos_periph_enable(window);
    if (enabled != 0)
    {
        return enabled;
    }
    int32_t const failed = bring_up(win, window, row, cfg);
    if (failed != 0)
    {
        (void)shut(win, window, row);
        return failed;
    }

    b->regs = win;
    b->window = static_cast<uint16_t>(window);
    b->notify_bit = cfg->notify_bit;
    b->board = row;
    return 0;
}

int32_t device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                    struct kos_i2c_device_config const* cfg)
{
    uint32_t const pclkb = kos_periph_clock_hz(b->window);
    if (pclkb == 0u)
    {
        return -KOS_ENOTSUP;
    }
    uint32_t ceiling = CEILING_HZ;
    if (board_text_starts(static_cast<board::device const*>(b->board)->device, FMP_CHANNEL))
    {
        ceiling = CEILING_FMP_HZ;
    }
    uint32_t hz = cfg->hz;
    if (hz > ceiling)
    {
        hz = ceiling;
    }
    uint32_t word = 0u;
    uint32_t reported = 0u;
    int32_t const bad = derive_rate(pclkb, hz, &word, &reported);
    if (bad != 0)
    {
        return bad;
    }

    d->bus = b;
    d->hz = reported;
    d->prog[PROG_RATE] = word;
    d->addr = cfg->addr;
    d->slot = cfg->slot;
    d->mode = cfg->mode;
    return static_cast<int32_t>(d->hz);
}

int32_t transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                 unsigned char* buf, uint32_t len, kos_monotonic_t until, uint32_t* xferred)
{
    uintptr_t const win = d->bus->regs;
    Run run = {win, 1u << d->bus->notify_bit, until, 0u, 0u, 0u, true, false};
    int64_t const period_ns = period_max_ns(d->hz);

    int32_t rc = apply_rate(win, d->prog[PROG_RATE]);
    if (rc != 0)
    {
        return rc;
    }

    // NACKF left standing stops both the transmit and the receive path (sec.43.2.10).
    status_clear(win, ALL_FLAGS);

    // Store one raises ACKWP by itself; only from the second store can ACKBT move. ACKBT
    // clears itself on a stop, but an abandoned transaction can leave it set.
    r8(win + rr::ICMR3) = static_cast<uint8_t>(r8(win + rr::ICMR3) | rr::ICMR3_ACKWP);
    icmr3_update(win, 0u, rr::ICMR3_ACKBT | rr::ICMR3_WAIT);

    // read_segment issues its own RS before the final ICDRR read, so after a read that
    // continues, the condition is already on the wire and neither branch below may fire.
    bool need_start = true;
    bool need_restart = false;
    bool latched = false;
    uint32_t off = 0u;
    for (uint8_t i = 0u; i < nseg; i++)
    {
        bool const rd = (seg[i].flags & KOS_BUS_SEG_RD) != 0u;
        bool const stop = (seg[i].flags & KOS_BUS_SEG_STOP) != 0u;

        rc = FOUND;
        if (need_restart)
        {
            rc = restart_condition(run);
        }
        else if (need_start)
        {
            rc = start_condition(run);
            if (rc != FOUND)
            {
                *xferred = off;
                return rc; // nothing of this transaction is on the wire
            }
        }
        if (rc == FOUND)
        {
            rc = address_phase(run, d, rd, &latched);
            if (rc == NACK)
            {
                rc = -KOS_ENXIO;
            }
        }
        uint32_t moved = 0u;
        if (rc == FOUND)
        {
            if (rd)
            {
                rc = read_segment(run, buf + off, seg[i].len, stop, period_ns, &moved);
            }
            else
            {
                rc = write_segment(run, buf + off, seg[i].len, stop, period_ns, &moved);
            }
        }
        if (rc != FOUND)
        {
            abandon(run, d);
            *xferred = off + moved;
            return rc;
        }
        off += seg[i].len;
        need_restart = not stop and not rd;
        need_start = stop;
        if (stop)
        {
            latched = false;
        }
    }
    *xferred = len;
    return static_cast<int32_t>(len);
}

int32_t bus_close(struct kos_i2c_bus* b)
{
    return shut(b->regs, b->window, static_cast<board::device const*>(b->board));
}
}
