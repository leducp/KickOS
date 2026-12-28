// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys OTG core in device mode behind usb::Cdc, at high and at full speed, the CPU moving its
// FIFOs. A chip joins by:
//   - a regs/dw_otg.h in its REGDIR that defines, in kickos::dw_otg, the core's registers and bits and
//     the FIFO limits, for a core with a transmit FIFO per IN endpoint;
//   - a kos_periph_enable that clocks the core and its PHY and releases both from reset.
//
// "XMC" in this folder is the XMC4700/XMC4800 reference manual V1.3, "DS" the CV1800B/CV1801B preliminary
// datasheet: the two documents of the core.
//
//   1. The core owns the data toggle, so every `pid` of the class layer is ignored. The sequence restarts
//      at SET_D0_PID, and endpoint 0's at each SETUP.
//   2. The receive FIFO is one queue for every endpoint, and the end of a SETUP or of an OUT transfer is
//      raised by popping its entry (XMC 17.9.1.4). So a pass empties the queue first, into Packets.
//   3. A SETUP makes endpoint 0 NAK both ways until it is armed again (XMC 17.9.3.1): what it completed
//      before belongs to the transfer the SETUP ends.
//   4. The address is written ahead of the status stage that acknowledges it (XMC 17.8.4.3).

#ifndef KICKOS_SYSTEM_DRIVER_DW_OTG_DW_OTG_H
#define KICKOS_SYSTEM_DRIVER_DW_OTG_DW_OTG_H

#include <kickos/sys/usb_cdc_service.h>

#include <regs/dw_otg.h>

#include <stdint.h>

namespace kickos::usb::dw
{
    constexpr uint32_t EP_COUNT = KOS_USB_CDC_EP_DATA + 1u; // the ones the console uses
    constexpr uint32_t BULK_PACKET_MAX = KOS_USB_CDC_HS_BULK_MAX_PACKET;

    // The receive FIFO, in words (XMC 17.14.1.1): the SETUP reserve, the global OUT NAK entry, two of the
    // largest packets with their status, and the end of transfer of each OUT endpoint.
    constexpr uint32_t OUT_ENDPOINTS = 2u;
    constexpr uint32_t RX_WORDS = 10u + 1u + 2u * (BULK_PACKET_MAX / 4u + 1u) + OUT_ENDPOINTS;
    // Transmit FIFO n is IN endpoint n's, one packet deep; 16 words is the least a FIFO may have.
    constexpr uint32_t TX_WORDS[EP_COUNT] = {KOS_USB_CDC_EP0_MAX_PACKET / 4u, 16u, BULK_PACKET_MAX / 4u};
    constexpr uint32_t TX0_START = RX_WORDS;
    constexpr uint32_t TX1_START = TX0_START + TX_WORDS[0];
    constexpr uint32_t TX2_START = TX1_START + TX_WORDS[1];

    // The packets between the FIFOs and the class layer, one each way. IRQ thread only.
    struct Packets
    {
        alignas(4) uint8_t ep0_in[KOS_USB_CDC_EP0_MAX_PACKET];
        alignas(4) uint8_t ep0_out[KOS_USB_CDC_EP0_MAX_PACKET];
        alignas(4) uint8_t bulk_in[BULK_PACKET_MAX];
        alignas(4) uint8_t bulk_out[BULK_PACKET_MAX];
    };

    class Otg
    {
    public:
        // `window` is the place of the core's register window in the calling thread's spawn list, and
        // `regs` its address.
        Otg(uintptr_t regs, uint32_t window, Packets* packets, Shared* sh)
            : regs_(regs)
            , window_(window)
            , packets_(packets)
            , sh_(sh)
        {
        }

        // The UsbDev interface. bring_up sleeps through the core's change to device mode, and answers
        // kos_periph_enable's refusal, -KOS_EIO for a core that does not end its reset or a flush of its
        // FIFOs, or -KOS_ETIMEDOUT for one that stays a host.
        int bring_up();
        void attach();
        uint32_t take_events();
        uint32_t take_buff_status();
        void setup_read(struct kos_usb_setup* out);
        void bus_reset_recover();
        void set_address(uint8_t addr);
        void ep_open_all();
        void ep0_in(uint8_t const* p, uint32_t n, uint8_t pid);
        void ep0_out_arm(uint32_t n, uint8_t pid);
        uint32_t ep0_out_read(uint8_t* out, uint32_t max);
        void ep0_stall();
        void ep_in(uint8_t ep, uint8_t const* p, uint32_t n, uint8_t pid);
        void ep_out_arm(uint8_t ep, uint8_t pid);
        uint32_t ep_out_read(uint8_t ep, uint8_t* out, uint32_t max);
        void ep_stall(uint8_t addr, bool on);
        bool high_speed() const { return high_speed_; }

    private:
        uint32_t rd(uintptr_t reg) const;
        void wr(uintptr_t reg, uint32_t value);
        void set(uintptr_t reg, uint32_t bits);
        void clear(uintptr_t reg, uint32_t bits);
        bool settles(uintptr_t reg, uint32_t mask, uint32_t want);

        bool core_reset();
        bool device_mode();
        bool fifos_lay_out();
        bool fifo_flush(uint32_t what);

        uint32_t bulk_packet() const;
        uint8_t* in_buffer(uint32_t ep);
        uint8_t* out_buffer(uint32_t ep, uint32_t* size);
        void rx_pop();
        void rx_drain();
        void send(uint32_t ep, uint8_t const* p, uint32_t n);
        void fifo_fill(uint32_t ep, uint8_t const* p, uint32_t n);
        void held_feed(uint32_t ep);
        void held_drop(uint32_t ep);
        uint32_t received(uint32_t ep, uint8_t* out, uint32_t max);
        bool in_stop(uint32_t ep);
        bool out_stop(uint32_t ep);
        void in_event(uint32_t ep);
        void out_event(uint32_t ep);

        uintptr_t regs_;
        uint32_t window_;
        Packets* packets_;
        Shared* sh_;
        uint32_t setup_[2] = {0u, 0u};
        uint32_t held_[EP_COUNT] = {};     // bytes of an IN packet that wait for room in its FIFO
        uint32_t received_[EP_COUNT] = {}; // bytes of the OUT packet not read yet
        uint32_t pending_ = 0u;            // completions, as take_buff_status reports them
        bool setup_ready_ = false;
        bool data_in_ = false; // the control transfer's data stage is device to host
        bool high_speed_ = false;
        bool wedged_ = false; // an IN endpoint the core does not give back
    };
}

#endif
