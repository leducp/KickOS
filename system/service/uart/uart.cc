// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART driver, a program: uart <the UART> <the path it serves>. It opens the one and serves
// <kickos/sys/uart.h> on the other, beside the raw sends every standard output is. Its UART's lines
// are the first thing its task watches. It ends, with the errno as its status, where it cannot start.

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

    constexpr uint32_t UART_EVENT = 1u << 0;
    constexpr uint32_t BAUD = 115200u;
    constexpr uint32_t TX_SIZE = 512u;
    constexpr uint32_t RX_SIZE = 256u;
    constexpr uint32_t SEGMENT = 64u;
    constexpr uint32_t REPLY_ROOM = KOS_EP_MSG_MAX - sizeof(struct kos_uart_rsp);
    constexpr std::chrono::milliseconds SEND_BOUND{200};
    constexpr std::chrono::microseconds SHIFTER_STEP{100};

    char const* g_device = nullptr;
    struct kos_uart g_uart = {};
    struct kos_uart_config g_cfg = {};
    struct kos_uart_stats g_stats = {};
    int32_t g_rate = 0;
    bool g_console = false;
    kickos::Atomic<uint32_t, kickos::Order::RELAXED> g_mode{0u};
    struct kos_byte_ring g_tx = {};
    struct kos_byte_ring g_rx = {};
    unsigned char g_tx_bytes[TX_SIZE];
    unsigned char g_rx_bytes[RX_SIZE];
    bool g_tx_short = false;

    struct Watcher
    {
        kos_cap_t cap;
        uint32_t badge;
    };
    Watcher g_watchers[KICKOS_MAX_SPAWN_GRANTS];
    uint32_t g_watcher_count = 0u;

    // A drain or a change of setting whose client waits until every byte taken before it has left.
    struct Kept
    {
        kos_reply_t client;
        uint32_t sent; // g_stats.tx_bytes when it came
        kos_monotonic_t until;
        bool configures;
        struct kos_uart_config cfg;
    };
    constexpr uint32_t KEPT_MAX = 4u;
    Kept g_kept[KEPT_MAX]; // the oldest first
    uint32_t g_kept_count = 0u;

    [[noreturn]] void end(int32_t error)
    {
        exit(-error);
    }

    // -KOS_EALREADY where a watcher has not taken the last one yet.
    void tell(uint32_t right)
    {
        for (uint32_t i = 0u; i < g_watcher_count; i++)
        {
            if (kos_badge_grants(g_watchers[i].badge, right))
            {
                (void)kos_notify(g_watchers[i].cap);
            }
        }
    }

    // The queued bytes that may leave now: those behind a kept request wait for its end.
    uint32_t sendable()
    {
        uint32_t const queued = kos_byte_ring_used(&g_tx);
        if (g_kept_count == 0u)
        {
            return queued;
        }
        return queued - (kos_counter_load(&g_stats.tx_bytes) - g_kept[0].sent);
    }

    void send_queued()
    {
        uint32_t may_leave = sendable();
        uint32_t have = 0u;
        uint32_t took = 0u;
        do
        {
            unsigned char const* const oldest = kos_byte_ring_front(&g_tx, &have);
            if (have > may_leave)
            {
                have = may_leave;
            }
            // Called with nothing to send too, which is what disarms the transmit interrupt.
            took = static_cast<uint32_t>(kos_uart_write(&g_uart, oldest, have));
            kos_byte_ring_drop(&g_tx, took);
            may_leave -= took;
        } while (took == have and may_leave != 0u);
        if (g_tx_short and kos_byte_ring_used(&g_tx) <= TX_SIZE / 2u)
        {
            g_tx_short = false;
            tell(KOS_RIGHT_WRITE);
        }
    }

    uint32_t rx_lost()
    {
        return kos_counter_load(&g_stats.rx_dropped) + kos_counter_load(&g_stats.rx_framing)
               + kos_counter_load(&g_stats.rx_parity) + kos_counter_load(&g_stats.rx_noise);
    }

    void serve_interrupt()
    {
        kos_counter_increment(&g_stats.irq_wakes, 1u);
        uint32_t const lost = rx_lost();
        bool const sending = kos_byte_ring_used(&g_tx) != 0u;
        unsigned char seg[SEGMENT];
        uint32_t const got = static_cast<uint32_t>(kos_uart_read(&g_uart, seg, SEGMENT));
        uint32_t const queued = kos_byte_ring_push(&g_rx, seg, got);
        kos_counter_increment(&g_stats.rx_dropped, got - queued);
        send_queued();
        if (got != 0u)
        {
            tell(KOS_RIGHT_READ);
        }
        else if (not sending and rx_lost() == lost)
        {
            kos_counter_increment(&g_stats.irq_spurious, 1u);
        }
    }

    uint32_t queue(unsigned char const* bytes, uint32_t n)
    {
        uint32_t const took = kos_byte_ring_push(&g_tx, bytes, n);
        kos_counter_increment(&g_stats.tx_bytes, took);
        send_queued();
        return took;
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

    // Returns the rate, or the refusal with the setting before it running again.
    int32_t reopen(struct kos_uart_config const& cfg)
    {
        (void)kos_uart_close(&g_uart);
        int32_t const rate = kos_uart_open(&g_uart, g_device, &cfg);
        if (rate > 0)
        {
            g_cfg = cfg;
            g_rate = rate;
            kos_byte_ring_drop(&g_rx, kos_byte_ring_used(&g_rx));
            return rate;
        }
        g_rate = kos_uart_open(&g_uart, g_device, &g_cfg);
        if (g_rate <= 0)
        {
            end(g_rate);
        }
        return rate;
    }

    // Answers each kept request whose bytes have left or whose bound has passed.
    void answer_kept()
    {
        while (g_kept_count != 0u)
        {
            Kept const kept = g_kept[0];
            int32_t status = -KOS_EBUSY;
            if (sendable() == 0u)
            {
                status = kos_uart_drained(&g_uart);
            }
            if (status != 0 and kos_monotonic_now().ns < kept.until.ns)
            {
                return;
            }
            g_kept_count--;
            memmove(&g_kept[0], &g_kept[1], g_kept_count * sizeof(Kept));
            unsigned char msg[sizeof(struct kos_uart_rsp) + sizeof(int32_t)];
            size_t len = 0u;
            if (status == 0 and kept.configures)
            {
                len = rate_reply(msg, reopen(kept.cfg));
            }
            else
            {
                len = status_reply(msg, status, 0u);
            }
            // -KOS_ESRCH where the client gave up.
            (void)kos_reply(kept.client, msg, len);
            send_queued();
        }
    }

    kos_monotonic_t kept_until()
    {
        if (g_kept_count == 0u)
        {
            return KOS_NEVER;
        }
        kos_monotonic_t until = g_kept[0].until;
        if (sendable() == 0u)
        {
            // No interrupt says that the last byte left the shifter.
            kos_monotonic_t const step = kos::after(SHIFTER_STEP);
            if (step.ns < until.ns)
            {
                until = step;
            }
        }
        return until;
    }

    // Returns 0 once kept, for answer_kept to answer.
    size_t keep(unsigned char* msg, kos_reply_t client, struct kos_uart_config const* cfg)
    {
        if (g_kept_count == KEPT_MAX)
        {
            return status_reply(msg, -KOS_EAGAIN, 0u);
        }
        Kept& kept = g_kept[g_kept_count];
        kept.client = client;
        kept.sent = kos_counter_load(&g_stats.tx_bytes);
        kept.until = kos::after(SEND_BOUND);
        kept.configures = cfg != nullptr;
        if (kept.configures)
        {
            kept.cfg = *cfg;
        }
        g_kept_count++;
        return 0u;
    }

    size_t configure(unsigned char* msg, struct kos_uart_req const& req, uint32_t badge, kos_reply_t client)
    {
        struct kos_uart_config ask = g_cfg;
        if (req.baud != 0u)
        {
            ask.baud = req.baud;
        }
        ask.data_bits = req.data_bits;
        ask.parity = req.parity;
        ask.stop_bits = req.stop_bits;
        ask.rsv = req.rsv;
        int32_t const bad = kos_uart_cfg_check(&ask);
        if (bad != 0)
        {
            return status_reply(msg, bad, 0u);
        }
        bool const same_rate = ask.baud == g_cfg.baud or ask.baud == static_cast<uint32_t>(g_rate);
        if (same_rate and ask.data_bits == g_cfg.data_bits and ask.parity == g_cfg.parity
            and ask.stop_bits == g_cfg.stop_bits)
        {
            return rate_reply(msg, g_rate);
        }
        if (not kos_badge_grants(badge, KOS_RIGHT_CONFIG))
        {
            return status_reply(msg, -KOS_EACCES, 0u);
        }
        return keep(msg, client, &ask);
    }

    size_t drain(unsigned char* msg, uint8_t flags, kos_reply_t client)
    {
        if ((flags & ~static_cast<uint32_t>(KOS_UART_F_NONBLOCK)) != 0u)
        {
            return status_reply(msg, -KOS_EINVAL, 0u);
        }
        if ((flags & KOS_UART_F_NONBLOCK) == 0u)
        {
            return keep(msg, client, nullptr);
        }
        if (kos_byte_ring_used(&g_tx) != 0u)
        {
            return status_reply(msg, -KOS_EBUSY, 0u);
        }
        return status_reply(msg, kos_uart_drained(&g_uart), 0u);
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
                    g_tx_short = true;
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
                uint32_t const got = kos_byte_ring_pop(&g_rx, msg + sizeof(struct kos_uart_rsp), want);
                return status_reply(msg, 0, got) + got;
            }
            case KOS_UART_STATS:
            {
                size_t const at = status_reply(msg, 0, sizeof(g_stats));
                console::stats_pack(msg + at, &g_stats, 0u, from.badge);
                return at + sizeof(g_stats);
            }
            case KOS_UART_SET_MODE:
            {
                return status_reply(msg, console::mode_apply(&g_mode, req.flags, 0u), 0u);
            }
            case KOS_UART_CONFIGURE:
            {
                return configure(msg, req, from.badge, from.reply_to);
            }
            case KOS_UART_DRAIN:
            {
                return drain(msg, req.flags, from.reply_to);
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
        while (done < n and (g_mode & KOS_UART_F_NONBLOCK) == 0u)
        {
            if (kos_byte_ring_space(&g_tx) == 0u)
            {
                int const rc = kos_notify_wait(UART_EVENT, kept_until(), nullptr);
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
        kos_counter_increment(&g_stats.tx_dropped, n - done);
    }

    void send(unsigned char const* bytes, uint32_t n)
    {
        if (KICKOS_CONSOLE_CRLF and g_console)
        {
            send_console(bytes, n);
            return;
        }
        kos_counter_increment(&g_stats.tx_dropped, n - send_raw(bytes, n));
    }

    void start(char const* device)
    {
        g_device = device;
        g_console = (kos_self()->flags & KOS_TABLE_TASK_CONSOLE) != 0u;
        kos_byte_ring_init(&g_tx, g_tx_bytes, TX_SIZE);
        kos_byte_ring_init(&g_rx, g_rx_bytes, RX_SIZE);
        uint32_t badge = KOS_BADGE_NONE;
        for (kos_cap_t cap = kos_grant_watcher(0u, &badge); cap != KOS_CAP_NONE;
             cap = kos_grant_watcher(g_watcher_count, &badge))
        {
            g_watchers[g_watcher_count] = {cap, badge};
            g_watcher_count++;
        }
        int const bound = kos_notify_bind(kos_grant_notify("/init/events"));
        if (bound != 0)
        {
            end(bound);
        }
        // The first wait forgets what an edge line raised before it, so it comes ahead of the open.
        (void)kos_notify_wait(UART_EVENT, KOS_POLL, nullptr);
        kos_uart_stats_measure(&g_stats, KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED | KOS_UART_STAT_RX_DROPPED
                                             | KOS_UART_STAT_IRQ_WAKES | KOS_UART_STAT_IRQ_SPURIOUS);
        g_cfg.stats = &g_stats;
        g_cfg.data_bits = 8u;
        g_cfg.parity = KOS_UART_PARITY_NONE;
        g_cfg.stop_bits = 1u;
        if (g_console)
        {
            // The rate the kernel left, which a board may boot without.
            g_rate = kos_uart_open(&g_uart, device, &g_cfg);
        }
        if (g_rate == 0 or g_rate == -KOS_ENOTSUP)
        {
            g_cfg.baud = BAUD;
            g_rate = kos_uart_open(&g_uart, device, &g_cfg);
        }
        if (g_rate <= 0)
        {
            end(g_rate);
        }
    }
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        end(-KOS_EINVAL);
    }
    start(argv[1]);
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kos_grant_endpoint(argv[2]), 0u, KOS_NEVER);
    unsigned char msg[KOS_EP_MSG_MAX];
    kos_reply_t client = KOS_REPLY_NONE;
    size_t answer = 0u;
    while (true)
    {
        opts.until = kept_until();
        opts.notify = UART_EVENT;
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
