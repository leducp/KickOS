// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The controller the usbcon program is built over here: program.cc has its body and the host.

#ifndef KICKOS_TESTS_UNIT_USBCONPROGRAM_FAKE_USBCON_ENGINE_H
#define KICKOS_TESTS_UNIT_USBCONPROGRAM_FAKE_USBCON_ENGINE_H

#include <kickos/driver/usb_cdc_device.h>

#include <stdint.h>

namespace kickos::usbcon
{
    struct Fake
    {
        int32_t bring_up(struct kos_window const& window, struct kos_uart_stats* stats);
        void attach();
        uint32_t take_events();
        uint32_t take_buff_status();
        void setup_read(struct kos_usb_setup* out);
        void bus_reset_recover() {}
        void set_address(uint8_t) {}
        void ep_open_all() {}
        void ep0_in(uint8_t const*, uint32_t, uint8_t) {}
        void ep0_out_arm(uint32_t, uint8_t) {}
        uint32_t ep0_out_read(uint8_t*, uint32_t) { return 0u; }
        void ep0_stall() {}
        void ep_in(uint8_t ep, uint8_t const* p, uint32_t n, uint8_t pid);
        void ep_out_arm(uint8_t, uint8_t) {}
        uint32_t ep_out_read(uint8_t ep, uint8_t* out, uint32_t max);
        void ep_stall(uint8_t, bool) {}
    };

    constexpr char DEVICE[] = "/raw/usb1";
    using Controller = Fake;
    using Speed = usb::FullSpeed<Controller>;
    constexpr uint32_t RX_SIZE = 512u;
}

#endif
