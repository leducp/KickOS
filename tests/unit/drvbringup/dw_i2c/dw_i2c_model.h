// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One DW_apb_i2c as a master: its registers as the CV1800B/CV1801B preliminary datasheet, 12.1.7,
// lists them, their behaviour as the RP2040 datasheet, RP-008371-DS-1, 4.3, gives it for the same IP
// ("DW"). It drives an i2c::Wire.
//
// Time moves when the driver reads the clock, while it is parked, and where a case makes it lose the
// CPU. Where neither manual speaks, the model takes what a wrong driver would trip on: a command is
// fetched ahead of the acknowledge of the one before it, and the controller stays active for a while
// after its STOP.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_DW_I2C_DW_I2C_MODEL_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_DW_I2C_DW_I2C_MODEL_H

#include <i2c_wire.h>
#include <regs/dw_i2c.h>

#include <stdint.h>

#include <deque>
#include <string>
#include <vector>

namespace kickos::test::dw
{
    namespace reg = kickos::dw_i2c;

    class Model
    {
    public:
        static constexpr uintptr_t BASE = 0x04000000u;
        static constexpr uint32_t CLOCK_HZ = 25000000u;

        i2c::Wire wire;
        uint32_t clock_hz = CLOCK_HZ;
        // SCL rise plus fall, which lengthen a counted period (DW Figure 86).
        int64_t edge_ns = 0;
        int64_t now = 1000000;
        // What one read of the clock costs the driver.
        int64_t tick_ns = 100;
        // Clocked and out of reset.
        bool running = false;
        uint32_t accesses = 0u;
        uint32_t parks = 0u;
        // The caller gave no deadline, so a park may have none.
        bool endless_park = false;
        uint32_t clock_reads = 0u;
        // Times the block was put in reset.
        uint32_t resets = 0u;
        // The most commands the transmit FIFO held.
        size_t most_queued = 0u;
        // What the manuals forbid and the driver did.
        std::vector<std::string> violations;
        // The driver thread loses the CPU for `preempt_ns` right after its `preempt_after`-th
        // command, its `preempt_read_after`-th read of a byte, or its `preempt_access`-th access.
        uint32_t preempt_after = i2c::NO_LIMIT;
        uint32_t preempt_read_after = i2c::NO_LIMIT;
        uint32_t preempt_access = i2c::NO_LIMIT;
        int64_t preempt_ns = 0;
        // Another master holds the bus between two of its bytes, both lines high. It ends with a
        // STOP at `foreign_stop_at`.
        bool foreign_busy = false;
        int64_t foreign_stop_at = i2c::FOREVER_NS;
        // A held SDA is met by a START that loses arbitration, not by a wait.
        bool held_sda_aborts = false;

        uint32_t read(uintptr_t offset);
        void write(uintptr_t offset, uint32_t value);
        int notify_wait(int64_t until);
        int64_t clock();
        void power(bool on);
        void route(bool sda, bool on);

        uint32_t interrupt_mask() const { return mask_; }
        bool enabled() const { return (enable_ & reg::ENABLE_ENABLE) != 0u; }
        uint32_t con() const { return con_; }
        uint32_t high_counts() const;
        uint32_t low_counts() const;
        uint32_t sda_hold() const { return sda_hold_; }
        int64_t period_ns() const;

    private:
        enum class State
        {
            IDLE,
            WAIT,    // for a free bus
            RUNNING, // an event is due
            HELD,    // SCL low for want of a command
            HELD_ACK, // the same ahead of a read byte's acknowledge
            STUCK    // a device keeps SCL low for good
        };

        enum class Event
        {
            NONE,
            START,
            RESTART,
            ADDRESS,
            FETCH,
            WRITTEN,
            WRITE_ACK,
            READ_BITS,
            READ_DONE,
            STOP,
            IDLE
        };

        static constexpr uint32_t NO_COMMAND = 0xFFFFFFFFu;
        static constexpr uint32_t ADDRESS_RESTART = 0x100u;

        void access(uintptr_t offset);
        void lose(uint32_t count, uint32_t at);
        void sync();
        void run();
        void schedule(Event event, int64_t after);
        bool bus_free() const;
        uint32_t raw() const;
        uint32_t take();
        void begin_address();
        void next_address();
        void data();
        void read_bits();
        void acknowledged(i2c::Answer answer, uint32_t source);
        void finished();
        void proceed(uint32_t command);
        void abort(uint32_t source, bool stops);
        void push(uint32_t command);
        void set_enable(uint32_t value);
        void went_idle();
        void config(uint32_t& field, uint32_t value);
        void reset_registers();

        uint32_t con_ = 0u;
        uint32_t tar_ = 0u;
        uint32_t ss_hcnt_ = 0u;
        uint32_t ss_lcnt_ = 0u;
        uint32_t fs_hcnt_ = 0u;
        uint32_t fs_lcnt_ = 0u;
        uint32_t spklen_ = 0u;
        uint32_t sda_hold_ = 0u;
        uint32_t tx_tl_ = 0u;
        uint32_t mask_ = 0u;
        uint32_t enable_ = 0u;
        uint32_t latched_ = 0u; // the interrupt sources a read clears
        uint32_t source_ = 0u;
        bool on_ = false; // IC_ENABLE_STATUS.IC_EN
        bool flushed_ = false;

        State state_ = State::IDLE;
        Event event_ = Event::NONE;
        int64_t event_at_ = 0;
        int64_t base_ = 0; // what a delay is counted from: the running event's own time, or `now`
        std::deque<uint32_t> tx_;
        std::deque<uint8_t> rx_;
        uint32_t command_ = NO_COMMAND;
        uint32_t fetched_ = NO_COMMAND;
        std::deque<uint32_t> address_;
        uint32_t address_byte_ = 0u;
        uint32_t address_index_ = 0u;
        bool full_address_sent_ = false;
        i2c::Answer answer_ = i2c::Answer::NACK;
        uint32_t pushes_ = 0u;
        uint32_t byte_reads_ = 0u;
        bool scl_routed_ = false;
        bool sda_routed_ = false;
    };
}

#endif
