// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "otg_model.h"

#include <gtest/gtest.h>

#include <string.h>

#include <algorithm>

namespace otg
{
namespace
{
    // The offsets and bits are written out: a driver header that has one wrong fails here.
    constexpr uintptr_t GOTGCTL = 0x000u;
    constexpr uintptr_t GAHBCFG = 0x008u;
    constexpr uintptr_t GUSBCFG = 0x00Cu;
    constexpr uintptr_t GRSTCTL = 0x010u;
    constexpr uintptr_t GINTSTS = 0x014u;
    constexpr uintptr_t GINTMSK = 0x018u;
    constexpr uintptr_t GRXSTSP = 0x020u;
    constexpr uintptr_t GRXFSIZ = 0x024u;
    constexpr uintptr_t GNPTXFSIZ = 0x028u;
    constexpr uintptr_t DIEPTXF1 = 0x104u;
    constexpr uintptr_t DCFG = 0x800u;
    constexpr uintptr_t DCTL = 0x804u;
    constexpr uintptr_t DSTS = 0x808u;
    constexpr uintptr_t DIEPMSK = 0x810u;
    constexpr uintptr_t DOEPMSK = 0x814u;
    constexpr uintptr_t DAINT = 0x818u;
    constexpr uintptr_t DAINTMSK = 0x81Cu;
    constexpr uintptr_t DIEPEMPMSK = 0x834u;
    constexpr uintptr_t DIEP = 0x900u;
    constexpr uintptr_t DOEP = 0xB00u;
    constexpr uintptr_t PCGCCTL = 0xE00u;
    constexpr uintptr_t FIFO = 0x1000u;

    constexpr uint32_t FIFO_RAM = 0x620u;
    constexpr uint32_t SETUP_RESERVE = 10u; // XMC 17.14.1.1

    constexpr uint32_t STS_HOST = 1u << 0;
    constexpr uint32_t STS_RXFLVL = 1u << 4;
    constexpr uint32_t STS_GOUTNAKEFF = 1u << 7;
    constexpr uint32_t STS_ERLYSUSP = 1u << 10;
    constexpr uint32_t STS_USBSUSP = 1u << 11;
    constexpr uint32_t STS_USBRST = 1u << 12;
    constexpr uint32_t STS_ENUMDONE = 1u << 13;
    constexpr uint32_t STS_IEP = 1u << 18;
    constexpr uint32_t STS_OEP = 1u << 19;
    constexpr uint32_t STS_WKUP = 1u << 31;

    constexpr uint32_t CTL_ACTIVE = 1u << 15;
    constexpr uint32_t CTL_STALL = 1u << 21;
    constexpr uint32_t CTL_CNAK = 1u << 26;
    constexpr uint32_t CTL_SNAK = 1u << 27;
    constexpr uint32_t CTL_SD0PID = 1u << 28;
    constexpr uint32_t CTL_SD1PID = 1u << 29;
    constexpr uint32_t CTL_EPDIS = 1u << 30;
    constexpr uint32_t CTL_EPENA = 1u << 31;
    constexpr uint32_t CTL_HELD = 0x7FFu | CTL_ACTIVE | (3u << 18) | CTL_STALL | (0xFu << 22);

    constexpr uint32_t INT_XFER = 1u << 0;
    constexpr uint32_t INT_DISBLD = 1u << 1;
    constexpr uint32_t INT_TIMEOUT = 1u << 3;
    constexpr uint32_t INT_SETUP = 1u << 3;
    constexpr uint32_t INT_NAKEFF = 1u << 6;
    constexpr uint32_t INT_TXFEMP = 1u << 7;

    constexpr uint32_t words(uint32_t bytes) { return (bytes + 3u) / 4u; }

    uint32_t packet_size(uint32_t ep, uint32_t in0_ctl, uint32_t ctl)
    {
        if (ep != 0u)
        {
            return ctl & 0x7FFu;
        }
        return 64u >> (in0_ctl & 3u);
    }
}

// XMC 17.19.1, GRSTCTL.CSftRst: every register but a few. The disconnection stays (DS 12.6.3.3).
void Model::core_reset_state()
{
    uint32_t const keep_usbcfg = regs_[GUSBCFG];
    uint32_t const discon = regs_[DCTL] & 2u;
    regs_.clear();
    regs_[GUSBCFG] = keep_usbcfg;
    regs_[DCTL] = discon;
    regs_[GRXFSIZ] = 0x600u;
    regs_[GNPTXFSIZ] = 0x00200600u;
    regs_[DIEPTXF1] = 0x06000620u;
    regs_[DIEPTXF1 + 4u] = 0x06000C20u;
    for (uint32_t ep = 0u; ep < ENDPOINTS; ep++)
    {
        in_[ep] = Endpoint{};
        out_[ep] = Endpoint{};
    }
    in_[0].ctl = CTL_ACTIVE;
    out_[0].ctl = CTL_ACTIVE;
    rx_.clear();
    rx_data_.clear();
    sts_ = 1u << 3; // SOF reads 1 after a reset (XMC 17.3.2)
    out_nak_ = false;
    out_nak_eff_ = false;
    setup_open_ = false;
    addr_ = 0u;
}

void Model::sleep(uint64_t ns)
{
    slept_ns += ns;
    if ((value(DCTL) & 2u) != 0u)
    {
        detached_ns += ns;
    }
    if (forced_ and not stays_host)
    {
        forced_for_ns_ += ns;
        if (forced_for_ns_ >= 25000000u)
        {
            host_mode_ = false;
        }
    }
}

void Model::device_only(uintptr_t at)
{
    EXPECT_FALSE(host_mode_) << "a device register in host mode: 0x" << std::hex << at;
}

uint32_t Model::value(uintptr_t at) const
{
    auto const it = regs_.find(at);
    if (it == regs_.end())
    {
        return 0u;
    }
    return it->second;
}

uint32_t Model::rx_depth() const
{
    return value(GRXFSIZ) & 0xFFFFu;
}

uint32_t Model::rx_used() const
{
    size_t n = 0u;
    for (Entry const& e : rx_)
    {
        n += 1u + e.words.size();
    }
    return static_cast<uint32_t>(n);
}

uint32_t Model::tx_depth(uint32_t ep) const
{
    if (ep == 0u)
    {
        return value(GNPTXFSIZ) >> 16;
    }
    uint32_t const fifo = (in_[ep].ctl >> 22) & 0xFu;
    EXPECT_NE(fifo, 0u) << "FIFO 0 is endpoint 0's";
    return value(DIEPTXF1 + 4u * (fifo - 1u)) >> 16;
}

uint32_t Model::tx_space(uint32_t ep) const
{
    uint32_t const used = static_cast<uint32_t>(in_[ep].fifo.size()) + in_[ep].stale;
    uint32_t const depth = tx_depth(ep);
    EXPECT_LE(used, depth);
    return depth - used;
}

// Each FIFO inside the RAM and off the others.
void Model::check_fifos() const
{
    struct Span
    {
        uint32_t start;
        uint32_t depth;
    };
    std::vector<Span> spans = {{0u, rx_depth()}};
    for (uintptr_t at : {GNPTXFSIZ, DIEPTXF1, DIEPTXF1 + 4u})
    {
        spans.push_back({value(at) & 0xFFFFu, value(at) >> 16});
    }
    std::sort(spans.begin(), spans.end(), [](Span const& a, Span const& b) { return a.start < b.start; });
    uint32_t end = 0u;
    for (Span const& s : spans)
    {
        EXPECT_GE(s.start, end) << "two FIFOs share words";
        EXPECT_GE(s.depth, 16u);
        end = s.start + s.depth;
    }
    EXPECT_LE(end, FIFO_RAM);
    EXPECT_LE(value(GNPTXFSIZ) >> 16, 0x20u);
}

uint32_t Model::daint() const
{
    uint32_t bits = 0u;
    for (uint32_t ep = 0u; ep < ENDPOINTS; ep++)
    {
        uint32_t mask = value(DIEPMSK);
        uint32_t ints = in_[ep].ints;
        if (in_[ep].fifo.empty() and in_[ep].stale == 0u)
        {
            ints |= INT_TXFEMP;
        }
        if ((value(DIEPEMPMSK) & (1u << ep)) != 0u)
        {
            mask |= INT_TXFEMP;
        }
        if ((ints & mask) != 0u)
        {
            bits |= 1u << ep;
        }
        if ((out_[ep].ints & value(DOEPMSK)) != 0u)
        {
            bits |= 1u << (16u + ep);
        }
    }
    return bits;
}

uint32_t Model::gintsts() const
{
    uint32_t v = sts_;
    if (host_mode_)
    {
        return v | STS_HOST;
    }
    if (not rx_.empty())
    {
        v |= STS_RXFLVL;
    }
    if (out_nak_eff_)
    {
        v |= STS_GOUTNAKEFF;
    }
    uint32_t const eps = daint() & value(DAINTMSK);
    if ((eps & 0xFFFFu) != 0u)
    {
        v |= STS_IEP;
    }
    if ((eps >> 16) != 0u)
    {
        v |= STS_OEP;
    }
    return v;
}

bool Model::line()
{
    return (value(GAHBCFG) & 1u) != 0u and (gintsts() & value(GINTMSK)) != 0u;
}

uint32_t Model::rx_status(uint32_t ep, uint32_t count, uint32_t status) const
{
    return ep | (count << 4) | (status << 17);
}

uint32_t Model::rx_pop()
{
    EXPECT_TRUE(rx_data_.empty()) << "an entry popped with words of the last packet left";
    EXPECT_FALSE(rx_.empty()) << "an empty receive FIFO popped";
    if (rx_.empty())
    {
        return 0u;
    }
    Entry const e = rx_.front();
    rx_.pop_front();
    rx_data_.assign(e.words.begin(), e.words.end());
    uint32_t const ep = e.status & 0xFu;
    uint32_t const kind = (e.status >> 17) & 0xFu;
    if (kind == 1u)
    {
        out_nak_eff_ = true;
    }
    if (kind == 3u)
    {
        out_[ep].ctl &= ~CTL_EPENA;
        out_[ep].ints |= INT_XFER;
    }
    if (kind == 4u)
    {
        out_[ep].ctl &= ~CTL_EPENA;
        out_[ep].ints |= INT_SETUP;
    }
    return e.status;
}

uint32_t Model::read(uintptr_t at)
{
    if (at == GRXSTSP)
    {
        return rx_pop();
    }
    if (at >= FIFO)
    {
        EXPECT_FALSE(rx_data_.empty()) << "more words read than the packet has";
        if (rx_data_.empty())
        {
            return 0u;
        }
        uint32_t const w = rx_data_.front();
        rx_data_.pop_front();
        return w;
    }
    if (at == GINTSTS)
    {
        return gintsts();
    }
    if (at >= DCFG and at < PCGCCTL)
    {
        device_only(at);
    }
    if (at == DAINT)
    {
        return daint();
    }
    if (at == DSTS)
    {
        uint32_t v = speed_ << 1;
        if (suspended_)
        {
            v |= 1u;
        }
        if (erratic_)
        {
            v |= 1u << 3;
        }
        return v;
    }
    if (at >= DIEP and at < PCGCCTL)
    {
        bool const is_in = at < DOEP;
        uintptr_t off = at - DIEP;
        Endpoint* eps = in_;
        if (not is_in)
        {
            off = at - DOEP;
            eps = out_;
        }
        uint32_t const ep = static_cast<uint32_t>(off / 0x20u);
        EXPECT_LT(ep, ENDPOINTS);
        Endpoint const& e = eps[ep];
        switch (off % 0x20u)
        {
        case 0x00u:
        {
            uint32_t v = e.ctl;
            if (e.nak)
            {
                v |= 1u << 17;
            }
            return v;
        }
        case 0x08u:
        {
            uint32_t v = e.ints;
            if (is_in and e.fifo.empty() and e.stale == 0u)
            {
                v |= INT_TXFEMP;
            }
            return v;
        }
        case 0x10u:
        {
            return e.size | (e.packets << 19);
        }
        case 0x18u:
        {
            return tx_space(ep);
        }
        default:
        {
            break;
        }
        }
        ADD_FAILURE() << "unmodelled read at 0x" << std::hex << at;
        return 0u;
    }
    if (at == GRSTCTL)
    {
        return value(GRSTCTL) | (1u << 31);
    }
    for (uintptr_t known : {GOTGCTL, GAHBCFG, GUSBCFG, GINTMSK, GRXFSIZ, GNPTXFSIZ, DCFG, DCTL, DIEPMSK, DOEPMSK,
                            DAINTMSK, DIEPEMPMSK, PCGCCTL})
    {
        if (at == known)
        {
            return value(at);
        }
    }
    ADD_FAILURE() << "unmodelled read at 0x" << std::hex << at;
    return 0u;
}

void Model::ep_control(Endpoint& e, uint32_t ep, bool is_in, uint32_t v)
{
    bool const was_enabled = (e.ctl & CTL_EPENA) != 0u;
    uint32_t held = v & CTL_HELD;
    if (ep == 0u)
    {
        held |= CTL_ACTIVE;
        held |= e.ctl & CTL_STALL; // only a SETUP clears it
    }
    e.ctl = held | (e.ctl & CTL_EPENA);
    if ((v & CTL_SD0PID) != 0u)
    {
        e.pid = 0u;
    }
    if ((v & CTL_SD1PID) != 0u)
    {
        e.pid = 1u;
    }
    if ((v & CTL_CNAK) != 0u)
    {
        e.nak = false;
        e.ints &= ~INT_NAKEFF;
    }
    if ((v & CTL_SNAK) != 0u)
    {
        e.nak = true;
        if (is_in and was_enabled)
        {
            e.ints |= INT_NAKEFF;
        }
    }
    if ((v & CTL_EPENA) != 0u and not was_enabled)
    {
        EXPECT_EQ(e.packets, 1u) << "enabled with no packet";
        e.ctl |= CTL_EPENA;
        e.packet_bytes = e.size;
        if (is_in)
        {
            EXPECT_TRUE(e.fifo.empty());
        }
        else
        {
            uint32_t const mps = packet_size(ep, in_[0].ctl, e.ctl);
            EXPECT_EQ(e.size % mps, 0u) << "an OUT transfer that is no whole packet";
            EXPECT_GT(e.size, 0u);
        }
    }
    if ((v & CTL_EPDIS) != 0u)
    {
        EXPECT_TRUE(was_enabled) << "EP_DIS on an endpoint that is not enabled";
        EXPECT_TRUE(is_in or ep != 0u) << "OUT endpoint 0 cannot be disabled";
        EXPECT_TRUE(e.nak);
        EXPECT_TRUE(is_in or out_nak_eff_) << "an OUT endpoint disabled ahead of the global OUT NAK";
        if (is_in and keeps_in_ep)
        {
            return;
        }
        e.ctl &= ~CTL_EPENA;
        e.ints |= INT_DISBLD;
    }
}

void Model::write(uintptr_t at, uint32_t v)
{
    if (at >= FIFO)
    {
        uint32_t const ep = static_cast<uint32_t>((at - FIFO) / 0x1000u);
        ASSERT_LT(ep, ENDPOINTS);
        Endpoint& e = in_[ep];
        EXPECT_NE(e.ctl & CTL_EPENA, 0u) << "data ahead of the enable (XMC 17.9.2.1)";
        ASSERT_GT(tx_space(ep), 0u) << "a full transmit FIFO written";
        ASSERT_GT(e.size, 0u) << "more words than the transfer has";
        e.fifo.push_back(v);
        e.size -= std::min(e.size, 4u);
        return;
    }
    if (at == GRSTCTL)
    {
        if ((v & 1u) != 0u)
        {
            core_resets++;
            core_reset_state();
            if (reset_end == ResetEnd::DONE_BIT)
            {
                regs_[GRSTCTL] = 1u | (1u << 29);
            }
            if (reset_end == ResetEnd::NEVER)
            {
                regs_[GRSTCTL] = 1u;
            }
            return;
        }
        regs_[GRSTCTL] = 0u;
        if ((v & (1u << 4)) != 0u)
        {
            rx_.clear();
        }
        if ((v & (1u << 5)) != 0u)
        {
            check_fifos();
            uint32_t const which = (v >> 6) & 0x1Fu;
            for (uint32_t ep = 0u; ep < ENDPOINTS; ep++)
            {
                if (which == 0x10u or which == ep)
                {
                    EXPECT_TRUE(in_[ep].nak or (in_[ep].ctl & CTL_EPENA) == 0u) << "a FIFO in use flushed";
                    in_[ep].fifo.clear();
                    in_[ep].stale = 0u;
                }
            }
        }
        return;
    }
    EXPECT_EQ(value(GRSTCTL) & 1u, 0u) << "a register written during the core's reset";
    if (at == GINTSTS)
    {
        sts_ &= ~v;
        return;
    }
    if (at == GUSBCFG)
    {
        regs_[at] = v;
        EXPECT_NE(v >> 29 & 3u, 3u) << "both modes forced";
        forced_ = (v & (1u << 30)) != 0u;
        return;
    }
    if (at >= DCFG and at < PCGCCTL)
    {
        device_only(at);
    }
    if (at == DCTL)
    {
        if ((v & (1u << 9)) != 0u)
        {
            EXPECT_FALSE(out_nak_eff_);
            out_nak_ = true;
            rx_.push_back({rx_status(0u, 0u, 1u), {}});
        }
        if ((v & (1u << 10)) != 0u)
        {
            out_nak_ = false;
            out_nak_eff_ = false;
        }
        if ((v & 2u) == 0u)
        {
            detached_ns = 0u;
        }
        regs_[DCTL] = v & 2u;
        return;
    }
    if (at >= DIEP and at < PCGCCTL)
    {
        bool const is_in = at < DOEP;
        uintptr_t off = at - DIEP;
        Endpoint* eps = in_;
        if (not is_in)
        {
            off = at - DOEP;
            eps = out_;
        }
        uint32_t const ep = static_cast<uint32_t>(off / 0x20u);
        ASSERT_LT(ep, ENDPOINTS);
        Endpoint& e = eps[ep];
        switch (off % 0x20u)
        {
        case 0x00u:
        {
            ep_control(e, ep, is_in, v);
            return;
        }
        case 0x08u:
        {
            e.ints &= ~(v & ~INT_NAKEFF);
            return;
        }
        case 0x10u:
        {
            EXPECT_EQ(e.ctl & CTL_EPENA, 0u) << "a transfer size written under a transfer";
            e.size = v & 0x7FFFFu;
            e.packets = (v >> 19) & 0x3FFu;
            regs_[at] = v;
            return;
        }
        default:
        {
            break;
        }
        }
    }
    for (uintptr_t known : {GOTGCTL, GAHBCFG, GINTMSK, GRXFSIZ, GNPTXFSIZ, DIEPTXF1, DIEPTXF1 + 4u, DCFG, DIEPMSK,
                            DOEPMSK, DAINTMSK, DIEPEMPMSK, PCGCCTL})
    {
        if (at == known)
        {
            regs_[at] = v;
            if (at == DCFG and ((v >> 4) & 0x7Fu) == 0u)
            {
                addr_ = 0u;
            }
            return;
        }
    }
    ADD_FAILURE() << "unmodelled write at 0x" << std::hex << at;
}

// ---------------------------------------------------------------------------------
// The host.

bool Model::attached() const
{
    return not host_mode_ and (value(DCTL) & 2u) == 0u;
}

void Model::bus_reset()
{
    suspended_ = false;
    for (uint32_t ep = 1u; ep < ENDPOINTS; ep++)
    {
        in_[ep].ctl &= ~CTL_ACTIVE;
        out_[ep].ctl &= ~CTL_ACTIVE;
    }
    sts_ |= STS_USBRST;
}

void Model::enumerated(Speed speed)
{
    speed_ = static_cast<uint32_t>(speed);
    sts_ |= STS_ENUMDONE;
}

void Model::suspend()
{
    suspended_ = true;
    sts_ |= STS_ERLYSUSP | STS_USBSUSP;
}

void Model::resume()
{
    suspended_ = false;
    sts_ |= STS_WKUP;
}

void Model::erratic()
{
    erratic_ = true;
    sts_ |= STS_ERLYSUSP;
}

void Model::setup(uint8_t addr, void const* packet)
{
    ASSERT_EQ(addr, addr_);
    EXPECT_NE((value(DOEP + 0x10u) >> 29) & 3u, 0u) << "no SETUP packet allowed for";
    Entry e = {rx_status(0u, 8u, 6u), {0u, 0u}};
    memcpy(e.words.data(), packet, 8u);
    rx_.push_back(e);
    in_[0].nak = true;
    out_[0].nak = true;
    if ((in_[0].ctl & CTL_EPENA) != 0u)
    {
        in_[0].ints |= INT_NAKEFF;
    }
    in_[0].ctl &= ~CTL_STALL;
    out_[0].ctl &= ~CTL_STALL;
    in_[0].pid = 1u;
    out_[0].pid = 1u;
    setup_open_ = true;
}

// The first token after a SETUP writes the entry that ends the stage (XMC 17.9.3.1).
void Model::setup_done()
{
    if (setup_open_)
    {
        setup_open_ = false;
        rx_.push_back({rx_status(0u, 0u, 4u), {}});
    }
}

In Model::in(uint8_t addr, uint32_t ep, bool lose_ack)
{
    Endpoint& e = in_[ep];
    if (addr != addr_ or (e.ctl & CTL_ACTIVE) == 0u)
    {
        return {Reply::NONE, "", 0u};
    }
    if (ep == 0u)
    {
        setup_done();
    }
    if ((e.ctl & CTL_STALL) != 0u)
    {
        return {Reply::STALL, "", 0u};
    }
    if (e.nak or (e.ctl & CTL_EPENA) == 0u or e.size != 0u)
    {
        return {Reply::NAK, "", 0u};
    }
    EXPECT_LE(e.packet_bytes, packet_size(ep, in_[0].ctl, e.ctl));
    EXPECT_EQ(e.fifo.size(), words(e.packet_bytes));
    std::string data(e.packet_bytes, '\0');
    if (not data.empty())
    {
        memcpy(data.data(), e.fifo.data(), data.size());
    }
    In const got = {Reply::ACK, data, e.pid};
    if (lose_ack)
    {
        if (ep == 0u)
        {
            e.ints |= INT_TIMEOUT;
        }
        return got;
    }
    e.fifo.clear();
    e.packets = 0u;
    e.pid ^= 1u;
    e.ctl &= ~CTL_EPENA;
    e.ints |= INT_XFER;
    if (ep == 0u and data.empty())
    {
        addr_ = static_cast<uint8_t>((value(DCFG) >> 4) & 0x7Fu);
    }
    return got;
}

Reply Model::out(uint8_t addr, uint32_t ep, std::string const& data)
{
    Endpoint& e = out_[ep];
    if (addr != addr_ or (e.ctl & CTL_ACTIVE) == 0u)
    {
        return Reply::NONE;
    }
    if (ep == 0u)
    {
        setup_done();
    }
    if ((e.ctl & CTL_STALL) != 0u)
    {
        return Reply::STALL;
    }
    uint32_t const n = static_cast<uint32_t>(data.size());
    uint32_t const mps = packet_size(ep, in_[0].ctl, e.ctl);
    EXPECT_LE(n, mps);
    if (out_nak_ or e.nak or (e.ctl & CTL_EPENA) == 0u or e.packets == 0u
        or rx_used() + 1u + words(n) + SETUP_RESERVE > rx_depth())
    {
        return Reply::NAK;
    }
    Entry p = {rx_status(ep, n, 2u), std::vector<uint32_t>(words(n))};
    if (n != 0u)
    {
        memcpy(p.words.data(), data.data(), n);
    }
    rx_.push_back(p);
    e.packets--;
    e.pid ^= 1u;
    if (e.packets == 0u or n < mps)
    {
        e.nak = true;
        rx_.push_back({rx_status(ep, 0u, 3u), {}});
    }
    return Reply::ACK;
}
}
