// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A USB CDC-ACM device over a chip's controller: the whole USB protocol between that controller and two byte
// rings. The usbcon program (system/service/usbcon) runs it.
//
// The UsbDev class supplies the implicit interface:
//     int32_t  bring_up(struct kos_window const& window, struct kos_uart_stats* stats);
//                                             // 0, or negative: nothing else may be called
//     void     attach();                      // present the device to the bus, LAST
//     uint32_t take_events();                 // KOS_USB_EV_* ; clears what it reports
//     uint32_t take_buff_status();            // bit 2n = EPn IN, 2n+1 = EPn OUT
//     void     setup_read(struct kos_usb_setup* out);
//     void     bus_reset_recover();
//     void     set_address(uint8_t addr);
//     void     ep_open_all();
//     void     ep0_in(uint8_t const* p, uint32_t n, uint8_t pid);
//     void     ep0_out_arm(uint32_t n, uint8_t pid);
//     uint32_t ep0_out_read(uint8_t* out, uint32_t max);
//     void     ep0_stall();
//     void     ep_in(uint8_t ep, uint8_t const* p, uint32_t n, uint8_t pid);
//     void     ep_out_arm(uint8_t ep, uint8_t pid);
//     uint32_t ep_out_read(uint8_t ep, uint8_t* out, uint32_t max);
//     void     ep_stall(uint8_t ep, bool on);
//     bool     high_speed() const;            // the bus's speed; a DualSpeed device alone
//
// Bulk IN runs only while a configuration is selected and the bus is not suspended. An unplug reads as
// the suspend or the bus reset that a bus with no host decays into, and the replug's bus reset
// drops the configuration.
//
// On the console each configuration opens the host's stream with the banner's identity rows
// (<kickos/sys/banner_identity.h>), ahead of anything the ring holds: the kernel's own
// banner never reaches this console. A resume continues the stream without them.
//
// Output flows from each configuration: what reaches a host before its opener sets the
// terminal is read in the terminal's default mode.
//
// Bulk IN completion sends the next packet. If the host stops reading without
// a bus reset, the packet in flight never completes and the ring can remain full.

#ifndef KICKOS_DRIVER_USB_CDC_DEVICE_H
#define KICKOS_DRIVER_USB_CDC_DEVICE_H

#include <kickos/sys.h>

#include <kickos/sys/banner_identity.h>
#include <kickos/sys/byte_ring.h>
#include <kickos/sys/uart.h>
#include <kickos/sys/usb_cdc.h>

#include <stdint.h>
#include <stddef.h>

namespace kickos::usb
{

// Controller events the class layer reacts to. A backend reports only what it saw and
// clears the source before returning.
//
// SUSPEND and RESUME are a STATE, not an edge: when the bus's suspend state changed since the
// last take, the backend reports exactly one of them, the state it reads now. Two edges that
// coalesce into one take would otherwise lose their order.
enum kos_usb_event
{
    KOS_USB_EV_BUS_RESET = 1u << 0,
    KOS_USB_EV_SETUP = 1u << 1,
    KOS_USB_EV_BUFFER = 1u << 2,
    KOS_USB_EV_SUSPEND = 1u << 3,
    KOS_USB_EV_RESUME = 1u << 4,
    // The controller cannot go on and needs the reset a bring-up gives it.
    KOS_USB_EV_FATAL = 1u << 5
};

// What the class declares to the host, and the packet its bulk endpoints then move: one full-speed
// configuration, or the one of the speed the bus came up at.
template <typename UsbDev>
struct FullSpeed
{
    static constexpr uint32_t BULK_PACKET_MAX = KOS_USB_CDC_BULK_MAX_PACKET;
    static uint32_t bulk_packet(UsbDev const&) { return BULK_PACKET_MAX; }
    static uint32_t descriptor(UsbDev const&, uint16_t wValue, uint8_t const** out)
    {
        return kos_usb_cdc_descriptor(wValue, out);
    }
};

template <typename UsbDev>
struct DualSpeed
{
    static constexpr uint32_t BULK_PACKET_MAX = KOS_USB_CDC_HS_BULK_MAX_PACKET;
    static uint32_t bulk_packet(UsbDev const& dev)
    {
        if (dev.high_speed())
        {
            return KOS_USB_CDC_HS_BULK_MAX_PACKET;
        }
        return KOS_USB_CDC_FS_BULK_MAX_PACKET;
    }
    static uint32_t descriptor(UsbDev const& dev, uint16_t wValue, uint8_t const** out)
    {
        return kos_usb_cdc_dual_speed_descriptor(wValue, dev.high_speed(), out);
    }
};

// ---------------------------------------------------------------------------------
// The class layer. `stats` counts what it and the controller see.
template <typename UsbDev, typename Speed = FullSpeed<UsbDev>>
class Cdc
{
public:
    Cdc(UsbDev& dev, struct kos_byte_ring* tx, struct kos_byte_ring* rx, struct kos_uart_stats* stats)
        : dev_(dev)
        , tx_(tx)
        , rx_(rx)
        , stats_(stats)
    {
    }

    // 0, or the backend's negative code. A refusal must NOT fall through to ep_open_all:
    // the window may still be unreachable, and its first read is what faults. `rows` is whether the
    // stream opens with the banner's identity rows.
    int32_t bring_up(struct kos_window const& window, bool rows)
    {
        int32_t const rc = dev_.bring_up(window, stats_);
        if (rc != 0)
        {
            return rc;
        }
        id_len_ = 0;
        if (rows)
        {
            id_len_ = static_cast<uint32_t>(banner_identity(id_, sizeof(id_)));
        }
        reset_state();
        dev_.ep_open_all();
        // The bus pull-up goes on LAST. A host that sees the device before EP0 can
        // answer starts enumerating into a controller that is not armed.
        dev_.attach();
        return 0;
    }

    // One pass over what the controller raised, whether or not it raised anything, then the next
    // packet, with at most `may_leave` bytes of the TX ring. Returns the events it found: after
    // KOS_USB_EV_FATAL the controller is off the bus, and nothing else may be called.
    uint32_t pass(uint32_t may_leave)
    {
        uint32_t const ev = dev_.take_events();
        if ((ev & KOS_USB_EV_FATAL) != 0u)
        {
            return ev;
        }
        if ((ev & KOS_USB_EV_BUS_RESET) != 0u)
        {
            on_bus_reset();
        }
        if ((ev & (KOS_USB_EV_SETUP | KOS_USB_EV_BUFFER)) != 0u)
        {
            suspended_ = false; // a transaction proves the bus awake
        }
        if ((ev & KOS_USB_EV_SETUP) != 0u)
        {
            on_setup();
        }
        if ((ev & KOS_USB_EV_BUFFER) != 0u)
        {
            on_buffers(dev_.take_buff_status());
        }
        // Last: the state the backend read when it took the events.
        if ((ev & KOS_USB_EV_SUSPEND) != 0u)
        {
            suspended_ = true;
        }
        if ((ev & KOS_USB_EV_RESUME) != 0u)
        {
            suspended_ = false;
        }
        pump_tx(may_leave);
        return ev;
    }

    // Whether the host acknowledged every packet it was sent, the zero-length one that closes a transfer
    // of full packets included: until that one its read stays open.
    bool all_acknowledged() const { return tx_inflight_ == 0u and not tx_open_; }

    // Bytes of the TX ring given to the controller and never acknowledged: a bus reset, a configuration
    // or a cleared halt took their packet away. They count as acknowledged above.
    uint32_t lost() const { return lost_; }

private:
    enum ep0_state
    {
        EP0_IDLE = 0,
        EP0_IN_DATA = 1,   // a device-to-host data stage is running
        EP0_IN_STATUS = 2, // the zero-length IN that acknowledges a no-data request
        EP0_OUT_DATA = 3   // a host-to-device data stage is running
    };

    // The one piece of controller encoding the class layer relies on: BUFF_STATUS bit 2n
    // is EPn IN, bit 2n+1 is EPn OUT. A backend whose hardware differs must translate.
    static uint32_t bit_in(uint8_t ep) { return 1u << (2u * ep); }
    static uint32_t bit_out(uint8_t ep) { return 1u << (2u * ep + 1u); }

    void reset_state()
    {
        ep0_ = EP0_IDLE;
        ep0_src_ = nullptr;
        ep0_left_ = 0;
        ep0_zlp_ = false;
        ep0_pid_ = 1;
        ep0_out_req_ = 0;
        pending_addr_ = 0;
        addr_pending_ = false;
        config_ = 0;
        suspended_ = false;
        bulk_in_pid_ = 0;
        bulk_out_pid_ = 0;
        zlp_inflight_ = false;
        id_left_ = 0;
        id_inflight_ = false;
        tx_inflight_ = 0;
        tx_open_ = false;
    }

    // Abandon a bulk IN buffer the controller still holds. Those bytes already left the
    // ring, so the loss must be counted here or it is invisible.
    void drop_in_flight()
    {
        // Identity bytes were never the ring's, so they are not counted.
        if (not id_inflight_)
        {
            kos_counter_increment(&stats_->tx_dropped, tx_inflight_);
            lost_ += tx_inflight_;
        }
        id_inflight_ = false;
        tx_inflight_ = 0;
        zlp_inflight_ = false;
        tx_open_ = false;
    }

    void on_bus_reset()
    {
        drop_in_flight(); // the re-open below discards whatever the controller holds
        dev_.bus_reset_recover();
        reset_state();
        dev_.ep_open_all();
    }

    void on_setup()
    {
        struct kos_usb_setup s;
        dev_.setup_read(&s);
        // Chapter 9: the DATA stage that follows a SETUP is always DATA1, whatever the
        // previous transfer left behind.
        ep0_pid_ = 1;
        ep0_ = EP0_IDLE;
        ep0_left_ = 0;
        ep0_zlp_ = false;
        uint8_t const type = static_cast<uint8_t>(s.bmRequestType & KOS_USB_REQ_TYPE_MASK);
        if (type == KOS_USB_REQ_TYPE_STANDARD)
        {
            std_request(s);
            return;
        }
        if (type == KOS_USB_REQ_TYPE_CLASS)
        {
            class_request(s);
            return;
        }
        dev_.ep0_stall();
    }

    void std_request(struct kos_usb_setup const& s)
    {
        switch (s.bRequest)
        {
        case KOS_USB_SET_ADDRESS:
        {
            // The address must not be live before the status stage completes, so it is
            // staged here and written when the zero-length IN comes back. SET_ADDRESS(0) is
            // legal (it returns the device to the default state), so the flag cannot be a
            // zero sentinel on the value.
            pending_addr_ = static_cast<uint8_t>(s.wValue & 0x7Fu);
            addr_pending_ = true;
            ep0_ack();
            return;
        }
        case KOS_USB_SET_CONFIGURATION:
        {
            config_ = static_cast<uint8_t>(s.wValue & 0xFFu);
            bulk_in_pid_ = 0;
            bulk_out_pid_ = 0;
            drop_in_flight();
            dev_.ep_open_all();
            if (config_ != 0u)
            {
                // An unarmed endpoint NAKs forever, so the first OUT buffer is armed here
                // rather than on an interrupt.
                dev_.ep_out_arm(KOS_USB_CDC_EP_DATA, bulk_out_pid_);
                id_left_ = id_len_;
            }
            ep0_ack();
            return;
        }
        case KOS_USB_GET_DESCRIPTOR:
        {
            uint8_t const* p = nullptr;
            uint32_t const n = Speed::descriptor(dev_, s.wValue, &p);
            if (n == 0u)
            {
                dev_.ep0_stall(); // a short answer reads as a malformed device
                return;
            }
            ep0_send(p, n, s.wLength);
            return;
        }
        case KOS_USB_GET_CONFIGURATION:
        {
            ep0_send(&config_, 1u, s.wLength);
            return;
        }
        case KOS_USB_GET_STATUS:
        {
            uint8_t const recip = static_cast<uint8_t>(s.bmRequestType & KOS_USB_REQ_RECIP_MASK);
            scratch_[0] = 0;
            scratch_[1] = 0;
            if (recip == KOS_USB_REQ_RECIP_ENDPOINT)
            {
                if (halted_ep(static_cast<uint8_t>(s.wIndex & 0xFFu)))
                {
                    scratch_[0] = 1;
                }
            }
            ep0_send(scratch_, 2u, s.wLength);
            return;
        }
        case KOS_USB_CLEAR_FEATURE:
        {
            feature(s, false);
            return;
        }
        case KOS_USB_SET_FEATURE:
        {
            feature(s, true);
            return;
        }
        case KOS_USB_SET_INTERFACE:
        {
            ep0_ack();
            return;
        }
        case KOS_USB_GET_INTERFACE:
        {
            scratch_[0] = 0;
            ep0_send(scratch_, 1u, s.wLength);
            return;
        }
        default:
        {
            dev_.ep0_stall();
            return;
        }
        }
    }

    void feature(struct kos_usb_setup const& s, bool on)
    {
        uint8_t const recip = static_cast<uint8_t>(s.bmRequestType & KOS_USB_REQ_RECIP_MASK);
        if (recip != KOS_USB_REQ_RECIP_ENDPOINT
            or s.wValue != KOS_USB_FEATURE_ENDPOINT_HALT)
        {
            // DEVICE_REMOTE_WAKEUP is accepted and ignored: this device never signals a
            // remote wakeup.
            ep0_ack();
            return;
        }
        uint8_t const addr = static_cast<uint8_t>(s.wIndex & 0xFFu);
        uint8_t const num = static_cast<uint8_t>(addr & 0x0Fu);
        // The backends index their endpoint registers with the host's number unchecked.
        if (addr != (0x80u | KOS_USB_CDC_EP_NOTIFY) and addr != KOS_USB_CDC_EP_DATA
            and addr != (0x80u | KOS_USB_CDC_EP_DATA))
        {
            dev_.ep0_stall();
            return;
        }
        dev_.ep_stall(addr, on);
        if (num == KOS_USB_CDC_EP_DATA and not on)
        {
            // Clearing a halt resets the endpoint's data toggle to DATA0 (chapter 9), and
            // the RP block's PID is software-owned, so nothing else does it.
            if ((addr & 0x80u) != 0u)
            {
                bulk_in_pid_ = 0;
                drop_in_flight();
            }
            else
            {
                bulk_out_pid_ = 0;
                dev_.ep_out_arm(KOS_USB_CDC_EP_DATA, bulk_out_pid_);
            }
        }
        ep0_ack();
    }

    // Always false: no halt state is tracked.
    bool halted_ep(uint8_t) const
    {
        return false;
    }

    void class_request(struct kos_usb_setup const& s)
    {
        switch (s.bRequest)
        {
        case KOS_CDC_SET_LINE_CODING:
        {
            if (s.wLength != KOS_CDC_LINE_CODING_LEN)
            {
                dev_.ep0_stall();
                return;
            }
            ep0_out_req_ = KOS_CDC_SET_LINE_CODING;
            ep0_ = EP0_OUT_DATA;
            dev_.ep0_out_arm(s.wLength, ep0_pid_);
            return;
        }
        case KOS_CDC_GET_LINE_CODING:
        {
            kos_cdc_line_coding_pack(scratch_, &line_coding_);
            ep0_send(scratch_, KOS_CDC_LINE_CODING_LEN, s.wLength);
            return;
        }
        case KOS_CDC_SET_CONTROL_LINE_STATE:
        case KOS_CDC_SEND_BREAK:
        {
            ep0_ack();
            return;
        }
        default:
        {
            dev_.ep0_stall();
            return;
        }
        }
    }

    // Device-to-host data stage. `want` is the host's wLength: a device may answer with
    // less, but then it must terminate with a short or zero-length packet.
    void ep0_send(uint8_t const* p, uint32_t n, uint16_t want)
    {
        if (want == 0u)
        {
            // Chapter 9: a request with wLength 0 has NO data stage whatever its
            // direction bit says, and its status stage is an IN. Falling through would
            // send a zero-length IN and then arm a status OUT the host never sends.
            ep0_ack();
            return;
        }
        if (n > want)
        {
            n = want;
        }
        ep0_src_ = p;
        ep0_left_ = n;
        ep0_zlp_ = false;
        if (n < want and n != 0u and (n % KOS_USB_CDC_EP0_MAX_PACKET) == 0u)
        {
            ep0_zlp_ = true;
        }
        ep0_ = EP0_IN_DATA;
        ep0_pump_in();
    }

    // Zero-length IN: the status stage of a request with no data stage.
    void ep0_ack()
    {
        ep0_ = EP0_IN_STATUS;
        ep0_src_ = nullptr;
        ep0_left_ = 0;
        ep0_zlp_ = false;
        dev_.ep0_in(nullptr, 0u, ep0_pid_);
        ep0_pid_ = 1;
    }

    void ep0_pump_in()
    {
        uint32_t n = ep0_left_;
        if (n > KOS_USB_CDC_EP0_MAX_PACKET)
        {
            n = KOS_USB_CDC_EP0_MAX_PACKET;
        }
        dev_.ep0_in(ep0_src_, n, ep0_pid_);
        ep0_pid_ = static_cast<uint8_t>(ep0_pid_ ^ 1u);
        ep0_src_ += n;
        ep0_left_ -= n;
        if (ep0_left_ == 0u and n != KOS_USB_CDC_EP0_MAX_PACKET)
        {
            ep0_zlp_ = false; // a short packet already terminated the transfer
        }
    }

    void on_buffers(uint32_t bits)
    {
        if ((bits & bit_in(0)) != 0u)
        {
            on_ep0_in_done();
        }
        if ((bits & bit_out(0)) != 0u)
        {
            on_ep0_out_done();
        }
        if ((bits & bit_in(KOS_USB_CDC_EP_DATA)) != 0u)
        {
            if (zlp_inflight_)
            {
                zlp_inflight_ = false;
                tx_open_ = false;
            }
            else
            {
                id_inflight_ = false;
                tx_inflight_ = 0;
            }
        }
        if ((bits & bit_out(KOS_USB_CDC_EP_DATA)) != 0u)
        {
            drain_out();
        }
    }

    void on_ep0_in_done()
    {
        if (ep0_ == EP0_IN_DATA)
        {
            if (ep0_left_ != 0u or ep0_zlp_)
            {
                if (ep0_left_ == 0u)
                {
                    ep0_zlp_ = false;
                }
                ep0_pump_in();
                return;
            }
            // The data stage is done: arm the host's zero-length status OUT, DATA1.
            ep0_ = EP0_IDLE;
            dev_.ep0_out_arm(0u, 1u);
            return;
        }
        if (ep0_ == EP0_IN_STATUS)
        {
            ep0_ = EP0_IDLE;
            if (addr_pending_)
            {
                dev_.set_address(pending_addr_);
                addr_pending_ = false;
            }
            return;
        }
    }

    void on_ep0_out_done()
    {
        if (ep0_ != EP0_OUT_DATA)
        {
            return; // the status stage of a device-to-host transfer: nothing to do
        }
        uint32_t const n = dev_.ep0_out_read(scratch_, sizeof(scratch_));
        ep0_ = EP0_IDLE;
        if (ep0_out_req_ == KOS_CDC_SET_LINE_CODING and n >= KOS_CDC_LINE_CODING_LEN)
        {
            kos_cdc_line_coding_unpack(&line_coding_, scratch_);
        }
        ep0_out_req_ = 0;
        ep0_pid_ = 1;
        ep0_ack();
    }

    void drain_out()
    {
        uint8_t buf[Speed::BULK_PACKET_MAX];
        uint32_t const n = dev_.ep_out_read(KOS_USB_CDC_EP_DATA, buf, sizeof(buf));
        // A full RX ring drops the NEWEST bytes and counts them, as on the UART.
        uint32_t const took = kos_byte_ring_push(rx_, buf, n);
        kos_counter_increment(&stats_->rx_bytes, took);
        kos_counter_increment(&stats_->rx_dropped, n - took);
        bulk_out_pid_ = static_cast<uint8_t>(bulk_out_pid_ ^ 1u);
        dev_.ep_out_arm(KOS_USB_CDC_EP_DATA, bulk_out_pid_);
    }

    void pump_tx(uint32_t may_leave)
    {
        if (config_ == 0u or suspended_)
        {
            return; // no host is reading: the bytes wait in the ring
        }
        if (tx_inflight_ != 0u or zlp_inflight_)
        {
            return; // one buffer is with the controller; its completion comes back here
        }
        uint32_t const packet = Speed::bulk_packet(dev_);
        if (id_left_ != 0u)
        {
            uint32_t n = id_left_;
            if (n > packet)
            {
                n = packet;
            }
            uint8_t const* const from
                = reinterpret_cast<uint8_t const*>(id_) + (id_len_ - id_left_);
            dev_.ep_in(KOS_USB_CDC_EP_DATA, from, n, bulk_in_pid_);
            bulk_in_pid_ = static_cast<uint8_t>(bulk_in_pid_ ^ 1u);
            id_inflight_ = true;
            tx_inflight_ = n;
            tx_open_ = n == packet;
            id_left_ -= n;
            return;
        }
        uint8_t buf[Speed::BULK_PACKET_MAX];
        uint32_t most = packet;
        if (most > may_leave)
        {
            most = may_leave;
        }
        uint32_t const n = kos_byte_ring_peek(tx_, buf, most);
        if (n == 0u)
        {
            if (tx_open_)
            {
                dev_.ep_in(KOS_USB_CDC_EP_DATA, nullptr, 0u, bulk_in_pid_);
                bulk_in_pid_ = static_cast<uint8_t>(bulk_in_pid_ ^ 1u);
                zlp_inflight_ = true;
            }
            return;
        }
        dev_.ep_in(KOS_USB_CDC_EP_DATA, buf, n, bulk_in_pid_);
        bulk_in_pid_ = static_cast<uint8_t>(bulk_in_pid_ ^ 1u);
        tx_inflight_ = n;
        tx_open_ = n == packet;
        kos_byte_ring_drop(tx_, n);
    }

    UsbDev& dev_;
    struct kos_byte_ring* tx_;
    struct kos_byte_ring* rx_;
    struct kos_uart_stats* stats_;
    struct kos_cdc_line_coding line_coding_ = {115200u, 0u, 0u, 8u};
    // Sized by the largest EP0 payload either direction: one 64-byte control packet.
    uint8_t scratch_[KOS_USB_CDC_EP0_MAX_PACKET];
    uint8_t const* ep0_src_ = nullptr;
    uint32_t ep0_left_ = 0;
    uint8_t ep0_ = EP0_IDLE;
    uint8_t ep0_pid_ = 1;
    uint8_t ep0_out_req_ = 0;
    uint8_t pending_addr_ = 0;
    uint8_t config_ = 0;
    uint8_t bulk_in_pid_ = 0;
    uint8_t bulk_out_pid_ = 0;
    bool ep0_zlp_ = false;
    bool addr_pending_ = false;
    bool zlp_inflight_ = false;
    // The last bulk IN packet was a full one and no short one has closed its transfer.
    bool tx_open_ = false;
    // Bytes of the packet with the controller, taken out of the ring and not acknowledged.
    uint32_t tx_inflight_ = 0;
    uint32_t lost_ = 0;
    bool suspended_ = false;
    // The identity rows, rendered once; id_left_ of them are still to go to the host.
    char id_[BANNER_IDENTITY_MAX] = {};
    uint32_t id_len_ = 0;
    uint32_t id_left_ = 0;
    bool id_inflight_ = false;
};

}

#endif
