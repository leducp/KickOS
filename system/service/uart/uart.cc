// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART driver, a program: uart <the UART> <the path it serves>. It opens the one and serves
// <kickos/sys/uart.h> on the other, beside the raw sends every standard output is. It ends, with the
// errno as its status, where it cannot start.

#include "../console_service.h"

#include <kickos/driver/uart.h>

#include <chrono>

#include <stdint.h>

namespace
{
    using kickos::console::end;

    constexpr uint32_t BAUD = 115200u;
    // 3 %, how far from BAUD the nearest rate of a divider may be.
    constexpr uint32_t BAUD_SLACK = BAUD * 3u / 100u;
    constexpr uint32_t TX_SIZE = 512u;
    constexpr uint32_t RX_SIZE = 256u;
    constexpr uint32_t READ_STEP = 64u;
    // The first look at a shifter with nothing behind it, and the longest pace of the later ones.
    constexpr std::chrono::microseconds SHIFTER_STEP{100};
    constexpr std::chrono::microseconds SHIFTER_STEP_MAX{10000};

    // The bytes a read or a write moved: none is the only refusal of an own UART.
    uint32_t moved(int32_t count)
    {
        if (count < 0)
        {
            return 0u;
        }
        return static_cast<uint32_t>(count);
    }

    // On main's stack, not in globals: on the sim several kernels share one copy of a program's globals.
    class Uart final : public kickos::console::Service
    {
        struct kos_event event() const override
        {
            return uart_.event;
        }

        void push() override
        {
            uint32_t may_leave = sendable();
            uint32_t have = 0u;
            uint32_t took = 0u;
            do
            {
                unsigned char const* const oldest = kos_byte_ring_front(&tx_, &have);
                if (have > may_leave)
                {
                    have = may_leave;
                }
                // Called with nothing to send too, which is what disarms the transmit interrupt.
                took = moved(kos_uart_write(&uart_, oldest, have, KOS_POLL));
                kos_byte_ring_drop(&tx_, took);
                may_leave -= took;
            } while (took == have and may_leave != 0u);
        }

        int32_t flushed() override
        {
            return kos_uart_flush(&uart_, KOS_POLL);
        }

        uint32_t rx_lost()
        {
            return kos_counter_load(&stats_.rx_dropped) + kos_counter_load(&stats_.rx_framing)
                   + kos_counter_load(&stats_.rx_parity) + kos_counter_load(&stats_.rx_noise);
        }

        void interrupt() override
        {
            kos_counter_increment(&stats_.irq_wakes, 1u);
            uint32_t const lost = rx_lost();
            bool const sending = kos_byte_ring_used(&tx_) != 0u;
            unsigned char seg[READ_STEP];
            uint32_t const got = moved(kos_uart_read(&uart_, seg, READ_STEP, KOS_POLL));
            uint32_t const queued = kos_byte_ring_push(&rx_, seg, got);
            kos_counter_increment(&stats_.rx_dropped, got - queued);
            send_queued();
            if (got != 0u)
            {
                tell(KOS_RIGHT_READ);
            }
            else if (not sending and rx_lost() == lost)
            {
                kos_counter_increment(&stats_.irq_spurious, 1u);
            }
        }

        // No interrupt says that the last byte left the shifter. A line held up may never let it go, with a
        // client that gave up: each wait is twice the one before.
        kos_monotonic_t next_look() override
        {
            if (first_kept() != looked_for_)
            {
                looked_for_ = first_kept();
                shifter_step_ = SHIFTER_STEP;
            }
            if (looked_for_ == KOS_REPLY_NONE or sendable() != 0u)
            {
                return KOS_NEVER;
            }
            kos_monotonic_t const until = kos::after(shifter_step_);
            shifter_step_ = shifter_step_ * 2;
            if (shifter_step_ > SHIFTER_STEP_MAX)
            {
                shifter_step_ = SHIFTER_STEP_MAX;
            }
            return until;
        }

        int32_t rate() const
        {
            return static_cast<int32_t>(uart_.baud);
        }

        // Returns the rate, or the refusal with the setting before it running again.
        int32_t reopen(struct kos_uart_config const& cfg)
        {
            (void)kos_uart_close(&uart_);
            int32_t const rc = kos_uart_open(&uart_, device_, &cfg);
            if (rc == 0)
            {
                cfg_ = cfg;
                kos_byte_ring_drop(&rx_, kos_byte_ring_used(&rx_));
                return rate();
            }
            int32_t const back = kos_uart_open(&uart_, device_, &cfg_);
            if (back != 0)
            {
                end(back);
            }
            return rc;
        }

        // Whether BAUD names the rate a console adopted, which is the nearest its divider has.
        bool adopted_baud() const
        {
            return cfg_.baud == 0u and uart_.baud >= BAUD - BAUD_SLACK and uart_.baud <= BAUD + BAUD_SLACK;
        }

        // The setting `req` asks for.
        struct kos_uart_config asked(struct kos_uart_req const& req) const
        {
            struct kos_uart_config ask = cfg_;
            if (req.baud != 0u)
            {
                ask.baud = req.baud;
            }
            ask.data_bits = req.data_bits;
            ask.parity = req.parity;
            ask.stop_bits = req.stop_bits;
            ask.rsv = req.rsv;
            return ask;
        }

        int32_t settled(struct kos_uart_req const& req, uint32_t badge) const override
        {
            struct kos_uart_config const ask = asked(req);
            int32_t const bad = kos_uart_cfg_check(&ask);
            if (bad != 0)
            {
                return bad;
            }
            bool const same_rate = ask.baud == cfg_.baud or ask.baud == uart_.baud
                                   or (ask.baud == BAUD and adopted_baud());
            if (same_rate and ask.data_bits == cfg_.data_bits and ask.parity == cfg_.parity
                and ask.stop_bits == cfg_.stop_bits)
            {
                return rate();
            }
            if (not kos_badge_grants(badge, KOS_RIGHT_CONFIG))
            {
                return -KOS_EACCES;
            }
            return 0;
        }

        int32_t change(struct kos_uart_req const& req) override
        {
            return reopen(asked(req));
        }

    public:
        explicit Uart(char const* device)
            : Service(tx_bytes_, TX_SIZE, rx_bytes_, RX_SIZE, 0u)
            , device_(device)
        {
            kos_uart_stats_measure(&stats_, KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED | KOS_UART_STAT_RX_DROPPED
                                                 | KOS_UART_STAT_IRQ_WAKES | KOS_UART_STAT_IRQ_SPURIOUS);
            cfg_.stats = &stats_;
            cfg_.data_bits = 8u;
            cfg_.parity = KOS_UART_PARITY_NONE;
            cfg_.stop_bits = 1u;
            int32_t opened = -KOS_ENOTSUP;
            if (console_)
            {
                // The rate the kernel left, which a board may boot without.
                opened = kos_uart_open(&uart_, device_, &cfg_);
            }
            if (opened == -KOS_ENOTSUP)
            {
                cfg_.baud = BAUD;
                opened = kos_uart_open(&uart_, device_, &cfg_);
            }
            if (opened == 0 and uart_.event.bits == 0u)
            {
                opened = -KOS_EACCES; // it does not watch its UART, and this program does not poll
            }
            if (opened != 0)
            {
                end(opened);
            }
        }

    private:
        char const* const device_;
        struct kos_uart uart_ = {};
        struct kos_uart_config cfg_ = {};
        kos_reply_t looked_for_ = KOS_REPLY_NONE; // the client the looks are for
        std::chrono::microseconds shifter_step_ = SHIFTER_STEP;
        unsigned char tx_bytes_[TX_SIZE];
        unsigned char rx_bytes_[RX_SIZE];
    };
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        end(-KOS_EINVAL);
    }
    Uart service(argv[1]);
    service.run(argv[2]);
}
