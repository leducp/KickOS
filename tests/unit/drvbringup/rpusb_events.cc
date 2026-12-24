// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RP USB backend's suspend and resume report (system/driver/rp2xxx/rpusb/rp_usb_dev.h) over a
// model of the controller's suspend half: a bus edge that lands as the backend clears its
// interrupt is not lost, and the line goes quiet only once the last report matches the bus. Over a
// model of its bulk OUT buffer, under the class layer: the host's bytes, and no others, reach the
// receive ring.

#include "rp_usb_dev.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <string>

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

void kickos::driver::trap()
{
    abort();
}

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

        void host_setup(uint8_t type, uint8_t request, uint16_t value, uint16_t index)
        {
            struct kos_usb_setup const s = {type, request, value, index, 0u};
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
        usb::Shared sh;
        kickos::rpusb::RpUsb dev;
        bool told_suspended = false;

        Line()
        {
            g_bus = Bus{};
            g_buffers = Buffers{};
            dev.sh = &sh;
            dev.dpram = reg::DPRAM_BASE;
            dev.regs = reg::REGS_BASE;
        }

        // The level line: the IRQ thread takes passes while INTS holds a bit.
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
    if (at < reg::DPRAM_SIZE)
    {
        g_buffers.word_set(at, value);
        return;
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
    // The class layer over the backend, configured, with one packet received and read.
    class RpUsbBulkOut : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::console::shared_init<usb::Transport>(&sh_);
            g_bus = Bus{};
            g_buffers = Buffers{};
            ASSERT_EQ(cdc_.bring_up(), 0);
            g_buffers.host_setup(0x00u, KOS_USB_SET_CONFIGURATION, 1u, 0u);
            cdc_.service_irq();
            ASSERT_TRUE(g_buffers.host_out(0u, "a line typed earlier"));
            cdc_.service_irq();
            ASSERT_EQ(received(), "a line typed earlier");
        }

        // A packet, then a request, both found by one pass.
        void packet_then_request(uint8_t type, uint8_t request, uint16_t value, uint16_t index)
        {
            ASSERT_TRUE(g_buffers.host_out(1u, "de"));
            g_buffers.host_setup(type, request, value, index);
            cdc_.service_irq();
        }

        void expect_only_the_next_packet()
        {
            EXPECT_EQ(received(), "") << "bytes the host did not send";
            EXPECT_TRUE(g_buffers.host_out(0u, "fgh")) << "the device waits for the other data PID";
            cdc_.service_irq();
            EXPECT_EQ(received(), "fgh");
        }

        std::string received()
        {
            uint8_t bytes[256];
            uint32_t const n = kos_byte_ring_pop(&sh_.rx, bytes, sizeof(bytes));
            return std::string(reinterpret_cast<char const*>(bytes), n);
        }

        usb::Shared sh_;
        kickos::rpusb::RpUsb dev_ = {&sh_, reg::DPRAM_BASE, reg::REGS_BASE};
        usb::Cdc<kickos::rpusb::RpUsb> cdc_{dev_, &sh_};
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
