// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The USB console, a program: usbcon <the USB device controller> <the path it serves>. The board is a serial
// port of the host its cable goes to, whose bytes it serves as <kickos/sys/uart.h>, beside the raw sends
// every standard output is. It ends, with the errno as its status, where it cannot start.
//
// The host may be absent, or never read, so no write waits: each takes what the queue has room for.

#include "usbcon_engine.h"

#include <kickos/config/system.h> // KICKOS_MAX_SPAWN_GRANTS
#include <kickos/driver/usb_cdc_device.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/byte_ring.h>
#include <kickos/sys/console_ring.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/table.h>
#include <kickos/sys/uart.h>

#include <chrono>
#include <new>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    namespace console = kickos::console;
    namespace usb = kickos::usb;
    namespace engine = kickos::usbcon;

    // Whatever its task watches: a bit that is not the controller's costs one pass that finds nothing.
    constexpr uint32_t ANY_EVENT = 0xFFFFFFFFu;
    // A boot's output waits here until a host reads it.
    constexpr uint32_t TX_SIZE = 1024u;
    constexpr uint32_t SEGMENT = 64u;
    constexpr uint32_t REPLY_ROOM = KOS_EP_MSG_MAX - sizeof(struct kos_uart_rsp);
    constexpr std::chrono::milliseconds DRAIN_BOUND{400};

    struct Watcher
    {
        kos_cap_t cap;
        uint32_t badge;
    };

    // A drain whose client waits until the host has every byte taken before it.
    struct Kept
    {
        kos_reply_t client;
        uint32_t sent; // stats.tx_bytes when it came
        uint32_t lost; // the class's count then
        kos_monotonic_t until;
    };
    constexpr uint32_t KEPT_MAX = 4u;

    [[noreturn]] void end(int32_t error)
    {
        exit(-error);
    }

    size_t status_reply(unsigned char* msg, int32_t status, uint32_t len)
    {
        struct kos_uart_rsp rsp = {};
        rsp.status = status;
        rsp.len = static_cast<uint16_t>(len);
        memcpy(msg, &rsp, sizeof(rsp));
        return sizeof(rsp);
    }

    class Service
    {
        // -KOS_EALREADY where a watcher has not taken the last one yet.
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

        // The queued bytes that may leave now: those behind a kept drain wait for its end.
        uint32_t sendable() const
        {
            uint32_t const queued = kos_byte_ring_used(&tx_);
            if (kept_count_ == 0u)
            {
                return queued;
            }
            return queued - (kos_counter_load(&stats_.tx_bytes) - kept_[0].sent);
        }

        // One look at the controller, which also sends: no interrupt says that it could take a packet.
        // Returns whether it had raised anything.
        bool serve_device()
        {
            uint32_t const received = kos_counter_load(&stats_.rx_bytes);
            uint32_t const events = cdc_.pass(sendable());
            if ((events & usb::KOS_USB_EV_FATAL) != 0u)
            {
                end(-KOS_EIO);
            }
            if (kos_counter_load(&stats_.rx_bytes) != received)
            {
                tell(KOS_RIGHT_READ);
            }
            if (tx_short_ and kos_byte_ring_used(&tx_) <= TX_SIZE / 2u)
            {
                tx_short_ = false;
                tell(KOS_RIGHT_WRITE);
            }
            return events != 0u;
        }

        void serve_interrupt()
        {
            kos_counter_increment(&stats_.irq_wakes, 1u);
            if (not serve_device())
            {
                kos_counter_increment(&stats_.irq_spurious, 1u);
            }
        }

        uint32_t queue(unsigned char const* bytes, uint32_t n)
        {
            uint32_t const took = kos_byte_ring_push(&tx_, bytes, n);
            kos_counter_increment(&stats_.tx_bytes, took);
            return took;
        }

        // Answers each kept drain whose bytes the host has, or never will, or whose bound has passed.
        void answer_kept()
        {
            while (kept_count_ != 0u)
            {
                Kept const kept = kept_[0];
                int32_t status = 0;
                if (cdc_.lost() != kept.lost)
                {
                    status = -KOS_EIO;
                }
                else if (sendable() != 0u or not cdc_.all_acknowledged())
                {
                    if (kos_monotonic_now().ns < kept.until.ns)
                    {
                        return;
                    }
                    status = -KOS_EBUSY;
                }
                kept_count_--;
                memmove(&kept_[0], &kept_[1], kept_count_ * sizeof(Kept));
                unsigned char msg[sizeof(struct kos_uart_rsp)];
                // -KOS_ESRCH where the client gave up.
                (void)kos_reply(kept.client, msg, status_reply(msg, status, 0u));
                (void)serve_device();
            }
        }

        // Returns 0 for a client kept, for answer_kept to answer.
        size_t drain(unsigned char* msg, struct kos_recv_info const& from, struct kos_uart_req const& req)
        {
            if ((req.flags & ~static_cast<uint32_t>(KOS_UART_F_NONBLOCK)) != 0u)
            {
                return status_reply(msg, -KOS_EINVAL, 0u);
            }
            if ((req.flags & KOS_UART_F_NONBLOCK) != 0u)
            {
                (void)serve_device();
                if (kos_byte_ring_used(&tx_) != 0u or not cdc_.all_acknowledged())
                {
                    return status_reply(msg, -KOS_EBUSY, 0u);
                }
                return status_reply(msg, 0, 0u);
            }
            if (kept_count_ == KEPT_MAX)
            {
                return status_reply(msg, -KOS_EAGAIN, 0u);
            }
            kept_[kept_count_] = {from.reply_to, kos_counter_load(&stats_.tx_bytes), cdc_.lost(),
                                  kos::after(DRAIN_BOUND)};
            kept_count_++;
            return 0u;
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
                    tx_short_ = tx_short_ or took < req.len;
                    (void)serve_device();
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
                    // Judged and not kept: the one mode there is is the one it runs in.
                    kickos::Atomic<uint32_t, kickos::Order::RELAXED> mode{KOS_UART_F_NONBLOCK};
                    return status_reply(msg, console::mode_apply(&mode, req.flags, KOS_UART_F_NONBLOCK), 0u);
                }
                case KOS_UART_CONFIGURE:
                {
                    return status_reply(msg, -KOS_ENOTSUP, 0u);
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

        // Returns the bytes given that were taken, to the last whole segment.
        uint32_t send_expanded(unsigned char const* bytes, uint32_t n)
        {
            uint32_t done = 0u;
            while (done < n)
            {
                unsigned char cooked[SEGMENT];
                uint32_t taken = 0u;
                uint32_t const len = console::cook_crlf(bytes + done, n - done, cooked, sizeof(cooked), &taken);
                uint32_t const took = queue(cooked, len);
                (void)serve_device();
                if (took < len)
                {
                    return done;
                }
                done += taken;
            }
            return done;
        }

        // A raw send, or what fits of it.
        void send(unsigned char const* bytes, uint32_t n)
        {
            uint32_t took = 0u;
            if (KICKOS_CONSOLE_CRLF and console_)
            {
                took = send_expanded(bytes, n);
            }
            else
            {
                took = queue(bytes, n);
                (void)serve_device();
            }
            kos_counter_increment(&stats_.tx_dropped, n - took);
        }

    public:
        void start(char const* device)
        {
            if (strcmp(device, engine::DEVICE) != 0)
            {
                end(-KOS_ENOENT);
            }
            kos_window_t const window = kos_grant_mmio(device);
            if (kos_window_addr(window) == nullptr)
            {
                end(-KOS_EACCES);
            }
            console_ = (kos_self()->flags & KOS_TABLE_TASK_CONSOLE) != 0u;
            kos_byte_ring_init(&tx_, tx_bytes_, TX_SIZE);
            kos_byte_ring_init(&rx_, rx_bytes_, engine::RX_SIZE);
            uint32_t badge = KOS_BADGE_NONE;
            for (kos_cap_t cap = kos_grant_watcher(0u, &badge); cap != KOS_CAP_NONE;
                 cap = kos_grant_watcher(watcher_count_, &badge))
            {
                watchers_[watcher_count_] = {cap, badge};
                watcher_count_++;
            }
            events_ = kos_grant_notify("/self/events");
            // The first wait forgets what an edge line raised before it, so it comes ahead of the
            // bring-up.
            int const armed = kos_notify_wait(events_, ANY_EVENT, KOS_POLL, nullptr);
            if (armed != 0 and armed != -KOS_EAGAIN)
            {
                end(armed);
            }
            // A USB error of any controller counts as framing. A packet has no parity and no noise flag.
            kos_uart_stats_measure(&stats_, KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED | KOS_UART_STAT_RX_BYTES
                                                 | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING
                                                 | KOS_UART_STAT_IRQ_WAKES | KOS_UART_STAT_IRQ_SPURIOUS);
            int32_t const up = cdc_.bring_up(window, console_);
            if (up != 0)
            {
                end(up);
            }
        }

        [[noreturn]] void run(char const* path)
        {
            struct kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, kos_grant_endpoint(path), 0u, KOS_NEVER);
            opts.notify_cap = events_;
            unsigned char msg[KOS_EP_MSG_MAX];
            kos_reply_t client = KOS_REPLY_NONE;
            size_t answer = 0u;
            while (true)
            {
                opts.until = KOS_NEVER;
                if (kept_count_ != 0u)
                {
                    opts.until = kept_[0].until;
                }
                opts.notify = ANY_EVENT;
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
        struct kos_uart_stats stats_ = {};
        struct kos_byte_ring tx_ = {};
        struct kos_byte_ring rx_ = {};
        engine::Controller controller_;
        usb::Cdc<engine::Controller, engine::Speed> cdc_{controller_, &tx_, &rx_, &stats_};
        bool console_ = false;
        kos_cap_t events_ = KOS_CAP_NONE;
        bool tx_short_ = false;
        Watcher watchers_[KICKOS_MAX_SPAWN_GRANTS];
        uint32_t watcher_count_ = 0u;
        Kept kept_[KEPT_MAX]; // the oldest first
        uint32_t kept_count_ = 0u;
        unsigned char tx_bytes_[TX_SIZE];
        unsigned char rx_bytes_[engine::RX_SIZE];
    };

    // Not on main's stack: the link then counts its queues, and a composition's `stack` need not.
    alignas(Service) unsigned char g_room[sizeof(Service)];
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        end(-KOS_EINVAL);
    }
    Service* const service = new (g_room) Service;
    service->start(argv[1]);
    service->run(argv[2]);
}
