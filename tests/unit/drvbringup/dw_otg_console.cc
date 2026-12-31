// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys OTG engine (system/driver/dw_otg) under the USB CDC class layer, over a model of the core
// and of the host at its other end: what the host sees on the bus, and what reaches the console's rings.

#include "dw_otg/otg_model.h"

#include "dw_otg.h"

#include <kickos/io/mmio.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <memory>
#include <string>

namespace
{
    namespace usb = kickos::usb;
    using usb::dw::Otg;
    using otg::Reply;
    using otg::Speed;

    constexpr uint32_t PLACE = 2u;
    struct kos_window const WINDOW = {reinterpret_cast<void*>(otg::REGS), 0x10000u, PLACE, KOS_WINDOW_DEVICE, 0u};
    constexpr uint32_t DATA = KOS_USB_CDC_EP_DATA;
    constexpr uint8_t ADDRESS = 21u;

    std::unique_ptr<otg::Model> g_core;
    int64_t g_now = 0;
    int g_enable_answer = 0;

    // Longer than a full-speed packet and shorter than a high-speed one.
    char const IDENTITY[] = "\n                   KickOS 0.0.0\n   board   planted\n   commit  0123abcd and more of it\n";
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u) << "the core takes words alone";
    return g_core->read(addr - otg::REGS);
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u) << "the core takes words alone";
    g_core->write(addr - otg::REGS, value);
}

extern "C"
{
    void kos_sleep_for(kos_duration_t d)
    {
        g_now += d.ns;
        g_core->sleep(static_cast<uint64_t>(d.ns));
    }

    int64_t kickos_monotonic_now(void)
    {
        g_now += 1000;
        return g_now;
    }

    int kos_periph_enable(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        return g_enable_answer;
    }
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
    class DwOtgCore : public ::testing::Test
    {
    protected:
        DwOtgCore()
        {
            g_core = std::make_unique<otg::Model>();
            g_enable_answer = 0;
            kos_byte_ring_init(&tx_, tx_bytes_, sizeof(tx_bytes_));
            kos_byte_ring_init(&rx_, rx_bytes_, sizeof(rx_bytes_));
        }

        uint32_t pass()
        {
            return cdc_.pass(kos_byte_ring_used(&tx_));
        }

        int32_t bring_up()
        {
            return cdc_.bring_up(WINDOW, true);
        }

        // A pass for every interrupt, and the line falls once nothing is left to do.
        void serve()
        {
            for (int i = 0; i < 32 and g_core->line(); i++)
            {
                (void)pass();
            }
            EXPECT_FALSE(g_core->line()) << "the line stays up";
        }

        // What a write runs.
        void look()
        {
            (void)pass();
            serve();
        }

        void start(Speed speed)
        {
            ASSERT_EQ(bring_up(), 0);
            ASSERT_TRUE(g_core->attached());
            reset(speed);
        }

        void reset(Speed speed)
        {
            g_core->bus_reset();
            serve();
            g_core->enumerated(speed);
            serve();
            address_ = 0u;
        }

        struct kos_usb_setup request(uint8_t type, uint8_t code, uint16_t value, uint16_t index, uint16_t length)
        {
            return {type, code, value, index, length};
        }

        // Tokens are retried while the device NAKs, as a host does.
        otg::In take(uint32_t ep)
        {
            otg::In got = g_core->in(address_, ep);
            for (int i = 0; i < 4 and got.reply == Reply::NAK; i++)
            {
                serve();
                got = g_core->in(address_, ep);
            }
            serve();
            return got;
        }

        Reply give(uint32_t ep, std::string const& data)
        {
            Reply got = g_core->out(address_, ep, data);
            for (int i = 0; i < 4 and got == Reply::NAK; i++)
            {
                serve();
                got = g_core->out(address_, ep, data);
            }
            serve();
            return got;
        }

        // A device-to-host transfer, its status stage included. The data stage ends at `length` bytes or
        // at a short packet, `packets_` holding their sizes.
        std::string control_in(struct kos_usb_setup const& s)
        {
            packets_.clear();
            g_core->setup(address_, &s);
            std::string data;
            uint32_t pid = 1u;
            while (data.size() < s.wLength)
            {
                otg::In const got = take(0u);
                EXPECT_EQ(got.reply, Reply::ACK);
                if (got.reply != Reply::ACK)
                {
                    return data;
                }
                EXPECT_EQ(got.pid, pid);
                pid ^= 1u;
                data += got.data;
                packets_.push_back(got.data.size());
                if (got.data.size() < KOS_USB_CDC_EP0_MAX_PACKET)
                {
                    break;
                }
            }
            EXPECT_EQ(give(0u, ""), Reply::ACK) << "the status stage";
            return data;
        }

        Reply control_out(struct kos_usb_setup const& s, std::string const& data = "")
        {
            g_core->setup(address_, &s);
            if (not data.empty())
            {
                EXPECT_EQ(give(0u, data), Reply::ACK);
            }
            otg::In const status = take(0u);
            if (status.reply == Reply::ACK)
            {
                EXPECT_EQ(status.data, "");
                EXPECT_EQ(status.pid, 1u);
            }
            return status.reply;
        }

        void address_and_configure()
        {
            ASSERT_EQ(control_out(request(0x00u, KOS_USB_SET_ADDRESS, ADDRESS, 0u, 0u)), Reply::ACK);
            address_ = ADDRESS;
            ASSERT_EQ(control_out(request(0x00u, KOS_USB_SET_CONFIGURATION, 1u, 0u, 0u)), Reply::ACK);
        }

        void configured(Speed speed)
        {
            ASSERT_NO_FATAL_FAILURE(start(speed));
            ASSERT_NO_FATAL_FAILURE(address_and_configure());
            drain();
        }

        // What the host reads until the device has nothing left.
        std::string drain()
        {
            std::string all;
            look();
            while (true)
            {
                otg::In const got = take(DATA);
                if (got.reply != Reply::ACK)
                {
                    break;
                }
                EXPECT_EQ(got.pid, bulk_in_pid_);
                bulk_in_pid_ ^= 1u;
                bulk_sizes_.push_back(got.data.size());
                all += got.data;
            }
            return all;
        }

        void print(std::string const& s)
        {
            ASSERT_EQ(kos_byte_ring_push(&tx_, reinterpret_cast<uint8_t const*>(s.data()),
                                         static_cast<uint32_t>(s.size())),
                      s.size());
        }

        std::string received()
        {
            std::string s(sizeof(rx_bytes_), '\0');
            s.resize(kos_byte_ring_pop(&rx_, reinterpret_cast<uint8_t*>(s.data()),
                                       static_cast<uint32_t>(s.size())));
            return s;
        }

        static std::string text(size_t n)
        {
            std::string s(n, '\0');
            for (size_t i = 0u; i < n; i++)
            {
                s[i] = static_cast<char>('a' + i % 26u);
            }
            return s;
        }

        uint8_t tx_bytes_[1024];
        uint8_t rx_bytes_[4096];
        struct kos_byte_ring tx_;
        struct kos_byte_ring rx_;
        struct kos_uart_stats stats_ = {};
        Otg dev_;
        usb::Cdc<Otg, usb::DualSpeed<Otg>> cdc_{dev_, &tx_, &rx_, &stats_};
        uint8_t address_ = 0u;
        uint32_t bulk_in_pid_ = 0u;
        std::vector<size_t> packets_;
        std::vector<size_t> bulk_sizes_;
    };

    class DwOtgSpeed : public DwOtgCore, public ::testing::WithParamInterface<Speed>
    {
    protected:
        size_t packet() const
        {
            if (GetParam() == Speed::HIGH)
            {
                return 512u;
            }
            return 64u;
        }
    };

    INSTANTIATE_TEST_SUITE_P(Both, DwOtgSpeed, ::testing::Values(Speed::HIGH, Speed::FULL),
                             [](::testing::TestParamInfo<Speed> const& i)
                             {
                                 if (i.param == Speed::HIGH)
                                 {
                                     return std::string("high");
                                 }
                                 return std::string("full");
                             });
}

// ---------------------------------------------------------------------------------
// The bring-up.

TEST_F(DwOtgCore, a_bring_up_leaves_a_device_the_host_sees_only_once_it_is_ready)
{
    ASSERT_EQ(dev_.bring_up(WINDOW, &stats_), 0);
    EXPECT_FALSE(g_core->attached());
    EXPECT_EQ(g_core->core_resets, 1u);
    EXPECT_FALSE(g_core->line());
    dev_.attach();
    EXPECT_TRUE(g_core->attached());
}

TEST_F(DwOtgCore, the_core_moves_nothing_through_memory_and_asks_for_the_highest_speed)
{
    ASSERT_EQ(bring_up(), 0);
    EXPECT_EQ(g_core->value(0x008u) & (1u << 5), 0u) << "GAHBCFG.DMAEn";
    EXPECT_EQ(g_core->value(0x800u) & (1u << 23), 0u) << "DCFG.DescDMA";
    EXPECT_EQ(g_core->value(0x800u) & 3u, 0u) << "DCFG.DevSpd";
    EXPECT_EQ(g_core->value(0x00Cu) >> 10 & 0xFu, 9u) << "the turnaround of an 8-bit PHY interface";
}

TEST_F(DwOtgCore, a_reset_that_clears_itself_is_a_reset_too)
{
    g_core->reset_end = otg::ResetEnd::SELF_CLEAR;
    EXPECT_EQ(bring_up(), 0);
    EXPECT_TRUE(g_core->attached());
}

TEST_F(DwOtgCore, a_reset_that_never_ends_is_refused_and_does_not_hang)
{
    g_core->reset_end = otg::ResetEnd::NEVER;
    int64_t const from = g_now;
    EXPECT_EQ(bring_up(), -KOS_EIO);
    EXPECT_LT(g_now - from, 5000000);
    EXPECT_FALSE(g_core->attached());
}

TEST_F(DwOtgCore, a_core_that_stays_a_host_is_refused_inside_half_a_second)
{
    g_core->stays_host = true;
    int64_t const from = g_now;
    EXPECT_EQ(bring_up(), -KOS_ETIMEDOUT);
    EXPECT_LT(g_now - from, 500000000);
}

TEST_F(DwOtgCore, a_refused_gate_leaves_the_registers_alone)
{
    g_enable_answer = -KOS_ENOTSUP;
    EXPECT_EQ(bring_up(), -KOS_ENOTSUP);
    EXPECT_EQ(g_core->core_resets, 0u);
}

TEST_F(DwOtgCore, a_restart_takes_the_dead_drivers_device_off_the_bus_first)
{
    configured(Speed::HIGH);
    ASSERT_TRUE(g_core->attached());
    Otg next;
    ASSERT_EQ(next.bring_up(WINDOW, &stats_), 0);
    EXPECT_FALSE(g_core->attached());
    EXPECT_GE(g_core->detached_ns, 25000000u) << "long enough for the host to see it leave";
}

// ---------------------------------------------------------------------------------
// Enumeration and control transfers.

TEST_P(DwOtgSpeed, an_enumeration_declares_the_packets_of_the_speed_it_got)
{
    start(GetParam());
    EXPECT_EQ(dev_.high_speed(), GetParam() == Speed::HIGH);

    // The host's first look: eight bytes of a longer transfer, cut short at one packet.
    std::string const device = control_in(request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0100u, 0u, 64u));
    ASSERT_EQ(device.size(), 18u);
    EXPECT_EQ(device[7], 64);

    ASSERT_EQ(control_out(request(0x00u, KOS_USB_SET_ADDRESS, ADDRESS, 0u, 0u)), Reply::ACK);
    EXPECT_EQ(g_core->device_address(), ADDRESS);
    EXPECT_EQ(g_core->in(0u, 0u).reply, Reply::NONE);
    address_ = ADDRESS;

    std::string const config = control_in(request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0200u, 0u, 255u));
    ASSERT_EQ(config.size(), 67u);
    EXPECT_EQ(packets_, (std::vector<size_t>{64u, 3u}));
    EXPECT_EQ(config[1], KOS_USB_DT_CONFIGURATION);
    auto const bulk = [](std::string const& c, size_t at)
    { return static_cast<size_t>(static_cast<uint8_t>(c[at])) | (static_cast<size_t>(static_cast<uint8_t>(c[at + 1u])) << 8); };
    EXPECT_EQ(bulk(config, 57u), packet());
    EXPECT_EQ(bulk(config, 64u), packet());

    std::string const other = control_in(request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0700u, 0u, 255u));
    ASSERT_EQ(other.size(), 67u);
    EXPECT_EQ(other[1], KOS_USB_DT_OTHER_SPEED_CONFIGURATION);
    EXPECT_EQ(bulk(other, 57u), 576u - packet());
    std::string const qualifier = control_in(request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0600u, 0u, 10u));
    ASSERT_EQ(qualifier.size(), 10u);
    EXPECT_EQ(qualifier[7], 64);

    ASSERT_EQ(control_out(request(0x00u, KOS_USB_SET_CONFIGURATION, 1u, 0u, 0u)), Reply::ACK);
    EXPECT_EQ(g_core->read(0xB40u) & 0x7FFu, packet());
    EXPECT_EQ(drain(), IDENTITY) << "the configuration opens the stream";
}

TEST_F(DwOtgCore, a_descriptor_that_ends_on_a_full_packet_is_closed_by_a_zero_length_one)
{
    configured(Speed::HIGH);
    // No descriptor of the console's is a multiple of 64 bytes long: the engine alone, without the class.
    struct kos_usb_setup const s = request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0200u, 0u, 128u);
    g_core->setup(address_, &s);
    EXPECT_EQ(g_core->in(address_, 0u).reply, Reply::NAK);
    ASSERT_EQ(dev_.take_events(), static_cast<uint32_t>(usb::KOS_USB_EV_SETUP));
    struct kos_usb_setup seen;
    dev_.setup_read(&seen);
    EXPECT_EQ(memcmp(&seen, &s, sizeof(s)), 0);
    std::string const full = text(64u);
    dev_.ep0_in(reinterpret_cast<uint8_t const*>(full.data()), 64u, 1u);
    EXPECT_EQ(g_core->in(address_, 0u).data, full);
    EXPECT_EQ(dev_.take_events(), static_cast<uint32_t>(usb::KOS_USB_EV_BUFFER));
    EXPECT_EQ(dev_.take_buff_status(), 1u);
    dev_.ep0_in(nullptr, 0u, 0u);
    otg::In const last = g_core->in(address_, 0u);
    EXPECT_EQ(last.reply, Reply::ACK);
    EXPECT_EQ(last.data, "");
    EXPECT_EQ(last.pid, 0u);
}

TEST_F(DwOtgCore, a_line_coding_the_host_sets_is_the_one_it_reads_back)
{
    configured(Speed::HIGH);
    std::string const coding("\x00\xC2\x01\x00\x02\x01\x07", 7u);
    EXPECT_EQ(control_out(request(0x21u, KOS_CDC_SET_LINE_CODING, 0u, 0u, 7u), coding), Reply::ACK);
    EXPECT_EQ(control_in(request(0xA1u, KOS_CDC_GET_LINE_CODING, 0u, 0u, 7u)), coding);
}

TEST_F(DwOtgCore, a_request_the_device_does_not_know_stalls_and_the_next_one_works)
{
    configured(Speed::FULL);
    struct kos_usb_setup const vendor = request(0xC0u, 0x01u, 0u, 0u, 4u);
    g_core->setup(address_, &vendor);
    EXPECT_EQ(take(0u).reply, Reply::STALL);
    EXPECT_EQ(control_in(request(0x80u, KOS_USB_GET_CONFIGURATION, 0u, 0u, 1u)), std::string("\x01", 1u));
}

TEST_F(DwOtgCore, the_last_of_two_setups_is_the_one_answered)
{
    configured(Speed::HIGH);
    struct kos_usb_setup const first = request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0100u, 0u, 18u);
    g_core->setup(address_, &first);
    EXPECT_EQ(control_in(request(0x80u, KOS_USB_GET_CONFIGURATION, 0u, 0u, 1u)), std::string("\x01", 1u));
}

TEST_F(DwOtgCore, a_setup_in_the_middle_of_a_data_stage_drops_the_rest_of_it)
{
    configured(Speed::HIGH);
    struct kos_usb_setup const s = request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0200u, 0u, 67u);
    g_core->setup(address_, &s);
    EXPECT_EQ(take(0u).data.size(), 64u);
    // The last packet waits in the FIFO, and is not the answer to what follows.
    EXPECT_EQ(control_in(request(0x80u, KOS_USB_GET_CONFIGURATION, 0u, 0u, 1u)), std::string("\x01", 1u));
}

TEST_F(DwOtgCore, a_lost_ack_of_the_last_packet_does_not_hold_the_status_stage)
{
    configured(Speed::FULL);
    struct kos_usb_setup const s = request(0x80u, KOS_USB_GET_CONFIGURATION, 0u, 0u, 1u);
    g_core->setup(address_, &s);
    EXPECT_EQ(g_core->in(address_, 0u).reply, Reply::NAK);
    serve();
    EXPECT_EQ(g_core->in(address_, 0u, true).data, std::string("\x01", 1u));
    serve();
    EXPECT_EQ(g_core->out(address_, 0u, ""), Reply::ACK) << "the host went on to the status stage";
    serve();
    EXPECT_EQ(control_in(s), std::string("\x01", 1u));
    EXPECT_EQ(kos_counter_load(&stats_.rx_framing), 1u);
}

// ---------------------------------------------------------------------------------
// The console's bytes.

TEST_P(DwOtgSpeed, a_transfer_of_full_packets_is_closed_by_a_zero_length_one)
{
    configured(GetParam());
    bulk_sizes_.clear();
    std::string const s = text(packet());
    print(s);
    EXPECT_EQ(drain(), s);
    EXPECT_EQ(bulk_sizes_, (std::vector<size_t>{packet(), 0u}));
    EXPECT_TRUE(cdc_.all_acknowledged());
}

TEST_P(DwOtgSpeed, what_was_printed_arrives_in_order_whatever_its_length)
{
    configured(GetParam());
    for (size_t n : {1u, 3u, 63u, 64u, 65u, 511u, 512u, 513u, 1000u})
    {
        SCOPED_TRACE(n);
        std::string const s = text(n);
        print(s);
        EXPECT_EQ(drain(), s);
    }
}

TEST_P(DwOtgSpeed, what_the_host_sends_arrives_in_order_whatever_its_length)
{
    configured(GetParam());
    for (size_t n = packet(); n != 0u; n -= packet() / 8u)
    {
        SCOPED_TRACE(n);
        EXPECT_EQ(give(DATA, text(n - 1u)), Reply::ACK);
        EXPECT_EQ(received(), text(n - 1u));
        EXPECT_EQ(give(DATA, text(n)), Reply::ACK);
        EXPECT_EQ(received(), text(n));
    }
    EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 0u);
}

TEST_F(DwOtgCore, a_second_packet_waits_until_the_first_is_read)
{
    configured(Speed::HIGH);
    EXPECT_EQ(g_core->out(address_, DATA, "one"), Reply::ACK);
    EXPECT_EQ(g_core->out(address_, DATA, "two"), Reply::NAK) << "the pass that empties the FIFO has not run";
    serve();
    EXPECT_EQ(g_core->out(address_, DATA, "two"), Reply::ACK);
    serve();
    EXPECT_EQ(received(), "onetwo");
}

TEST_F(DwOtgCore, a_packet_the_transmit_fifo_has_no_room_for_leaves_once_it_empties)
{
    configured(Speed::HIGH);
    g_core->in_fifo_busy(DATA, 1u);
    std::string const s = text(512u);
    print(s);
    look();
    EXPECT_EQ(g_core->in(address_, DATA).reply, Reply::NAK) << "a packet is never written in part";
    g_core->in_fifo_busy(DATA, 0u);
    EXPECT_TRUE(g_core->line()) << "the FIFO that empties wakes the driver";
    serve();
    EXPECT_EQ(drain(), s);
}

TEST_F(DwOtgCore, a_halted_endpoint_stalls_and_restarts_at_data0)
{
    configured(Speed::HIGH);
    EXPECT_EQ(control_out(request(0x02u, KOS_USB_SET_FEATURE, 0u, 0x82u, 0u)), Reply::ACK);
    EXPECT_EQ(control_out(request(0x02u, KOS_USB_SET_FEATURE, 0u, 0x02u, 0u)), Reply::ACK);
    EXPECT_EQ(g_core->in(address_, DATA).reply, Reply::STALL);
    EXPECT_EQ(g_core->out(address_, DATA, "x"), Reply::STALL);
    EXPECT_EQ(control_out(request(0x02u, KOS_USB_CLEAR_FEATURE, 0u, 0x82u, 0u)), Reply::ACK);
    EXPECT_EQ(control_out(request(0x02u, KOS_USB_CLEAR_FEATURE, 0u, 0x02u, 0u)), Reply::ACK);
    bulk_in_pid_ = 0u;
    print("again");
    EXPECT_EQ(drain(), "again");
    EXPECT_EQ(give(DATA, "typed"), Reply::ACK);
    EXPECT_EQ(received(), "typed");
}

TEST_F(DwOtgCore, a_configuration_set_with_packets_both_ways_drops_them_and_works)
{
    configured(Speed::HIGH);
    print("lost");
    look();
    EXPECT_EQ(g_core->out(address_, DATA, "lost too"), Reply::ACK);
    // Both found by the pass that reads the request.
    EXPECT_EQ(control_out(request(0x00u, KOS_USB_SET_CONFIGURATION, 1u, 0u, 0u)), Reply::ACK);
    (void)received();
    bulk_in_pid_ = 0u;
    EXPECT_EQ(drain(), IDENTITY);
    EXPECT_EQ(kos_counter_load(&stats_.tx_dropped), 4u);
    EXPECT_EQ(give(DATA, "typed"), Reply::ACK);
    EXPECT_EQ(received(), "typed");
}

// ---------------------------------------------------------------------------------
// The bus.

TEST_F(DwOtgCore, nothing_leaves_the_ring_while_the_bus_is_suspended)
{
    configured(Speed::HIGH);
    g_core->suspend();
    serve();
    print("asleep");
    look();
    EXPECT_EQ(kos_byte_ring_used(&tx_), 6u);
    g_core->resume();
    serve();
    EXPECT_EQ(drain(), "asleep");
}

TEST_F(DwOtgCore, a_suspend_over_before_it_is_read_is_no_suspend)
{
    configured(Speed::HIGH);
    g_core->suspend();
    g_core->resume();
    serve();
    print("awake");
    EXPECT_EQ(drain(), "awake");
}

TEST_P(DwOtgSpeed, a_reset_in_the_middle_of_transfers_starts_again_at_either_speed)
{
    configured(GetParam());
    print(text(100u));
    look();
    EXPECT_EQ(g_core->out(address_, DATA, "half a line"), Reply::ACK);
    struct kos_usb_setup const s = request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0200u, 0u, 67u);
    g_core->setup(address_, &s);
    EXPECT_EQ(g_core->in(address_, 0u).reply, Reply::NAK);

    Speed other = Speed::HIGH;
    if (GetParam() == Speed::HIGH)
    {
        other = Speed::FULL;
    }
    reset(other);
    EXPECT_EQ(g_core->rx_entries(), 0u);
    address_and_configure();
    EXPECT_EQ(received(), "") << "bytes of the transfer the reset ended";
    bulk_in_pid_ = 0u;
    std::string const after = drain();
    EXPECT_EQ(after.substr(0u, sizeof(IDENTITY) - 1u), IDENTITY);
    EXPECT_EQ(kos_counter_load(&stats_.tx_dropped) + (after.size() - (sizeof(IDENTITY) - 1u)), 100u);
    EXPECT_EQ(give(DATA, "typed"), Reply::ACK);
    EXPECT_EQ(received(), "typed");
}

TEST_F(DwOtgCore, a_setup_the_reset_overtook_is_not_served)
{
    configured(Speed::HIGH);
    struct kos_usb_setup const s = request(0x00u, KOS_USB_SET_ADDRESS, 33u, 0u, 0u);
    g_core->setup(address_, &s);
    EXPECT_EQ(g_core->in(address_, 0u).reply, Reply::NAK);
    reset(Speed::HIGH);
    EXPECT_EQ(g_core->value(0x800u) >> 4 & 0x7Fu, 0u) << "DCFG.DevAddr";
}

TEST_F(DwOtgCore, a_first_reset_found_late_keeps_the_hosts_setup)
{
    ASSERT_EQ(bring_up(), 0);
    g_core->bus_reset();
    g_core->enumerated(Speed::FULL);
    EXPECT_EQ(control_in(request(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0100u, 0u, 18u)).size(), 18u);
    EXPECT_FALSE(dev_.high_speed());
}

TEST_F(DwOtgCore, an_erratic_phy_leaves_the_bus_and_is_reported_as_the_end)
{
    configured(Speed::HIGH);
    g_core->erratic();
    EXPECT_EQ(pass(), static_cast<uint32_t>(usb::KOS_USB_EV_FATAL));
    EXPECT_FALSE(g_core->attached());
}

TEST_F(DwOtgCore, an_endpoint_the_core_does_not_give_back_ends_the_driver)
{
    configured(Speed::HIGH);
    print("stuck");
    look();
    g_core->keeps_in_ep = true;
    struct kos_usb_setup const s = request(0x00u, KOS_USB_SET_CONFIGURATION, 1u, 0u, 0u);
    g_core->setup(address_, &s);
    EXPECT_EQ(g_core->in(address_, 0u).reply, Reply::NAK);
    uint32_t seen = 0u;
    for (int i = 0; i < 4 and seen != usb::KOS_USB_EV_FATAL; i++)
    {
        seen = pass();
    }
    EXPECT_EQ(seen, static_cast<uint32_t>(usb::KOS_USB_EV_FATAL));
    EXPECT_FALSE(g_core->attached());
}
