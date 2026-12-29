// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys OTG core in device mode, its FIFOs moved by the CPU, and the host at the other end of its
// cable: a model written from the XMC4700/XMC4800 reference manual V1.3 ("XMC") and the CV1800B/CV1801B
// preliminary datasheet, 12.6, with the core reset as the CV1800B ends it. What the two manuals forbid
// software is a test failure here.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_DW_OTG_OTG_MODEL_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_DW_OTG_OTG_MODEL_H

#include <stdint.h>

#include <deque>
#include <map>
#include <string>
#include <vector>

namespace otg
{
    constexpr uintptr_t REGS = 0x04340000u;
    constexpr uint32_t ENDPOINTS = 3u;

    enum class Speed : uint32_t
    {
        HIGH = 0u,
        FULL = 1u
    };

    enum class ResetEnd
    {
        DONE_BIT,   // this part: bit 29 rises and software clears bit 0
        SELF_CLEAR, // both manuals
        NEVER
    };

    // The device's answer to a token.
    enum class Reply
    {
        ACK,
        NAK,
        STALL,
        NONE // no handshake at all
    };

    struct In
    {
        Reply reply;
        std::string data;
        uint32_t pid;
    };

    struct Entry
    {
        uint32_t status;
        std::vector<uint32_t> words;
    };

    struct Endpoint
    {
        uint32_t ctl = 0u;
        uint32_t ints = 0u;
        uint32_t size = 0u; // bytes left of the transfer
        uint32_t packets = 0u;
        uint32_t pid = 0u;
        bool nak = true;
        // An IN endpoint's FIFO: what the CPU pushed, and the words something else still takes in it.
        std::vector<uint32_t> fifo;
        uint32_t stale = 0u;
        uint32_t packet_bytes = 0u;
    };

    class Model
    {
    public:
        ResetEnd reset_end = ResetEnd::DONE_BIT;
        bool stays_host = false;    // the forced mode never takes effect
        bool keeps_in_ep = false;   // an IN endpoint ignores its disable
        uint32_t core_resets = 0u;
        uint64_t slept_ns = 0u;
        uint64_t detached_ns = 0u; // since the device last left the bus

        // The CPU's side.
        uint32_t read(uintptr_t at);
        void write(uintptr_t at, uint32_t value);
        bool line();
        void sleep(uint64_t ns);

        // The host's side.
        bool attached() const;
        void bus_reset();
        void enumerated(Speed speed);
        void suspend();
        void resume();
        // Three words into the receive FIFO, whatever the endpoint does.
        void setup(uint8_t addr, void const* packet);
        // One token. A lost ACK leaves the device believing its packet did not arrive.
        In in(uint8_t addr, uint32_t ep, bool lose_ack = false);
        Reply out(uint8_t addr, uint32_t ep, std::string const& data);
        void erratic();
        void in_fifo_busy(uint32_t ep, uint32_t words) { in_[ep].stale = words; }

        uint32_t value(uintptr_t at) const;
        uint8_t device_address() const { return addr_; }
        size_t rx_entries() const { return rx_.size(); }

    private:
        void core_reset_state();
        void device_only(uintptr_t at);
        uint32_t rx_depth() const;
        uint32_t rx_used() const;
        uint32_t tx_depth(uint32_t ep) const;
        uint32_t tx_space(uint32_t ep) const;
        uint32_t daint() const;
        uint32_t gintsts() const;
        uint32_t rx_status(uint32_t ep, uint32_t count, uint32_t status) const;
        uint32_t rx_pop();
        void setup_done();
        void ep_control(Endpoint& e, uint32_t ep, bool is_in, uint32_t value);
        void check_fifos() const;

        std::map<uintptr_t, uint32_t> regs_;
        Endpoint in_[ENDPOINTS];
        Endpoint out_[ENDPOINTS];
        std::deque<Entry> rx_;
        std::deque<uint32_t> rx_data_; // the words of the entry popped last
        uint32_t sts_ = 0u;            // GINTSTS's latched half
        bool host_mode_ = true;
        uint64_t forced_for_ns_ = 0u;
        bool forced_ = false;
        bool suspended_ = false;
        bool erratic_ = false;
        bool out_nak_ = false;
        bool out_nak_eff_ = false;
        bool setup_open_ = false; // no "setup done" entry for the last SETUP yet
        uint32_t speed_ = 0u;
        // The address answered. DCFG's replaces it at the end of a status stage, and 0 at once.
        uint8_t addr_ = 0u;
    };
}

#endif
