// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An I2C bus for a host register model of a controller to drive: the two lines, the devices on
// them and a log of what went over the wire. A controller model calls start, write, read, stop
// and pulse as its registers make the bus move; a test reads the log and the devices.
//
// The log is one token per event, space separated: `S` a START, `Sr` a repeated one, `P` a
// STOP, `XX+` a byte the receiver acknowledged and `XX-` one it refused, each as two hex
// digits whoever sent it, `c` an SCL pulse outside any byte and `!` a transaction the master
// dropped with no STOP. An SCL cycle driven by hand leaves no token.

#ifndef KICKOS_TESTS_UNIT_COMMON_I2C_WIRE_H
#define KICKOS_TESTS_UNIT_COMMON_I2C_WIRE_H

#include <stdint.h>
#include <stdio.h>

#include <string>
#include <vector>

namespace kickos::test::i2c
{
    constexpr uint32_t NO_LIMIT = 0xFFFFFFFFu;
    constexpr int64_t FOREVER_NS = INT64_MAX;

    enum class Answer
    {
        ACK,
        NACK,
        LOST // another master drove the line: arbitration is lost on this byte
    };

    struct Target
    {
        uint16_t addr = 0u;
        bool ten_bit = false;
        // Payload bytes of one write it acknowledges before it refuses the next.
        uint32_t acks = NO_LIMIT;
        // Times it acknowledges its 7-bit address before it answers no more.
        uint32_t answers = NO_LIMIT;
        // The clock stretch before it answers payload byte `stretch_at` of a write or sends
        // that byte of a read.
        uint32_t stretch_at = NO_LIMIT;
        int64_t stretch_ns = 0;
        std::vector<uint8_t> reply;
        std::vector<uint8_t> received;
        uint32_t accepted = 0u; // payload bytes of the write in progress
        uint32_t sent = 0u;
    };

    class Wire
    {
    public:
        std::vector<Target> targets;
        std::string log;
        // SCL pulses clocked outside any byte, and every SCL cycle outside one, the pulses and
        // the hand-driven ones.
        uint32_t pulses = 0u;
        uint32_t cycles = 0u;
        // A device stuck mid-byte holds SDA low until it has seen this many pulses.
        uint32_t stuck_until_pulses = 0u;
        // A device stopped in a byte it sends: the level it puts on SDA after each SCL cycle it
        // has seen, 0 for low, and released past the last.
        std::vector<uint8_t> stuck_bits;
        bool scl_stuck = false;
        // The byte this master sends, counted from 0 at each START, on which another master
        // wins the bus.
        uint32_t lose_at = NO_LIMIT;

        bool sda_low() const
        {
            if (cycles < stuck_bits.size() and stuck_bits[cycles] == 0u)
            {
                return true;
            }
            return pulses < stuck_until_pulses;
        }

        bool scl_low() const
        {
            return scl_stuck;
        }

        bool busy() const
        {
            return in_transaction_;
        }

        void start()
        {
            if (in_transaction_)
            {
                token("Sr");
            }
            else
            {
                token("S");
            }
            in_transaction_ = true;
            phase_ = Phase::HEAD;
            index_ = 0u;
            stretch_ = 0;
        }

        void stop()
        {
            token("P");
            in_transaction_ = false;
            selected_ = NONE;
            latched_ = NONE;
            phase_ = Phase::IDLE;
        }

        // The master let go of a transaction with no STOP.
        void drop()
        {
            if (in_transaction_)
            {
                token("!");
            }
            in_transaction_ = false;
            phase_ = Phase::IDLE;
        }

        void pulse()
        {
            token("c");
            pulses++;
            cycles++;
        }

        // One SCL cycle driven by hand.
        void cycle()
        {
            cycles++;
        }

        // One byte from the master, address bytes included.
        Answer write(uint8_t byte)
        {
            Answer answer = Answer::NACK;
            stretch_ = 0;
            if (index_ == lose_at)
            {
                answer = Answer::LOST;
            }
            else if (phase_ == Phase::HEAD)
            {
                answer = head(byte);
            }
            else if (phase_ == Phase::LOW)
            {
                answer = low(byte);
            }
            else if (phase_ == Phase::WRITE and selected_ != NONE)
            {
                Target& t = targets[selected_];
                stretch_ = stretch_of(t, t.accepted);
                if (t.accepted < t.acks)
                {
                    t.received.push_back(byte);
                    t.accepted++;
                    answer = Answer::ACK;
                }
            }
            index_++;
            byte_token(byte, answer == Answer::ACK);
            if (answer == Answer::LOST)
            {
                in_transaction_ = false;
                phase_ = Phase::IDLE;
            }
            return answer;
        }

        // The stretch the selected device puts before the byte it sends next.
        int64_t read_stretch() const
        {
            if (phase_ == Phase::READ and selected_ != NONE)
            {
                return stretch_of(targets[selected_], targets[selected_].sent);
            }
            return 0;
        }

        // One byte from the selected device, which the master acknowledges or not.
        uint8_t read(bool ack)
        {
            uint8_t byte = 0xFFu;
            stretch_ = 0;
            if (phase_ == Phase::READ and selected_ != NONE)
            {
                Target& t = targets[selected_];
                if (t.sent < t.reply.size())
                {
                    byte = t.reply[t.sent];
                }
                t.sent++;
            }
            byte_token(byte, ack);
            return byte;
        }

        // The stretch the device put on the byte write just answered.
        int64_t stretch() const
        {
            return stretch_;
        }

    private:
        enum class Phase
        {
            IDLE,
            HEAD,
            LOW,
            WRITE,
            READ
        };

        static constexpr size_t NONE = static_cast<size_t>(-1);

        static int64_t stretch_of(Target const& t, uint32_t index)
        {
            if (index == t.stretch_at)
            {
                return t.stretch_ns;
            }
            return 0;
        }

        void select(size_t i, bool rd)
        {
            selected_ = i;
            targets[i].accepted = 0u;
            if (rd)
            {
                phase_ = Phase::READ;
            }
            else
            {
                phase_ = Phase::WRITE;
            }
        }

        Answer head(uint8_t byte)
        {
            bool const rd = (byte & 1u) != 0u;
            if ((byte & 0xF8u) == 0xF0u)
            {
                high_ = static_cast<uint16_t>((byte >> 1) & 0x03u);
                if (rd)
                {
                    // A 10-bit read selects the device the full address latched before the
                    // repeated START.
                    if (latched_ != NONE and (targets[latched_].addr >> 8) == high_)
                    {
                        select(latched_, true);
                        return Answer::ACK;
                    }
                    return Answer::NACK;
                }
                for (Target const& t : targets)
                {
                    if (t.ten_bit and (t.addr >> 8) == high_)
                    {
                        phase_ = Phase::LOW;
                        return Answer::ACK;
                    }
                }
                return Answer::NACK;
            }
            for (size_t i = 0u; i < targets.size(); i++)
            {
                if (not targets[i].ten_bit and targets[i].addr == (byte >> 1) and targets[i].answers != 0u)
                {
                    if (targets[i].answers != NO_LIMIT)
                    {
                        targets[i].answers--;
                    }
                    select(i, rd);
                    return Answer::ACK;
                }
            }
            return Answer::NACK;
        }

        Answer low(uint8_t byte)
        {
            for (size_t i = 0u; i < targets.size(); i++)
            {
                if (targets[i].ten_bit and targets[i].addr == ((high_ << 8) | byte))
                {
                    select(i, false);
                    latched_ = i;
                    return Answer::ACK;
                }
            }
            phase_ = Phase::IDLE;
            return Answer::NACK;
        }

        void token(char const* text)
        {
            if (not log.empty())
            {
                log += ' ';
            }
            log += text;
        }

        void byte_token(uint8_t byte, bool ack)
        {
            char text[8];
            char mark = '-';
            if (ack)
            {
                mark = '+';
            }
            snprintf(text, sizeof(text), "%02X%c", byte, mark);
            token(text);
        }

        bool in_transaction_ = false;
        Phase phase_ = Phase::IDLE;
        size_t selected_ = NONE;
        size_t latched_ = NONE;
        uint16_t high_ = 0u;
        uint32_t index_ = 0u;
        int64_t stretch_ = 0;
    };
}

#endif
