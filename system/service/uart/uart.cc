// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART driver, a program: uart <the UART> <the path it serves>. It opens the one and serves
// <kickos/sys/uart.h> on the other, beside the raw sends every standard output is. It ends, with the
// errno as its status, where it cannot start.

#include <kickos/config/system.h> // KICKOS_MAX_SPAWN_GRANTS
#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/byte_ring.h>
#include <kickos/sys/console_ring.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/table.h>
#include <kickos/sys/uart.h>

#include <chrono>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    namespace console = kickos::console;

    constexpr uint32_t BAUD = 115200u;
    // 3 %, how far from BAUD the nearest rate of a divider may be.
    constexpr uint32_t BAUD_SLACK = BAUD * 3u / 100u;
    constexpr uint32_t TX_SIZE = 512u;
    constexpr uint32_t RX_SIZE = 256u;
    constexpr uint32_t SEGMENT = 64u;
    constexpr uint32_t REPLY_ROOM = KOS_EP_MSG_MAX - sizeof(struct kos_uart_rsp);
    // The first look at a shifter with nothing behind it, and the longest pace of the later ones.
    constexpr std::chrono::microseconds SHIFTER_STEP{100};
    constexpr std::chrono::microseconds SHIFTER_STEP_MAX{10000};

    struct Watcher
    {
        kos_cap_t cap;
        uint32_t badge;
    };

    // A drain or a setting whose client waits until every byte taken before it has left.
    struct Kept
    {
        kos_reply_t client;
        uint32_t sent; // stats.tx_bytes when it came
        uint32_t badge;
        struct kos_uart_req req;
    };
    constexpr uint32_t KEPT_MAX = 4u;

    [[noreturn]] void end(int32_t error)
    {
        exit(-error);
    }

    // The bytes a read or a write moved: none is the only refusal of an own UART.
    uint32_t moved(int32_t count)
    {
        if (count < 0)
        {
            return 0u;
        }
        return static_cast<uint32_t>(count);
    }

    size_t status_reply(unsigned char* msg, int32_t status, uint32_t len)
    {
        struct kos_uart_rsp rsp = {};
        rsp.status = status;
        rsp.len = static_cast<uint16_t>(len);
        memcpy(msg, &rsp, sizeof(rsp));
        return sizeof(rsp);
    }

    size_t rate_reply(unsigned char* msg, int32_t rate)
    {
        if (rate < 0)
        {
            return status_reply(msg, rate, 0u);
        }
        size_t const at = status_reply(msg, 0, sizeof(rate));
        memcpy(msg + at, &rate, sizeof(rate));
        return at + sizeof(rate);
    }

    // On main's stack, not in globals: on the sim several kernels share one copy of a program's globals.
    class Service
    {
        void tell(uint32_t right)
        {
            for (uint32_t i = 0u; i < watcher_count_; i++)
            {
                if (kos_badge_grants(watchers_[i].badge, right))
                {
                    (void)kos_notify(watchers_[i].cap);
                }
            }
        }

        // The queued bytes that may leave now: those behind a kept request wait for its end.
        uint32_t sendable()
        {
            uint32_t const queued = kos_byte_ring_used(&tx_);
            if (kept_count_ == 0u)
            {
                return queued;
            }
            return queued - (kos_counter_load(&stats_.tx_bytes) - kept_[0].sent);
        }

        void send_queued()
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
                took = moved(kos_uart_write(&uart_, oldest, have));
                kos_byte_ring_drop(&tx_, took);
                may_leave -= took;
            } while (took == have and may_leave != 0u);
            if (tx_short_ and kos_byte_ring_used(&tx_) <= TX_SIZE / 2u)
            {
                tx_short_ = false;
                tell(KOS_RIGHT_WRITE);
            }
        }

        uint32_t rx_lost()
        {
            return kos_counter_load(&stats_.rx_dropped) + kos_counter_load(&stats_.rx_framing)
                   + kos_counter_load(&stats_.rx_parity) + kos_counter_load(&stats_.rx_noise);
        }

        void serve_interrupt()
        {
            kos_counter_increment(&stats_.irq_wakes, 1u);
            uint32_t const lost = rx_lost();
            bool const sending = kos_byte_ring_used(&tx_) != 0u;
            unsigned char seg[SEGMENT];
            uint32_t const got = moved(kos_uart_read(&uart_, seg, SEGMENT));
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

        uint32_t queue(unsigned char const* bytes, uint32_t n)
        {
            uint32_t const took = kos_byte_ring_push(&tx_, bytes, n);
            kos_counter_increment(&stats_.tx_bytes, took);
            send_queued();
            return took;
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

        // What a KOS_UART_CONFIGURE is answered without the UART: the rate in place, or a refusal. 0 where
        // `ask`, the setting it gives, is another one to open.
        int32_t settled(struct kos_uart_req const& req, uint32_t badge, struct kos_uart_config* ask) const
        {
            *ask = cfg_;
            if (req.baud != 0u)
            {
                ask->baud = req.baud;
            }
            ask->data_bits = req.data_bits;
            ask->parity = req.parity;
            ask->stop_bits = req.stop_bits;
            ask->rsv = req.rsv;
            int32_t const bad = kos_uart_cfg_check(ask);
            if (bad != 0)
            {
                return bad;
            }
            bool const same_rate = ask->baud == cfg_.baud or ask->baud == uart_.baud
                                   or (ask->baud == BAUD and adopted_baud());
            if (same_rate and ask->data_bits == cfg_.data_bits and ask->parity == cfg_.parity
                and ask->stop_bits == cfg_.stop_bits)
            {
                return rate();
            }
            if (not kos_badge_grants(badge, KOS_RIGHT_CONFIG))
            {
                return -KOS_EACCES;
            }
            return 0;
        }

        // Takes the kept request at `i` out, and returns its client. What waited behind it alone may leave then,
        // with the next send_queued.
        kos_reply_t forget(uint32_t i)
        {
            kos_reply_t const client = kept_[i].client;
            shifter_step_ = SHIFTER_STEP;
            kept_count_--;
            memmove(&kept_[i], &kept_[i + 1u], (kept_count_ - i) * sizeof(Kept));
            return client;
        }

        // Answers each kept request that needs nothing of the UART or whose bytes have left.
        void answer_kept()
        {
            while (kept_count_ != 0u)
            {
                Kept const kept = kept_[0];
                bool const configures = kept.req.op == KOS_UART_CONFIGURE;
                struct kos_uart_config ask = {};
                int32_t rate = 0;
                if (configures)
                {
                    rate = settled(kept.req, kept.badge, &ask);
                }
                int32_t status = 0;
                if (rate == 0)
                {
                    if (sendable() != 0u)
                    {
                        return;
                    }
                    status = kos_uart_flush(&uart_, KOS_POLL);
                    if (status == -KOS_EAGAIN)
                    {
                        return;
                    }
                }
                (void)forget(0u);
                unsigned char msg[sizeof(struct kos_uart_rsp) + sizeof(int32_t)];
                size_t len = 0u;
                if (status != 0 or not configures)
                {
                    len = status_reply(msg, status, 0u);
                }
                else
                {
                    if (rate == 0)
                    {
                        rate = reopen(ask);
                    }
                    len = rate_reply(msg, rate);
                }
                // -KOS_ESRCH where the client gave up.
                (void)kos_reply(kept.client, msg, len);
                send_queued();
            }
        }

        kos_monotonic_t kept_until()
        {
            if (kept_count_ == 0u or sendable() != 0u)
            {
                return KOS_NEVER;
            }
            // No interrupt says that the last byte left the shifter. A line held up may never let it go, with a
            // client that gave up: each wait is twice the one before.
            kos_monotonic_t const until = kos::after(shifter_step_);
            shifter_step_ = shifter_step_ * 2;
            if (shifter_step_ > SHIFTER_STEP_MAX)
            {
                shifter_step_ = SHIFTER_STEP_MAX;
            }
            return until;
        }

        // Returns 0 once kept, for answer_kept to answer.
        size_t keep(unsigned char* msg, struct kos_recv_info const& from, struct kos_uart_req const& req)
        {
            if (kept_count_ == KEPT_MAX)
            {
                return status_reply(msg, -KOS_EAGAIN, 0u);
            }
            Kept& kept = kept_[kept_count_];
            kept.client = from.reply_to;
            kept.sent = kos_counter_load(&stats_.tx_bytes);
            kept.badge = from.badge;
            kept.req = req;
            kept_count_++;
            return 0u;
        }

        // The change `badge` still has waiting is not made.
        void withdraw(uint32_t badge)
        {
            for (uint32_t i = 0u; i < kept_count_; i++)
            {
                if (kept_[i].req.op != KOS_UART_CONFIGURE or kept_[i].badge != badge)
                {
                    continue;
                }
                unsigned char answer[sizeof(struct kos_uart_rsp)];
                size_t const len = status_reply(answer, -KOS_ECANCELED, 0u);
                // -KOS_ESRCH where the client gave up.
                (void)kos_reply(forget(i), answer, len);
                send_queued();
                return;
            }
        }

        size_t configure(unsigned char* msg, struct kos_recv_info const& from, struct kos_uart_req const& req)
        {
            struct kos_uart_config ask = {};
            int32_t const rate = settled(req, from.badge, &ask);
            if (rate < 0)
            {
                return rate_reply(msg, rate);
            }
            withdraw(from.badge);
            if (rate != 0)
            {
                return rate_reply(msg, rate);
            }
            return keep(msg, from, req);
        }

        size_t drain(unsigned char* msg, struct kos_recv_info const& from, struct kos_uart_req const& req)
        {
            if ((req.flags & ~static_cast<uint32_t>(KOS_UART_F_NONBLOCK)) != 0u)
            {
                return status_reply(msg, -KOS_EINVAL, 0u);
            }
            if ((req.flags & KOS_UART_F_NONBLOCK) == 0u)
            {
                return keep(msg, from, req);
            }
            if (kos_byte_ring_used(&tx_) != 0u)
            {
                return status_reply(msg, -KOS_EAGAIN, 0u);
            }
            return status_reply(msg, kos_uart_flush(&uart_, KOS_POLL), 0u);
        }

        // Answers the request in `msg` in place. Returns the reply's length, or 0 for a client kept.
        size_t serve(struct kos_recv_info const& from, unsigned char* msg, size_t n)
        {
            struct kos_uart_req req;
            if (n < sizeof(req))
            {
                return status_reply(msg, -KOS_EINVAL, 0u);
            }
            memcpy(&req, msg, sizeof(req));
            if (not kos_badge_grants(from.badge, console::op_right(req.op)))
            {
                return status_reply(msg, -KOS_EACCES, 0u);
            }
            switch (req.op)
            {
                case KOS_UART_WRITE:
                {
                    if (req.len > n - sizeof(req))
                    {
                        return status_reply(msg, -KOS_EINVAL, 0u);
                    }
                    uint32_t const took = queue(msg + sizeof(req), req.len);
                    if (took < req.len)
                    {
                        tx_short_ = true;
                        // There may be room already.
                        send_queued();
                    }
                    return status_reply(msg, 0, took);
                }
                case KOS_UART_READ:
                {
                    if ((req.flags & KOS_UART_F_BLOCK) != 0u)
                    {
                        return status_reply(msg, -KOS_ENOSYS, 0u);
                    }
                    uint32_t want = req.len;
                    if (want > REPLY_ROOM)
                    {
                        want = REPLY_ROOM;
                    }
                    uint32_t const got = kos_byte_ring_pop(&rx_, msg + sizeof(struct kos_uart_rsp), want);
                    return status_reply(msg, 0, got) + got;
                }
                case KOS_UART_STATS:
                {
                    size_t const at = status_reply(msg, 0, sizeof(stats_));
                    console::stats_pack(msg + at, &stats_, from.badge);
                    return at + sizeof(stats_);
                }
                case KOS_UART_SET_MODE:
                {
                    return status_reply(msg, console::mode_apply(&mode_, req.flags, 0u), 0u);
                }
                case KOS_UART_CONFIGURE:
                {
                    return configure(msg, from, req);
                }
                case KOS_UART_DRAIN:
                {
                    return drain(msg, from, req);
                }
                default:
                {
                    return status_reply(msg, -KOS_EINVAL, 0u);
                }
            }
        }

        // A raw send in whole, or what fits of it in KOS_UART_F_NONBLOCK. While it waits for room its
        // sender's successors wait in the endpoint's queue. Returns the bytes taken.
        uint32_t send_raw(unsigned char const* bytes, uint32_t n)
        {
            uint32_t done = queue(bytes, n);
            while (done < n and (mode_ & KOS_UART_F_NONBLOCK) == 0u)
            {
                if (kos_byte_ring_space(&tx_) == 0u)
                {
                    int const rc = kos_event_wait(uart_.event, kept_until(), nullptr);
                    if (rc == 0)
                    {
                        serve_interrupt();
                    }
                    else if (rc != -KOS_ETIMEDOUT)
                    {
                        end(rc);
                    }
                    answer_kept();
                }
                done += queue(bytes + done, n - done);
            }
            return done;
        }

        void send_console(unsigned char const* bytes, uint32_t n)
        {
            uint32_t done = 0u;
            while (done < n)
            {
                unsigned char cooked[SEGMENT];
                uint32_t taken = 0u;
                uint32_t const len = console::cook_crlf(bytes + done, n - done, cooked, sizeof(cooked), &taken);
                if (send_raw(cooked, len) < len)
                {
                    break;
                }
                done += taken;
            }
            kos_counter_increment(&stats_.tx_dropped, n - done);
        }

        void send(unsigned char const* bytes, uint32_t n)
        {
            if (KICKOS_CONSOLE_CRLF and console_)
            {
                send_console(bytes, n);
                return;
            }
            kos_counter_increment(&stats_.tx_dropped, n - send_raw(bytes, n));
        }

    public:
        void start(char const* device)
        {
            device_ = device;
            console_ = (kos_self()->flags & KOS_TABLE_TASK_CONSOLE) != 0u;
            kos_byte_ring_init(&tx_, tx_bytes_, TX_SIZE);
            kos_byte_ring_init(&rx_, rx_bytes_, RX_SIZE);
            Watcher found = {};
            while (kos_find_watcher(watcher_count_, &found.cap, &found.badge) == 0)
            {
                watchers_[watcher_count_] = found;
                watcher_count_++;
            }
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
                opened = kos_uart_open(&uart_, device, &cfg_);
            }
            if (opened == -KOS_ENOTSUP)
            {
                cfg_.baud = BAUD;
                opened = kos_uart_open(&uart_, device, &cfg_);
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

        [[noreturn]] void run(char const* path)
        {
            kos_cap_t ep = KOS_CAP_NONE;
            int const served = kos_find_served(path, &ep);
            if (served != 0)
            {
                end(served);
            }
            struct kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
            opts.notify_cap = uart_.event.notification;
            unsigned char msg[KOS_EP_MSG_MAX];
            kos_reply_t client = KOS_REPLY_NONE;
            size_t answer = 0u;
            while (true)
            {
                opts.until = kept_until();
                opts.notify = uart_.event.bits;
                int32_t const n = kos_reply_recv(client, msg, kos_call_lens_pack(answer, sizeof(msg)), &opts);
                client = KOS_REPLY_NONE;
                answer = 0u;
                // A request may come back with the interrupt.
                if (opts.notify != 0u)
                {
                    serve_interrupt();
                }
                if (n >= 0 and opts.info.reply_to != KOS_REPLY_NONE)
                {
                    answer = serve(opts.info, msg, static_cast<size_t>(n));
                    if (answer != 0u)
                    {
                        client = opts.info.reply_to;
                    }
                }
                else if (n >= 0)
                {
                    if (kos_badge_grants(opts.info.badge, KOS_RIGHT_WRITE))
                    {
                        send(msg, static_cast<uint32_t>(n));
                    }
                }
                else if (n != -KOS_ENOTIFY and n != -KOS_ETIMEDOUT and not kos::serve_transaction_failed(n))
                {
                    end(n);
                }
                answer_kept();
            }
        }

    private:
        char const* device_ = nullptr;
        struct kos_uart uart_ = {};
        struct kos_uart_config cfg_ = {};
        struct kos_uart_stats stats_ = {};
        bool console_ = false;
        kickos::Atomic<uint32_t, kickos::Order::RELAXED> mode_{0u};
        struct kos_byte_ring tx_ = {};
        struct kos_byte_ring rx_ = {};
        unsigned char tx_bytes_[TX_SIZE];
        unsigned char rx_bytes_[RX_SIZE];
        bool tx_short_ = false;
        Watcher watchers_[KICKOS_MAX_SPAWN_GRANTS];
        uint32_t watcher_count_ = 0u;
        Kept kept_[KEPT_MAX]; // the oldest first
        uint32_t kept_count_ = 0u;
        std::chrono::microseconds shifter_step_ = SHIFTER_STEP;
    };
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        end(-KOS_EINVAL);
    }
    Service service;
    service.start(argv[1]);
    service.run(argv[2]);
}
