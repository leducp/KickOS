// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The I2C bus service, a program: i2c <the bus> <the path it serves>. It opens the one and serves
// <kickos/sys/bus.h> on the other. Each request is a whole transfer and carries the address and the rate of its
// device, an address its client's badge grants. It ends, with the errno as its status, where it cannot start.

#include <kickos/driver/i2c.h>
#include <kickos/driver/i2c_calls.h> // served_deadline_too_far
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/bus_rights.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    constexpr uint16_t ADDRESS_7BIT_MAX = 0x7Fu;

    // Where a transfer's bytes lie in the message while the bus runs it: past the longest framing, so that
    // laying them out from the last segment to the first writes over none still to move.
    constexpr size_t STREAM = KOS_EP_MSG_MAX - KOS_I2C_SERVED_LEN_MAX;

    [[noreturn]] void end(int32_t error)
    {
        exit(-error);
    }

    bool reads(struct kos_bus_seg const& seg)
    {
        return (seg.flags & KOS_BUS_SEG_RD) != 0u;
    }

    // On main's stack, not in globals: on the sim several kernels share one copy of a program's globals.
    class Service
    {
        // Until this returns 0 the bus is closed, and each request that needs it calls this once more.
        int32_t open()
        {
            int32_t const rc = kos_i2c_bus_open(&bus_, name_, nullptr);
            open_ = rc == 0;
            return rc;
        }

        bool address_granted(uint32_t badge, struct kos_bus_req const& req) const
        {
            if (((req.mode & KOS_BUS_ADDR_10BIT) != 0u) != (req.addr > ADDRESS_7BIT_MAX))
            {
                return false;
            }
            for (uint32_t i = 0u; i < address_count_; i++)
            {
                if (addresses_[i] == req.addr)
                {
                    return ((badge >> i) & 1u) != 0u;
                }
            }
            return false;
        }

        int32_t device(struct kos_i2c_device* dev, struct kos_bus_req const& req)
        {
            if (not open_)
            {
                int32_t const rc = open();
                if (rc != 0)
                {
                    return rc;
                }
            }
            struct kos_i2c_device_config cfg = {};
            cfg.hz = req.hz;
            cfg.addr = req.addr;
            cfg.mode = req.mode;
            return kos_i2c_device_open(dev, &bus_, &cfg);
        }

        int32_t rate(struct kos_bus_req const& req, unsigned char* msg)
        {
            struct kos_i2c_device dev;
            int32_t const rc = device(&dev, req);
            if (rc != 0)
            {
                return rc;
            }
            memcpy(msg + sizeof(struct kos_bus_rsp), &dev.hz, sizeof(dev.hz));
            return sizeof(dev.hz);
        }

        // Returns the bytes that follow the reply header, or a refusal with the bytes that went through in `moved`.
        int32_t transfer(struct kos_bus_req const& req, uint32_t badge, unsigned char* msg, size_t n,
                         uint32_t* moved)
        {
            struct kos_bus_deadline deadline;
            struct kos_bus_seg seg[KOS_BUS_SEG_MAX];
            size_t const segs = req.nseg * sizeof(struct kos_bus_seg);
            size_t const framing = sizeof(req) + sizeof(deadline) + segs;
            if (req.nseg > KOS_BUS_SEG_MAX or n < framing)
            {
                return -KOS_EINVAL;
            }
            memcpy(&deadline, msg + sizeof(req), sizeof(deadline));
            memcpy(seg, msg + sizeof(req) + sizeof(deadline), segs);
            if (not kos_badge_grants(badge, kickos::bus::request_rights(req, seg, req.nseg)))
            {
                return -KOS_EACCES;
            }

            uint32_t total = 0u;
            uint32_t written = 0u;
            for (uint8_t i = 0u; i < req.nseg; i++)
            {
                total += seg[i].len;
                if (not reads(seg[i]))
                {
                    written += seg[i].len;
                }
            }
            // Past the message is what the buffer still holds of another client.
            int32_t const bad = kos_i2c_seg_check(seg, req.nseg, total);
            if (bad != 0 or written != n - framing)
            {
                return -KOS_EINVAL;
            }
            // The bus of the program is its own, which has no limit, and `msg` holds no more.
            if (total > static_cast<uint32_t>(KOS_I2C_SERVED_LEN_MAX))
            {
                return -KOS_EMSGSIZE;
            }

            kos_monotonic_t until;
            until.ns = static_cast<int64_t>((static_cast<uint64_t>(deadline.hi) << 32) | deadline.lo);
            if (kickos::i2c::served_deadline_too_far(until))
            {
                return -KOS_EINVAL;
            }
            // Ahead of the device, which opens a closed bus.
            if (until.ns <= kos_monotonic_now().ns)
            {
                return -KOS_ETIMEDOUT;
            }
            struct kos_i2c_device dev;
            int32_t rc = device(&dev, req);
            if (rc < 0)
            {
                return rc;
            }

            unsigned char* const stream = msg + STREAM;
            uint32_t at = total;
            size_t from = n;
            for (uint8_t i = req.nseg; i > 0u; i--)
            {
                struct kos_bus_seg const& s = seg[i - 1u];
                at -= s.len;
                if (not reads(s))
                {
                    from -= s.len;
                    memmove(stream + at, msg + from, s.len);
                }
            }
            rc = kos_i2c_transfer(&dev, seg, req.nseg, stream, total, until, moved);
            if (rc < 0)
            {
                held_ = rc == -KOS_EBUSY;
                return rc;
            }
            size_t to = sizeof(struct kos_bus_rsp);
            for (uint8_t i = 0u; i < req.nseg; i++)
            {
                if (reads(seg[i]))
                {
                    memmove(msg + to, stream + at, seg[i].len);
                    to += seg[i].len;
                }
                at += seg[i].len;
            }
            return static_cast<int32_t>(to - sizeof(struct kos_bus_rsp));
        }

        int32_t act(uint32_t badge, unsigned char* msg, size_t n, uint32_t* moved)
        {
            struct kos_bus_req req;
            if (n < sizeof(req))
            {
                return -KOS_EINVAL;
            }
            memcpy(&req, msg, sizeof(req));
            if (req.proto != KOS_BUS_I2C or (req.op != KOS_BUS_OP_XFER and req.op != KOS_BUS_OP_CONFIG)
                or req.device != 0u or req.word_bits != 0u)
            {
                return -KOS_EINVAL;
            }
            if (not address_granted(badge, req))
            {
                return -KOS_EACCES;
            }
            if (req.op == KOS_BUS_OP_CONFIG)
            {
                if (n != sizeof(req) or req.nseg != 0u)
                {
                    return -KOS_EINVAL;
                }
                return rate(req, msg);
            }
            return transfer(req, badge, msg, n, moved);
        }

        // Answers the request in `msg` in place. Returns the reply's length.
        size_t serve(uint32_t badge, unsigned char* msg, size_t n)
        {
            uint32_t moved = 0u;
            int32_t const rc = act(badge, msg, n, &moved);
            struct kos_bus_rsp rsp = {};
            size_t len = sizeof(rsp);
            if (rc < 0)
            {
                rsp.status = static_cast<int16_t>(rc);
                rsp.len = static_cast<uint16_t>(moved);
            }
            else
            {
                rsp.len = static_cast<uint16_t>(rc);
                len += rsp.len;
            }
            memcpy(msg, &rsp, sizeof(rsp));
            return len;
        }

    public:
        void start(char const* name, char const* path)
        {
            name_ = name;
            int const served = kos_find_addresses(path, &addresses_, &address_count_);
            if (served != 0)
            {
                end(served);
            }
            int32_t const opened = open();
            if (opened != 0 and opened != -KOS_EBUSY)
            {
                end(opened);
            }
        }

        [[noreturn]] void run(char const* path)
        {
            kos_cap_t ep = KOS_CAP_NONE;
            int const served = kos_find_served(path, &ep);
            if (served != 0)
            {
                end(served);
            }
            struct kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
            unsigned char msg[KOS_EP_MSG_MAX];
            kos_reply_t client = KOS_REPLY_NONE;
            size_t answer = 0u;
            while (true)
            {
                if (held_)
                {
                    // The client has its answer before the recovery of the lines, which takes its time.
                    held_ = false;
                    (void)kos_reply(client, msg, answer);
                    client = KOS_REPLY_NONE;
                    answer = 0u;
                    (void)kos_i2c_bus_close(&bus_);
                    (void)open();
                }
                int32_t const n = kos_reply_recv(client, msg, kos_call_lens_pack(answer, sizeof(msg)), &opts);
                client = KOS_REPLY_NONE;
                answer = 0u;
                if (n >= 0)
                {
                    // A plain send is no request.
                    if (opts.info.reply_to != KOS_REPLY_NONE)
                    {
                        answer = serve(opts.info.badge, msg, static_cast<size_t>(n));
                        client = opts.info.reply_to;
                    }
                }
                else if (not kos::serve_transaction_failed(n))
                {
                    end(n);
                }
            }
        }

    private:
        struct kos_i2c_bus bus_ = {};
        char const* name_ = nullptr;
        uint16_t const* addresses_ = nullptr;
        uint32_t address_count_ = 0u;
        bool open_ = false;
        bool held_ = false; // by a device, as the last transfer found it
    };
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        end(-KOS_EINVAL);
    }
    Service service;
    service.start(argv[1], argv[2]);
    service.run(argv[2]);
}
