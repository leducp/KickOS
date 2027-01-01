// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The USB console, a program: usbcon <the USB device controller> <the path it serves>. The board is a serial
// port of the host its cable goes to, whose bytes it serves as <kickos/sys/uart.h>, beside the raw sends
// every standard output is. It ends, with the errno as its status, where it cannot start.
//
// The host may be absent, or never read, so no write waits: each takes what the queue has room for.

#include "usbcon_engine.h"

#include "../console_service.h"

#include <kickos/driver/line_arm.h>
#include <kickos/driver/usb_cdc_device.h>

#include <new>

#include <stdint.h>
#include <string.h>

namespace
{
    namespace usb = kickos::usb;
    namespace engine = kickos::usbcon;
    using kickos::console::end;

    // A boot's output waits here until a host reads it.
    constexpr uint32_t TX_SIZE = 1024u;

    // No write waits: the one mode there is is KOS_UART_F_NONBLOCK.
    class UsbConsole final : public kickos::console::Service
    {
        struct kos_event event() const override
        {
            return event_;
        }

        // One look at the controller, which also sends: no interrupt says that it could take a packet.
        void push() override
        {
            uint32_t const received = kos_counter_load(&stats_.rx_bytes);
            uint32_t const events = cdc_.pass(sendable());
            if ((events & usb::KOS_USB_EV_FATAL) != 0u)
            {
                end(-KOS_EIO);
            }
            if (kos_counter_load(&stats_.rx_bytes) != received)
            {
                tell(KOS_RIGHT_READ);
            }
            raised_ = events != 0u;
        }

        void interrupt() override
        {
            kos_counter_increment(&stats_.irq_wakes, 1u);
            send_queued();
            if (not raised_)
            {
                kos_counter_increment(&stats_.irq_spurious, 1u);
            }
        }

        int32_t flushed() override
        {
            if (not cdc_.all_acknowledged())
            {
                return -KOS_EAGAIN;
            }
            return 0;
        }

        uint32_t lost() const override
        {
            return cdc_.lost();
        }

    public:
        explicit UsbConsole(char const* device)
            : Service(tx_bytes_, TX_SIZE, rx_bytes_, engine::RX_SIZE, KOS_UART_F_NONBLOCK)
        {
            if (strcmp(device, engine::DEVICE) != 0)
            {
                end(-KOS_ENOENT);
            }
            struct kos_window window;
            if (kos_find_device(device, &window) != 0)
            {
                end(-KOS_EACCES);
            }
            // Arming drops what an edge line raised before, so it comes ahead of the bring-up.
            int32_t const armed = kickos::driver::lines_arm(device, {}, &event_);
            if (armed != 0)
            {
                end(armed);
            }
            if (event_.bits == 0u)
            {
                end(-KOS_EACCES);
            }
            // A USB error of any controller counts as framing. A packet has no parity and no noise flag.
            kos_uart_stats_measure(&stats_, KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED | KOS_UART_STAT_RX_BYTES
                                                 | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING
                                                 | KOS_UART_STAT_IRQ_WAKES | KOS_UART_STAT_IRQ_SPURIOUS);
            int32_t const up = cdc_.bring_up(window, console_);
            if (up != 0)
            {
                end(up);
            }
        }

    private:
        engine::Controller controller_;
        usb::Cdc<engine::Controller, engine::Speed> cdc_{controller_, &tx_, &rx_, &stats_};
        struct kos_event event_ = {};
        bool raised_ = false; // by the controller, as the last look found it
        unsigned char tx_bytes_[TX_SIZE];
        unsigned char rx_bytes_[engine::RX_SIZE];
    };

    // Not on main's stack: the link then counts its queues, and a composition's `stack` need not.
    alignas(UsbConsole) unsigned char g_room[sizeof(UsbConsole)];
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        end(-KOS_EINVAL);
    }
    UsbConsole* const service = new (g_room) UsbConsole(argv[1]);
    service->run(argv[2]);
}
