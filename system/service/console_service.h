// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the programs that serve <kickos/sys/uart.h> have in common: the queues, the rights, the kept clients, the
// plain sends every standard output is, and the loop. The device of one is the derived class.

#ifndef KICKOS_SYSTEM_SERVICE_CONSOLE_SERVICE_H
#define KICKOS_SYSTEM_SERVICE_CONSOLE_SERVICE_H

#include <kickos/config/system.h> // KICKOS_MAX_SPAWN_GRANTS
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/byte_ring.h>
#include <kickos/sys/console_ring.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/server.h>
#include <kickos/sys/table.h>
#include <kickos/sys/uart.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace kickos::console
{
    [[noreturn]] inline void end(int32_t error)
    {
        exit(-error);
    }

    class Service
    {
        static constexpr uint32_t SEGMENT = 64u;
        static constexpr uint32_t REPLY_ROOM = KOS_EP_MSG_MAX - KOS_ANSWER_DATA;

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
            uint32_t lost; // what lost() said then
            uint32_t badge;
            struct kos_uart_req req;
        };
        static constexpr uint32_t KEPT_MAX = 4u;

    public:
        [[noreturn]] void run(char const* path)
        {
            struct kos_server s;
            kos_server_open(&s, path);
            s.in.event = event();
            unsigned char msg[KOS_EP_MSG_MAX];
            while (true)
            {
                s.in.until = next_look();
                kos_server_next(&s, msg, sizeof(msg));
                // A request may come back with the interrupt.
                if (s.in.bits != 0u)
                {
                    interrupt();
                }
                if (s.client != KOS_REPLY_NONE)
                {
                    s.answer = serve(s.in, msg);
                    if (s.answer == 0u)
                    {
                        s.client = KOS_REPLY_NONE;
                    }
                }
                else if (kos_badge_grants(s.in.badge, KOS_RIGHT_WRITE))
                {
                    send(msg, s.in.len);
                }
                answer_kept();
            }
        }

    protected:
        // The sizes are powers of two. `mode` holds the kos_uart_flags that a SET_MODE cannot clear.
        Service(unsigned char* tx, uint32_t tx_size, unsigned char* rx, uint32_t rx_size, uint32_t mode)
            : mode_required_(mode)
            , mode_(mode)
        {
            kos_byte_ring_init(&tx_, tx, tx_size);
            kos_byte_ring_init(&rx_, rx, rx_size);
            Watcher found = {};
            while (kos_find_watcher(watcher_count_, &found.cap, &found.badge) == 0)
            {
                watchers_[watcher_count_] = found;
                watcher_count_++;
            }
        }
        ~Service() = default;

        // What the interrupts of the device raise.
        virtual struct kos_event event() const = 0;

        // Takes what raised the interrupt. The device says tell(KOS_RIGHT_READ) where bytes came.
        virtual void interrupt() = 0;

        // Hands the device as many of the first sendable() bytes of tx_ as it takes. Called with none too.
        virtual void push() = 0;

        // Whether the bytes the device was handed have left: 0, -KOS_EAGAIN for not yet, or why they never will.
        virtual int32_t flushed() = 0;

        // Counts up where the device lost bytes it was handed.
        virtual uint32_t lost() const
        {
            return 0u;
        }

        // When to look again at a device that raises no interrupt for its last byte.
        virtual kos_monotonic_t next_look()
        {
            return KOS_NEVER;
        }

        // What a KOS_UART_CONFIGURE of `badge` is answered without the device: the rate in place, or a refusal. 0
        // for another setting, which change() then makes once the bytes before it have left.
        virtual int32_t settled(struct kos_uart_req const&, uint32_t) const
        {
            return -KOS_ENOTSUP;
        }

        // Returns the rate, or the refusal with the setting before it running again.
        virtual int32_t change(struct kos_uart_req const&)
        {
            return -KOS_ENOTSUP;
        }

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
        uint32_t sendable() const
        {
            uint32_t const queued = kos_byte_ring_used(&tx_);
            if (kept_count_ == 0u)
            {
                return queued;
            }
            return queued - (kos_counter_load(&stats_.tx_bytes) - kept_[0].sent);
        }

        // The client whose request is the next to end, KOS_REPLY_NONE for nobody.
        kos_reply_t first_kept() const
        {
            if (kept_count_ == 0u)
            {
                return KOS_REPLY_NONE;
            }
            return kept_[0].client;
        }

        // push(), which makes room for a writer that found too little.
        void send_queued()
        {
            push();
            if (tx_short_ and kos_byte_ring_used(&tx_) <= tx_.size / 2u)
            {
                tx_short_ = false;
                tell(KOS_RIGHT_WRITE);
            }
        }

        bool const console_ = (kos_self()->flags & KOS_TABLE_TASK_CONSOLE) != 0u;
        struct kos_uart_stats stats_ = {};
        struct kos_byte_ring tx_ = {};
        struct kos_byte_ring rx_ = {};

    private:
        uint32_t take(unsigned char const* bytes, uint32_t n)
        {
            uint32_t const took = kos_byte_ring_push(&tx_, bytes, n);
            kos_counter_increment(&stats_.tx_bytes, took);
            return took;
        }

        uint32_t queue(unsigned char const* bytes, uint32_t n)
        {
            uint32_t const took = take(bytes, n);
            send_queued();
            return took;
        }

        // Takes the kept request at `i` out, and returns its client. What waited behind it alone may leave then,
        // with the next send_queued.
        kos_reply_t forget(uint32_t i)
        {
            kos_reply_t const client = kept_[i].client;
            kept_count_--;
            memmove(&kept_[i], &kept_[i + 1u], (kept_count_ - i) * sizeof(Kept));
            return client;
        }

        // Whether the bytes before the first kept request have left, as flushed() says it.
        int32_t first_left()
        {
            if (lost() != kept_[0].lost)
            {
                return -KOS_EIO;
            }
            if (sendable() != 0u)
            {
                return -KOS_EAGAIN;
            }
            return flushed();
        }

        // To a client that was kept, whose place may let the bytes behind it leave.
        void answer(kos_reply_t client, int32_t result)
        {
            // -KOS_ESRCH where the client gave up.
            (void)kos_reply(client, &result, sizeof(result));
            send_queued();
        }

        // Answers each kept request that needs nothing of the device or whose bytes have left.
        void answer_kept()
        {
            while (kept_count_ != 0u)
            {
                Kept const kept = kept_[0];
                bool const configures = kept.req.op == KOS_UART_CONFIGURE;
                int32_t result = 0;
                if (configures)
                {
                    result = settled(kept.req, kept.badge);
                }
                bool const waits = result == 0;
                if (waits)
                {
                    result = first_left();
                    if (result == -KOS_EAGAIN)
                    {
                        return;
                    }
                }
                (void)forget(0u);
                if (waits and configures and result == 0)
                {
                    result = change(kept.req);
                }
                answer(kept.client, result);
            }
        }

        // Returns 0 once kept, for answer_kept to answer.
        size_t keep(unsigned char* msg, struct kos_recv const& from, struct kos_uart_req const& req)
        {
            if (kept_count_ == KEPT_MAX)
            {
                return kos_answer_put(msg, -KOS_EAGAIN, 0u);
            }
            kept_[kept_count_] = {from.reply_to, kos_counter_load(&stats_.tx_bytes), lost(), from.badge, req};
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
                answer(forget(i), -KOS_ECANCELED);
                return;
            }
        }

        size_t configure(unsigned char* msg, struct kos_recv const& from, struct kos_uart_req const& req)
        {
            int32_t const rate = settled(req, from.badge);
            if (rate < 0)
            {
                return kos_answer_put(msg, rate, 0u);
            }
            withdraw(from.badge);
            if (rate != 0)
            {
                return kos_answer_put(msg, rate, 0u);
            }
            return keep(msg, from, req);
        }

        size_t drain(unsigned char* msg, struct kos_recv const& from, struct kos_uart_req const& req)
        {
            if ((req.flags & ~static_cast<uint32_t>(KOS_UART_F_NONBLOCK)) != 0u)
            {
                return kos_answer_put(msg, -KOS_EINVAL, 0u);
            }
            if ((req.flags & KOS_UART_F_NONBLOCK) == 0u)
            {
                return keep(msg, from, req);
            }
            send_queued();
            if (kos_byte_ring_used(&tx_) != 0u)
            {
                return kos_answer_put(msg, -KOS_EAGAIN, 0u);
            }
            return kos_answer_put(msg, flushed(), 0u);
        }

        // Answers the request in `msg` in place. Returns the answer's length, or 0 for a client kept or answered here.
        size_t serve(struct kos_recv const& from, unsigned char* msg)
        {
            struct kos_uart_req req;
            if (from.len < sizeof(req))
            {
                return kos_answer_put(msg, -KOS_EINVAL, 0u);
            }
            memcpy(&req, msg, sizeof(req));
            if (not kos_badge_grants(from.badge, op_right(req.op)))
            {
                return kos_answer_put(msg, -KOS_EACCES, 0u);
            }
            switch (req.op)
            {
                case KOS_UART_WRITE:
                {
                    if (req.len > from.len - sizeof(req))
                    {
                        return kos_answer_put(msg, -KOS_EINVAL, 0u);
                    }
                    uint32_t const took = take(msg + sizeof(req), req.len);
                    // Set ahead of the push, after which there may be room already.
                    tx_short_ = tx_short_ or took < req.len;
                    send_queued();
                    return kos_answer_put(msg, static_cast<int32_t>(took), 0u);
                }
                case KOS_UART_READ:
                {
                    if ((req.flags & KOS_UART_F_BLOCK) != 0u)
                    {
                        return kos_answer_put(msg, -KOS_ENOSYS, 0u);
                    }
                    uint32_t want = req.len;
                    if (want > REPLY_ROOM)
                    {
                        want = REPLY_ROOM;
                    }
                    uint32_t const got = kos_byte_ring_peek(&rx_, msg + KOS_ANSWER_DATA, want);
                    size_t const len = kos_answer_put(msg, static_cast<int32_t>(got), got);
                    if (got == 0u)
                    {
                        return len;
                    }
                    // Answered here, for what became of it: the bytes of a client that gave up are the next one's.
                    if (kos_reply(from.reply_to, msg, len) == 0)
                    {
                        kos_byte_ring_drop(&rx_, got);
                    }
                    return 0u;
                }
                case KOS_UART_STATS:
                {
                    stats_pack(msg + KOS_ANSWER_DATA, &stats_, from.badge);
                    return kos_answer_put(msg, sizeof(stats_), sizeof(stats_));
                }
                case KOS_UART_SET_MODE:
                {
                    return kos_answer_put(msg, mode_apply(&mode_, req.flags, mode_required_), 0u);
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
                    return kos_answer_put(msg, -KOS_EINVAL, 0u);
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
                    int const rc = kos_event_wait(event(), next_look(), nullptr);
                    if (rc == 0)
                    {
                        interrupt();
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

        // Returns the bytes taken, to the last whole segment.
        uint32_t send_expanded(unsigned char const* bytes, uint32_t n)
        {
            uint32_t done = 0u;
            while (done < n)
            {
                unsigned char cooked[SEGMENT];
                uint32_t taken = 0u;
                uint32_t const len = cook_crlf(bytes + done, n - done, cooked, sizeof(cooked), &taken);
                if (send_raw(cooked, len) < len)
                {
                    break;
                }
                done += taken;
            }
            return done;
        }

        void send(unsigned char const* bytes, uint32_t n)
        {
            uint32_t took = 0u;
            if (KICKOS_CONSOLE_CRLF and console_)
            {
                took = send_expanded(bytes, n);
            }
            else
            {
                took = send_raw(bytes, n);
            }
            kos_counter_increment(&stats_.tx_dropped, n - took);
        }

        uint32_t const mode_required_;
        kickos::Atomic<uint32_t, kickos::Order::RELAXED> mode_;
        bool tx_short_ = false;
        Watcher watchers_[KICKOS_MAX_SPAWN_GRANTS];
        uint32_t watcher_count_ = 0u;
        Kept kept_[KEPT_MAX]; // the oldest first
        uint32_t kept_count_ = 0u;
    };
}

#endif
