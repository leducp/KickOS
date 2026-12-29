// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys OTG core behind usb::Cdc; see dw_otg.h.

#include "dw_otg.h"

#include <kickos/io/mmio.h> // r32
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/bytes.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

#include <chrono>

namespace kickos::usb::dw
{
namespace
{
    namespace reg = kickos::dw_otg;
    using namespace std::chrono_literals;

    static_assert(TX2_START + TX_WORDS[2] <= reg::FIFO_RAM_WORDS, "the FIFOs do not fit the core's RAM");
    static_assert(RX_WORDS <= reg::RX_FIFO_MAX and TX_WORDS[0] <= reg::TX0_FIFO_MAX
                      and TX_WORDS[1] <= reg::TXN_FIFO_MAX and TX_WORDS[2] <= reg::TXN_FIFO_MAX,
                  "a FIFO is deeper than the core allows");

    // The longest a register spin lasts. Each waits for clocks of the PHY, or for the packet on the bus,
    // 45 us at full speed.
    constexpr auto SPIN = 1ms;
    // The core's reset ends before its PHY domain takes an access (XMC 17.19.1, GRSTCTL.CSftRst).
    constexpr auto RESET_SETTLE = 1ms;
    // A forced mode takes effect after 25 ms (XMC 17.19.1, GUSBCFG.ForceDevMode).
    constexpr auto MODE_STEP = 25ms;
    constexpr uint32_t MODE_STEPS = 8u;

    constexpr uint32_t EVENTS = reg::GINT_ERLY_SUSP | reg::GINT_USB_SUSP | reg::GINT_USB_RST
                                | reg::GINT_ENUM_DONE | reg::GINT_WK_UP;
    constexpr uint32_t SOURCES = EVENTS | reg::GINT_RXF_LVL | reg::GINT_IEP | reg::GINT_OEP;

    constexpr uint32_t EP0 = 0u;
    constexpr uint32_t EP_NOTIFY = KOS_USB_CDC_EP_NOTIFY;
    constexpr uint32_t EP_DATA = KOS_USB_CDC_EP_DATA;

    constexpr uint32_t bit_in(uint32_t ep) { return 1u << (2u * ep); }
    constexpr uint32_t bit_out(uint32_t ep) { return 1u << (2u * ep + 1u); }

    constexpr uint32_t words(uint32_t bytes) { return (bytes + 3u) / 4u; }

    constexpr uint32_t fifo_size(uint32_t start, uint32_t depth)
    {
        return (depth << reg::FIFO_SIZE_SHIFT) | start;
    }

    // An endpoint of the configuration, NAKing until it is armed.
    constexpr uint32_t opened(uint32_t type, uint32_t packet)
    {
        return reg::EPCTL_USB_ACT_EP | reg::EPCTL_SET_D0_PID | reg::EPCTL_SNAK | (type << reg::EPCTL_TYPE_SHIFT)
               | packet;
    }
}

uint32_t Otg::rd(uintptr_t reg) const
{
    return r32(regs_ + reg);
}

void Otg::wr(uintptr_t reg, uint32_t value)
{
    r32(regs_ + reg) = value;
}

void Otg::set(uintptr_t reg, uint32_t bits)
{
    wr(reg, rd(reg) | bits);
}

void Otg::clear(uintptr_t reg, uint32_t bits)
{
    wr(reg, rd(reg) & ~bits);
}

// Whether `mask` of `reg` reads `want` inside SPIN.
bool Otg::settles(uintptr_t reg, uint32_t mask, uint32_t want)
{
    kos_monotonic_t const until = kos::after(SPIN);
    while ((rd(reg) & mask) != want)
    {
        if (kos_monotonic_now().ns >= until.ns)
        {
            return (rd(reg) & mask) == want;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------
// Bring-up.

bool Otg::core_reset()
{
    if (not settles(reg::GRSTCTL, reg::GRSTCTL_AHB_IDLE, reg::GRSTCTL_AHB_IDLE))
    {
        return false;
    }
    wr(reg::GRSTCTL, reg::GRSTCTL_CSFT_RST);
    kos_monotonic_t const until = kos::after(SPIN);
    uint32_t seen = rd(reg::GRSTCTL);
    while ((seen & reg::GRSTCTL_CSFT_RST) != 0u and (seen & reg::GRSTCTL_CSFT_RST_DONE) == 0u)
    {
        if (kos_monotonic_now().ns >= until.ns)
        {
            return false;
        }
        seen = rd(reg::GRSTCTL);
    }
    if ((seen & reg::GRSTCTL_CSFT_RST) != 0u)
    {
        wr(reg::GRSTCTL, seen & ~reg::GRSTCTL_CSFT_RST);
    }
    kos::sleep_for(RESET_SETTLE);
    return settles(reg::GRSTCTL, reg::GRSTCTL_AHB_IDLE | reg::GRSTCTL_CSFT_RST, reg::GRSTCTL_AHB_IDLE);
}

// The mode the connector's ID pin asks for does not count: the console is a device.
bool Otg::device_mode()
{
    uint32_t cfg = rd(reg::GUSBCFG);
    uint32_t turnaround = reg::TRD_TIM_8BIT;
    if ((cfg & reg::GUSBCFG_PHY_16BIT) != 0u)
    {
        turnaround = reg::TRD_TIM_16BIT;
    }
    cfg &= ~(reg::GUSBCFG_FORCE_HOST | reg::GUSBCFG_SRP_CAP | reg::GUSBCFG_HNP_CAP | reg::GUSBCFG_TRD_TIM_MASK);
    cfg |= reg::GUSBCFG_FORCE_DEVICE | (turnaround << reg::GUSBCFG_TRD_TIM_SHIFT);
    wr(reg::GUSBCFG, cfg);
    for (uint32_t i = 0u; i < MODE_STEPS; i++)
    {
        kos::sleep_for(MODE_STEP);
        if ((rd(reg::GINTSTS) & reg::GINT_CUR_MOD_HOST) == 0u)
        {
            return true;
        }
    }
    return false;
}

bool Otg::fifo_flush(uint32_t what)
{
    if (not settles(reg::GRSTCTL, reg::GRSTCTL_AHB_IDLE, reg::GRSTCTL_AHB_IDLE))
    {
        return false;
    }
    wr(reg::GRSTCTL, what);
    return settles(reg::GRSTCTL, reg::GRSTCTL_TXF_FLSH | reg::GRSTCTL_RXF_FLSH, 0u);
}

bool Otg::fifos_lay_out()
{
    wr(reg::GRXFSIZ, RX_WORDS);
    wr(reg::GNPTXFSIZ, fifo_size(TX0_START, TX_WORDS[EP0]));
    wr(reg::dieptxf(EP_NOTIFY), fifo_size(TX1_START, TX_WORDS[EP_NOTIFY]));
    wr(reg::dieptxf(EP_DATA), fifo_size(TX2_START, TX_WORDS[EP_DATA]));
    return fifo_flush((reg::TXF_NUM_ALL << reg::GRSTCTL_TXF_NUM_SHIFT) | reg::GRSTCTL_TXF_FLSH)
           and fifo_flush(reg::GRSTCTL_RXF_FLSH);
}

int32_t Otg::bring_up(kos_window_t window, struct kos_uart_stats* stats)
{
    regs_ = reinterpret_cast<uintptr_t>(kos_window_addr(window));
    stats_ = stats;
    int32_t const rc = kos_periph_enable(kos_window_index(window));
    if (rc != 0)
    {
        return rc;
    }
    clear(reg::PCGCCTL, reg::PCGCCTL_STOP_PCLK | reg::PCGCCTL_GATE_HCLK);
    // A driver that died left the device attached: the host sees it leave through the waits below. The
    // device registers answer in device mode alone.
    if ((rd(reg::GINTSTS) & reg::GINT_CUR_MOD_HOST) == 0u)
    {
        set(reg::DCTL, reg::DCTL_SFT_DISCON);
    }
    if (not core_reset())
    {
        return -KOS_EIO;
    }
    if (not device_mode())
    {
        return -KOS_ETIMEDOUT;
    }
    set(reg::DCTL, reg::DCTL_SFT_DISCON);
    // VBUS is taken as present: an unplug is then a suspend.
    set(reg::GOTGCTL, reg::GOTGCTL_BVALID_OV_EN | reg::GOTGCTL_BVALID_OV_VAL);
    wr(reg::GAHBCFG, reg::GAHBCFG_TXF_EMPTY);
    uint32_t const cfg
        = rd(reg::DCFG) & ~(reg::DCFG_DEV_SPD_MASK | reg::DCFG_DEV_ADDR_MASK | reg::DCFG_DESC_DMA);
    wr(reg::DCFG, cfg | reg::DCFG_NZ_STS_OUT_HSHK);
    if (not fifos_lay_out())
    {
        return -KOS_EIO;
    }
    wr(reg::DIEPMSK, reg::EPINT_XFER_COMPL | reg::DIEPINT_TIMEOUT);
    wr(reg::DOEPMSK, reg::EPINT_XFER_COMPL | reg::DOEPINT_SETUP | reg::DOEPINT_BBLE_ERR);
    wr(reg::DIEPEMPMSK, 0u);
    wr(reg::DAINTMSK,
       reg::daint_in(EP0) | reg::daint_out(EP0) | reg::daint_in(EP_DATA) | reg::daint_out(EP_DATA));
    wr(reg::doeptsiz(EP0), reg::DOEPTSIZ0_SUP_CNT_3);
    wr(reg::GINTSTS, ~0u);
    wr(reg::GINTMSK, SOURCES);
    return 0;
}

void Otg::attach()
{
    set(reg::GAHBCFG, reg::GAHBCFG_GLBL_INTR);
    clear(reg::DCTL, reg::DCTL_SFT_DISCON);
}

// ---------------------------------------------------------------------------------
// The FIFOs, which take words alone.

uint32_t Otg::bulk_packet() const
{
    return DualSpeed<Otg>::bulk_packet(*this);
}

uint8_t* Otg::in_buffer(uint32_t ep)
{
    if (ep == EP0)
    {
        return packets_.ep0_in;
    }
    return packets_.bulk_in;
}

uint8_t* Otg::out_buffer(uint32_t ep, uint32_t* size)
{
    if (ep == EP0)
    {
        *size = sizeof(packets_.ep0_out);
        return packets_.ep0_out;
    }
    *size = sizeof(packets_.bulk_out);
    return packets_.bulk_out;
}

// The top entry of the receive FIFO, with its packet.
void Otg::rx_pop()
{
    uint32_t const entry = rd(reg::GRXSTSP);
    uint32_t const ep = entry & reg::RXSTS_EP_MASK;
    uint32_t const n = (entry >> reg::RXSTS_COUNT_SHIFT) & reg::RXSTS_COUNT_MASK;
    uint32_t const status = (entry >> reg::RXSTS_STATUS_SHIFT) & reg::RXSTS_STATUS_MASK;
    if (status == reg::PKT_SETUP_DATA)
    {
        for (uint32_t i = 0u; i < words(n); i++)
        {
            uint32_t const w = rd(reg::fifo(EP0));
            setup_[i & 1u] = w;
        }
        return;
    }
    if (status != reg::PKT_OUT_DATA or (ep != EP0 and ep != EP_DATA))
    {
        return;
    }
    uint32_t size = 0u;
    uint8_t* const buf = out_buffer(ep, &size);
    uint32_t kept = 0u;
    for (uint32_t i = 0u; i < words(n); i++)
    {
        uint32_t const w = rd(reg::fifo(ep));
        uint32_t take = n - 4u * i;
        if (take > sizeof(w))
        {
            take = sizeof(w);
        }
        if (kept + take <= size)
        {
            mem_copy(buf + kept, &w, take);
            kept += take;
        }
    }
    received_[ep] = kept;
}

// Bounded by what the FIFO can hold: an entry behind it raises the line again.
void Otg::rx_drain()
{
    for (uint32_t i = 0u; i < RX_WORDS and (rd(reg::GINTSTS) & reg::GINT_RXF_LVL) != 0u; i++)
    {
        rx_pop();
    }
}

void Otg::fifo_fill(uint32_t ep, uint8_t const* p, uint32_t n)
{
    for (uint32_t at = 0u; at < n; at += 4u)
    {
        uint32_t w = 0u;
        uint32_t take = n - at;
        if (take > sizeof(w))
        {
            take = sizeof(w);
        }
        mem_copy(&w, p + at, take);
        wr(reg::fifo(ep), w);
    }
}

// One packet. The endpoint is enabled ahead of its data (XMC 17.9.2.1), which waits for room for all of it.
void Otg::send(uint32_t ep, uint8_t const* p, uint32_t n)
{
    if ((rd(reg::diepctl(ep)) & reg::EPCTL_EP_ENA) != 0u)
    {
        wedged_ = true;
        return;
    }
    wr(reg::dieptsiz(ep), reg::TSIZ_ONE_PACKET | n);
    set(reg::diepctl(ep), reg::EPCTL_EP_ENA | reg::EPCTL_CNAK);
    if (n == 0u)
    {
        return;
    }
    if ((rd(reg::dtxfsts(ep)) & reg::DTXFSTS_SPACE_MASK) < words(n))
    {
        mem_copy(in_buffer(ep), p, n);
        held_[ep] = n;
        set(reg::DIEPEMPMSK, reg::daint_in(ep));
        return;
    }
    fifo_fill(ep, p, n);
}

void Otg::held_feed(uint32_t ep)
{
    if (held_[ep] == 0u or (rd(reg::dtxfsts(ep)) & reg::DTXFSTS_SPACE_MASK) < words(held_[ep]))
    {
        return;
    }
    fifo_fill(ep, in_buffer(ep), held_[ep]);
    held_drop(ep);
}

void Otg::held_drop(uint32_t ep)
{
    if (held_[ep] != 0u)
    {
        held_[ep] = 0u;
        clear(reg::DIEPEMPMSK, reg::daint_in(ep));
    }
}

uint32_t Otg::received(uint32_t ep, uint8_t* out, uint32_t max)
{
    uint32_t size = 0u;
    uint8_t const* const buf = out_buffer(ep, &size);
    uint32_t n = received_[ep];
    if (n > max)
    {
        n = max;
    }
    mem_copy(out, buf, n);
    received_[ep] = 0u;
    return n;
}

// ---------------------------------------------------------------------------------
// Taking an armed endpoint back.

// XMC 17.8.6.2. An endpoint that does not say its NAK took effect is disabled all the same.
bool Otg::in_stop(uint32_t ep)
{
    bool stopped = true;
    if ((rd(reg::diepctl(ep)) & reg::EPCTL_EP_ENA) != 0u)
    {
        set(reg::diepctl(ep), reg::EPCTL_SNAK);
        (void)settles(reg::diepint(ep), reg::DIEPINT_NAK_EFF, reg::DIEPINT_NAK_EFF);
        // EP_DIS is for an endpoint still enabled: the packet may have gone since.
        if ((rd(reg::diepctl(ep)) & reg::EPCTL_EP_ENA) != 0u)
        {
            set(reg::diepctl(ep), reg::EPCTL_EP_DIS | reg::EPCTL_SNAK);
            stopped = settles(reg::diepctl(ep), reg::EPCTL_EP_ENA, 0u);
        }
        (void)fifo_flush((ep << reg::GRSTCTL_TXF_NUM_SHIFT) | reg::GRSTCTL_TXF_FLSH);
    }
    held_drop(ep);
    wr(reg::diepint(ep), reg::EPINT_XFER_COMPL | reg::EPINT_EP_DISBLD | reg::DIEPINT_TIMEOUT);
    pending_ &= ~bit_in(ep);
    return stopped;
}

// XMC 17.8.5.1: under the global OUT NAK, which takes effect once its entry is popped. Never endpoint 0,
// which the core does not let software disable.
bool Otg::out_stop(uint32_t ep)
{
    bool stopped = true;
    if ((rd(reg::doepctl(ep)) & reg::EPCTL_EP_ENA) != 0u)
    {
        set(reg::DCTL, reg::DCTL_SG_OUT_NAK);
        kos_monotonic_t const until = kos::after(SPIN);
        while ((rd(reg::GINTSTS) & reg::GINT_GOUT_NAK_EFF) == 0u and kos_monotonic_now().ns < until.ns)
        {
            rx_drain();
        }
        if ((rd(reg::doepctl(ep)) & reg::EPCTL_EP_ENA) != 0u)
        {
            set(reg::doepctl(ep), reg::EPCTL_EP_DIS | reg::EPCTL_SNAK);
            stopped = settles(reg::doepctl(ep), reg::EPCTL_EP_ENA, 0u);
        }
        set(reg::DCTL, reg::DCTL_CG_OUT_NAK);
    }
    wr(reg::doepint(ep), reg::EPINT_XFER_COMPL | reg::EPINT_EP_DISBLD | reg::DOEPINT_BBLE_ERR);
    pending_ &= ~bit_out(ep);
    received_[ep] = 0u;
    return stopped;
}

// ---------------------------------------------------------------------------------
// The interrupt.

void Otg::in_event(uint32_t ep)
{
    uint32_t const seen = rd(reg::diepint(ep));
    uint32_t const taken = seen & (reg::EPINT_XFER_COMPL | reg::DIEPINT_TIMEOUT);
    if (taken != 0u)
    {
        wr(reg::diepint(ep), taken);
    }
    if ((taken & reg::EPINT_XFER_COMPL) != 0u)
    {
        pending_ |= bit_in(ep);
    }
    if ((taken & reg::DIEPINT_TIMEOUT) != 0u)
    {
        kos_counter_increment(&stats_->rx_framing, 1u);
        // The host may have taken the packet and its ACK been lost: it then goes to the status stage
        // (XMC 17.8.6.3).
        if (ep == EP0 and data_in_)
        {
            ep0_out_arm(0u, 0u);
        }
    }
    if ((seen & reg::DIEPINT_TXF_EMP) != 0u)
    {
        held_feed(ep);
    }
}

void Otg::out_event(uint32_t ep)
{
    uint32_t const taken
        = rd(reg::doepint(ep)) & (reg::EPINT_XFER_COMPL | reg::DOEPINT_SETUP | reg::DOEPINT_BBLE_ERR);
    if (taken != 0u)
    {
        wr(reg::doepint(ep), taken);
    }
    if ((taken & reg::DOEPINT_BBLE_ERR) != 0u)
    {
        kos_counter_increment(&stats_->rx_framing, 1u);
    }
    if ((taken & reg::EPINT_XFER_COMPL) != 0u)
    {
        pending_ |= bit_out(ep);
        if (ep == EP0 and data_in_)
        {
            (void)in_stop(EP0); // the host took a packet whose ACK was lost
        }
    }
    if ((taken & reg::DOEPINT_SETUP) != 0u)
    {
        setup_ready_ = true;
    }
}

uint32_t Otg::take_events()
{
    uint32_t const raised = rd(reg::GINTSTS) & EVENTS;
    if (raised != 0u)
    {
        wr(reg::GINTSTS, raised);
    }
    // DS 12.6.7.2, DSTS.ErrticErr: only a disconnection and a reset of the core recover from it.
    bool const erratic
        = (raised & reg::GINT_ERLY_SUSP) != 0u and (rd(reg::DSTS) & reg::DSTS_ERRTIC_ERR) != 0u;
    if (erratic or wedged_)
    {
        set(reg::DCTL, reg::DCTL_SFT_DISCON);
        return KOS_USB_EV_FATAL;
    }

    uint32_t ev = 0u;
    if ((raised & (reg::GINT_USB_SUSP | reg::GINT_WK_UP)) != 0u)
    {
        ev |= KOS_USB_EV_RESUME;
        // A wake alone is a resume, whatever the state still reads.
        if ((raised & reg::GINT_USB_SUSP) != 0u and (rd(reg::DSTS) & reg::DSTS_SUSP_STS) != 0u)
        {
            ev = KOS_USB_EV_SUSPEND;
        }
    }
    if ((raised & reg::GINT_ENUM_DONE) != 0u)
    {
        high_speed_ = (rd(reg::DSTS) & reg::DSTS_ENUM_SPD_MASK) == 0u;
    }
    rx_drain();
    if ((raised & reg::GINT_USB_RST) != 0u)
    {
        // A SETUP is from before the reset, unless this pass is late enough to find the enumeration over
        // too, on a device that already answered address 0.
        if ((raised & reg::GINT_ENUM_DONE) == 0u or (rd(reg::DCFG) & reg::DCFG_DEV_ADDR_MASK) != 0u)
        {
            wr(reg::doepint(EP0), reg::DOEPINT_SETUP);
        }
        setup_ready_ = false;
        return ev | KOS_USB_EV_BUS_RESET;
    }

    uint32_t const eps = rd(reg::DAINT) & rd(reg::DAINTMSK);
    for (uint32_t ep : {EP0, EP_DATA})
    {
        if ((eps & reg::daint_in(ep)) != 0u)
        {
            in_event(ep);
        }
        if ((eps & reg::daint_out(ep)) != 0u)
        {
            out_event(ep);
        }
    }
    if (setup_ready_)
    {
        setup_ready_ = false;
        ev |= KOS_USB_EV_SETUP;
    }
    if (pending_ != 0u)
    {
        ev |= KOS_USB_EV_BUFFER;
    }
    return ev;
}

uint32_t Otg::take_buff_status()
{
    uint32_t const done = pending_;
    pending_ = 0u;
    return done;
}

// ---------------------------------------------------------------------------------
// The bus and endpoint 0.

// XMC 17.8.4.1. The FIFOs keep the sizes bring_up gave them.
void Otg::bus_reset_recover()
{
    (void)in_stop(EP0);
    set(reg::doepctl(EP0), reg::EPCTL_SNAK);
    wr(reg::doepint(EP0), reg::EPINT_XFER_COMPL);
    pending_ &= ~bit_out(EP0);
    received_[EP0] = 0u;
    data_in_ = false;
    clear(reg::DCFG, reg::DCFG_DEV_ADDR_MASK);
    wr(reg::doeptsiz(EP0), reg::DOEPTSIZ0_SUP_CNT_3);
}

void Otg::setup_read(struct kos_usb_setup* out)
{
    mem_copy(out, setup_, sizeof(*out));
    // Note 3 of dw_otg.h.
    (void)in_stop(EP0);
    wr(reg::doepint(EP0), reg::EPINT_XFER_COMPL);
    pending_ &= ~bit_out(EP0);
    received_[EP0] = 0u;
    wr(reg::doeptsiz(EP0), reg::DOEPTSIZ0_SUP_CNT_3);
    data_in_ = (out->bmRequestType & KOS_USB_REQ_DIR_IN) != 0u and out->wLength != 0u;
    if (out->bmRequestType == KOS_USB_REQ_TYPE_STANDARD and out->bRequest == KOS_USB_SET_ADDRESS)
    {
        uint32_t const addr = (static_cast<uint32_t>(out->wValue) << reg::DCFG_DEV_ADDR_SHIFT)
                              & reg::DCFG_DEV_ADDR_MASK;
        wr(reg::DCFG, (rd(reg::DCFG) & ~reg::DCFG_DEV_ADDR_MASK) | addr);
    }
}

// Note 4 of dw_otg.h: setup_read wrote it.
void Otg::set_address(uint8_t)
{
}

void Otg::ep0_in(uint8_t const* p, uint32_t n, uint8_t)
{
    if (n > KOS_USB_CDC_EP0_MAX_PACKET)
    {
        n = KOS_USB_CDC_EP0_MAX_PACKET;
    }
    send(EP0, p, n);
}

// The size asked for is a whole packet, whatever the host sends (XMC 17.9.5).
void Otg::ep0_out_arm(uint32_t, uint8_t)
{
    uint32_t arm = reg::EPCTL_CNAK;
    if ((rd(reg::doepctl(EP0)) & reg::EPCTL_EP_ENA) == 0u)
    {
        wr(reg::doeptsiz(EP0), reg::DOEPTSIZ0_SUP_CNT_3 | reg::TSIZ_ONE_PACKET | KOS_USB_CDC_EP0_MAX_PACKET);
        arm |= reg::EPCTL_EP_ENA;
    }
    set(reg::doepctl(EP0), arm);
}

uint32_t Otg::ep0_out_read(uint8_t* out, uint32_t max)
{
    return received(EP0, out, max);
}

// The core clears both at the next SETUP.
void Otg::ep0_stall()
{
    set(reg::diepctl(EP0), reg::EPCTL_STALL);
    set(reg::doepctl(EP0), reg::EPCTL_STALL);
}

// ---------------------------------------------------------------------------------
// The endpoints of the configuration.

void Otg::ep_open_all()
{
    (void)in_stop(EP_DATA);
    (void)out_stop(EP_DATA);
    uint32_t const packet = bulk_packet();
    wr(reg::diepctl(EP_NOTIFY), opened(KOS_USB_EP_INTERRUPT, KOS_USB_CDC_NOTIFY_MAX_PACKET)
                                    | (EP_NOTIFY << reg::EPCTL_TXF_NUM_SHIFT));
    wr(reg::diepctl(EP_DATA), opened(KOS_USB_EP_BULK, packet) | (EP_DATA << reg::EPCTL_TXF_NUM_SHIFT));
    wr(reg::doepctl(EP_DATA), opened(KOS_USB_EP_BULK, packet));
}

void Otg::ep_in(uint8_t ep, uint8_t const* p, uint32_t n, uint8_t)
{
    if (ep != EP_DATA)
    {
        return;
    }
    if (n > bulk_packet())
    {
        n = bulk_packet();
    }
    send(ep, p, n);
}

void Otg::ep_out_arm(uint8_t ep, uint8_t)
{
    if (ep != EP_DATA)
    {
        return;
    }
    uint32_t arm = reg::EPCTL_CNAK;
    if ((rd(reg::doepctl(ep)) & reg::EPCTL_EP_ENA) == 0u)
    {
        wr(reg::doeptsiz(ep), reg::TSIZ_ONE_PACKET | bulk_packet());
        arm |= reg::EPCTL_EP_ENA;
    }
    set(reg::doepctl(ep), arm);
}

uint32_t Otg::ep_out_read(uint8_t ep, uint8_t* out, uint32_t max)
{
    if (ep != EP_DATA)
    {
        return 0u;
    }
    return received(ep, out, max);
}

// Clearing a halt restarts the data toggle at DATA0 (USB 2.0 chapter 9).
void Otg::ep_stall(uint8_t addr, bool on)
{
    uint32_t const ep = addr & 0x0Fu;
    if (ep != EP_NOTIFY and ep != EP_DATA)
    {
        return;
    }
    uintptr_t ctl = reg::doepctl(ep);
    if ((addr & 0x80u) != 0u)
    {
        ctl = reg::diepctl(ep);
        (void)in_stop(ep);
    }
    else
    {
        (void)out_stop(ep);
    }
    if (on)
    {
        set(ctl, reg::EPCTL_STALL);
        return;
    }
    wr(ctl, (rd(ctl) & ~reg::EPCTL_STALL) | reg::EPCTL_SET_D0_PID);
}
}
