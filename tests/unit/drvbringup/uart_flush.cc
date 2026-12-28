// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// KOS_UART_DRAIN on a buffered UART console (docs/reference/console.md): the service thread
// answers only once the ring AND the device's transmit path have drained, or its bound expired,
// and the reply carries which. The service loop of <kickos/sys/console_service.h> and the IRQ
// loop of <kickos/sys/uart_service.h> run here on two host threads over a fake device whose FIFO
// empties only through a test of its transmit path, so a byte still in the FIFO when the reply goes
// is a drain that did not wait. Also the IRQ loop's count of the wakes that found nothing.

#include <kickos/sys/driver_service.h>
#include <kickos/sys/uart_service.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <string.h>

namespace uart = kickos::uart;

namespace
{
    constexpr uint32_t FIFO_DEPTH = 64u;

    // Never destroyed: a parked thread still waits on them at exit, and destroying a condition
    // variable with a waiter blocks.
    std::mutex& g_lock = *new std::mutex;
    std::condition_variable& g_raised = *new std::condition_variable;
    bool g_pending = false;
    // Bumped at each arm's end: an IRQ thread of an earlier generation parks for good.
    uint32_t g_generation = 0u;
    thread_local uint32_t t_generation = 0u;

    // The device, under g_lock.
    uint8_t g_fifo[FIFO_DEPTH];
    uint32_t g_fifo_used = 0u;
    std::string g_wire;
    // Non-zero: the transmit path never drains, every test answering it.
    int32_t g_flush_rc = 0;
    // The tests answered busy before the transmit path drains.
    uint32_t g_busy_tests = 0u;
    // Blocking flushes, a wait on the device, and single tests of its transmit path.
    std::atomic<uint32_t> g_dev_flushes{0u};
    std::atomic<uint32_t> g_drained_tests{0u};

    std::atomic<uint32_t> g_sleeps{0u};
    std::atomic<bool> g_real_sleep{true};

    // Receive errors the next device read clears, counted into g_rx_stats.
    std::atomic<uint32_t> g_rx_errors{0u};
    struct kos_uart_stats* g_rx_stats = nullptr;
    std::atomic<uint32_t> g_waits{0u};
    // Under g_lock: the current IRQ thread is blocked in its wait.
    bool g_waiting = false;

    // The service thread's script: what each receive delivers, a plain send or a KOS_UART_DRAIN
    // call, and what the device held when the receive after the last message was reached.
    constexpr kos_cap_t REPLY_CAP = 40;
    char const* const DRAIN = "drain";
    char const* const DRAIN_ONCE = "drain once";
    char const* const DRAIN_UNKNOWN = "drain with an unknown flag";
    char const* const CONFIGURE = "configure";
    char const* g_script[4] = {};
    uint32_t g_script_badge[4] = {};
    uint32_t g_script_len = 0u;
    uint32_t g_receives = 0u;
    uint32_t g_fifo_at_return = 0u;
    std::string g_wire_at_return;
    // The status of the reply the service sent with its last receive, and the FIFO then.
    bool g_replied = false;
    int32_t g_reply_status = 1;
    uint32_t g_fifo_at_reply = 0u;
    // A KOS_UART_CONFIGURE call's request, and the rate its reply carried.
    struct kos_uart_req g_configure = {};
    uint32_t g_reply_rate = 0u;

    // The device's opens and closes, in order: the rate asked, 0 for a close. It opens at any rate
    // but g_open_refuses.
    std::vector<uint32_t> g_opens;
    std::string g_wire_at_close;
    uint32_t g_open_refuses = 0u;
    constexpr uint16_t WINDOW = 2u;
    char const* const DEVICE = "/raw/uart1";

    void arm_reset()
    {
        std::lock_guard<std::mutex> lk(g_lock);
        g_pending = false;
        g_fifo_used = 0u;
        g_wire.clear();
        g_flush_rc = 0;
        g_busy_tests = 0u;
        g_dev_flushes = 0u;
        g_drained_tests = 0u;
        g_sleeps = 0u;
        g_real_sleep = true;
        g_rx_errors = 0u;
        g_rx_stats = nullptr;
        g_waits = 0u;
        g_waiting = false;
        g_script_len = 0u;
        for (uint32_t& badge : g_script_badge)
        {
            badge = KOS_RIGHT_WRITE;
        }
        g_receives = 0u;
        g_fifo_at_return = 0u;
        g_wire_at_return.clear();
        g_replied = false;
        g_reply_status = 1;
        g_fifo_at_reply = 0u;
        g_configure = {};
        g_reply_rate = 0u;
        g_opens.clear();
        g_wire_at_close.clear();
        g_open_refuses = 0u;
    }

    void retire_irq_thread()
    {
        std::lock_guard<std::mutex> lk(g_lock);
        g_generation++;
        g_raised.notify_all();
    }

    void irq_thread_body(uart::Shared* sh, uint32_t generation)
    {
        t_generation = generation;
        struct kos_uart dev = {};
        dev.regs = 1u;
        dev.window = WINDOW;
        uart::irq_loop(dev, sh);
    }

    // Until the IRQ thread is blocked in its wait with no raise pending: one still working when
    // its arm ends would count its next wake into the next arm's block.
    void wait_parked()
    {
        for (uint32_t i = 0; i < 20000u; i++)
        {
            {
                std::lock_guard<std::mutex> lk(g_lock);
                if (g_waiting and not g_pending)
                {
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }

    std::thread start_irq_thread(uart::Shared* sh)
    {
        uint32_t generation = 0u;
        {
            std::lock_guard<std::mutex> lk(g_lock);
            generation = g_generation;
        }
        return std::thread(irq_thread_body, sh, generation);
    }
}

extern "C"
{
    int kos_reply_recv(kos_cap_t reply_cap, void* buf, uintptr_t, struct kos_reply_recv_opts* opts)
    {
        if (reply_cap == REPLY_CAP)
        {
            struct kos_uart_rsp rsp;
            memcpy(&rsp, buf, sizeof(rsp));
            std::lock_guard<std::mutex> lk(g_lock);
            g_replied = true;
            g_reply_status = rsp.status;
            if (rsp.len == sizeof(g_reply_rate))
            {
                memcpy(&g_reply_rate, static_cast<uint8_t const*>(buf) + sizeof(rsp), sizeof(g_reply_rate));
            }
            g_fifo_at_reply = g_fifo_used;
        }
        uint32_t const i = g_receives;
        g_receives++;
        if (i < g_script_len)
        {
            opts->info.badge = g_script_badge[i];
        }
        if (i < g_script_len and (g_script[i] == DRAIN or g_script[i] == DRAIN_ONCE or g_script[i] == DRAIN_UNKNOWN))
        {
            struct kos_uart_req req = {};
            req.op = KOS_UART_DRAIN;
            if (g_script[i] == DRAIN_ONCE)
            {
                req.flags = KOS_UART_F_NONBLOCK;
            }
            if (g_script[i] == DRAIN_UNKNOWN)
            {
                req.flags = KOS_UART_F_NONBLOCK | 0x80u;
            }
            memcpy(buf, &req, sizeof(req));
            opts->info.reply_cap = REPLY_CAP;
            return static_cast<int>(sizeof(req));
        }
        if (i < g_script_len and g_script[i] == CONFIGURE)
        {
            memcpy(buf, &g_configure, sizeof(g_configure));
            opts->info.reply_cap = REPLY_CAP;
            return static_cast<int>(sizeof(g_configure));
        }
        if (i < g_script_len)
        {
            size_t const n = strlen(g_script[i]);
            memcpy(buf, g_script[i], n);
            return static_cast<int>(n);
        }
        std::lock_guard<std::mutex> lk(g_lock);
        g_fifo_at_return = g_fifo_used;
        g_wire_at_return = g_wire;
        return -KOS_EBADF;
    }

    // Latched like the kernel's: a raise with nobody waiting is delivered to the next wait.
    int kos_notify(kos_cap_t)
    {
        std::lock_guard<std::mutex> lk(g_lock);
        g_pending = true;
        g_raised.notify_all();
        return 0;
    }

    int kos_word_wake(uint32_t*, uint32_t, uint32_t)
    {
        std::lock_guard<std::mutex> lk(g_lock);
        g_raised.notify_all();
        return 0;
    }

    int kos_word_wait(uint32_t* word, uint32_t expect, kos_monotonic_t)
    {
        std::unique_lock<std::mutex> lk(g_lock);
        g_raised.wait(lk, [&] { return __atomic_load_n(word, __ATOMIC_ACQUIRE) != expect; });
        return 0;
    }

    int kos_notify_bind(kos_cap_t)
    {
        return 0;
    }

    int kos_notify_wait(uint32_t, kos_monotonic_t, uint32_t*)
    {
        g_waits.store(g_waits.load() + 1u);
        std::unique_lock<std::mutex> lk(g_lock);
        g_waiting = true;
        g_raised.wait(lk, [] { return g_pending or t_generation != g_generation; });
        if (t_generation == g_generation)
        {
            g_waiting = false;
        }
        while (t_generation != g_generation)
        {
            // An earlier arm's thread: returning would let irq_loop exit the process.
            g_raised.wait(lk);
        }
        g_pending = false;
        return 0;
    }

    void kos_sleep_for(kos_duration_t d)
    {
        g_sleeps.store(g_sleeps.load() + 1u);
        if (g_real_sleep)
        {
            std::this_thread::sleep_for(std::chrono::nanoseconds(d.ns));
        }
    }

    int32_t kos_uart_read(struct kos_uart*, unsigned char*, uint32_t)
    {
        if (g_rx_errors != 0u)
        {
            g_rx_errors.store(g_rx_errors.load() - 1u);
            kos_counter_increment(&g_rx_stats->rx_dropped, 1u);
        }
        return 0;
    }

    int32_t kos_uart_write(struct kos_uart*, unsigned char const* src, uint32_t n)
    {
        std::lock_guard<std::mutex> lk(g_lock);
        uint32_t took = 0u;
        while (took < n and g_fifo_used < FIFO_DEPTH)
        {
            g_fifo[g_fifo_used] = src[took];
            g_fifo_used++;
            took++;
        }
        return static_cast<int32_t>(took);
    }

    int32_t kos_uart_drained(struct kos_uart*)
    {
        g_drained_tests.store(g_drained_tests.load() + 1u);
        std::lock_guard<std::mutex> lk(g_lock);
        if (g_flush_rc != 0)
        {
            return g_flush_rc;
        }
        if (g_busy_tests != 0u)
        {
            g_busy_tests--;
            return -KOS_EBUSY;
        }
        g_wire.append(reinterpret_cast<char const*>(g_fifo), g_fifo_used);
        g_fifo_used = 0u;
        return 0;
    }

    int32_t kos_uart_flush(struct kos_uart* u)
    {
        g_dev_flushes.store(g_dev_flushes.load() + 1u);
        while (true)
        {
            int32_t const rc = kos_uart_drained(u);
            if (rc != -KOS_EBUSY or g_flush_rc != 0)
            {
                return rc;
            }
        }
    }

    int32_t kos_uart_close(struct kos_uart* u)
    {
        g_opens.push_back(0u);
        {
            std::lock_guard<std::mutex> lk(g_lock);
            g_wire_at_close = g_wire;
        }
        u->regs = 0u;
        return 0;
    }

    int32_t kos_uart_open_window(struct kos_uart* u, uint32_t window, char const* device,
                                 struct kos_uart_config const* cfg)
    {
        g_opens.push_back(cfg->baud);
        if (window != WINDOW or device != DEVICE or u->regs != 0u)
        {
            return -KOS_EBADF;
        }
        if (cfg->baud == g_open_refuses)
        {
            return -KOS_ENOTSUP;
        }
        u->regs = 1u;
        u->window = static_cast<uint16_t>(window);
        return static_cast<int32_t>(cfg->baud) - 1;
    }
}

namespace kickos::driver
{
    void trap()
    {
        abort();
    }
}

namespace
{
    alignas(16) uart::Shared g_sh;

    TEST(UartFlush, a_drain_is_answered_only_once_the_device_drained)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        std::thread irq = start_irq_thread(&g_sh);
        g_script[0] = "hello\n";
        g_script[1] = DRAIN;
        g_script_len = 2u;
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_TRUE(g_replied);
        EXPECT_EQ(g_reply_status, 0);
        EXPECT_EQ(g_fifo_at_reply, 0u) << "the reply went with bytes still in the device's FIFO";
        EXPECT_EQ(g_wire_at_return.find("hello"), 0u) << "wire: " << g_wire_at_return;
        retire_irq_thread();
        irq.detach();
    }

    // No client writes and the device raises nothing: the announce's own doorbell sends it.
    TEST(UartFlush, the_announce_leaves_with_no_client_writing)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        std::thread irq = start_irq_thread(&g_sh);
        wait_parked();
        uart::announce(&g_sh, "[uart] up\n");
        wait_parked();
        EXPECT_EQ(kos_byte_ring_used(&g_sh.tx), 0u);
        {
            std::lock_guard<std::mutex> lk(g_lock);
            EXPECT_EQ(std::string(reinterpret_cast<char const*>(g_fifo), g_fifo_used),
                      "[uart] up\n");
        }
        retire_irq_thread();
        irq.detach();
    }

    // The IRQ thread tests a busy transmitter once per wake and never waits on it: the service
    // thread rings again at each poll until the test finds it drained.
    TEST(UartFlush, a_busy_transmitter_is_tested_once_per_ring_and_never_waited_on)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_busy_tests = 5u;
        std::thread irq = start_irq_thread(&g_sh);
        g_script[0] = "hello\n";
        g_script[1] = DRAIN;
        g_script_len = 2u;
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_EQ(g_reply_status, 0);
        EXPECT_EQ(g_fifo_at_reply, 0u);
        EXPECT_EQ(g_dev_flushes, 0u) << "the IRQ thread waited on the device";
        EXPECT_EQ(g_drained_tests, 6u);
        wait_parked();
        retire_irq_thread();
        irq.detach();
    }

    TEST(UartFlush, a_drain_whose_bound_expires_is_answered_as_a_failure)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_real_sleep = false;
        g_script[0] = "hello\n";
        g_script[1] = DRAIN;
        g_script_len = 2u;
        // No IRQ thread: the ring never empties, so the drain's bound expires.
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_TRUE(g_replied);
        EXPECT_EQ(g_reply_status, -KOS_EBUSY);
    }

    TEST(UartFlush, a_zero_length_send_is_taken_and_carries_nothing)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_script[0] = "";
        g_script_len = 1u;
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_FALSE(g_replied);
        EXPECT_EQ(kos_byte_ring_used(&g_sh.tx), 0u);
        EXPECT_EQ(g_sleeps, 0u) << "a probe started a drain";
    }

    TEST(UartFlush, a_plain_send_without_write_is_dropped_uncounted)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_script[0] = "secret\n";
        g_script_badge[0] = KOS_RIGHT_READ | KOS_RIGHT_CONTROL;
        g_script_len = 1u;
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_EQ(kos_byte_ring_used(&g_sh.tx), 0u) << "a send without `write` reached the ring";
        EXPECT_EQ(kos_counter_load(&g_sh.stats.tx_dropped), 0u) << "a refused send counted as a writer's loss";
    }

    void configure_arm(uint32_t baud)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_sh.device = DEVICE;
        g_sh.ucfg.stats = &g_sh.stats;
        g_sh.ucfg.baud = 115200u;
        g_sh.ucfg.data_bits = 8u;
        g_sh.ucfg.stop_bits = 1u;
        g_sh.rate = 115199;
        g_configure.op = KOS_UART_CONFIGURE;
        g_configure.baud = baud;
        g_configure.data_bits = 8u;
        g_configure.parity = KOS_UART_PARITY_EVEN;
        g_configure.stop_bits = 1u;
        g_script[0] = "old\n";
        g_script[1] = CONFIGURE;
        g_script_badge[1] = KOS_RIGHT_CONFIG;
        g_script_len = 2u;
        unsigned char const noise[3] = {1u, 2u, 3u};
        ASSERT_EQ(kos_byte_ring_push(&g_sh.rx, noise, sizeof(noise)), sizeof(noise));
    }

    void run_service()
    {
        std::thread irq = start_irq_thread(&g_sh);
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh, false), -KOS_EBADF);
        wait_parked();
        retire_irq_thread();
        irq.detach();
    }

    TEST(UartConfigure, the_new_setting_starts_past_the_bytes_queued_before_it)
    {
        configure_arm(9600u);
        run_service();
        EXPECT_TRUE(g_replied);
        EXPECT_EQ(g_reply_status, 0);
        EXPECT_EQ(g_reply_rate, 9599u) << "the rate answered is the device's, not the one asked";
        EXPECT_EQ(g_opens, (std::vector<uint32_t>{0u, 9600u}));
        EXPECT_EQ(g_wire_at_close, "old\n") << "the bytes queued first left before the close";
        EXPECT_EQ(g_sh.ucfg.baud, 9600u);
        EXPECT_EQ(g_sh.rate, 9599) << "what a request for the setting in place is answered";
        EXPECT_EQ(g_sh.ucfg.parity, KOS_UART_PARITY_EVEN);
        EXPECT_EQ(kos_byte_ring_used(&g_sh.rx), 0u) << "a byte of the old setting is still read";
    }

    TEST(UartConfigure, rate_0_keeps_the_rate_and_takes_the_frame)
    {
        configure_arm(0u);
        run_service();
        EXPECT_EQ(g_opens, (std::vector<uint32_t>{0u, 115200u}));
        EXPECT_EQ(g_sh.ucfg.parity, KOS_UART_PARITY_EVEN);
    }

    TEST(UartConfigure, a_refused_setting_leaves_the_old_one_running)
    {
        configure_arm(3u);
        g_open_refuses = 3u;
        g_sh.rate = 1; // not what the device opens at
        run_service();
        EXPECT_EQ(g_reply_status, -KOS_ENOTSUP);
        EXPECT_EQ(g_opens, (std::vector<uint32_t>{0u, 3u, 115200u}));
        EXPECT_EQ(g_sh.ucfg.baud, 115200u);
        EXPECT_EQ(g_sh.rate, 115199);
        EXPECT_EQ(g_sh.ucfg.parity, KOS_UART_PARITY_NONE);
        EXPECT_EQ(kos_byte_ring_used(&g_sh.rx), 3u) << "a refusal dropped received bytes";
    }

    TEST(UartConfigure, bytes_that_do_not_leave_in_time_keep_the_setting)
    {
        configure_arm(9600u);
        g_real_sleep = false;
        g_flush_rc = -KOS_EBUSY;
        run_service();
        EXPECT_EQ(g_reply_status, -KOS_EBUSY);
        EXPECT_TRUE(g_opens.empty()) << "the device was closed under bytes still leaving";
    }

    // No IRQ thread runs and no sleep is real: a request that reached for the device would hang.
    TEST(UartConfigure, the_setting_in_place_is_answered_to_any_client_and_touches_nothing)
    {
        for (uint32_t const baud : {0u, 115200u, 115199u})
        {
            for (uint32_t const badge : {static_cast<uint32_t>(KOS_BADGE_NONE), static_cast<uint32_t>(KOS_RIGHT_WRITE),
                                         static_cast<uint32_t>(KOS_RIGHT_CONFIG)})
            {
                configure_arm(baud);
                g_configure.parity = KOS_UART_PARITY_NONE;
                g_script_badge[1] = badge;
                EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh, false), -KOS_EBADF);
                EXPECT_TRUE(g_replied);
                EXPECT_EQ(g_reply_status, 0) << baud << " asked with badge " << badge;
                EXPECT_EQ(g_reply_rate, 115199u);
                EXPECT_EQ(g_sleeps, 0u);
                EXPECT_EQ(kos_byte_ring_used(&g_sh.tx), 4u) << "the bytes queued were waited for";
                EXPECT_EQ(kos_byte_ring_used(&g_sh.rx), 3u) << "a received byte was dropped";
                EXPECT_EQ(g_sh.configure_req.load(), 0u);
            }
        }
    }

    TEST(UartConfigure, any_other_setting_needs_config)
    {
        struct Change
        {
            uint32_t baud;
            uint8_t data_bits;
            uint8_t parity;
            uint8_t stop_bits;
        };
        for (Change const& ask : {Change{9600u, 8u, KOS_UART_PARITY_NONE, 1u}, Change{0u, 7u, KOS_UART_PARITY_NONE, 1u},
                                  Change{115200u, 8u, KOS_UART_PARITY_ODD, 1u}, Change{0u, 8u, KOS_UART_PARITY_NONE, 2u}})
        {
            configure_arm(ask.baud);
            g_configure.data_bits = ask.data_bits;
            g_configure.parity = ask.parity;
            g_configure.stop_bits = ask.stop_bits;
            g_script_badge[1] = KOS_RIGHT_WRITE | KOS_RIGHT_READ | KOS_RIGHT_CONTROL;
            EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh, false), -KOS_EBADF);
            EXPECT_EQ(g_reply_status, -KOS_EACCES);
            EXPECT_EQ(g_sleeps, 0u);
            EXPECT_EQ(kos_byte_ring_used(&g_sh.rx), 3u);
            EXPECT_EQ(g_sh.configure_req.load(), 0u);
            EXPECT_EQ(g_sh.ucfg.baud, 115200u);
        }
    }

    TEST(UartFlush, a_drain_asked_not_to_wait_tests_a_busy_transmitter_once)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_flush_rc = -KOS_EBUSY;
        std::thread irq = start_irq_thread(&g_sh);
        wait_parked();
        g_script[0] = DRAIN_ONCE;
        g_script_len = 1u;
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_EQ(g_reply_status, -KOS_EBUSY);
        EXPECT_EQ(g_drained_tests, 1u);
        EXPECT_EQ(g_sleeps, 0u) << "the service waited";
        wait_parked();
        retire_irq_thread();
        irq.detach();
    }

    TEST(UartFlush, a_drain_asked_not_to_wait_answers_0_once_the_device_drained)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        std::thread irq = start_irq_thread(&g_sh);
        g_script[0] = DRAIN_ONCE;
        g_script_len = 1u;
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_EQ(g_reply_status, 0);
        EXPECT_EQ(g_sleeps, 0u);
        wait_parked();
        retire_irq_thread();
        irq.detach();
    }

    // No IRQ thread: bytes in the ring answer without it.
    TEST(UartFlush, a_drain_asked_not_to_wait_is_busy_with_bytes_still_queued)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_script[0] = "hello\n";
        g_script[1] = DRAIN_ONCE;
        g_script_len = 2u;
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_EQ(g_reply_status, -KOS_EBUSY);
        EXPECT_EQ(g_sleeps, 0u);
    }

    TEST(UartFlush, a_drain_with_an_unknown_flag_is_refused)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_script[0] = DRAIN_UNKNOWN;
        g_script_len = 1u;
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&g_sh), -KOS_EBADF);
        EXPECT_EQ(g_reply_status, -KOS_EINVAL);
    }

    TEST(UartFlush, a_request_raised_before_the_irq_thread_first_waits_is_answered)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_sh.flush_req = 1u;
        (void)kos_notify(uart::KOS_UART_CAP_DOORBELL);
        std::thread irq = start_irq_thread(&g_sh);
        for (uint32_t i = 0; i < 2000u and g_sh.flush_ack != 1u; i++)
        {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        EXPECT_EQ(g_sh.flush_ack, 1u);
        EXPECT_EQ(g_drained_tests, 1u);
        retire_irq_thread();
        irq.detach();
    }

    TEST(UartFlush, a_dead_irq_thread_bounds_the_flush_and_reports_it_undrained)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_real_sleep = false;
        EXPECT_EQ(uart::flush(&g_sh), -KOS_EBUSY);
        EXPECT_EQ(g_sleeps, kickos::console::KOS_CONSOLE_FLUSH_MAX);
    }

    TEST(UartFlush, a_device_that_never_drains_is_reported_undrained_and_tested_once_per_wake)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_flush_rc = -KOS_EBUSY;
        g_real_sleep = false;
        std::thread irq = start_irq_thread(&g_sh);
        EXPECT_EQ(uart::flush(&g_sh), -KOS_EBUSY);
        wait_parked();
        uint32_t const tests = g_drained_tests;
        EXPECT_GE(tests, 1u);
        EXPECT_LE(tests, kos_counter_load(&g_sh.stats.irq_wakes)) << "a wake tested the device twice";
        EXPECT_EQ(g_dev_flushes, 0u) << "the IRQ thread waited on the device";
        EXPECT_NE(g_sh.flush_ack, g_sh.flush_req);
        retire_irq_thread();
        irq.detach();
    }

    void wait_for_waits(uint32_t n)
    {
        for (uint32_t i = 0; i < 20000u and g_waits < n; i++)
        {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        ASSERT_EQ(g_waits, n);
    }

    TEST(UartFlush, a_wake_that_only_clears_a_receive_error_is_not_spurious)
    {
        arm_reset();
        uart::shared_init(&g_sh);
        g_rx_stats = &g_sh.stats;
        g_rx_errors = 1u;
        std::thread irq = start_irq_thread(&g_sh);
        wait_for_waits(1u);
        (void)kos_notify(uart::KOS_UART_CAP_DOORBELL);
        wait_for_waits(2u);
        (void)kos_notify(uart::KOS_UART_CAP_DOORBELL);
        wait_for_waits(3u);
        EXPECT_EQ(kos_counter_load(&g_sh.stats.rx_dropped), 1u);
        EXPECT_EQ(kos_counter_load(&g_sh.stats.irq_wakes), 2u);
        EXPECT_EQ(kos_counter_load(&g_sh.stats.irq_spurious), 1u)
            << "the wake that cleared an overrun was counted as finding nothing";
        retire_irq_thread();
        irq.detach();
    }
}
