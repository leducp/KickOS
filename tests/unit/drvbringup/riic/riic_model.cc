// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "riic_model.h"

#include <kickos/sys/errno.h>

#include <algorithm>

namespace kickos::test::riic
{
    namespace
    {
        constexpr unsigned RXI = 0u;
        constexpr unsigned TXI = 1u;
        constexpr unsigned TEI = 2u;
        constexpr unsigned EEI = 3u;
        constexpr uint8_t EEI_FLAGS = rr::ICSR2_TMOF | rr::ICSR2_AL | rr::ICSR2_START | rr::ICSR2_STOP
                                      | rr::ICSR2_NACKF;
        constexpr uint8_t REQUESTS = rr::ICCR2_ST | rr::ICCR2_RS | rr::ICCR2_SP;
        constexpr int64_t BITS_PER_BYTE = 9;
        constexpr int64_t DATA_BITS = 8;

        constexpr uint32_t HELD = (1u << rr::ICCR1) | (1u << rr::ICCR2) | (1u << rr::ICMR1)
                                  | (1u << rr::ICMR3) | (1u << rr::ICFER) | (1u << rr::ICSER)
                                  | (1u << rr::ICIER) | (1u << rr::ICSR2) | (1u << rr::ICBRL)
                                  | (1u << rr::ICBRH) | (1u << rr::ICDRT) | (1u << rr::ICDRR);

        bool holds(uintptr_t reg)
        {
            return reg < rr::SPAN and ((HELD >> reg) & 1u) != 0u;
        }
    }

    void Model::violation(char const* text)
    {
        violations.push_back(text);
    }

    bool Model::master() const
    {
        uint8_t const both = rr::ICCR2_MST | rr::ICCR2_BBSY;
        return (reg_[rr::ICCR2] & both) == both;
    }

    bool Model::busy() const
    {
        return foreign_busy or (reg_[rr::ICCR2] & rr::ICCR2_BBSY) != 0u;
    }

    bool Model::transmitting() const
    {
        return master() and (reg_[rr::ICCR2] & rr::ICCR2_TRS) != 0u;
    }

    bool Model::channel_enabled() const
    {
        return (reg_[rr::ICCR1] & rr::ICCR1_ICE) != 0u;
    }

    bool Model::in_reset() const
    {
        return (reg_[rr::ICCR1] & rr::ICCR1_IICRST) != 0u;
    }

    uint32_t Model::phi_hz() const
    {
        uint32_t const cks = (reg_[rr::ICMR1] & rr::ICMR1_CKS_MASK) >> rr::ICMR1_CKS_SHIFT;
        return pclkb_hz >> cks;
    }

    uint32_t Model::counts() const
    {
        return (reg_[rr::ICBRH] & rr::ICBR_MASK) + 1u + (reg_[rr::ICBRL] & rr::ICBR_MASK) + 1u;
    }

    int64_t Model::low_ns() const
    {
        return ((reg_[rr::ICBRL] & rr::ICBR_MASK) + 1) * 1000000000ll / phi_hz();
    }

    int64_t Model::high_ns() const
    {
        return ((reg_[rr::ICBRH] & rr::ICBR_MASK) + 1) * 1000000000ll / phi_hz();
    }

    // sec.43.2.14.
    int64_t Model::period_ns() const
    {
        return static_cast<int64_t>(counts()) * 1000000000 / phi_hz() + edge_ns;
    }

    void Model::schedule(Event event, int64_t after)
    {
        event_ = event;
        event_at_ = base_ + after;
    }

    // Table 43.6: RXI and TXI are detected on the edge of their request, TEI and EEI on its
    // level. A line the kernel delivered stays masked until the driver's next wait.
    void Model::irq_update()
    {
        bool request[LINES];
        request[RXI] = (reg_[rr::ICSR2] & reg_[rr::ICIER] & rr::ICSR2_RDRF) != 0u;
        request[TXI] = (reg_[rr::ICSR2] & reg_[rr::ICIER] & rr::ICSR2_TDRE) != 0u;
        request[TEI] = (reg_[rr::ICSR2] & reg_[rr::ICIER] & rr::ICSR2_TEND) != 0u;
        request[EEI] = (reg_[rr::ICSR2] & reg_[rr::ICIER] & EEI_FLAGS) != 0u;
        for (unsigned line = 0u; line < LINES; line++)
        {
            bool const edge = line == RXI or line == TXI;
            if (edge)
            {
                if (request[line] and not previous_[line])
                {
                    latched_[line] = true;
                }
            }
            else
            {
                latched_[line] = request[line];
            }
            previous_[line] = request[line];
            if (latched_[line] and not masked_[line])
            {
                pending_ = true;
                masked_[line] = true;
                if (edge)
                {
                    latched_[line] = false;
                }
            }
        }
    }

    void Model::sync()
    {
        while (event_ != Event::NONE and event_at_ <= now)
        {
            run();
        }
        base_ = now;
        irq_update();
    }

    // Fig.43.37: BBSY falls one ICBRL count after the STOP.
    void Model::stop_now()
    {
        wire.stop();
        reg_[rr::ICCR2] = rr::ICCR2_BBSY;
        rx_ = Rx::IDLE;
        schedule(Event::FREE, low_ns());
        reg_[rr::ICSR2] = static_cast<uint8_t>((reg_[rr::ICSR2] | rr::ICSR2_STOP)
                                      & ~(rr::ICSR2_TDRE | rr::ICSR2_TEND | rr::ICSR2_START));
        reg_[rr::ICMR3] = static_cast<uint8_t>(reg_[rr::ICMR3] & ~rr::ICMR3_ACKBT);
        shifting_ = false;
        tx_full_ = false;
    }

    void Model::tx_load()
    {
        shift_ = reg_[rr::ICDRT];
        tx_full_ = false;
        shifting_ = true;
        reg_[rr::ICSR2] |= rr::ICSR2_TDRE;
        schedule(Event::TX_DONE, BITS_PER_BYTE * period_ns());
    }

    // The rising edge of the ninth SCL of a transmitted byte.
    void Model::tx_ack()
    {
        bool const first = since_start_ == 0u;
        bool const to_read = first and (shift_ & 1u) != 0u;
        since_start_++;
        shifting_ = false;
        if (answer_ == i2c::Answer::LOST)
        {
            if ((reg_[rr::ICFER] & rr::ICFER_MALE) != 0u)
            {
                reg_[rr::ICSR2] |= rr::ICSR2_AL;
            }
            reg_[rr::ICCR2] = rr::ICCR2_BBSY;
            reg_[rr::ICSR2] = static_cast<uint8_t>(reg_[rr::ICSR2] & ~rr::ICSR2_TDRE);
            return;
        }
        if ((reg_[rr::ICSR2] & rr::ICSR2_TDRE) != 0u)
        {
            reg_[rr::ICSR2] |= rr::ICSR2_TEND;
        }
        if (to_read)
        {
            rx_ = Rx::HELD;
            reg_[rr::ICCR2] = static_cast<uint8_t>(reg_[rr::ICCR2] & ~rr::ICCR2_TRS);
            reg_[rr::ICSR2] = static_cast<uint8_t>((reg_[rr::ICSR2] | rr::ICSR2_RDRF)
                                                   & ~(rr::ICSR2_TDRE | rr::ICSR2_TEND));
        }
        if (answer_ == i2c::Answer::NACK)
        {
            if ((reg_[rr::ICFER] & rr::ICFER_NACKE) != 0u)
            {
                reg_[rr::ICSR2] |= rr::ICSR2_NACKF;
            }
        }
        else if (not to_read and tx_full_)
        {
            tx_load();
            return;
        }
        if ((reg_[rr::ICCR2] & rr::ICCR2_SP) != 0u and not to_read)
        {
            schedule(Event::STOP, period_ns());
        }
        else if ((reg_[rr::ICCR2] & rr::ICCR2_RS) != 0u and not to_read)
        {
            schedule(Event::START, period_ns());
        }
    }

    void Model::rx_shift()
    {
        rx_ = Rx::SHIFTING;
        int64_t const stretch = wire.read_stretch();
        if (stretch == i2c::FOREVER_NS)
        {
            wire.scl_stuck = true;
            return;
        }
        schedule(Event::RX_BITS, stretch + DATA_BITS * period_ns());
    }

    // The ninth clock of a received byte: ACKBT goes out and the byte reaches ICDRR.
    void Model::rx_ack()
    {
        reg_[rr::ICDRR] = wire.read((reg_[rr::ICMR3] & rr::ICMR3_ACKBT) == 0u);
        reg_[rr::ICSR2] |= rr::ICSR2_RDRF;
        if ((reg_[rr::ICMR3] & rr::ICMR3_WAIT) != 0u)
        {
            rx_ = Rx::HELD;
        }
        else if ((reg_[rr::ICCR2] & rr::ICCR2_SP) != 0u)
        {
            rx_ = Rx::IDLE;
            schedule(Event::STOP, period_ns());
        }
        else if ((reg_[rr::ICCR2] & rr::ICCR2_RS) != 0u)
        {
            rx_ = Rx::IDLE;
            schedule(Event::START, period_ns());
        }
        else
        {
            rx_shift();
        }
    }

    void Model::run()
    {
        Event const event = event_;
        event_ = Event::NONE;
        base_ = event_at_;
        if (event == Event::START)
        {
            // sec.43.2.6: FMPE is 1 for a rate over Fast-mode's and 0 for every other.
            bool const fmp_rate = phi_hz() > static_cast<uint64_t>(400000u) * counts();
            if (fmp_rate != ((reg_[rr::ICFER] & rr::ICFER_FMPE) != 0u))
            {
                violation("ICFER.FMPE does not follow the rate");
            }
            wire.start();
            reg_[rr::ICCR2] = rr::ICCR2_BBSY | rr::ICCR2_MST | rr::ICCR2_TRS;
            reg_[rr::ICSR2] = static_cast<uint8_t>((reg_[rr::ICSR2] | rr::ICSR2_START | rr::ICSR2_TDRE)
                                                   & ~rr::ICSR2_TEND);
            since_start_ = 0u;
            shifting_ = false;
            tx_full_ = false;
            rx_ = Rx::IDLE;
        }
        else if (event == Event::TX_DONE)
        {
            answer_ = wire.write(shift_);
            int64_t const stretch = wire.stretch();
            if (stretch == i2c::FOREVER_NS)
            {
                wire.scl_stuck = true;
            }
            else if (stretch > 0)
            {
                schedule(Event::TX_ACK, stretch);
            }
            else
            {
                tx_ack();
            }
        }
        else if (event == Event::TX_ACK)
        {
            tx_ack();
        }
        else if (event == Event::RX_BITS)
        {
            if ((reg_[rr::ICSR2] & rr::ICSR2_RDRF) != 0u)
            {
                rx_ = Rx::FULL;
            }
            else
            {
                rx_ = Rx::ACKING;
                schedule(Event::RX_ACK, period_ns());
            }
        }
        else if (event == Event::RX_ACK)
        {
            rx_ack();
        }
        else if (event == Event::STOP)
        {
            stop_now();
        }
        else if (event == Event::FREE)
        {
            reg_[rr::ICCR2] = static_cast<uint8_t>(reg_[rr::ICCR2] & ~rr::ICCR2_BBSY);
        }
        else if (event == Event::CLO)
        {
            wire.pulse();
            reg_[rr::ICCR1] = static_cast<uint8_t>(reg_[rr::ICCR1] & ~rr::ICCR1_CLO);
        }
    }

    // sec.43.2.1: SCLO and SDAO drive the pins. SDA moving while SCL is high is a condition.
    void Model::manual_drive(bool scl, bool sda)
    {
        if (scl == manual_scl_ and sda == manual_sda_)
        {
            return;
        }
        if (manual_at_ != 0 and now - manual_at_ < (period_ns() - edge_ns) / 2)
        {
            violation("a line stepped sooner than half a counted SCL period after the last");
        }
        manual_at_ = now;
        if (manual_scl_ and not scl)
        {
            wire.cycle();
        }
        if (manual_scl_ and scl and sda != manual_sda_)
        {
            if (not sda)
            {
                violation("a START driven on the pins by hand");
            }
            else if (not wire.sda_low())
            {
                wire.stop();
                reg_[rr::ICSR2] |= rr::ICSR2_STOP;
                if ((reg_[rr::ICCR2] & rr::ICCR2_BBSY) != 0u)
                {
                    schedule(Event::FREE, low_ns());
                }
            }
        }
        manual_scl_ = scl;
        manual_sda_ = sda;
    }

    void Model::write_iccr1(uint8_t value)
    {
        bool const ice = (value & rr::ICCR1_ICE) != 0u;
        bool const reset = (value & rr::ICCR1_IICRST) != 0u;
        if (reset)
        {
            if (master())
            {
                wire.drop();
            }
            shifting_ = false;
            tx_full_ = false;
            rx_ = Rx::IDLE;
            manual_scl_ = true;
            manual_sda_ = true;
            if (ice)
            {
                // Internal reset (Table 43.7): BBSY and the settings are retained, and the bus
                // free time goes on being measured.
                if (event_ != Event::FREE)
                {
                    event_ = Event::NONE;
                }
                reg_[rr::ICCR2] = static_cast<uint8_t>(reg_[rr::ICCR2] & rr::ICCR2_BBSY);
                reg_[rr::ICSR2] = 0u;
                seen_ = 0u;
            }
            else
            {
                if ((reg_[rr::ICCR1] & rr::ICCR1_IICRST) == 0u or channel_enabled())
                {
                    riic_resets++;
                }
                event_ = Event::NONE;
                reg_ = RESET;
                seen_ = 0u;
            }
            reg_[rr::ICCR1] =
                static_cast<uint8_t>((value & (rr::ICCR1_ICE | rr::ICCR1_IICRST)) | rr::ICCR1_IDLE);
            return;
        }
        if ((value & rr::ICCR1_SOWP) == 0u)
        {
            if (not ice)
            {
                violation("SCLO or SDAO written with ICE 0");
            }
            if (master() or wire.busy() or foreign_busy)
            {
                violation("SCLO or SDAO written during a transfer");
            }
            manual_drive((value & rr::ICCR1_SCLO) != 0u, (value & rr::ICCR1_SDAO) != 0u);
        }
        uint8_t keep = static_cast<uint8_t>(reg_[rr::ICCR1] & rr::ICCR1_CLO);
        if ((value & rr::ICCR1_CLO) != 0u and ice)
        {
            if ((reg_[rr::ICFER] & rr::ICFER_MALE) != 0u)
            {
                violation("CLO written with ICFER.MALE set");
            }
            if (busy() and not master())
            {
                violation("CLO written on a bus another master holds");
            }
            keep = rr::ICCR1_CLO;
            if (not wire.scl_low())
            {
                schedule(Event::CLO, period_ns());
            }
        }
        if (not ice)
        {
            manual_scl_ = true;
            manual_sda_ = true;
        }
        reg_[rr::ICCR1] =
            static_cast<uint8_t>((value & (rr::ICCR1_ICE | rr::ICCR1_IICRST)) | keep | rr::ICCR1_SOWP);
    }

    void Model::write_iccr2(uint8_t value)
    {
        if ((value & REQUESTS) == 0u)
        {
            if ((reg_[rr::ICCR2] & rr::ICCR2_ST) != 0u and event_ == Event::START)
            {
                event_ = Event::NONE;
            }
            reg_[rr::ICCR2] = static_cast<uint8_t>(reg_[rr::ICCR2] & ~REQUESTS);
            return;
        }
        if ((value & rr::ICCR2_ST) != 0u)
        {
            if (busy())
            {
                if ((reg_[rr::ICFER] & rr::ICFER_MALE) != 0u)
                {
                    reg_[rr::ICSR2] |= rr::ICSR2_AL;
                }
                return;
            }
            reg_[rr::ICCR2] |= rr::ICCR2_ST;
            if (not wire.sda_low() and not wire.scl_low())
            {
                schedule(Event::START, period_ns());
            }
            return;
        }
        if (not master())
        {
            if ((value & rr::ICCR2_RS) != 0u)
            {
                violation("RS written while not the master of a busy bus");
            }
            return; // sec.43.2.2: SP cannot be written with BBSY 0
        }
        if ((value & rr::ICCR2_RS) != 0u)
        {
            if ((reg_[rr::ICCR2] & rr::ICCR2_SP) != 0u)
            {
                violation("RS written while a stop is being generated");
            }
            reg_[rr::ICCR2] |= rr::ICCR2_RS;
            if (restart_blocked)
            {
                wire.scl_stuck = true;
            }
            else if (transmitting() and not shifting_)
            {
                schedule(Event::START, period_ns());
            }
            return;
        }
        if ((reg_[rr::ICCR2] & rr::ICCR2_RS) != 0u)
        {
            violation("SP written while a restart is being generated");
        }
        reg_[rr::ICCR2] |= rr::ICCR2_SP;
        if (transmitting() and not shifting_)
        {
            schedule(Event::STOP, period_ns());
        }
    }

    void Model::tx_write(uint8_t value)
    {
        reg_[rr::ICDRT] = value;
        if (not transmitting())
        {
            return;
        }
        reg_[rr::ICSR2] = static_cast<uint8_t>(reg_[rr::ICSR2] & ~(rr::ICSR2_TDRE | rr::ICSR2_TEND));
        tx_full_ = true;
        handed_++;
        // sec.43.2.10, NACKF note: the byte is retained and not moved to ICDRS.
        if ((reg_[rr::ICSR2] & rr::ICSR2_NACKF) == 0u and not shifting_)
        {
            tx_load();
        }
        if (handed_ == preempt_after)
        {
            now += preempt_ns;
            sync();
            if (preempt_drops_mastership)
            {
                mastership_gone();
            }
        }
    }

    // sec.43.3.4: a read of ICDRR releases the low-hold the receiver is in.
    void Model::rx_read()
    {
        if ((reg_[rr::ICSR2] & rr::ICSR2_RDRF) == 0u)
        {
            return;
        }
        reg_[rr::ICSR2] = static_cast<uint8_t>(reg_[rr::ICSR2] & ~rr::ICSR2_RDRF);
        if (not master() or (reg_[rr::ICCR2] & rr::ICCR2_TRS) != 0u
            or (reg_[rr::ICSR2] & rr::ICSR2_NACKF) != 0u)
        {
            if (master() and (reg_[rr::ICCR2] & rr::ICCR2_SP) != 0u)
            {
                rx_ = Rx::IDLE;
                schedule(Event::STOP, period_ns());
            }
            return;
        }
        if (rx_ == Rx::FULL)
        {
            rx_ = Rx::ACKING;
            schedule(Event::RX_ACK, period_ns());
        }
        else if (rx_ == Rx::HELD)
        {
            if ((reg_[rr::ICCR2] & rr::ICCR2_SP) != 0u)
            {
                rx_ = Rx::IDLE;
                schedule(Event::STOP, period_ns());
            }
            else if ((reg_[rr::ICCR2] & rr::ICCR2_RS) != 0u)
            {
                rx_ = Rx::IDLE;
                schedule(Event::START, period_ns());
            }
            else
            {
                rx_shift();
            }
        }
    }

    void Model::route(bool sda, bool on)
    {
        sync();
        if (not sda)
        {
            scl_routed_ = on;
            return;
        }
        bool const was = sda_routed_;
        sda_routed_ = on;
        bool const scl_high = not scl_routed_ or not wire.scl_low();
        if (on and not was and enabled and channel_enabled() and wire.sda_low() and scl_high)
        {
            reg_[rr::ICCR2] |= rr::ICCR2_BBSY;
            reg_[rr::ICSR2] |= rr::ICSR2_START;
        }
    }

    uint32_t Model::read(uintptr_t reg)
    {
        accesses++;
        sync();
        if (not holds(reg))
        {
            violation("a read of a register the model does not hold");
            return 0u;
        }
        if (not enabled)
        {
            return RESET[reg];
        }
        if (reg == rr::ICCR1)
        {
            uint8_t const lines = rr::ICCR1_SDAI | rr::ICCR1_SCLI | rr::ICCR1_SCLO | rr::ICCR1_SDAO;
            uint8_t value = static_cast<uint8_t>(reg_[rr::ICCR1] & ~lines);
            bool const hold = master() and not shifting_;
            if (manual_scl_)
            {
                value |= rr::ICCR1_SCLO;
            }
            if (manual_sda_)
            {
                value |= rr::ICCR1_SDAO;
            }
            bool const scl_held = scl_routed_ and wire.scl_low();
            bool const sda_held = sda_routed_ and wire.sda_low();
            if (manual_scl_ and not scl_held and not hold)
            {
                value |= rr::ICCR1_SCLI;
            }
            if (manual_sda_ and not sda_held)
            {
                value |= rr::ICCR1_SDAI;
            }
            return value;
        }
        if (reg == rr::ICCR2 and foreign_busy)
        {
            return static_cast<uint8_t>(reg_[rr::ICCR2] | rr::ICCR2_BBSY);
        }
        if (reg == rr::ICSR2)
        {
            seen_ |= reg_[rr::ICSR2];
        }
        uint8_t const value = reg_[reg];
        if (reg == rr::ICDRR)
        {
            rx_read();
            reads_++;
            if (reads_ == preempt_read_after)
            {
                now += preempt_ns;
                sync();
            }
            irq_update();
        }
        return value;
    }

    void Model::write(uintptr_t reg, uint8_t value)
    {
        accesses++;
        sync();
        if (not holds(reg) or reg == rr::ICDRR)
        {
            violation("a write of a register the model does not hold");
            return;
        }
        if (not enabled)
        {
            return;
        }
        if (reg == rr::ICCR1)
        {
            write_iccr1(value);
        }
        else if (reg == rr::ICCR2)
        {
            write_iccr2(value);
        }
        else if (reg == rr::ICMR3)
        {
            // sec.43.2.5 Note 1: ACKBT takes a write only where ACKWP was already 1.
            uint8_t next = value;
            if ((reg_[rr::ICMR3] & rr::ICMR3_ACKWP) == 0u)
            {
                next = static_cast<uint8_t>((next & ~rr::ICMR3_ACKBT) | (reg_[rr::ICMR3] & rr::ICMR3_ACKBT));
            }
            reg_[rr::ICMR3] = next;
        }
        else if (reg == rr::ICSR2)
        {
            // sec.43.2.10: a flag clears on a 0 written after a read that showed it; TDRE is
            // read-only.
            uint8_t const clear = static_cast<uint8_t>(~value & seen_ & ~rr::ICSR2_TDRE);
            reg_[rr::ICSR2] = static_cast<uint8_t>(reg_[rr::ICSR2] & ~clear);
            seen_ = static_cast<uint8_t>(seen_ & ~clear);
        }
        else if (reg == rr::ICDRT)
        {
            tx_write(value);
        }
        else
        {
            if (reg == rr::ICFER and (value & rr::ICFER_FMPE) != 0u and not has_fmpe)
            {
                violation("ICFER bit 7 written 1 on a channel where it is reserved");
            }
            reg_[reg] = value;
        }
        irq_update();
    }

    int Model::notify_wait(uint32_t mask, int64_t until)
    {
        if (mask == 0u)
        {
            return -KOS_EINVAL;
        }
        sync();
        for (unsigned line = 0u; line < LINES; line++)
        {
            masked_[line] = false;
        }
        irq_update();
        if (until != 0)
        {
            parks++;
            if (reg_[rr::ICIER] == 0u)
            {
                violation("a park with no interrupt request enabled");
            }
            if (until == INT64_MAX)
            {
                violation("a park with no limit");
            }
        }
        while (true)
        {
            if (pending_)
            {
                pending_ = false;
                return 0;
            }
            if (until == 0)
            {
                return -KOS_EAGAIN;
            }
            if (event_ == Event::NONE or event_at_ > until)
            {
                now = std::max(now, until);
                return -KOS_ETIMEDOUT;
            }
            now = std::max(now, event_at_);
            run();
            base_ = now;
            irq_update();
        }
    }

    int64_t Model::clock()
    {
        sync();
        clock_reads++;
        if (master())
        {
            owned_clock_reads++;
        }
        int64_t const read = now;
        now += tick_ns;
        return read;
    }

    // sec.43.16.2: the IR flag is cleared with ICE 0 and the enables read back 0.
    void Model::discard(unsigned line)
    {
        discards++;
        if (channel_enabled())
        {
            violation("an IR flag cleared with ICE 1");
        }
        if (reg_[rr::ICIER] != 0u)
        {
            violation("an IR flag cleared with an interrupt request enabled");
        }
        if (line < LINES)
        {
            latched_[line] = false;
        }
    }

    void Model::bus_freed()
    {
        reg_[rr::ICCR2] = static_cast<uint8_t>(reg_[rr::ICCR2] & ~rr::ICCR2_BBSY);
    }

    void Model::mastership_gone()
    {
        reg_[rr::ICCR2] = static_cast<uint8_t>(reg_[rr::ICCR2] & ~(rr::ICCR2_MST | rr::ICCR2_TRS));
        reg_[rr::ICSR2] = static_cast<uint8_t>(reg_[rr::ICSR2] & ~rr::ICSR2_TDRE);
    }
}
