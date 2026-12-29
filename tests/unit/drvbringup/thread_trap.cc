// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A failing USB driver thread traps, which ends its task whichever thread failed.
// The thread bodies of the USB CDC service run
// here over the recording seam; the trap reaches the host as SIGILL.

#include <kickos/sys/driver_service.h>
#include <kickos/sys/usb_cdc_service.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include "kos_seam.h"

#include <gtest/gtest.h>

#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <vector>

namespace usb = kickos::usb;

namespace
{
    volatile int g_bind_rc = 0;
    volatile int g_recv_rc = -KOS_EBADF;
    volatile int g_wait_rc = -KOS_EBADF;
    // Receives answered -KOS_EFAULT, a client-buffer fault, before g_recv_rc.
    uint32_t g_recv_faults = 0u;
    uint32_t g_receives = 0u;
    uint32_t g_waits = 0u;
    // What the bind is to find stated in g_bind_stats, where that is set: 0 or 5 the same way.
    struct kos_uart_stats* volatile g_bind_stats = nullptr;
    volatile uint32_t g_bind_stated = 0u;
    // Each capability signalled, in order.
    std::vector<kos_cap_t> g_raised;
    // Where set, the second wait ends the process with 0 if this capability was signalled once, else 7.
    kos_cap_t g_raise_wanted = KOS_CAP_NONE;
}

extern "C"
{
    int kos_reply_recv(kos_reply_t, void*, uintptr_t, struct kos_reply_recv_opts*)
    {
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

    alignas(16) usb::Shared g_usb;

    void usb_irq_thread(uint32_t events = 0u)
    {
        NullUsb dev;
        dev.events = events;
        usb::Cdc<NullUsb> cdc(dev, &g_usb);
        usb::irq_loop(cdc, &g_usb);
    }

    TEST(DriverThread, a_receiver_receives_again_after_a_client_buffer_fault)
    {
        g_receives = 0u;
        g_recv_faults = 2u;
        usb::shared_init(&g_usb);
        EXPECT_EQ(kickos::console::console_serve_loop<usb::Transport>(&g_usb), -KOS_EBADF);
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

    class Events : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            usb::shared_init(&g_usb);
            struct kos_driver_instance in = {};
            in.line_count = 2u;
            in.watchers = 2u;
            in.readers = 1u;
            in.writers = 3u;
            kickos::console::events_init(&g_usb.events, &in);
            g_raised.clear();
        }

        uint32_t fill(uint32_t n)
        {
            std::vector<uint8_t> const bytes(n, 'x');
            return kos_byte_ring_push(&g_usb.tx, bytes.data(), n);
        }

        // A framed write of `n` bytes, whole or short.
        void write(uint16_t n)
        {
            uint8_t msg[KOS_EP_MSG_MAX] = {};
            struct kos_uart_req req = {};
            req.op = KOS_UART_WRITE;
            req.len = n;
            memcpy(msg, &req, sizeof(req));
            (void)kickos::console::serve_one<usb::Transport>(&g_usb, KOS_RIGHT_WRITE, msg, sizeof(req) + n);
        }

        // The notification and two lines come first in the IRQ thread's table.
        std::vector<kos_cap_t> const READERS = {KOS_SPAWN_DELEGATED_CAP0 + 3u};
        std::vector<kos_cap_t> const WRITERS = {KOS_SPAWN_DELEGATED_CAP0 + 3u, KOS_SPAWN_DELEGATED_CAP0 + 4u};
    };

    TEST_F(Events, a_pass_that_received_signals_each_watcher_that_reads_and_no_other)
    {
        kickos::console::events_pass(&g_usb, false);
        EXPECT_TRUE(g_raised.empty());
        kickos::console::events_pass(&g_usb, true);
        EXPECT_EQ(g_raised, READERS);
    }

    TEST_F(Events, a_short_write_is_told_once_when_half_the_ring_is_free)
    {
        ASSERT_EQ(fill(usb::KOS_USB_TX_SIZE - 4u), usb::KOS_USB_TX_SIZE - 4u);
        write(8u);
        EXPECT_EQ(g_raised, (std::vector<kos_cap_t>{usb::KOS_USB_CAP_DOORBELL, usb::KOS_USB_CAP_DOORBELL}))
            << "rung again once the short accept is recorded";
        g_raised.clear();
        kos_byte_ring_drop(&g_usb.tx, kos_byte_ring_used(&g_usb.tx) - usb::KOS_USB_TX_SIZE / 2u - 1u);
        kickos::console::events_pass(&g_usb, false);
        EXPECT_TRUE(g_raised.empty()) << "less than half is free";
        kos_byte_ring_drop(&g_usb.tx, 1u);
        kickos::console::events_pass(&g_usb, false);
        EXPECT_EQ(g_raised, WRITERS);
        kickos::console::events_pass(&g_usb, false);
        EXPECT_EQ(g_raised, WRITERS) << "told once";
    }

    TEST_F(Events, a_write_taken_whole_asks_for_no_signal)
    {
        write(8u);
        g_raised.clear();
        kickos::console::events_pass(&g_usb, false);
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
}
