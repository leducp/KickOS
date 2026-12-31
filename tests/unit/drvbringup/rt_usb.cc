// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The i.MX RT1062 USB controller's backend (system/driver/imxrt1062/rt_usb_dev.h) under the USB CDC class
// layer, over a model of the controller, of the memory it masters and of the host at its other end. The model
// is written from IMXRT1060RM Rev. 3, chapter 42: it reads the queue heads and descriptors by the addresses the
// driver gave it, and only at a prime, which a barrier must precede.

#include "rt_usb_dev.h"

#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

#include <map>
#include <memory>
#include <string>

namespace
{
    namespace reg = kickos::rtusb::reg;
    namespace usb = kickos::usb;
    using kickos::rtusb::Block;
    using kickos::rtusb::RtUsb;

    constexpr uintptr_t REGS = 0x402E0000u;
    constexpr uint16_t PLACE = 1u;
    struct kos_window const WINDOW = {reinterpret_cast<void*>(REGS), 0x200u, PLACE, KOS_WINDOW_DEVICE, 0u};
    // Where the controller reaches the block, nowhere the driver does.
    constexpr uint32_t AT_DEVICE = 0x20200800u;
    constexpr uint8_t LEFT = 0xA5u; // what a dead driver left in the block
    constexpr uint8_t DATA = KOS_USB_CDC_EP_DATA;

    // Longer than one packet.
    char const IDENTITY[] = "\n                   KickOS 0.0.0\n   board   planted\n";

    alignas(Block) unsigned char g_memory[sizeof(Block)];

    enum class Reply
    {
        ACK,
        NAK,
        STALL
    };

    struct In
    {
        Reply reply;
        std::string data;
    };

    struct Model
    {
        std::map<uintptr_t, uint32_t> regs;
        int enable = 0;
        int dma = 0;
        bool resets = true; // the controller ends its reset
        uint32_t reset_count = 0u;
        size_t touched_at_reset = 0u; // bytes that no longer held what the dead driver left
        bool dma_cleared_running = false;
        size_t dirty_at_list = 0u; // bytes not zero as the controller is given the list
        uint32_t primed = 0u;      // as ENDPTSTAT
        bool ordered = false;      // a barrier since the last write of the block
        unsigned char seen[sizeof(Block)];
        uint32_t token[reg::QH_COUNT] = {}; // what each primed direction transfers
        uint32_t buffer[reg::QH_COUNT] = {};
        uint32_t next[reg::QH_COUNT] = {};

        uint32_t& at(uintptr_t offset) { return regs[offset]; }

        void* reached(uint32_t address, size_t n)
        {
            EXPECT_GE(address, AT_DEVICE);
            EXPECT_LE(address + n, AT_DEVICE + sizeof(Block)) << "outside the device's memory";
            return g_memory + (address - AT_DEVICE);
        }

        uint32_t word(uint32_t address)
        {
            uint32_t v = 0u;
            memcpy(&v, reached(address, sizeof(v)), sizeof(v));
            return v;
        }

        void word_set(uint32_t address, uint32_t v)
        {
            memcpy(reached(address, sizeof(v)), &v, sizeof(v));
        }

        uint32_t head(uint32_t qi)
        {
            return at(reg::ENDPTLISTADDR) + qi * static_cast<uint32_t>(sizeof(reg::Dqh));
        }

        static uint32_t bit(uint32_t qi)
        {
            if ((qi & 1u) != 0u)
            {
                return 1u << (16u + qi / 2u);
            }
            return 1u << (qi / 2u);
        }

        void prime(uint32_t bits)
        {
            EXPECT_TRUE(ordered and memcmp(seen, g_memory, sizeof(seen)) == 0)
                << "primed with descriptor writes no barrier ordered";
            for (uint32_t qi = 0u; qi < reg::QH_COUNT; qi++)
            {
                if ((bits & bit(qi)) == 0u)
                {
                    continue;
                }
                EXPECT_EQ(primed & bit(qi), 0u) << "primed over a live transfer, queue head " << qi;
                next[qi] = word(head(qi) + 8u);
                EXPECT_EQ(next[qi] & 0x1Fu, 0u) << "a terminated or misaligned descriptor";
                EXPECT_EQ(word(next[qi]), 1u) << "one descriptor at a time";
                token[qi] = word(next[qi] + 4u);
                EXPECT_EQ(token[qi] & 0xFFu, 0x80u) << "active, and no error";
                buffer[qi] = word(next[qi] + 8u);
                primed |= bit(qi);
            }
        }

        void retire(uint32_t qi, uint32_t moved, uint32_t error = 0u)
        {
            uint32_t const left = ((token[qi] >> 16) & 0x7FFFu) - moved;
            word_set(next[qi] + 4u, (left << 16) | (1u << 15) | error);
            primed &= ~bit(qi);
            at(reg::ENDPTCOMPLETE) |= bit(qi);
            at(reg::USBSTS) |= 1u << 0;
        }

        bool line()
        {
            return (at(reg::USBSTS) & at(reg::USBINTR)) != 0u;
        }

        bool attached()
        {
            return (at(reg::USBCMD) & 1u) != 0u;
        }

        // The host.
        void setup(struct kos_usb_setup const& s)
        {
            memcpy(reached(head(0u) + 40u, sizeof(s)), &s, sizeof(s));
            at(reg::ENDPTSETUPSTAT) |= 1u;
            at(reg::USBSTS) |= 1u << 0;
            // Both stall bits of endpoint 0 fall at a SETUP.
            at(reg::endptctrl(0u)) &= ~((1u << 0) | (1u << 16));
            seen_again();
        }

        // The controller's own writes need no barrier of the driver's.
        void seen_again()
        {
            memcpy(seen, g_memory, sizeof(seen));
        }

        In in(uint32_t ep)
        {
            uint32_t const qi = 2u * ep + 1u;
            if ((at(reg::endptctrl(static_cast<uint8_t>(ep))) & (1u << 16)) != 0u)
            {
                return {Reply::STALL, ""};
            }
            if ((primed & bit(qi)) == 0u)
            {
                return {Reply::NAK, ""};
            }
            uint32_t const n = (token[qi] >> 16) & 0x7FFFu;
            EXPECT_LE(n, (word(head(qi)) >> 16) & 0x7FFu) << "more than one packet";
            std::string data(n, '\0');
            if (n != 0u)
            {
                memcpy(data.data(), reached(buffer[qi], n), n);
            }
            retire(qi, n);
            seen_again();
            return {Reply::ACK, data};
        }

        Reply out(uint32_t ep, std::string const& data, uint32_t error = 0u)
        {
            uint32_t const qi = 2u * ep;
            if ((at(reg::endptctrl(static_cast<uint8_t>(ep))) & 1u) != 0u)
            {
                return Reply::STALL;
            }
            if ((primed & bit(qi)) == 0u)
            {
                return Reply::NAK;
            }
            EXPECT_LE(data.size(), (token[qi] >> 16) & 0x7FFFu);
            if (not data.empty())
            {
                memcpy(reached(buffer[qi], data.size()), data.data(), data.size());
            }
            retire(qi, static_cast<uint32_t>(data.size()), error);
            seen_again();
            return Reply::ACK;
        }
    };
    std::unique_ptr<Model> g;

    size_t bytes_other_than(uint8_t value)
    {
        size_t n = 0u;
        for (unsigned char b : g_memory)
        {
            if (b != value)
            {
                n++;
            }
        }
        return n;
    }
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const at = addr - REGS;
    if (at == reg::ENDPTSTAT)
    {
        return g->primed;
    }
    return g->at(at);
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const at = addr - REGS;
    if (at == reg::USBCMD and (value & reg::USBCMD_RST) != 0u)
    {
        g->reset_count++;
        g->touched_at_reset = bytes_other_than(LEFT);
        // The controller's own last writes, landed by the time it is reset.
        memset(g_memory, LEFT, sizeof(g_memory));
        g->regs.clear();
        g->primed = 0u;
        if (not g->resets)
        {
            g->at(at) = value;
        }
        return;
    }
    if (at == reg::USBSTS or at == reg::ENDPTSETUPSTAT or at == reg::ENDPTCOMPLETE)
    {
        g->at(at) &= ~value;
        return;
    }
    if (at == reg::ENDPTPRIME)
    {
        g->prime(value);
        return;
    }
    if (at == reg::ENDPTFLUSH)
    {
        g->primed &= ~value;
        return;
    }
    if (at == reg::ENDPTLISTADDR)
    {
        EXPECT_EQ(value, AT_DEVICE);
        g->dirty_at_list = bytes_other_than(0u);
    }
    g->at(at) = value;
}

void dma_order()
{
    g->ordered = true;
    g->seen_again();
}

extern "C"
{
    int kos_periph_enable(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        return g->enable;
    }

    int kos_dma_get(uint32_t window, size_t size, struct kos_dma_block* out)
    {
        EXPECT_EQ(window, PLACE);
        EXPECT_EQ(size, sizeof(Block));
        g->dma_cleared_running = g->reset_count == 0u or g->attached();
        if (g->dma != 0)
        {
            return g->dma;
        }
        memset(g_memory, 0, sizeof(g_memory));
        *out = {g_memory, sizeof(g_memory), AT_DEVICE};
        return 0;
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
    class RtUsbCore : public ::testing::Test
    {
      protected:
        RtUsbCore()
        {
            g = std::make_unique<Model>();
            // A driver that died, its device still attached.
            memset(g_memory, LEFT, sizeof(g_memory));
            g->at(reg::USBCMD) = 0x00080000u | reg::USBCMD_RS;
            kos_byte_ring_init(&tx_, tx_bytes_, sizeof(tx_bytes_));
            kos_byte_ring_init(&rx_, rx_bytes_, sizeof(rx_bytes_));
        }

        uint32_t pass()
        {
            return cdc_.pass(kos_byte_ring_used(&tx_));
        }

        void serve()
        {
            for (int i = 0; i < 16 and g->line(); i++)
            {
                (void)pass();
            }
            EXPECT_FALSE(g->line()) << "the line stays up";
        }

        std::string control_in(uint8_t type, uint8_t code, uint16_t value, uint16_t length)
        {
            g->setup({type, code, value, 0u, length});
            serve();
            std::string data;
            while (data.size() < length)
            {
                In const got = g->in(0u);
                EXPECT_EQ(got.reply, Reply::ACK);
                if (got.reply != Reply::ACK)
                {
                    return data;
                }
                serve();
                data += got.data;
                if (got.data.size() < KOS_USB_CDC_EP0_MAX_PACKET)
                {
                    break;
                }
            }
            EXPECT_EQ(g->out(0u, ""), Reply::ACK) << "the status stage";
            serve();
            return data;
        }

        Reply control_out(uint8_t type, uint8_t code, uint16_t value, uint16_t index = 0u, std::string const& data = "")
        {
            g->setup({type, code, value, index, static_cast<uint16_t>(data.size())});
            serve();
            if (not data.empty())
            {
                EXPECT_EQ(g->out(0u, data), Reply::ACK);
                serve();
            }
            In const status = g->in(0u);
            EXPECT_EQ(status.data, "");
            serve();
            return status.reply;
        }

        void start()
        {
            ASSERT_EQ(cdc_.bring_up(WINDOW, true), 0);
            g->at(reg::USBSTS) |= reg::USBSTS_URI;
            serve();
        }

        void configured()
        {
            ASSERT_NO_FATAL_FAILURE(start());
            ASSERT_EQ(control_out(0x00u, KOS_USB_SET_CONFIGURATION, 1u), Reply::ACK);
            (void)drain();
        }

        // What the host reads until the device has nothing left.
        std::string drain()
        {
            std::string all;
            (void)pass();
            while (true)
            {
                In const got = g->in(DATA);
                if (got.reply != Reply::ACK)
                {
                    break;
                }
                packets_.push_back(got.data.size());
                all += got.data;
                serve();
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
            uint8_t bytes[512];
            uint32_t const n = kos_byte_ring_pop(&rx_, bytes, sizeof(bytes));
            return std::string(reinterpret_cast<char const*>(bytes), n);
        }

        uint8_t tx_bytes_[1024];
        uint8_t rx_bytes_[512];
        struct kos_byte_ring tx_;
        struct kos_byte_ring rx_;
        struct kos_uart_stats stats_ = {};
        RtUsb dev_;
        usb::Cdc<RtUsb> cdc_{dev_, &tx_, &rx_, &stats_};
        std::vector<size_t> packets_;
    };
}

// ---------------------------------------------------------------------------------
// The bring-up.

TEST_F(RtUsbCore, a_restart_takes_the_memory_only_once_the_controller_is_reset)
{
    ASSERT_EQ(cdc_.bring_up(WINDOW, true), 0);
    EXPECT_EQ(g->reset_count, 1u);
    EXPECT_EQ(g->touched_at_reset, 0u) << "bytes written under a running controller";
    EXPECT_FALSE(g->dma_cleared_running);
    EXPECT_EQ(g->dirty_at_list, 0u) << "bytes the last driver left in the list";
}

TEST_F(RtUsbCore, a_controller_that_does_not_end_its_reset_is_given_no_memory)
{
    g->resets = false;
    EXPECT_EQ(cdc_.bring_up(WINDOW, true), -KOS_EIO);
    EXPECT_EQ(g->at(reg::ENDPTLISTADDR), 0u);
    EXPECT_FALSE(g->attached());
}

TEST_F(RtUsbCore, a_refusal_comes_back_as_it_is)
{
    g->enable = -KOS_ENOTSUP;
    EXPECT_EQ(cdc_.bring_up(WINDOW, true), -KOS_ENOTSUP);
    EXPECT_EQ(g->reset_count, 0u) << "a register written behind a closed gate";
    g->enable = 0;
    g->dma = -KOS_ENOENT;
    EXPECT_EQ(cdc_.bring_up(WINDOW, true), -KOS_ENOENT);
    EXPECT_FALSE(g->attached());
}

// Written out: a driver header that has a bit wrong fails here.
TEST_F(RtUsbCore, a_bring_up_leaves_a_full_speed_device_attached_with_its_interrupts_on)
{
    ASSERT_EQ(cdc_.bring_up(WINDOW, true), 0);
    EXPECT_EQ(g->at(0x1A8u) & 0x1Fu, 0x0Au) << "USBMODE: a device, little endian, setup lockout off";
    EXPECT_NE(g->at(0x184u) & (1u << 24), 0u) << "PORTSC1.PFSC";
    EXPECT_NE(g->at(0x1A4u) & (1u << 3), 0u) << "OTGSC.OT";
    EXPECT_EQ(g->at(0x148u), 0x157u) << "USBINTR: every one of the driver's, and no start of frame";
    EXPECT_EQ(g->at(0x140u) & 1u, 1u) << "USBCMD.RS";
    EXPECT_EQ(g->at(0x1C4u), 0x00CC000Cu) << "ENDPTCTRL1: interrupt IN";
    EXPECT_EQ(g->at(0x1C8u), 0x00C800C8u) << "ENDPTCTRL2: bulk both ways";
}

// ---------------------------------------------------------------------------------
// Enumeration.

TEST_F(RtUsbCore, a_host_enumerates_it)
{
    start();
    std::string const device = control_in(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0100u, 64u);
    EXPECT_EQ(device, std::string(reinterpret_cast<char const*>(kos_usb_cdc_device_desc), 18u));
    EXPECT_EQ(control_out(0x00u, KOS_USB_SET_ADDRESS, 21u), Reply::ACK);
    EXPECT_EQ(g->at(0x154u), 21u << 25) << "DEVICEADDR.USBADR";
    std::string const config = control_in(0x80u, KOS_USB_GET_DESCRIPTOR, 0x0200u, 255u);
    EXPECT_EQ(config, std::string(reinterpret_cast<char const*>(kos_usb_cdc_config_desc), KOS_USB_CDC_CONFIG_DESC_LEN));
    EXPECT_EQ(control_out(0x00u, KOS_USB_SET_CONFIGURATION, 1u), Reply::ACK);
    EXPECT_EQ(drain(), IDENTITY) << "the configuration opens the stream";
}

TEST_F(RtUsbCore, the_address_is_not_live_before_its_status_stage)
{
    start();
    g->setup({0x00u, KOS_USB_SET_ADDRESS, 21u, 0u, 0u});
    serve();
    EXPECT_EQ(g->at(0x154u), 0u);
    EXPECT_EQ(g->in(0u).reply, Reply::ACK);
    serve();
    EXPECT_EQ(g->at(0x154u), 21u << 25);
}

TEST_F(RtUsbCore, a_line_coding_the_host_sets_is_the_one_it_reads_back)
{
    configured();
    std::string const coding("\x00\xC2\x01\x00\x02\x01\x07", 7u);
    EXPECT_EQ(control_out(0x21u, KOS_CDC_SET_LINE_CODING, 0u, 0u, coding), Reply::ACK);
    EXPECT_EQ(control_in(0xA1u, KOS_CDC_GET_LINE_CODING, 0u, 7u), coding);
}

TEST_F(RtUsbCore, a_request_the_device_does_not_know_stalls_and_the_next_one_works)
{
    configured();
    g->setup({0xC0u, 0x01u, 0u, 0u, 4u});
    serve();
    EXPECT_EQ(g->in(0u).reply, Reply::STALL);
    EXPECT_EQ(control_in(0x80u, KOS_USB_GET_CONFIGURATION, 0u, 1u), std::string("\x01", 1u));
}

TEST_F(RtUsbCore, a_setup_in_the_middle_of_a_data_stage_drops_the_rest_of_it)
{
    configured();
    g->setup({0x80u, KOS_USB_GET_DESCRIPTOR, 0x0200u, 0u, 67u});
    serve();
    EXPECT_EQ(g->in(0u).data.size(), 64u);
    // The last packet is primed by the pass the next SETUP finds.
    serve();
    EXPECT_EQ(control_in(0x80u, KOS_USB_GET_CONFIGURATION, 0u, 1u), std::string("\x01", 1u));
}

// ---------------------------------------------------------------------------------
// The console's bytes.

TEST_F(RtUsbCore, what_was_printed_arrives_in_order_whatever_its_length)
{
    configured();
    for (size_t n : {1u, 31u, 32u, 33u, 64u, 200u})
    {
        SCOPED_TRACE(n);
        std::string s(n, '\0');
        for (size_t i = 0u; i < n; i++)
        {
            s[i] = static_cast<char>('a' + i % 26u);
        }
        packets_.clear();
        print(s);
        EXPECT_EQ(drain(), s);
        EXPECT_LT(packets_.back(), static_cast<size_t>(KOS_USB_CDC_BULK_MAX_PACKET)) << "a transfer left open";
    }
}

TEST_F(RtUsbCore, what_the_host_sends_arrives_in_order)
{
    configured();
    for (std::string const& s : {std::string("typed"), std::string(32u, 'x'), std::string(""), std::string("y")})
    {
        EXPECT_EQ(g->out(DATA, s), Reply::ACK);
        serve();
        EXPECT_EQ(received(), s);
    }
}

TEST_F(RtUsbCore, a_transfer_in_error_adds_no_byte_and_is_counted)
{
    configured();
    EXPECT_EQ(g->out(DATA, "bad", reg::DTD_XACT_ERR), Reply::ACK);
    serve();
    EXPECT_EQ(received(), "");
    EXPECT_EQ(kos_counter_load(&stats_.rx_framing), 1u);
    EXPECT_EQ(g->out(DATA, "good"), Reply::ACK);
    serve();
    EXPECT_EQ(received(), "good");
}

TEST_F(RtUsbCore, a_halted_endpoint_stalls_and_restarts_its_toggle)
{
    configured();
    EXPECT_EQ(control_out(0x02u, KOS_USB_SET_FEATURE, 0u, 0x82u), Reply::ACK);
    EXPECT_EQ(g->in(DATA).reply, Reply::STALL);
    EXPECT_EQ(control_out(0x02u, KOS_USB_CLEAR_FEATURE, 0u, 0x82u), Reply::ACK);
    EXPECT_NE(g->at(0x1C8u) & (1u << 22), 0u) << "ENDPTCTRL2.TXR";
    print("again");
    EXPECT_EQ(drain(), "again");
}

TEST_F(RtUsbCore, a_configuration_set_with_packets_both_ways_drops_them_and_works)
{
    configured();
    print("lost");
    (void)pass();
    EXPECT_EQ(g->out(DATA, "lost too"), Reply::ACK);
    EXPECT_EQ(control_out(0x00u, KOS_USB_SET_CONFIGURATION, 1u), Reply::ACK);
    (void)received();
    EXPECT_EQ(drain(), IDENTITY);
    EXPECT_EQ(kos_counter_load(&stats_.tx_dropped), 4u);
    EXPECT_EQ(g->out(DATA, "typed"), Reply::ACK);
    serve();
    EXPECT_EQ(received(), "typed");
}

// ---------------------------------------------------------------------------------
// The bus.

TEST_F(RtUsbCore, nothing_leaves_the_ring_while_the_bus_is_suspended)
{
    configured();
    g->at(reg::PORTSC1) |= 1u << 7;
    g->at(reg::USBSTS) |= reg::USBSTS_SLI;
    serve();
    print("asleep");
    (void)pass();
    EXPECT_EQ(g->in(DATA).reply, Reply::NAK);
    g->at(reg::PORTSC1) &= ~(1u << 7);
    g->at(reg::USBSTS) |= reg::USBSTS_PCI;
    serve();
    EXPECT_EQ(drain(), "asleep");
}

TEST_F(RtUsbCore, a_system_error_takes_the_device_off_the_bus)
{
    configured();
    g->at(reg::USBSTS) |= reg::USBSTS_SEI;
    EXPECT_EQ(pass(), static_cast<uint32_t>(usb::KOS_USB_EV_FATAL));
    EXPECT_FALSE(g->attached());
}
