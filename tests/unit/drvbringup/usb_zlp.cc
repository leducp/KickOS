// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The USB CDC class layer's bulk IN pump and the service's flush over a recording fake
// controller: a transfer that ends on a full packet is closed by a zero-length one, the flush
// completes only once the host has taken it, each configuration opens the stream with the
// identity rows, output flows once a host configures the device, nothing leaves the ring
// while the bus is suspended, an unplug included, and an endpoint halt reaches only the
// endpoints the configuration declares.

#include <kickos/sys/usb_cdc_service.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
    int kos_notify(kos_cap_t)
    {
        return 0;
    }

    void kos_sleep_for(kos_duration_t)
    {
    }
}

// A pass over a controller that cannot go on traps; no case here makes one.
void kickos::driver::trap()
{
    abort();
}

namespace
{
    // Longer than one bulk packet, so the rows take two.
    char const IDENTITY[] = "\n                   KickOS 0.0.0\n   board   planted\n"
                            "   commit  0123abcd\n";
}

size_t kickos::banner_identity(char* out, size_t cap)
{
    size_t const n = sizeof(IDENTITY) - 1u;
    EXPECT_LT(n, cap);
    memcpy(out, IDENTITY, n + 1u);
    return n;
}

namespace
{
    namespace usb = kickos::usb;

    struct FakeDev
    {
        std::vector<uint32_t> in_lens;
        std::string in_bytes;
        struct kos_usb_setup setup = {};
        uint32_t events = 0u;
        uint32_t buff = 0u;

        int bring_up() { return 0; }
        void attach() {}
        uint32_t take_events()
        {
            uint32_t const e = events;
            events = 0u;
            return e;
        }
        uint32_t take_buff_status()
        {
            uint32_t const b = buff;
            buff = 0u;
            return b;
        }
        void setup_read(struct kos_usb_setup* out) { *out = setup; }
        void bus_reset_recover() {}
        void set_address(uint8_t) {}
        void ep_open_all() {}
        void ep0_in(uint8_t const*, uint32_t, uint8_t) {}
        void ep0_out_arm(uint32_t, uint8_t) {}
        uint32_t ep0_out_read(uint8_t* out, uint32_t max)
        {
            uint32_t const n = KOS_CDC_LINE_CODING_LEN;
            EXPECT_LE(n, max);
            memset(out, 0, n);
            return n;
        }
        void ep0_stall() { ep0_stalls++; }
        void ep_in(uint8_t ep, uint8_t const* p, uint32_t n, uint8_t)
        {
            if (ep == KOS_USB_CDC_EP_DATA)
            {
                in_lens.push_back(n);
                in_bytes.append(reinterpret_cast<char const*>(p), n);
            }
        }
        void ep_out_arm(uint8_t, uint8_t) {}
        uint32_t ep_out_read(uint8_t, uint8_t*, uint32_t) { return 0u; }
        void ep_stall(uint8_t ep, bool) { halted.push_back(ep); }

        uint32_t ep0_stalls = 0u;
        std::vector<uint8_t> halted;
    };

    struct Rig
    {
        usb::Shared sh;
        FakeDev dev;
        usb::Cdc<FakeDev> cdc{dev, &sh};

        Rig()
        {
            kickos::console::shared_init<usb::Transport>(&sh);
            configure();
        }

        void queue(uint32_t n)
        {
            uint8_t bytes[256];
            memset(bytes, 'x', sizeof(bytes));
            ASSERT_EQ(kos_byte_ring_push(&sh.tx, bytes, n), n);
        }

        void pass() { cdc.service_irq(); }

        // The host selects configuration 1.
        void configure()
        {
            dev.setup = {};
            dev.setup.bmRequestType = KOS_USB_REQ_TYPE_STANDARD;
            dev.setup.bRequest = KOS_USB_SET_CONFIGURATION;
            dev.setup.wValue = 1u;
            dev.events = usb::KOS_USB_EV_SETUP;
            cdc.service_irq();
        }

        void line_state(uint16_t bits)
        {
            dev.setup = {};
            dev.setup.bmRequestType = KOS_USB_REQ_TYPE_CLASS;
            dev.setup.bRequest = KOS_CDC_SET_CONTROL_LINE_STATE;
            dev.setup.wValue = bits;
            dev.events = usb::KOS_USB_EV_SETUP;
            cdc.service_irq();
        }

        // The host takes every buffer until the controller holds none.
        void drain()
        {
            for (size_t before = dev.in_lens.size() + 1u; before != dev.in_lens.size();)
            {
                before = dev.in_lens.size();
                complete();
            }
        }

        void halt(uint16_t ep)
        {
            dev.setup = {};
            dev.setup.bmRequestType =
                static_cast<uint8_t>(KOS_USB_REQ_TYPE_STANDARD | KOS_USB_REQ_RECIP_ENDPOINT);
            dev.setup.bRequest = KOS_USB_SET_FEATURE;
            dev.setup.wValue = KOS_USB_FEATURE_ENDPOINT_HALT;
            dev.setup.wIndex = ep;
            dev.events = usb::KOS_USB_EV_SETUP;
            cdc.service_irq();
        }

        void bus(uint32_t event)
        {
            dev.events = event;
            cdc.service_irq();
        }

        // The host takes the bulk IN buffer the controller holds.
        void complete()
        {
            dev.events = usb::KOS_USB_EV_BUFFER;
            dev.buff = 1u << (2u * KOS_USB_CDC_EP_DATA);
            cdc.service_irq();
        }
    };
}

TEST(UsbZlp, a_transfer_ending_on_a_full_packet_is_closed_by_a_zero_length_one)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    r.pass();
    r.complete();
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET, 0u};
    EXPECT_EQ(r.dev.in_lens, want);
    r.complete();
    r.pass();
    EXPECT_EQ(r.dev.in_lens, want) << "one zero-length packet closes the transfer";
}

TEST(UsbZlp, a_short_last_packet_needs_no_zero_length_one)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET + 1u);
    r.pass();
    r.complete();
    r.complete();
    r.pass();
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET, 1u};
    EXPECT_EQ(r.dev.in_lens, want);
}

TEST(UsbZlp, bytes_queued_behind_a_full_packet_continue_the_transfer)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    r.pass();
    r.queue(10u);
    r.complete();
    r.complete();
    r.pass();
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET, 10u};
    EXPECT_EQ(r.dev.in_lens, want);
}

TEST(UsbZlp, the_flush_completes_only_once_the_closing_packet_was_taken)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    r.pass();
    r.complete();
    EXPECT_EQ(usb::Transport::flush(&r.sh), -KOS_EBUSY) << "the host's read is still open";
    r.complete();
    EXPECT_EQ(usb::Transport::flush(&r.sh), 0);
}

TEST(UsbZlp, a_drained_test_is_busy_at_each_stage_a_flush_waits_out)
{
    Rig r;
    EXPECT_EQ(usb::Transport::drained(&r.sh), 0);
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    EXPECT_EQ(usb::Transport::drained(&r.sh), -KOS_EBUSY) << "bytes in the ring";
    r.pass();
    EXPECT_EQ(usb::Transport::drained(&r.sh), -KOS_EBUSY) << "a packet in the controller";
    r.complete();
    EXPECT_EQ(usb::Transport::drained(&r.sh), -KOS_EBUSY) << "the host's read is still open";
    r.complete();
    EXPECT_EQ(usb::Transport::drained(&r.sh), 0);
}

TEST(UsbZlp, a_console_with_no_rate_answers_none_whoever_asks)
{
    Rig r;
    for (bool const granted : {false, true})
    {
        struct kos_uart_req req = {};
        EXPECT_EQ(usb::Transport::configure(&r.sh, req, granted), -KOS_ENOTSUP);
    }
}

TEST(UsbZlp, a_bus_reset_owes_no_zero_length_packet)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    r.pass();
    r.dev.events = usb::KOS_USB_EV_BUS_RESET;
    r.pass();
    EXPECT_EQ(usb::Transport::flush(&r.sh), 0);
    r.configure();
    r.pass();
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET};
    EXPECT_EQ(r.dev.in_lens, want);
}

TEST(UsbIdentity, each_configuration_opens_the_stream_with_the_rows_ahead_of_the_ring)
{
    Rig r;
    ASSERT_EQ(r.cdc.bring_up(), 0);
    r.queue(10u);
    r.pass();
    EXPECT_TRUE(r.dev.in_lens.empty()) << "nothing goes before a host configures the device";
    r.configure();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, std::string(IDENTITY) + std::string(10u, 'x'));
    EXPECT_EQ(r.dev.in_lens.back(), 10u) << "the ring's bytes follow in a packet of their own";
    r.configure();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, std::string(IDENTITY) + std::string(10u, 'x') + IDENTITY)
        << "a later configuration sends the rows again";
}

TEST(UsbIdentity, a_bus_reset_restarts_the_rows_and_counts_them_as_no_lost_byte)
{
    Rig r;
    ASSERT_EQ(r.cdc.bring_up(), 0);
    r.configure();
    ASSERT_EQ(r.dev.in_lens.size(), 1u);
    r.dev.events = usb::KOS_USB_EV_BUS_RESET;
    r.pass();
    EXPECT_EQ(static_cast<uint32_t>(r.sh.tx_lost_link), 0u);
    EXPECT_EQ(usb::Transport::flush(&r.sh), 0);
    r.dev.in_bytes.clear();
    r.configure();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, IDENTITY);
}

TEST(UsbOutput, a_host_raising_dtr_does_not_stop_the_stream)
{
    Rig r;
    ASSERT_EQ(r.cdc.bring_up(), 0);
    r.configure();
    r.drain();
    r.dev.in_bytes.clear();
    r.line_state(0u);
    r.line_state(KOS_CDC_CTRL_DTR | KOS_CDC_CTRL_RTS);
    r.queue(10u);
    r.pass();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, std::string(10u, 'x'));
}

TEST(UsbUnplug, an_unplug_holds_the_ring_and_the_replug_opens_with_the_rows)
{
    Rig r;
    ASSERT_EQ(r.cdc.bring_up(), 0);
    r.configure();
    r.drain();
    ASSERT_EQ(r.dev.in_bytes, IDENTITY);
    size_t const sent = r.dev.in_lens.size();
    r.bus(usb::KOS_USB_EV_SUSPEND);
    r.queue(10u);
    r.pass();
    EXPECT_EQ(r.dev.in_lens.size(), sent) << "a packet went to a bus with no host";
    r.bus(usb::KOS_USB_EV_BUS_RESET);
    EXPECT_EQ(static_cast<uint32_t>(r.sh.tx_lost_link), 0u) << "the replug lost the held bytes";
    r.pass();
    EXPECT_EQ(r.dev.in_lens.size(), sent) << "nothing goes before the new host configures";
    r.configure();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, std::string(IDENTITY) + IDENTITY + std::string(10u, 'x'))
        << "the replug's stream opens with the rows, then the bytes held across the unplug";
}

TEST(UsbUnplug, a_resume_continues_the_stream_without_the_rows)
{
    Rig r;
    ASSERT_EQ(r.cdc.bring_up(), 0);
    r.configure();
    r.drain();
    r.bus(usb::KOS_USB_EV_SUSPEND);
    r.queue(10u);
    r.pass();
    size_t const sent = r.dev.in_lens.size();
    r.bus(usb::KOS_USB_EV_RESUME);
    ASSERT_EQ(r.dev.in_lens.size(), sent + 1u) << "the resume itself restarts the pump";
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, std::string(IDENTITY) + std::string(10u, 'x'));
}

TEST(UsbUnplug, a_setup_proves_a_bus_awake_that_was_last_read_suspended)
{
    Rig r;
    r.bus(usb::KOS_USB_EV_SUSPEND);
    r.queue(10u);
    r.configure();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, std::string(10u, 'x'));
}

TEST(UsbUnplug, a_suspend_read_after_a_setup_in_the_same_pass_holds)
{
    Rig r;
    r.queue(10u);
    r.dev.setup = {};
    r.dev.setup.bmRequestType = KOS_USB_REQ_TYPE_CLASS;
    r.dev.setup.bRequest = KOS_CDC_SET_CONTROL_LINE_STATE;
    r.dev.setup.wValue = KOS_CDC_CTRL_DTR | KOS_CDC_CTRL_RTS;
    r.bus(usb::KOS_USB_EV_SETUP | usb::KOS_USB_EV_SUSPEND);
    EXPECT_TRUE(r.dev.in_lens.empty()) << "the state read last is the bus's now";
}

TEST(UsbHalt, an_endpoint_halt_reaches_only_the_endpoints_the_configuration_declares)
{
    Rig r;
    uint16_t const undeclared[] = {0x00u, 0x80u, 0x01u, 0x03u, 0x0Fu, 0x8Fu};
    for (uint16_t ep : undeclared)
    {
        r.halt(ep);
    }
    EXPECT_TRUE(r.dev.halted.empty());
    EXPECT_EQ(r.dev.ep0_stalls, 6u);
    r.dev.ep0_stalls = 0u;
    uint16_t const declared[] = {0x81u, 0x02u, 0x82u};
    for (uint16_t ep : declared)
    {
        r.halt(ep);
    }
    std::vector<uint8_t> const want = {0x81u, 0x02u, 0x82u};
    EXPECT_EQ(r.dev.halted, want);
    EXPECT_EQ(r.dev.ep0_stalls, 0u);
}
