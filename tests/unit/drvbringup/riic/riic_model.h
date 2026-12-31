// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One RIICa channel as the RX72M Group User's Manual: Hardware (R01UH0804EJ0120, Rev.1.20)
// sec.43 states it, as a master: its registers, the transmit pair ICDRT and ICDRS, the four
// interrupt requests of Table 43.6 as the ICU and the kernel's line masking deliver them, and
// the clock. It drives an i2c::Wire.
//
// Time moves when the driver reads the clock and while it is parked: a park ends at the next
// interrupt or at its limit. A receiver with ICMR3.WAIT 0 shifts the next byte in as soon as it
// delivers one and holds SCL before that byte's ninth clock until ICDRR is read; with WAIT 1 it
// holds SCL after the ninth (sec.43.2.16, sec.43.8.3, Fig.43.31). ICCR2.BBSY outlives a STOP by
// the bus free time, an ICBRL count (sec.43.2.2, Fig.43.37). A pin reads high until it is
// routed, and routing SDA onto a line held low is a START to the channel. A byte handed to
// ICDRT while a restart is still being generated goes out ahead of it: the driver is held to
// the START flag.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_RIIC_RIIC_MODEL_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_RIIC_RIIC_MODEL_H

#include <i2c_wire.h>
#include <regs/riic.h>

#include <stdint.h>

#include <array>
#include <string>
#include <vector>

namespace kickos::test::riic
{
    namespace rr = kickos::rx::reg::riic;

    class Model
    {
    public:
        static constexpr uintptr_t BASE = 0x00088320u;
        static constexpr uint32_t PCLKB_HZ = 60000000u;
        static constexpr unsigned LINES = 4u; // RXI, TXI, TEI, EEI

        i2c::Wire wire;
        uint32_t pclkb_hz = PCLKB_HZ;
        // SCL rise plus fall, which the rate formula adds to the counted period (sec.43.2.14).
        int64_t edge_ns = 0;
        int64_t now = 1000000;
        // What one read of the clock costs the driver.
        int64_t tick_ns = 100;
        // Out of module stop (sec.43.16.1).
        bool enabled = false;
        uint32_t accesses = 0u;
        uint32_t parks = 0u;
        // The caller gave no deadline, so a park may have none.
        bool endless_park = false;
        // What the manual forbids and the driver did.
        std::vector<std::string> violations;
        // The driver thread loses the CPU for `preempt_ns` right after it hands the controller
        // its `preempt_after`-th byte, counted from 1 over the whole run.
        uint32_t preempt_after = i2c::NO_LIMIT;
        int64_t preempt_ns = 0;
        // A STOP another node drove meanwhile took the bus from this one.
        bool preempt_drops_mastership = false;
        // The same loss right after the driver's `preempt_read_after`-th read of ICDRR.
        uint32_t preempt_read_after = i2c::NO_LIMIT;
        uint32_t clock_reads = 0u;
        // Clock reads made while this node mastered the bus.
        uint32_t owned_clock_reads = 0u;
        // RIIC resets, ICE 0 with IICRST 1.
        uint32_t riic_resets = 0u;
        // The channel is RIIC0, the one with ICFER.FMPE (sec.43.2.6 Note 1).
        bool has_fmpe = false;
        // Another master holds the bus between two of its own bytes, both lines high.
        bool foreign_busy = false;
        // A device takes SCL low for good once a restart is asked for.
        bool restart_blocked = false;

        uint32_t read(uintptr_t reg);
        void write(uintptr_t reg, uint8_t value);
        int notify_wait(uint32_t mask, int64_t until);
        int64_t clock();
        // The ICU holds a request of `line` from before (sec.43.16.2).
        void latch(unsigned line);
        // The pin function controller put SCL or SDA on the channel, or took it off.
        void route(bool sda, bool on);
        // The bus comes free of another master.
        void bus_freed();
        // This node stops being the master with no flag raised.
        void mastership_gone();

        uint8_t interrupt_enables() const { return reg_[rr::ICIER]; }
        bool channel_enabled() const;
        bool in_reset() const;
        int64_t period_ns() const;
        int64_t low_ns() const;
        int64_t high_ns() const;
        // The counted rate is phi_hz() / counts().
        uint32_t phi_hz() const;
        uint32_t counts() const;

    private:
        enum class Event
        {
            NONE,
            START,
            TX_DONE,
            TX_ACK,
            RX_BITS,
            RX_ACK,
            STOP,
            FREE,
            CLO
        };

        // A master receiver: SCL held after a ninth clock, eight bits in flight, eight bits in
        // with their ninth clock held, or that ninth clock in flight.
        enum class Rx
        {
            IDLE,
            HELD,
            SHIFTING,
            FULL,
            ACKING
        };

        void sync();
        void run();
        void schedule(Event event, int64_t after);
        void irq_update();
        void write_iccr1(uint8_t value);
        void write_iccr2(uint8_t value);
        void manual_drive(bool scl, bool sda);
        void tx_write(uint8_t value);
        void tx_load();
        void tx_ack();
        void rx_read();
        void rx_shift();
        void rx_ack();
        void stop_now();
        void violation(char const* text);
        bool master() const;
        bool busy() const;
        bool transmitting() const;

        // Reset values by register offset (sec.43.2).
        static constexpr std::array<uint8_t, rr::SPAN> RESET = [] {
            std::array<uint8_t, rr::SPAN> reset = {};
            reset[rr::ICCR1] = 0x1Fu;
            reset[rr::ICMR1] = 0x08u;
            reset[rr::ICFER] = 0x72u;
            reset[rr::ICSER] = 0x09u;
            reset[rr::ICBRL] = 0xFFu;
            reset[rr::ICBRH] = 0xFFu;
            reset[rr::ICDRT] = 0xFFu;
            return reset;
        }();

        std::array<uint8_t, rr::SPAN> reg_ = RESET;
        uint8_t seen_ = 0u; // ICSR2 flags a read showed set: a 0 written clears one of them

        Event event_ = Event::NONE;
        int64_t event_at_ = 0;
        // What a delay is counted from: the running event's own time, the clock otherwise.
        int64_t base_ = 1000000;
        uint8_t shift_ = 0u;
        bool shifting_ = false;
        bool tx_full_ = false;
        Rx rx_ = Rx::IDLE;
        uint32_t reads_ = 0u;
        bool scl_routed_ = false;
        bool sda_routed_ = false;
        i2c::Answer answer_ = i2c::Answer::NACK;
        uint32_t since_start_ = 0u;
        uint32_t handed_ = 0u;
        bool manual_scl_ = true;
        bool manual_sda_ = true;
        int64_t manual_at_ = 0;

        bool previous_[LINES] = {};
        bool latched_[LINES] = {};
        bool masked_[LINES] = {};
        bool pending_ = false;
    };
}

#endif
