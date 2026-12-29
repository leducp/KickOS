// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The USB CDC class layer (system/include/kickos/driver/usb_cdc_device.h) over a recording fake
// controller: a transfer that ends on a full packet is closed by a zero-length one, each configuration
// opens the stream with the identity rows, output flows once a host configures the device, nothing leaves
// the ring while the bus is suspended, an unplug included, nor past what its caller lets leave, and an
// endpoint halt reaches only the endpoints the configuration declares.

#include <kickos/driver/usb_cdc_device.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <string.h>

#include <string>
#include <vector>

#include <gtest/gtest.h>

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

        int32_t bring_up(kos_window_t, struct kos_uart_stats*) { return refusal; }
        void attach() { attached = true; }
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
        void ep_open_all() { opened++; }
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
        uint32_t ep_out_read(uint8_t, uint8_t* out, uint32_t max)
        {
            memset(out, 0, max);
            return 0u;
        }
        void ep_stall(uint8_t ep, bool) { halted.push_back(ep); }

        uint32_t ep0_stalls = 0u;
        std::vector<uint8_t> halted;
        int32_t refusal = 0;
        bool attached = false;
        uint32_t opened = 0u;
    };

    struct Rig
    {
        uint8_t tx_bytes[1024];
        uint8_t rx_bytes[512];
        struct kos_byte_ring tx;
        struct kos_byte_ring rx;
        struct kos_uart_stats stats = {};
        FakeDev dev;
        usb::Cdc<FakeDev> cdc{dev, &tx, &rx, &stats};

        Rig()
        {
            kos_byte_ring_init(&tx, tx_bytes, sizeof(tx_bytes));
            kos_byte_ring_init(&rx, rx_bytes, sizeof(rx_bytes));
            configure();
        }

        int32_t bring_up(bool rows = true) { return cdc.bring_up({nullptr, 0u, 0u}, rows); }

        bool drained() const { return kos_byte_ring_used(&tx) == 0u and cdc.all_acknowledged(); }

        void queue(uint32_t n)
        {
            uint8_t bytes[256];
            memset(bytes, 'x', sizeof(bytes));
            ASSERT_EQ(kos_byte_ring_push(&tx, bytes, n), n);
        }

        uint32_t pass() { return cdc.pass(kos_byte_ring_used(&tx)); }

        // The host selects configuration 1.
        void configure()
        {
            dev.setup = {};
            dev.setup.bmRequestType = KOS_USB_REQ_TYPE_STANDARD;
            dev.setup.bRequest = KOS_USB_SET_CONFIGURATION;
            dev.setup.wValue = 1u;
            dev.events = usb::KOS_USB_EV_SETUP;
            (void)pass();
        }

        void line_state(uint16_t bits)
        {
            dev.setup = {};
            dev.setup.bmRequestType = KOS_USB_REQ_TYPE_CLASS;
            dev.setup.bRequest = KOS_CDC_SET_CONTROL_LINE_STATE;
            dev.setup.wValue = bits;
            dev.events = usb::KOS_USB_EV_SETUP;
            (void)pass();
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
            (void)pass();
        }

        void bus(uint32_t event)
        {
            dev.events = event;
            (void)pass();
        }

        // The host takes the bulk IN buffer the controller holds.
        void complete()
        {
            dev.events = usb::KOS_USB_EV_BUFFER;
            dev.buff = 1u << (2u * KOS_USB_CDC_EP_DATA);
            (void)pass();
        }
    };
}

TEST(UsbZlp, a_transfer_ending_on_a_full_packet_is_closed_by_a_zero_length_one)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    (void)r.pass();
    r.complete();
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET, 0u};
    EXPECT_EQ(r.dev.in_lens, want);
    r.complete();
    (void)r.pass();
    EXPECT_EQ(r.dev.in_lens, want) << "one zero-length packet closes the transfer";
}

TEST(UsbZlp, a_short_last_packet_needs_no_zero_length_one)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET + 1u);
    (void)r.pass();
    r.complete();
    r.complete();
    (void)r.pass();
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET, 1u};
    EXPECT_EQ(r.dev.in_lens, want);
}

TEST(UsbZlp, bytes_queued_behind_a_full_packet_continue_the_transfer)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    (void)r.pass();
    r.queue(10u);
    r.complete();
    r.complete();
    (void)r.pass();
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET, 10u};
    EXPECT_EQ(r.dev.in_lens, want);
}

TEST(UsbZlp, all_is_acknowledged_only_once_the_closing_packet_was_taken)
{
    Rig r;
    EXPECT_TRUE(r.drained());
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    EXPECT_FALSE(r.drained()) << "bytes in the ring";
    (void)r.pass();
    EXPECT_FALSE(r.drained()) << "a packet in the controller";
    r.complete();
    EXPECT_FALSE(r.drained()) << "the host's read is still open";
    r.complete();
    EXPECT_TRUE(r.drained());
}

TEST(UsbZlp, a_bus_reset_owes_no_zero_length_packet)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET);
    (void)r.pass();
    r.dev.events = usb::KOS_USB_EV_BUS_RESET;
    (void)r.pass();
    EXPECT_TRUE(r.drained());
    r.configure();
    (void)r.pass();
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET};
    EXPECT_EQ(r.dev.in_lens, want);
}

TEST(UsbPass, no_byte_leaves_past_what_the_caller_lets_leave)
{
    Rig r;
    r.queue(KOS_USB_CDC_BULK_MAX_PACKET + 10u);
    (void)r.cdc.pass(KOS_USB_CDC_BULK_MAX_PACKET);
    r.dev.events = usb::KOS_USB_EV_BUFFER;
    r.dev.buff = 1u << (2u * KOS_USB_CDC_EP_DATA);
    (void)r.cdc.pass(0u);
    std::vector<uint32_t> const want = {KOS_USB_CDC_BULK_MAX_PACKET, 0u};
    EXPECT_EQ(r.dev.in_lens, want) << "what may leave ends its transfer";
    EXPECT_EQ(kos_byte_ring_used(&r.tx), 10u);
}

TEST(UsbPass, a_controller_that_cannot_go_on_is_touched_no_more)
{
    Rig r;
    r.queue(10u);
    r.dev.events = usb::KOS_USB_EV_FATAL;
    EXPECT_NE(r.pass() & usb::KOS_USB_EV_FATAL, 0u);
    EXPECT_TRUE(r.dev.in_lens.empty());
    EXPECT_EQ(r.pass(), 0u);
}

TEST(UsbPass, a_bus_reset_counts_the_packet_it_lost)
{
    Rig r;
    r.queue(10u);
    (void)r.pass();
    EXPECT_EQ(r.cdc.lost(), 0u);
    r.bus(usb::KOS_USB_EV_BUS_RESET);
    EXPECT_EQ(kos_counter_load(&r.stats.tx_dropped), 10u);
    EXPECT_EQ(r.cdc.lost(), 10u);
}

TEST(UsbBringUp, a_refused_controller_is_neither_opened_nor_shown_to_the_host)
{
    Rig r;
    r.dev.opened = 0u;
    r.dev.refusal = -KOS_EIO;
    EXPECT_EQ(r.bring_up(), -KOS_EIO);
    EXPECT_EQ(r.dev.opened, 0u);
    EXPECT_FALSE(r.dev.attached);
}

TEST(UsbIdentity, each_configuration_opens_the_stream_with_the_rows_ahead_of_the_ring)
{
    Rig r;
    ASSERT_EQ(r.bring_up(), 0);
    r.queue(10u);
    (void)r.pass();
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
    ASSERT_EQ(r.bring_up(), 0);
    r.configure();
    ASSERT_EQ(r.dev.in_lens.size(), 1u);
    r.dev.events = usb::KOS_USB_EV_BUS_RESET;
    (void)r.pass();
    EXPECT_EQ(kos_counter_load(&r.stats.tx_dropped), 0u);
    EXPECT_EQ(r.cdc.lost(), 0u);
    EXPECT_TRUE(r.drained());
    r.dev.in_bytes.clear();
    r.configure();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, IDENTITY);
}

TEST(UsbOutput, a_host_raising_dtr_does_not_stop_the_stream)
{
    Rig r;
    ASSERT_EQ(r.bring_up(), 0);
    r.configure();
    r.drain();
    r.dev.in_bytes.clear();
    r.line_state(0u);
    r.line_state(KOS_CDC_CTRL_DTR | KOS_CDC_CTRL_RTS);
    r.queue(10u);
    (void)r.pass();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, std::string(10u, 'x'));
}

TEST(UsbUnplug, an_unplug_holds_the_ring_and_the_replug_opens_with_the_rows)
{
    Rig r;
    ASSERT_EQ(r.bring_up(), 0);
    r.configure();
    r.drain();
    ASSERT_EQ(r.dev.in_bytes, IDENTITY);
    size_t const sent = r.dev.in_lens.size();
    r.bus(usb::KOS_USB_EV_SUSPEND);
    r.queue(10u);
    (void)r.pass();
    EXPECT_EQ(r.dev.in_lens.size(), sent) << "a packet went to a bus with no host";
    r.bus(usb::KOS_USB_EV_BUS_RESET);
    EXPECT_EQ(kos_counter_load(&r.stats.tx_dropped), 0u) << "the replug lost the held bytes";
    (void)r.pass();
    EXPECT_EQ(r.dev.in_lens.size(), sent) << "nothing goes before the new host configures";
    r.configure();
    r.drain();
    EXPECT_EQ(r.dev.in_bytes, std::string(IDENTITY) + IDENTITY + std::string(10u, 'x'))
        << "the replug's stream opens with the rows, then the bytes held across the unplug";
}

TEST(UsbUnplug, a_resume_continues_the_stream_without_the_rows)
{
    Rig r;
    ASSERT_EQ(r.bring_up(), 0);
    r.configure();
    r.drain();
    r.bus(usb::KOS_USB_EV_SUSPEND);
    r.queue(10u);
    (void)r.pass();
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
