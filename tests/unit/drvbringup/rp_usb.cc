// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RP2040 / RP2350 USB controller's backend (system/driver/rp2xxx/rp_usb_dev.h). Its suspend and resume
// report is held over a model of the controller's suspend half: a bus edge that lands as the backend clears its
// interrupt is not lost, and the line goes quiet only once the last report matches the bus. Under the class
// layer, over a model of its packet buffers and of the host, what the host and the console send each other
// arrives whole, and every buffer is handed over in two writes.

#include "rp_usb_dev.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <utility>
#include <vector>

size_t kickos::banner_identity(char* out, size_t)
{
    out[0] = 'k';
    return 1u;
}

namespace
{
    namespace reg = kickos::rpusb::reg;
    namespace usb = kickos::usb;

    // As both datasheets document it: SIE_STATUS.SUSPENDED reads the bus state, INTR.DEV_SUSPEND
    // is a latch of its own, raised on every change of that state and cleared by writing
    // SUSPENDED, and SIE_STATUS.RESUME is a write-1-to-clear latch behind DEV_RESUME_FROM_HOST.
    struct Bus
    {
        bool suspended = false;
        bool dev_suspend = false;
        bool resume = false;
        // Runs once, as the next write to SIE_STATUS is about to land.
        void (*before_status_write)() = nullptr;

        void host_suspend()
        {
            suspended = true;
            dev_suspend = true;
        }

        void host_resume()
        {
            suspended = false;
            dev_suspend = true;
            resume = true;
        }

        uint32_t ints() const
        {
            uint32_t v = 0u;
            if (dev_suspend)
            {
                v |= reg::INT_DEV_SUSPEND;
            }
            if (resume)
            {
                v |= reg::INT_DEV_RESUME_FROM_HOST;
            }
            return v;
        }

        uint32_t sie_status() const
        {
            uint32_t v = 0u;
            if (suspended)
            {
                v |= reg::SIE_STATUS_SUSPENDED;
            }
            if (resume)
            {
                v |= reg::SIE_STATUS_RESUME;
            }
            return v;
        }
    };

    Bus g_bus;

    constexpr uint8_t OUT_EP = KOS_USB_CDC_EP_DATA;

    // The buffers' memory and the two latches a packet raises. The controller takes a packet into a
    // buffer that is AVAILABLE and whose PID matches; it then sets FULL and the length, clears
    // AVAILABLE and latches BUFF_STATUS (RP2040 DS 4.1.2.7.4, Table 396).
    struct Buffers
    {
        uint8_t dpram[reg::DPRAM_SIZE] = {};
        uint32_t buff_status = 0u;
        bool setup = false;
        bool on_bus = false;          // the pull-up
        uint64_t left_ns = 0u;        // how long the host saw no device
        std::vector<std::pair<uintptr_t, uint32_t>> written; // each register, in order

        uint32_t word(uintptr_t at) const
        {
            uint32_t v = 0u;
            memcpy(&v, dpram + at, sizeof(v));
            return v;
        }

        void word_set(uintptr_t at, uint32_t v)
        {
            memcpy(dpram + at, &v, sizeof(v));
        }

        // A buffer control word: AVAILABLE goes in a write of its own, after the rest of the word
        // (RP2040 DS 4.1.2.7.1).
        void control_word_set(uintptr_t at, uint32_t v)
        {
            if ((v & reg::BUF_AVAILABLE) != 0u)
            {
                EXPECT_EQ(word(at), v & ~reg::BUF_AVAILABLE) << "handed over in one write, at 0x" << std::hex << at;
            }
            word_set(at, v);
        }

        // One packet of an IN endpoint. False while it holds none.
        bool host_in(uint8_t ep, uint32_t pid, std::string* data)
        {
            uintptr_t const at = reg::dp_buf_ctrl_in(ep);
            uint32_t const w = word(at);
            if ((w & reg::BUF_AVAILABLE) == 0u)
            {
                return false;
            }
            EXPECT_NE(w & reg::BUF_FULL, 0u);
            EXPECT_EQ((w & reg::BUF_PID_DATA1) != 0u, pid != 0u) << "the other data PID, which the host drops";
            uintptr_t from = reg::DP_EP0_BUF;
            if (ep != 0u)
            {
                from = word(reg::dp_ep_ctrl_in(ep)) & reg::EPC_ADDR_MASK;
            }
            data->assign(reinterpret_cast<char const*>(dpram + from), w & reg::BUF_LEN_MASK);
            word_set(at, w & ~(reg::BUF_AVAILABLE | reg::BUF_FULL));
            buff_status |= 1u << (2u * ep);
            return true;
        }

        // The zero-length packet that ends a device-to-host request.
        bool host_status_out()
        {
            uintptr_t const at = reg::dp_buf_ctrl_out(0);
            uint32_t const w = word(at);
            if ((w & (reg::BUF_AVAILABLE | reg::BUF_PID_DATA1)) != (reg::BUF_AVAILABLE | reg::BUF_PID_DATA1))
            {
                return false;
            }
            word_set(at, (w & ~(reg::BUF_AVAILABLE | reg::BUF_LEN_MASK)) | reg::BUF_FULL);
            buff_status |= 1u << 1;
            return true;
        }

        void host_setup(uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint16_t length = 0u)
        {
            struct kos_usb_setup const s = {type, request, value, index, length};
            memcpy(dpram + reg::DP_SETUP, &s, sizeof(s));
            setup = true;
        }

        // Whether the device took the packet.
        bool host_out(uint32_t pid, std::string const& data)
        {
            uint32_t const w = word(reg::dp_buf_ctrl_out(OUT_EP));
            uint32_t expected = 0u;
            if ((w & reg::BUF_PID_DATA1) != 0u)
            {
                expected = 1u;
            }
            if ((w & reg::BUF_AVAILABLE) == 0u or pid != expected)
            {
                return false;
            }
            memcpy(dpram + kickos::rpusb::BULK_OUT_BUF, data.data(), data.size());
            word_set(reg::dp_buf_ctrl_out(OUT_EP), (w & ~(reg::BUF_AVAILABLE | reg::BUF_LEN_MASK))
                                                       | reg::BUF_FULL | static_cast<uint32_t>(data.size()));
            buff_status |= 1u << (2u * OUT_EP + 1u);
            return true;
        }

        uint32_t ints() const
        {
            uint32_t v = 0u;
            if (setup)
            {
                v |= reg::INT_SETUP_REQ;
            }
            if (buff_status != 0u)
            {
                v |= reg::INT_BUFF_STATUS;
            }
            return v;
        }
    };

    Buffers g_buffers;

    struct Line
    {
        struct kos_uart_stats stats = {};
        kickos::rpusb::RpUsb dev;
        bool told_suspended = false;

        Line()
        {
            g_bus = Bus{};
            g_buffers = Buffers{};
            dev.stats = &stats;
            dev.dpram = reg::DPRAM_BASE;
            dev.regs = reg::REGS_BASE;
        }

        // The level line: a pass while INTS holds a bit.
        void serve()
        {
            for (int pass = 0; pass < 4 and g_bus.ints() != 0u; pass++)
            {
                uint32_t const ev = dev.take_events();
                bool const suspend = (ev & usb::KOS_USB_EV_SUSPEND) != 0u;
                bool const resume = (ev & usb::KOS_USB_EV_RESUME) != 0u;
                EXPECT_FALSE(suspend and resume);
                if (suspend)
                {
                    told_suspended = true;
                }
                if (resume)
                {
                    told_suspended = false;
                }
            }
            EXPECT_EQ(g_bus.ints(), 0u);
        }
    };
}

extern "C" void kos_sleep_for(kos_duration_t d)
{
    if (not g_buffers.on_bus)
    {
        g_buffers.left_ns += static_cast<uint64_t>(d.ns);
    }
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    uintptr_t const at = addr - reg::DPRAM_BASE;
    if (at < reg::DPRAM_SIZE and width == 1u)
    {
        return g_buffers.dpram[at];
    }
    EXPECT_EQ(width, 4u);
    if (at < reg::DPRAM_SIZE)
    {
        return g_buffers.word(at);
    }
    if (addr == reg::REGS_BASE + reg::BUFF_STATUS)
    {
        return g_buffers.buff_status;
    }
    if (addr == reg::REGS_BASE + reg::INTS)
    {
        return g_bus.ints() | g_buffers.ints();
    }
    if (addr == reg::REGS_BASE + reg::SIE_STATUS)
    {
        return g_bus.sie_status();
    }
    ADD_FAILURE() << "unmodelled read at 0x" << std::hex << addr;
    return 0u;
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    uintptr_t const at = addr - reg::DPRAM_BASE;
    if (at < reg::DPRAM_SIZE and width == 1u)
    {
        g_buffers.dpram[at] = static_cast<uint8_t>(value);
        return;
    }
    EXPECT_EQ(width, 4u);
    if (at >= 0x80u and at < 0x100u)
    {
        g_buffers.control_word_set(at, value);
        return;
    }
    if (at < reg::DPRAM_SIZE)
    {
        g_buffers.word_set(at, value);
        return;
    }
    g_buffers.written.emplace_back(addr - reg::REGS_BASE, value);
    if (addr == reg::REGS_BASE + reg::SIE_CTRL)
    {
        g_buffers.on_bus = (value & reg::SIE_CTRL_PULLUP_EN) != 0u;
    }
    for (uintptr_t const plain : {reg::USB_MUXING, reg::USB_PWR, reg::MAIN_CTRL, reg::SIE_CTRL, reg::INTE,
                                  reg::ADDR_ENDP, reg::EP_STALL_ARM})
    {
        if (addr == reg::REGS_BASE + plain)
        {
            return;
        }
    }
    if (addr == reg::REGS_BASE + reg::BUFF_STATUS)
    {
        g_buffers.buff_status &= ~value;
        return;
    }
    if (addr == reg::REGS_BASE + reg::SIE_STATUS)
    {
        void (*const hook)() = g_bus.before_status_write;
        g_bus.before_status_write = nullptr;
        if (hook != nullptr)
        {
            hook();
        }
        if ((value & reg::SIE_STATUS_SUSPENDED) != 0u)
        {
            g_bus.dev_suspend = false;
        }
        if ((value & reg::SIE_STATUS_RESUME) != 0u)
        {
            g_bus.resume = false;
        }
        if ((value & reg::SIE_STATUS_SETUP_REC) != 0u)
        {
            g_buffers.setup = false;
        }
        return;
    }
    ADD_FAILURE() << "unmodelled write at 0x" << std::hex << addr;
}

TEST(RpUsbEvents, a_suspend_and_a_resume_each_report_the_bus_state)
{
    Line l;
    g_bus.host_suspend();
    l.serve();
    EXPECT_TRUE(l.told_suspended);
    g_bus.host_resume();
    l.serve();
    EXPECT_FALSE(l.told_suspended);
}

TEST(RpUsbEvents, a_resume_landing_as_the_backend_clears_is_not_lost)
{
    Line l;
    g_bus.host_suspend();
    g_bus.before_status_write = [] { g_bus.host_resume(); };
    l.serve();
    EXPECT_FALSE(l.told_suspended);
}

TEST(RpUsbEvents, a_suspend_landing_as_the_backend_clears_is_not_lost)
{
    Line l;
    g_bus.host_suspend();
    l.serve();
    g_bus.host_resume();
    g_bus.before_status_write = [] { g_bus.host_suspend(); };
    l.serve();
    EXPECT_TRUE(l.told_suspended);
}

namespace
{
    // The class layer over the backend, from its bring-up on.
    class RpUsbCore : public ::testing::Test
    {
      protected:
        RpUsbCore()
        {
            kos_byte_ring_init(&tx_, tx_bytes_, sizeof(tx_bytes_));
            kos_byte_ring_init(&rx_, rx_bytes_, sizeof(rx_bytes_));
            g_bus = Bus{};
            g_buffers = Buffers{};
            // What a driver that died left.
            memset(g_buffers.dpram, 0xA5, sizeof(g_buffers.dpram));
            g_buffers.on_bus = true;
            g_buffers.setup = true;
            g_buffers.buff_status = 0xFu;
            g_bus.host_resume();
            EXPECT_EQ(cdc_.bring_up({reinterpret_cast<void*>(reg::DPRAM_BASE), 0x20000u, 0u, KOS_WINDOW_DEVICE, 0u}, true), 0);
        }

        void pass()
        {
            (void)cdc_.pass(kos_byte_ring_used(&tx_));
        }

        // A request with no data stage, its status stage included.
        void control(uint8_t type, uint8_t request, uint16_t value, uint16_t index = 0u)
        {
            g_buffers.host_setup(type, request, value, index);
            pass();
            std::string status;
            EXPECT_TRUE(g_buffers.host_in(0u, 1u, &status));
            EXPECT_EQ(status, "");
            pass();
        }

        std::string control_in(uint16_t value, uint16_t length)
        {
            g_buffers.host_setup(0x80u, KOS_USB_GET_DESCRIPTOR, value, 0u, length);
            pass();
            std::string all;
            std::string packet;
            uint32_t pid = 1u;
            while (all.size() < length and g_buffers.host_in(0u, pid, &packet))
            {
                all += packet;
                pid ^= 1u;
                pass();
                if (packet.size() < KOS_USB_CDC_EP0_MAX_PACKET)
                {
                    break;
                }
            }
            EXPECT_TRUE(g_buffers.host_status_out()) << "the status stage";
            pass();
            return all;
        }

        // What the host reads until the device has nothing left.
        std::string drain()
        {
            pass();
            std::string all;
            std::string packet;
            while (g_buffers.host_in(OUT_EP, in_pid_, &packet))
            {
                all += packet;
                in_pid_ ^= 1u;
                pass();
            }
            return all;
        }

        void print(std::string const& bytes)
        {
            ASSERT_EQ(kos_byte_ring_push(&tx_, reinterpret_cast<uint8_t const*>(bytes.data()),
                                         static_cast<uint32_t>(bytes.size())),
                      bytes.size());
        }

        std::string received()
        {
            uint8_t bytes[256];
            uint32_t const n = kos_byte_ring_pop(&rx_, bytes, sizeof(bytes));
            return std::string(reinterpret_cast<char const*>(bytes), n);
        }

        uint8_t tx_bytes_[1024];
        uint8_t rx_bytes_[512];
        struct kos_byte_ring tx_;
        struct kos_byte_ring rx_;
        struct kos_uart_stats stats_ = {};
        kickos::rpusb::RpUsb dev_;
        usb::Cdc<kickos::rpusb::RpUsb> cdc_{dev_, &tx_, &rx_, &stats_};
        uint32_t in_pid_ = 0u;
    };

    // Configured, with one packet received and read.
    class RpUsbBulkOut : public RpUsbCore
    {
      protected:
        void SetUp() override
        {
            g_buffers.host_setup(0x00u, KOS_USB_SET_CONFIGURATION, 1u, 0u);
            pass();
            ASSERT_TRUE(g_buffers.host_out(0u, "a line typed earlier"));
            pass();
            ASSERT_EQ(received(), "a line typed earlier");
        }

        // A packet, then a request, both found by one pass.
        void packet_then_request(uint8_t type, uint8_t request, uint16_t value, uint16_t index)
        {
            ASSERT_TRUE(g_buffers.host_out(1u, "de"));
            g_buffers.host_setup(type, request, value, index);
            pass();
        }

        void expect_only_the_next_packet()
        {
            EXPECT_EQ(received(), "") << "bytes the host did not send";
            EXPECT_TRUE(g_buffers.host_out(0u, "fgh")) << "the device waits for the other data PID";
            pass();
            EXPECT_EQ(received(), "fgh");
        }
    };
}

TEST_F(RpUsbBulkOut, a_halt_cleared_with_a_packet_pending_adds_no_byte_and_keeps_the_next_packet)
{
    packet_then_request(0x02u, KOS_USB_CLEAR_FEATURE, KOS_USB_FEATURE_ENDPOINT_HALT, OUT_EP);
    expect_only_the_next_packet();
}

TEST_F(RpUsbBulkOut, a_configuration_set_with_a_packet_pending_adds_no_byte_and_keeps_the_next_packet)
{
    packet_then_request(0x00u, KOS_USB_SET_CONFIGURATION, 1u, 0u);
    expect_only_the_next_packet();
}

TEST_F(RpUsbBulkOut, a_halt_set_with_a_packet_pending_holds)
{
    packet_then_request(0x02u, KOS_USB_SET_FEATURE, KOS_USB_FEATURE_ENDPOINT_HALT, OUT_EP);
    EXPECT_EQ(g_buffers.word(reg::dp_buf_ctrl_out(OUT_EP)) & (reg::BUF_STALL | reg::BUF_AVAILABLE),
              reg::BUF_STALL);
    EXPECT_EQ(received(), "");
}

// The offsets and bits are written out: a driver header that has one wrong fails here.
TEST_F(RpUsbCore, a_bring_up_writes_each_register_whole_and_shows_the_device_last)
{
    std::vector<std::pair<uintptr_t, uint32_t>> const want = {
        {0x4Cu, 0x20000000u},  // SIE_CTRL: EP0_INT_1BUF, off the bus
        {0x00u, 0x0u},         // ADDR_ENDP
        {0x50u, 0x870A0810u},  // SIE_STATUS: every latch the driver acts on
        {0x58u, 0xFFFFFFFFu},  // BUFF_STATUS
        {0x74u, 0x9u},         // USB_MUXING: TO_PHY, SOFTCON
        {0x78u, 0x4u},         // USB_PWR: VBUS_DETECT, then its override
        {0x78u, 0xCu},         //
        {0x40u, 0x1u},         // MAIN_CTRL: CONTROLLER_EN, and PHY_ISO clear
        {0x90u, 0x1D010u},     // INTE
        {0x4Cu, 0x20010000u},  // SIE_CTRL: and PULLUP_EN
    };
    EXPECT_EQ(g_buffers.written, want);
    EXPECT_EQ(g_buffers.word(0x08u), 0xAC000200u) << "the notification endpoint: interrupt IN";
    EXPECT_EQ(g_buffers.word(0x10u), 0xA8000180u) << "the data endpoint: bulk IN";
    EXPECT_EQ(g_buffers.word(0x14u), 0xA80001C0u) << "and bulk OUT";
    for (uintptr_t at = 0x80u; at < 0x100u; at += 4u)
    {
        EXPECT_EQ(g_buffers.word(at), 0u) << "a buffer armed before a host asked, at 0x" << std::hex << at;
    }
}

TEST_F(RpUsbCore, a_restart_leaves_the_bus_and_forgets_what_the_last_driver_was_told)
{
    EXPECT_GE(g_buffers.left_ns, 1000000u) << "the host keeps the configuration of a device it never saw leave";
    EXPECT_EQ(g_bus.ints() | g_buffers.ints(), 0u);
    EXPECT_TRUE(g_buffers.on_bus);
}

TEST_F(RpUsbCore, a_host_enumerates_it)
{
    EXPECT_EQ(control_in(0x0100u, 64u), std::string(reinterpret_cast<char const*>(kos_usb_cdc_device_desc), 18u));
    g_buffers.host_setup(0x00u, KOS_USB_SET_ADDRESS, 21u, 0u);
    g_buffers.written.clear();
    pass();
    for (auto const& [at, value] : g_buffers.written)
    {
        EXPECT_NE(at, reg::ADDR_ENDP) << "live before its status stage";
    }
    std::string status;
    EXPECT_TRUE(g_buffers.host_in(0u, 1u, &status));
    pass();
    EXPECT_EQ(g_buffers.written.back(), (std::pair<uintptr_t, uint32_t>{0x00u, 21u}));
    EXPECT_EQ(control_in(0x0200u, 255u),
              std::string(reinterpret_cast<char const*>(kos_usb_cdc_config_desc), KOS_USB_CDC_CONFIG_DESC_LEN));
    control(0x00u, KOS_USB_SET_CONFIGURATION, 1u);
    EXPECT_EQ(drain(), "k") << "the configuration opens the stream";
}

TEST_F(RpUsbCore, a_request_it_does_not_know_stalls_both_ways)
{
    g_buffers.host_setup(0xC0u, 1u, 0u, 0u, 4u);
    g_buffers.written.clear();
    pass();
    EXPECT_EQ(g_buffers.written.back(), (std::pair<uintptr_t, uint32_t>{0x68u, 3u})) << "EP_STALL_ARM";
    EXPECT_EQ(g_buffers.word(0x80u), 0x800u);
    EXPECT_EQ(g_buffers.word(0x84u), 0x800u);
}

TEST_F(RpUsbCore, what_was_printed_arrives_in_order_whatever_its_length)
{
    control(0x00u, KOS_USB_SET_CONFIGURATION, 1u);
    (void)drain();
    for (size_t n : {1u, 31u, 32u, 33u, 64u, 200u})
    {
        SCOPED_TRACE(n);
        std::string s(n, '\0');
        for (size_t i = 0u; i < n; i++)
        {
            s[i] = static_cast<char>('a' + i % 26u);
        }
        print(s);
        EXPECT_EQ(drain(), s);
    }
}

TEST_F(RpUsbCore, what_the_host_sends_arrives_in_order)
{
    control(0x00u, KOS_USB_SET_CONFIGURATION, 1u);
    uint32_t pid = 0u;
    for (std::string const& s : {std::string("typed"), std::string(32u, 'x'), std::string("y")})
    {
        EXPECT_TRUE(g_buffers.host_out(pid, s));
        pass();
        EXPECT_EQ(received(), s);
        pid ^= 1u;
    }
}
