// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "dw_i2c_model.h"

#include <kickos/sys/errno.h>

namespace kickos::test::dw
{
    namespace
    {
        constexpr int64_t BITS_PER_BYTE = 9;
        constexpr int64_t DATA_BITS = 8;
        constexpr uint32_t LATCHED = reg::INTR_TX_ABRT | reg::INTR_STOP_DET | reg::INTR_START_DET;
        constexpr uint8_t GARBAGE = 0xEEu;
    }

    void Model::reset_registers()
    {
        con_ = 0x7Fu;
        tar_ = 0x55u;
        ss_hcnt_ = 0x190u;
        ss_lcnt_ = 0x1D6u;
        fs_hcnt_ = 0x3Cu;
        fs_lcnt_ = 0x82u;
        spklen_ = 5u;
        sda_hold_ = 1u;
        tx_tl_ = 0u;
        mask_ = 0x8FFu;
        enable_ = 0u;
        latched_ = 0u;
        source_ = 0u;
        on_ = false;
        flushed_ = false;
        state_ = State::IDLE;
        event_ = Event::NONE;
        tx_.clear();
        rx_.clear();
        command_ = NO_COMMAND;
        fetched_ = NO_COMMAND;
        address_.clear();
        full_address_sent_ = false;
    }

    void Model::power(bool on)
    {
        if (not on)
        {
            sync();
            wire.drop();
            resets++;
        }
        if (on and not running)
        {
            reset_registers();
        }
        running = on;
    }

    void Model::route(bool sda, bool on)
    {
        if (sda)
        {
            sda_routed_ = on;
        }
        else
        {
            scl_routed_ = on;
        }
    }

    uint32_t Model::high_counts() const
    {
        uint32_t hcnt = ss_hcnt_;
        if (((con_ >> reg::CON_SPEED_SHIFT) & 3u) == reg::SPEED_FAST)
        {
            hcnt = fs_hcnt_;
        }
        return hcnt + spklen_ + 7u;
    }

    uint32_t Model::low_counts() const
    {
        uint32_t lcnt = ss_lcnt_;
        if (((con_ >> reg::CON_SPEED_SHIFT) & 3u) == reg::SPEED_FAST)
        {
            lcnt = fs_lcnt_;
        }
        return lcnt + 1u;
    }

    int64_t Model::period_ns() const
    {
        return static_cast<int64_t>(high_counts() + low_counts()) * 1000000000 / clock_hz + edge_ns;
    }

    void Model::schedule(Event event, int64_t after)
    {
        state_ = State::RUNNING;
        event_ = event;
        event_at_ = base_ + after;
    }

    bool Model::bus_free() const
    {
        return not foreign_busy and not wire.scl_low() and not wire.sda_low();
    }

    // DW 4.3.17, IC_RAW_INTR_STAT.
    uint32_t Model::raw() const
    {
        uint32_t value = latched_;
        if ((enable_ & reg::ENABLE_ENABLE) != 0u and tx_.size() <= tx_tl_)
        {
            value |= reg::INTR_TX_EMPTY;
        }
        return value;
    }

    uint32_t Model::take()
    {
        if (tx_.empty())
        {
            return NO_COMMAND;
        }
        uint32_t const command = tx_.front();
        tx_.pop_front();
        return command;
    }

    void Model::sync()
    {
        if (foreign_busy and foreign_stop_at <= now)
        {
            foreign_busy = false;
            latched_ |= reg::INTR_STOP_DET;
        }
        while (event_ != Event::NONE and event_at_ <= now)
        {
            run();
        }
        base_ = now;
        if (state_ == State::WAIT and event_ == Event::NONE)
        {
            if (bus_free())
            {
                // DW 4.3.17, IC_SS_SCL_HCNT: the bus is idle after HCNT + 10 counts, then the START's hold.
                schedule(Event::START, period_ns());
                state_ = State::WAIT;
            }
            else if (held_sda_aborts and wire.sda_low() and not wire.scl_low())
            {
                abort(reg::ABRT_ARB_LOST, false);
            }
        }
    }

    void Model::begin_address()
    {
        bool const rd = (command_ & reg::DATA_CMD_READ) != 0u;
        address_.clear();
        address_index_ = 0u;
        if ((con_ & reg::CON_10BIT_MASTER) == 0u)
        {
            address_.push_back(((tar_ & 0x7Fu) << 1) | static_cast<uint32_t>(rd));
        }
        else
        {
            uint32_t const head = 0xF0u | ((tar_ >> 7) & 0x06u);
            if (not rd or not full_address_sent_)
            {
                address_.push_back(head);
                address_.push_back(tar_ & 0xFFu);
            }
            if (rd)
            {
                if (not full_address_sent_)
                {
                    address_.push_back(ADDRESS_RESTART);
                }
                address_.push_back(head | 1u);
            }
        }
        next_address();
    }

    void Model::next_address()
    {
        if (address_.empty())
        {
            full_address_sent_ = true;
            data();
            return;
        }
        address_byte_ = address_.front();
        address_.pop_front();
        if (address_byte_ == ADDRESS_RESTART)
        {
            schedule(Event::RESTART, period_ns());
            return;
        }
        schedule(Event::ADDRESS, BITS_PER_BYTE * period_ns());
    }

    void Model::data()
    {
        if ((command_ & reg::DATA_CMD_READ) == 0u)
        {
            schedule(Event::FETCH, DATA_BITS * period_ns());
            return;
        }
        int64_t const stretch = wire.read_stretch();
        if (stretch == i2c::FOREVER_NS)
        {
            wire.scl_stuck = true;
            state_ = State::STUCK;
            return;
        }
        schedule(Event::READ_BITS, stretch + DATA_BITS * period_ns());
    }

    // The master's own acknowledge waits for the command that says whether more is read.
    void Model::read_bits()
    {
        if ((command_ & reg::DATA_CMD_STOP) == 0u and fetched_ == NO_COMMAND)
        {
            fetched_ = take();
            if (fetched_ == NO_COMMAND)
            {
                state_ = State::HELD_ACK;
                return;
            }
        }
        schedule(Event::READ_DONE, period_ns());
    }

    void Model::abort(uint32_t source, bool stops)
    {
        latched_ |= reg::INTR_TX_ABRT;
        source_ = source;
        tx_.clear();
        rx_.clear();
        fetched_ = NO_COMMAND;
        flushed_ = true;
        if (stops)
        {
            schedule(Event::STOP, period_ns());
            return;
        }
        event_ = Event::NONE;
        went_idle();
    }

    void Model::acknowledged(i2c::Answer answer, uint32_t source)
    {
        if (answer == i2c::Answer::LOST)
        {
            foreign_busy = true;
            abort(reg::ABRT_ARB_LOST, false);
        }
        else if (answer == i2c::Answer::NACK)
        {
            abort(source, true);
        }
    }

    void Model::proceed(uint32_t command)
    {
        bool const turns = ((command ^ command_) & reg::DATA_CMD_READ) != 0u;
        command_ = command;
        if (turns or (command & reg::DATA_CMD_RESTART) != 0u)
        {
            address_.clear();
            address_byte_ = NO_COMMAND;
            schedule(Event::RESTART, period_ns());
            return;
        }
        data();
    }

    void Model::finished()
    {
        if ((command_ & reg::DATA_CMD_STOP) != 0u)
        {
            schedule(Event::STOP, period_ns());
            return;
        }
        uint32_t command = fetched_;
        fetched_ = NO_COMMAND;
        if (command == NO_COMMAND)
        {
            command = take();
        }
        if (command == NO_COMMAND)
        {
            state_ = State::HELD;
            return;
        }
        proceed(command);
    }

    void Model::went_idle()
    {
        state_ = State::IDLE;
        if ((enable_ & reg::ENABLE_ENABLE) == 0u)
        {
            on_ = false;
        }
        else if (not tx_.empty())
        {
            state_ = State::WAIT;
        }
    }

    void Model::run()
    {
        Event const event = event_;
        event_ = Event::NONE;
        base_ = event_at_;
        switch (event)
        {
            case Event::START:
            {
                if (not bus_free())
                {
                    state_ = State::WAIT;
                    break;
                }
                if (not scl_routed_ or not sda_routed_)
                {
                    violations.push_back("a START with a pin off the controller");
                }
                wire.start();
                latched_ |= reg::INTR_START_DET;
                full_address_sent_ = false;
                command_ = take();
                begin_address();
                break;
            }
            case Event::RESTART:
            {
                wire.start();
                latched_ |= reg::INTR_START_DET;
                if (address_byte_ == ADDRESS_RESTART)
                {
                    next_address();
                }
                else
                {
                    begin_address();
                }
                break;
            }
            case Event::ADDRESS:
            {
                answer_ = wire.write(static_cast<uint8_t>(address_byte_));
                uint32_t source = reg::ABRT_7B_ADDR_NOACK;
                if ((con_ & reg::CON_10BIT_MASTER) != 0u)
                {
                    source = reg::ABRT_10ADDR1_NOACK;
                    if (address_index_ == 1u)
                    {
                        source = reg::ABRT_10ADDR2_NOACK;
                    }
                }
                address_index_++;
                if (answer_ == i2c::Answer::ACK)
                {
                    next_address();
                }
                else
                {
                    acknowledged(answer_, source);
                }
                break;
            }
            case Event::FETCH:
            {
                if ((command_ & reg::DATA_CMD_STOP) == 0u)
                {
                    fetched_ = take();
                }
                schedule(Event::WRITTEN, period_ns());
                break;
            }
            case Event::WRITTEN:
            {
                answer_ = wire.write(static_cast<uint8_t>(command_ & reg::DATA_CMD_BYTE));
                if (wire.stretch() == i2c::FOREVER_NS)
                {
                    wire.scl_stuck = true;
                    state_ = State::STUCK;
                    break;
                }
                schedule(Event::WRITE_ACK, wire.stretch());
                break;
            }
            case Event::WRITE_ACK:
            {
                if (answer_ == i2c::Answer::ACK)
                {
                    finished();
                }
                else
                {
                    acknowledged(answer_, reg::ABRT_TXDATA_NOACK);
                }
                break;
            }
            case Event::READ_BITS:
            {
                read_bits();
                break;
            }
            case Event::READ_DONE:
            {
                bool const last = (command_ & reg::DATA_CMD_STOP) != 0u
                                  or (fetched_ & reg::DATA_CMD_RESTART) != 0u
                                  or (fetched_ & reg::DATA_CMD_READ) == 0u;
                uint8_t const byte = wire.read(not last);
                if (rx_.size() == reg::FIFO_DEPTH)
                {
                    violations.push_back("a byte came in on a full receive FIFO");
                }
                else if ((enable_ & reg::ENABLE_ENABLE) != 0u)
                {
                    rx_.push_back(byte);
                }
                finished();
                break;
            }
            case Event::STOP:
            {
                wire.stop();
                latched_ |= reg::INTR_STOP_DET;
                schedule(Event::IDLE, static_cast<int64_t>(low_counts()) * 1000000000 / clock_hz);
                break;
            }
            case Event::IDLE:
            {
                went_idle();
                break;
            }
            case Event::NONE:
            {
                break;
            }
        }
    }

    void Model::push(uint32_t command)
    {
        pushes_++;
        if ((enable_ & reg::ENABLE_ENABLE) == 0u)
        {
            violations.push_back("a command to a disabled controller, which loses it");
            return;
        }
        if (flushed_)
        {
            return; // held in reset until IC_CLR_TX_ABRT is read
        }
        if (tx_.size() == reg::FIFO_DEPTH)
        {
            violations.push_back("a command to a full transmit FIFO");
            return;
        }
        tx_.push_back(command & 0x7FFu);
        if (tx_.size() > most_queued)
        {
            most_queued = tx_.size();
        }
        if (state_ == State::IDLE)
        {
            state_ = State::WAIT;
            sync();
        }
        else if (state_ == State::HELD)
        {
            proceed(take());
        }
        else if (state_ == State::HELD_ACK)
        {
            read_bits();
        }
    }

    void Model::set_enable(uint32_t value)
    {
        if ((value & ~reg::ENABLE_ENABLE) != 0u)
        {
            violations.push_back("a reserved bit of IC_ENABLE set");
        }
        bool const was = (enable_ & reg::ENABLE_ENABLE) != 0u;
        enable_ = value & reg::ENABLE_ENABLE;
        if (enable_ != 0u)
        {
            // DW 4.3.14.1 and 4.3.10: the counts' minima, and a master that is no slave.
            uint32_t const hcnt = high_counts() - spklen_ - 7u;
            uint32_t const lcnt = low_counts() - 1u;
            if (hcnt <= spklen_ + 5u or lcnt <= spklen_ + 7u or hcnt > 65525u)
            {
                violations.push_back("SCL counts outside the controller's");
            }
            uint32_t const master = reg::CON_MASTER | reg::CON_SLAVE_DISABLE | reg::CON_RESTART_EN;
            if ((con_ & master) != master)
            {
                violations.push_back("enabled as something other than a master that can restart");
            }
            on_ = true;
            return;
        }
        if (not was)
        {
            return;
        }
        tx_.clear();
        rx_.clear();
        if (state_ == State::WAIT)
        {
            event_ = Event::NONE;
            state_ = State::IDLE;
        }
        if (state_ == State::IDLE)
        {
            on_ = false;
        }
    }

    void Model::lose(uint32_t count, uint32_t at)
    {
        if (count == at)
        {
            now += preempt_ns;
            sync();
        }
    }

    void Model::config(uint32_t& field, uint32_t value)
    {
        if (on_)
        {
            violations.push_back("a configuration register written while the controller is on");
            return;
        }
        field = value;
    }

    void Model::access(uintptr_t offset)
    {
        accesses++;
        if (not running)
        {
            violations.push_back("an access to a block in reset, offset " + std::to_string(offset));
        }
        sync();
    }

    uint32_t Model::read(uintptr_t offset)
    {
        access(offset);
        uint32_t value = 0u;
        switch (offset)
        {
            case reg::REG_DATA_CMD:
            {
                byte_reads_++;
                value = GARBAGE;
                if (not rx_.empty())
                {
                    value = rx_.front();
                    rx_.pop_front();
                }
                else if (not flushed_)
                {
                    violations.push_back("a byte read from an empty receive FIFO");
                }
                lose(byte_reads_, preempt_read_after);
                break;
            }
            case reg::REG_INTR_MASK:
            {
                value = mask_;
                break;
            }
            case reg::REG_RAW_INTR_STAT:
            {
                value = raw();
                break;
            }
            case reg::REG_TX_TL:
            {
                value = tx_tl_;
                break;
            }
            case reg::REG_CLR_INTR:
            {
                latched_ &= ~LATCHED;
                source_ = 0u;
                break;
            }
            case reg::REG_CLR_TX_ABRT:
            {
                latched_ &= ~reg::INTR_TX_ABRT;
                source_ = 0u;
                flushed_ = false;
                break;
            }
            case reg::REG_CLR_STOP_DET:
            {
                latched_ &= ~reg::INTR_STOP_DET;
                break;
            }
            case reg::REG_ENABLE:
            {
                value = enable_;
                break;
            }
            case reg::REG_STATUS:
            {
                if (state_ != State::IDLE)
                {
                    value |= reg::STATUS_MST_ACTIVITY;
                }
                break;
            }
            case reg::REG_TXFLR:
            {
                value = static_cast<uint32_t>(tx_.size());
                break;
            }
            case reg::REG_RXFLR:
            {
                value = static_cast<uint32_t>(rx_.size());
                break;
            }
            case reg::REG_TX_ABRT_SOURCE:
            {
                value = source_;
                break;
            }
            case reg::REG_ENABLE_STATUS:
            {
                value = static_cast<uint32_t>(on_);
                break;
            }
            default:
            {
                violations.push_back("a read of offset " + std::to_string(offset));
                break;
            }
        }
        lose(accesses, preempt_access);
        return value;
    }

    void Model::write(uintptr_t offset, uint32_t value)
    {
        access(offset);
        switch (offset)
        {
            case reg::REG_CON:
            {
                config(con_, value & 0x7Fu);
                break;
            }
            case reg::REG_TAR:
            {
                config(tar_, value & 0xFFFu);
                break;
            }
            case reg::REG_DATA_CMD:
            {
                push(value);
                lose(pushes_, preempt_after);
                break;
            }
            case reg::REG_SS_SCL_HCNT:
            {
                config(ss_hcnt_, value & 0xFFFFu);
                break;
            }
            case reg::REG_SS_SCL_LCNT:
            {
                config(ss_lcnt_, value & 0xFFFFu);
                break;
            }
            case reg::REG_FS_SCL_HCNT:
            {
                config(fs_hcnt_, value & 0xFFFFu);
                break;
            }
            case reg::REG_FS_SCL_LCNT:
            {
                config(fs_lcnt_, value & 0xFFFFu);
                break;
            }
            case reg::REG_FS_SPKLEN:
            {
                config(spklen_, value & 0xFFu);
                break;
            }
            case reg::REG_SDA_HOLD:
            {
                config(sda_hold_, value & 0xFFFFu);
                break;
            }
            case reg::REG_TX_TL:
            {
                tx_tl_ = value & 0xFFu;
                break;
            }
            case reg::REG_INTR_MASK:
            {
                mask_ = value & 0xFFFu;
                break;
            }
            case reg::REG_ENABLE:
            {
                set_enable(value);
                break;
            }
            default:
            {
                violations.push_back("a store to offset " + std::to_string(offset));
                break;
            }
        }
        lose(accesses, preempt_access);
    }

    int64_t Model::clock()
    {
        clock_reads++;
        now += tick_ns;
        sync();
        return now;
    }

    // The line is a level: the wait's own rearm sees a source that stands already.
    int Model::notify_wait(int64_t until)
    {
        parks++;
        if (until == INT64_MAX and not endless_park)
        {
            violations.push_back("a park with no limit");
        }
        while (true)
        {
            sync();
            if (running and (raw() & mask_) != 0u)
            {
                return 0;
            }
            if (until <= now)
            {
                return -KOS_ETIMEDOUT;
            }
            int64_t next = until;
            if (event_ != Event::NONE and event_at_ < next)
            {
                next = event_at_;
            }
            if (foreign_busy and foreign_stop_at < next)
            {
                next = foreign_stop_at;
            }
            if (next == INT64_MAX)
            {
                return -KOS_ECANCELED; // nothing else ever ends this park
            }
            now = next;
        }
    }
}
