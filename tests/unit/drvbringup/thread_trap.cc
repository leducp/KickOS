// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A failing UART or USB driver thread traps, which ends its task whichever thread failed.
// The thread bodies of the UART and USB CDC services run
// here over the recording seam; the trap reaches the host as SIGILL.

#include <kickos/sys/driver_service.h>
#include <kickos/sys/table.h>
#include <kickos/sys/uart_service.h>
#include <kickos/sys/usb_cdc_service.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include "kos_seam.h"

#include <gtest/gtest.h>

#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <vector>

namespace drv = kickos::driver;
namespace uart = kickos::uart;
namespace usb = kickos::usb;

namespace
{
    volatile int32_t g_open_rc = -KOS_EIO;
    volatile int g_bind_rc = 0;
    volatile int g_recv_rc = -KOS_EBADF;
    volatile int g_wait_rc = -KOS_EBADF;
    // Receives answered -KOS_EFAULT, a client-buffer fault, before g_recv_rc.
    uint32_t g_recv_faults = 0u;
    uint32_t g_receives = 0u;
    uint32_t g_waits = 0u;
    // The open ends the process: 0 when it was handed g_open_place and g_open_device, 3 otherwise.
    volatile bool g_open_exits = false;
    // What the engine's open states it measures.
    constexpr uint32_t K_ENGINE_STATS = KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_NOISE;
    // The bind ends the process: 0 where the IRQ thread reached it with g_bind_sees's stats
    // stating the engine's counters and its own and its rate the one the open returned, 5 otherwise.
    kickos::uart::Shared* volatile g_bind_sees = nullptr;
    // What the bind is to find stated in g_bind_stats, where that is set: 0 or 5 the same way.
    struct kos_uart_stats* volatile g_bind_stats = nullptr;
    volatile uint32_t g_bind_stated = 0u;
    // The receive ends the process: 0 where the service thread reached it with g_recv_sees's
    // announce queued and its transmit counters stated, 5 otherwise.
    kickos::uart::Ctx* volatile g_recv_sees = nullptr;
    volatile uint32_t g_open_place = 0u;
    // Each capability signalled, in order.
    std::vector<kos_cap_t> g_raised;
    // Where set, the second wait ends the process with 0 if this capability was signalled once, else 7.
    kos_cap_t g_raise_wanted = KOS_CAP_NONE;
    char const* volatile g_open_device = nullptr;
}

extern "C"
{
    int kos_reply_recv(kos_reply_t, void*, uintptr_t, struct kos_reply_recv_opts*)
    {
        if (g_recv_sees != nullptr)
        {
            kickos::uart::Ctx* const ctx = g_recv_sees;
            uint32_t const tx = KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED;
            // The line as queued, less the carriage returns a board's console may cook in.
            uint8_t queued[64] = {};
            uint32_t const n = kos_byte_ring_peek(&ctx->sh.tx, queued, sizeof(queued));
            char line[64] = {};
            uint32_t kept = 0u;
            for (uint32_t i = 0; i < n; i++)
            {
                if (queued[i] != '\r')
                {
                    line[kept] = static_cast<char>(queued[i]);
                    kept++;
                }
            }
            int status = 5;
            if (strcmp(line, ctx->announce) == 0
                and kos_counter_load(&ctx->sh.stats.tx_bytes) >= strlen(ctx->announce)
                and kos_counter_load(&ctx->sh.stats.measured) == tx)
            {
                status = 0;
            }
            _exit(status);
        }
        g_receives++;
        if (g_receives <= g_recv_faults)
        {
            return -KOS_EFAULT;
        }
        return g_recv_rc;
    }

    int kos_notify(kos_cap_t cap)
    {
        g_raised.push_back(cap);
        return 0;
    }

    int32_t kos_uart_open_window(struct kos_uart*, uint32_t window, char const* device,
                                 struct kos_uart_config const* cfg)
    {
        if (g_open_exits)
        {
            int status = 3;
            if (window == g_open_place and device == g_open_device)
            {
                status = 0;
            }
            _exit(status);
        }
        if (g_open_rc > 0)
        {
            kos_uart_stats_measure(cfg->stats, K_ENGINE_STATS);
        }
        return g_open_rc;
    }

    int kos_notify_bind(kos_cap_t)
    {
        if (g_bind_stats != nullptr)
        {
            int status = 5;
            if (kos_counter_load(&g_bind_stats->measured) == g_bind_stated)
            {
                status = 0;
            }
            _exit(status);
        }
        if (g_bind_sees != nullptr)
        {
            uint32_t const want = K_ENGINE_STATS | KOS_UART_STAT_IRQ_WAKES
                                  | KOS_UART_STAT_IRQ_SPURIOUS | KOS_UART_STAT_RX_DROPPED;
            int status = 5;
            if (kos_counter_load(&g_bind_sees->stats.measured) == want and g_bind_sees->rate == g_open_rc)
            {
                status = 0;
            }
            _exit(status);
        }
        return g_bind_rc;
    }

    // The notification gone: the IRQ thread's loop breaks. A second wait ends the process
    // with 6: the first one's pass came back.
    int kos_notify_wait(uint32_t, kos_monotonic_t, uint32_t*)
    {
        g_waits++;
        if (g_waits > 1u)
        {
            if (g_raise_wanted != KOS_CAP_NONE)
            {
                int status = 7;
                if (g_raised == std::vector<kos_cap_t>{g_raise_wanted})
                {
                    status = 0;
                }
                _exit(status);
            }
            _exit(6);
        }
        return g_wait_rc;
    }
}

namespace kickos::uart
{
    void irq_pass(struct kos_uart*, Shared*)
    {
    }

    void dev_shutdown(struct kos_uart*)
    {
    }

    int32_t dev_configure(struct kos_uart*, Shared*)
    {
        return -KOS_ENOSYS;
    }

    int32_t dev_drained(struct kos_uart*)
    {
        return 0;
    }
}

namespace
{
    // Never reached past a failed bind or wait; every method only has to exist.
    struct NullUsb
    {
        int bring_up() { return 0; }
        void attach() {}
        uint32_t take_events() { return events; }
        uint32_t take_buff_status() { return 0u; }
        void setup_read(struct kos_usb_setup* s) { *s = {}; }
        void bus_reset_recover() {}
        void set_address(uint8_t) {}
        void ep_open_all() {}
        void ep0_in(uint8_t const*, uint32_t, uint8_t) {}
        void ep0_out_arm(uint32_t, uint8_t) {}
        uint32_t ep0_out_read(uint8_t*, uint32_t) { return 0u; }
        void ep0_stall() {}
        void ep_in(uint8_t, uint8_t const*, uint32_t, uint8_t) {}
        void ep_out_arm(uint8_t, uint8_t) {}
        uint32_t ep_out_read(uint8_t, uint8_t*, uint32_t) { return 0u; }
        void ep_stall(uint8_t, bool) {}

        uint32_t events = 0u;
    };

    alignas(16) uart::Ctx g_ctx;
    alignas(16) usb::Shared g_usb;

    void usb_irq_thread(uint32_t events = 0u)
    {
        NullUsb dev;
        dev.events = events;
        usb::Cdc<NullUsb> cdc(dev, &g_usb);
        usb::irq_loop(cdc, &g_usb);
    }


    TEST(DriverThread, a_receiver_whose_receive_fails_traps)
    {
        uart::shared_init(&g_ctx.sh);
        g_ctx.announce = "[uart] up\n";
        EXPECT_EXIT(uart::console_thread(&g_ctx), ::testing::KilledBySignal(SIGILL), "");
    }

    TEST(DriverThread, the_service_thread_queues_its_announce_and_states_its_counters_first)
    {
        uart::shared_init(&g_ctx.sh);
        g_ctx.announce = "[uart] up\n";
        g_recv_sees = &g_ctx;
        EXPECT_EXIT(uart::console_thread(&g_ctx), ::testing::ExitedWithCode(0), "");
        g_recv_sees = nullptr;
    }

    TEST(DriverThread, an_irq_thread_whose_device_refuses_its_open_traps)
    {
        EXPECT_EXIT(uart::irq_thread<struct kos_uart>(&g_ctx), ::testing::KilledBySignal(SIGILL),
                    "");
    }

    TEST(DriverThread, an_irq_thread_whose_wait_fails_traps)
    {
        g_open_rc = 0;
        EXPECT_EXIT(uart::irq_thread<struct kos_uart>(&g_ctx), ::testing::KilledBySignal(SIGILL),
                    "");
        g_open_rc = -KOS_EIO;
    }

    TEST(DriverThread, an_irq_thread_whose_bind_fails_traps)
    {
        g_open_rc = 0;
        g_bind_rc = -KOS_EBUSY;
        EXPECT_EXIT(uart::irq_thread<struct kos_uart>(&g_ctx), ::testing::KilledBySignal(SIGILL),
                    "");
        g_open_rc = -KOS_EIO;
        g_bind_rc = 0;
    }

    TEST(DriverThread, a_receiver_receives_again_after_a_client_buffer_fault)
    {
        g_receives = 0u;
        g_recv_faults = 2u;
        alignas(16) static uart::Shared sh;
        uart::shared_init(&sh);
        EXPECT_EQ(kickos::console::console_serve_loop<uart::Transport>(&sh), -KOS_EBADF);
        EXPECT_EQ(g_receives, 3u);
        g_recv_faults = 0u;
    }

    TEST(DriverThread, a_usb_receiver_whose_receive_fails_traps)
    {
        EXPECT_EXIT(usb::console_serve_loop(&g_usb), ::testing::KilledBySignal(SIGILL), "");
    }

    TEST(DriverThread, a_usb_irq_thread_whose_wait_fails_traps)
    {
        EXPECT_EXIT(usb_irq_thread(), ::testing::KilledBySignal(SIGILL), "");
    }

    TEST(DriverThread, a_usb_irq_thread_whose_controller_reports_it_cannot_go_on_traps)
    {
        g_wait_rc = 0;
        EXPECT_EXIT(usb_irq_thread(usb::KOS_USB_EV_FATAL), ::testing::KilledBySignal(SIGILL), "");
        EXPECT_EXIT(usb_irq_thread(), ::testing::ExitedWithCode(6), "")
            << "a pass with no such event";
        g_wait_rc = -KOS_EBADF;
    }

    TEST(DriverThread, a_usb_irq_thread_states_the_counters_it_keeps_before_it_waits)
    {
        g_usb.stats = {};
        g_bind_stats = &g_usb.stats;
        g_bind_stated = KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING
                        | KOS_UART_STAT_IRQ_WAKES | KOS_UART_STAT_IRQ_SPURIOUS;
        EXPECT_EXIT(usb_irq_thread(), ::testing::ExitedWithCode(0), "");
        g_bind_stats = nullptr;
    }

    TEST(DriverThread, a_usb_irq_thread_whose_bind_fails_traps)
    {
        g_bind_rc = -KOS_EBUSY;
        EXPECT_EXIT(usb_irq_thread(), ::testing::KilledBySignal(SIGILL), "");
        g_bind_rc = 0;
    }

    constexpr uint16_t K_PLACE = 1u;
    constexpr char K_DEVICE[] = "/raw/uart0";

    class UartWindow : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kos_seam_reset();
            ctx_.window = K_PLACE;
            ctx_.sh.device = K_DEVICE;
            g_open_place = K_PLACE;
            g_open_device = K_DEVICE;
            g_open_exits = true;
        }

        void TearDown() override
        {
            g_open_exits = false;
            kos_seam_reset();
        }

        void irq_thread()
        {
            uart::irq_thread<struct kos_uart>(&ctx_);
        }

        uart::Ctx ctx_ = {};
    };

    TEST_F(UartWindow, the_irq_thread_opens_its_device_by_the_instance_s_place_and_device)
    {
        EXPECT_EXIT(irq_thread(), ::testing::ExitedWithCode(0), "");
    }

    TEST_F(UartWindow, the_place_opened_is_the_instance_s_and_no_other)
    {
        g_open_place = K_PLACE + 1u;
        EXPECT_EXIT(irq_thread(), ::testing::ExitedWithCode(3), "");
        ctx_.window = K_PLACE + 1u;
        EXPECT_EXIT(irq_thread(), ::testing::ExitedWithCode(0), "");
    }

    TEST_F(UartWindow, an_instance_with_no_window_opens_no_place)
    {
        ctx_.window = KOS_TABLE_NONE;
        ctx_.sh.device = nullptr;
        g_open_place = KOS_TABLE_NONE;
        g_open_device = nullptr;
        EXPECT_EXIT(irq_thread(), ::testing::ExitedWithCode(0), "");
    }

    TEST_F(UartWindow, the_irq_thread_traps_when_the_open_refuses_its_place)
    {
        g_open_exits = false;
        g_open_rc = -KOS_EBADF;
        EXPECT_EXIT(irq_thread(), ::testing::KilledBySignal(SIGILL), "");
        g_open_rc = -KOS_EIO;
    }

    TEST_F(UartWindow, the_irq_thread_states_its_counters_beside_the_engine_s_before_it_waits)
    {
        g_open_exits = false;
        g_open_rc = 115200;
        uart::shared_init(&ctx_.sh);
        ctx_.sh.ucfg.stats = &ctx_.sh.stats;
        g_bind_sees = &ctx_.sh;
        EXPECT_EXIT(irq_thread(), ::testing::ExitedWithCode(0), "");
        g_bind_sees = nullptr;
        g_open_rc = -KOS_EIO;
    }

    class Events : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            uart::shared_init(&g_ctx.sh);
            struct kos_driver_instance in = {};
            in.line_count = 2u;
            in.watchers = 2u;
            in.readers = 1u;
            in.writers = 3u;
            kickos::console::events_init(&g_ctx.sh.events, &in);
            g_raised.clear();
        }

        uint32_t fill(uint32_t n)
        {
            std::vector<uint8_t> const bytes(n, 'x');
            return kos_byte_ring_push(&g_ctx.sh.tx, bytes.data(), n);
        }

        // A framed write of `n` bytes, whole or short.
        void write(uint16_t n)
        {
            uint8_t msg[KOS_EP_MSG_MAX] = {};
            struct kos_uart_req req = {};
            req.op = KOS_UART_WRITE;
            req.len = n;
            memcpy(msg, &req, sizeof(req));
            (void)kickos::console::serve_one<uart::Transport>(&g_ctx.sh, KOS_RIGHT_WRITE, msg, sizeof(req) + n);
        }

        // The notification and two lines come first in the IRQ thread's table.
        std::vector<kos_cap_t> const READERS = {KOS_SPAWN_DELEGATED_CAP0 + 3u};
        std::vector<kos_cap_t> const WRITERS = {KOS_SPAWN_DELEGATED_CAP0 + 3u, KOS_SPAWN_DELEGATED_CAP0 + 4u};
    };

    TEST_F(Events, a_pass_that_received_signals_each_watcher_that_reads_and_no_other)
    {
        kickos::console::events_pass(&g_ctx.sh, false);
        EXPECT_TRUE(g_raised.empty());
        kickos::console::events_pass(&g_ctx.sh, true);
        EXPECT_EQ(g_raised, READERS);
    }

    TEST_F(Events, a_short_write_is_told_once_when_half_the_ring_is_free)
    {
        ASSERT_EQ(fill(uart::KOS_UART_TX_SIZE - 4u), uart::KOS_UART_TX_SIZE - 4u);
        write(8u);
        EXPECT_EQ(g_raised, (std::vector<kos_cap_t>{uart::KOS_UART_CAP_DOORBELL, uart::KOS_UART_CAP_DOORBELL}))
            << "rung again once the short accept is recorded";
        g_raised.clear();
        kos_byte_ring_drop(&g_ctx.sh.tx, kos_byte_ring_used(&g_ctx.sh.tx) - uart::KOS_UART_TX_SIZE / 2u - 1u);
        kickos::console::events_pass(&g_ctx.sh, false);
        EXPECT_TRUE(g_raised.empty()) << "less than half is free";
        kos_byte_ring_drop(&g_ctx.sh.tx, 1u);
        kickos::console::events_pass(&g_ctx.sh, false);
        EXPECT_EQ(g_raised, WRITERS);
        kickos::console::events_pass(&g_ctx.sh, false);
        EXPECT_EQ(g_raised, WRITERS) << "told once";
    }

    TEST_F(Events, a_write_taken_whole_asks_for_no_signal)
    {
        write(8u);
        g_raised.clear();
        kickos::console::events_pass(&g_ctx.sh, false);
        EXPECT_TRUE(g_raised.empty());
    }

    TEST(UsbEvents, a_pass_with_room_again_signals_the_watcher_that_writes)
    {
        usb::shared_init(&g_usb);
        struct kos_driver_instance in = {};
        in.line_count = 1u;
        in.watchers = 1u;
        in.writers = 1u;
        kickos::console::events_init(&g_usb.events, &in);
        g_usb.events.tx_short = 1u;
        g_raised.clear();
        g_wait_rc = 0;
        // The second wait ends the process, so the first pass's signals are judged there.
        g_raise_wanted = KOS_SPAWN_DELEGATED_CAP0 + 2u;
        EXPECT_EXIT(usb_irq_thread(), ::testing::ExitedWithCode(0), "");
        g_raise_wanted = KOS_CAP_NONE;
        g_wait_rc = -KOS_EBADF;
    }

    TEST(UartAnnounce, a_line_longer_than_the_ring_s_room_is_cut_and_never_waited_for)
    {
        uart::Shared sh;
        uart::shared_init(&sh);
        // The ring holds one byte less than its size.
        uint8_t fill[uart::KOS_UART_TX_SIZE - 4u] = {};
        ASSERT_EQ(kos_byte_ring_push(&sh.tx, fill, sizeof(fill)), sizeof(fill));
        uart::announce(&sh, "[uart] up\n");
        EXPECT_EQ(kos_byte_ring_used(&sh.tx), uart::KOS_UART_TX_SIZE - 1u);
        EXPECT_EQ(kos_counter_load(&sh.stats.tx_bytes), 3u);
    }

    TEST(UartContext, the_instance_s_window_and_line_0_index_reach_the_class_config)
    {
        struct kos_driver_instance in = {};
        in.window = 2u;
        in.device = K_DEVICE;
        in.line_count = 1;
        in.lines[0] = {40u, 3u};
        in.console = 1u;
        uart::Ctx ctx;
        char const K_UP[] = "[uart] up\n";
        EXPECT_EQ(uart::ctx_init(&ctx, &in, 0u, K_UP), 0);
        EXPECT_EQ(ctx.announce, K_UP);
        EXPECT_EQ(ctx.window, 2u);
        EXPECT_EQ(ctx.sh.device, K_DEVICE);
        EXPECT_EQ(ctx.sh.ucfg.line_index, 3u);
        EXPECT_EQ(ctx.sh.ucfg.baud, 0u) << "the console keeps the boot console's rate";

        in.line_count = 0;
        EXPECT_EQ(uart::ctx_init(&ctx, &in, 0u, K_UP), 0);
        EXPECT_EQ(ctx.sh.ucfg.line_index, 0u) << "an instance with no line routes onto index 0";
    }

    TEST(UartContext, an_instance_beside_the_console_announces_nothing_and_has_a_rate_of_its_own)
    {
        struct kos_driver_instance in = {};
        uart::Ctx ctx;
        EXPECT_EQ(uart::ctx_init(&ctx, &in, 0u, "[uart] up\n"), 0);
        EXPECT_FALSE(ctx.console);
        EXPECT_EQ(ctx.announce, nullptr);
        EXPECT_EQ(ctx.sh.ucfg.baud, uart::KOS_UART_DEFAULT_BAUD);
        EXPECT_EQ(uart::ctx_init(&ctx, &in, 9600u, "[uart] up\n"), 0);
        EXPECT_EQ(ctx.sh.ucfg.baud, 9600u);
    }
}
