// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The I2C bus service, a program: i2c <the bus> <the path it serves>. It opens the one and serves
// <kickos/sys/bus.h> on the other. Each request is a whole transfer and carries the address and the rate of its
// device, an address its client's badge grants. It ends, with the errno as its status, where it cannot start.

#include <kickos/driver/i2c.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/bus_rights.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/server.h>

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

        int32_t rate(struct kos_bus_req const& req)
        {
            struct kos_i2c_device dev;
            int32_t const rc = device(&dev, req);
            if (rc != 0)
            {
                return rc;
            }
            return static_cast<int32_t>(dev.hz);
        }

        // `*data` is the length of what an answer carries behind its result.
        int32_t transfer(struct kos_bus_req const& req, uint32_t badge, unsigned char* msg, size_t n,
                         size_t* data)
        {
            struct kos_bus_seg seg[KOS_BUS_SEG_MAX];
            size_t const segs = req.nseg * sizeof(struct kos_bus_seg);
            size_t const framing = sizeof(req) + sizeof(kos_monotonic_t) + segs;
            if (req.nseg > KOS_BUS_SEG_MAX or n < framing)
            {
                return -KOS_EINVAL;
            }
            memcpy(seg, msg + sizeof(req) + sizeof(kos_monotonic_t), segs);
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

            // Ahead of the device, which opens a closed bus.
            kos_monotonic_t until;
            int32_t rc = kos_request_deadline(msg + sizeof(req), KOS_I2C_SERVED_DEADLINE_MAX_MS, &until);
            if (rc != 0)
            {
                return rc;
            }
            struct kos_i2c_device dev;
            rc = device(&dev, req);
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
            uint32_t moved = 0u;
            rc = kos_i2c_transfer(&dev, seg, req.nseg, stream, total, until, &moved);
            if (rc < 0)
            {
                held_ = rc == -KOS_EBUSY;
                memcpy(msg + KOS_ANSWER_DATA, &moved, sizeof(moved));
                *data = sizeof(moved);
                return rc;
            }
            size_t to = KOS_ANSWER_DATA;
            for (uint8_t i = 0u; i < req.nseg; i++)
            {
                if (reads(seg[i]))
                {
                    memmove(msg + to, stream + at, seg[i].len);
                    to += seg[i].len;
                }
                at += seg[i].len;
            }
            *data = to - KOS_ANSWER_DATA;
            return static_cast<int32_t>(total);
        }

        int32_t act(uint32_t badge, unsigned char* msg, size_t n, size_t* data)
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
                return rate(req);
            }
            return transfer(req, badge, msg, n, data);
        }

        // Answers the request in `msg` in place. Returns the reply's length.
        size_t serve(uint32_t badge, unsigned char* msg, size_t n)
        {
            size_t data = 0u;
            int32_t const rc = act(badge, msg, n, &data);
            return kos_answer_put(msg, rc, data);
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
            struct kos_server s;
            kos_server_open(&s, path);
            unsigned char msg[KOS_EP_MSG_MAX];
            while (true)
            {
                if (held_)
                {
                    // The client has its answer before the recovery of the lines, which takes its time.
                    held_ = false;
                    (void)kos_reply(s.client, msg, s.answer);
                    s.client = KOS_REPLY_NONE;
                    (void)kos_i2c_bus_close(&bus_);
                    (void)open();
                }
                kos_server_next(&s, msg, sizeof(msg));
                // A plain send is no request.
                if (s.client != KOS_REPLY_NONE)
                {
                    s.answer = serve(s.in.badge, msg, s.in.len);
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
