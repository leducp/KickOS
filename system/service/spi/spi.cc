// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI bus service, a program: spi <the bus> <the path it serves>. It opens the one and serves
// <kickos/sys/bus.h> on the other. Each request carries the setting of its device and names a chip select its
// client's badge grants. It ends, with the errno as its status, where it cannot start.

#include <kickos/driver/spi.h>
#include <kickos/driver/spi_calls.h> // served_deadline_too_far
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
    static_assert(KOS_SPI_CS_NONE == KOS_BADGE_SELECT_BITS - 1u,
                  "the last of a badge's chip selects stands for none");

    [[noreturn]] void end(int32_t error)
    {
        exit(-error);
    }

    bool select_granted(uint32_t badge, uint8_t cs)
    {
        return cs < KOS_BADGE_SELECT_BITS and ((badge >> cs) & 1u) != 0u;
    }

    // On main's stack, not in globals: on the sim several kernels share one copy of a program's globals.
    class Service
    {
        // A client holds the bus from its BEGIN to its END or to its deadline.
        bool held() const
        {
            return holder_ != KOS_BADGE_NONE;
        }

        // Returns 0, or what ended the transaction before.
        int32_t release()
        {
            holder_ = KOS_BADGE_NONE;
            return kos_spi_end(&held_);
        }

        // The deadline behind the header of a request: 0 with it in `until`, or the refusal.
        static int32_t deadline_of(unsigned char const* msg, size_t n, kos_monotonic_t* until)
        {
            struct kos_bus_deadline deadline;
            if (n < sizeof(struct kos_bus_req) + sizeof(deadline))
            {
                return -KOS_EINVAL;
            }
            memcpy(&deadline, msg + sizeof(struct kos_bus_req), sizeof(deadline));
            until->ns = static_cast<int64_t>((static_cast<uint64_t>(deadline.hi) << 32) | deadline.lo);
            if (kickos::spi::served_deadline_too_far(*until))
            {
                return -KOS_EINVAL;
            }
            return 0;
        }

        // Returns the bytes that follow the reply header. The message bounds their number.
        int32_t transfer(struct kos_spi_device* dev, unsigned char* msg, size_t n)
        {
            kos_monotonic_t until;
            int32_t rc = deadline_of(msg, n, &until);
            if (rc != 0)
            {
                return rc;
            }
            size_t const framing = sizeof(struct kos_bus_req) + sizeof(struct kos_bus_deadline);
            uint32_t const len = static_cast<uint32_t>(n - framing);
            unsigned char* const data = msg + sizeof(struct kos_bus_rsp);
            memmove(data, msg + framing, len);
            rc = kos_spi_transfer(dev, data, data, len, until);
            if (rc != 0)
            {
                return rc;
            }
            return static_cast<int32_t>(len);
        }

        int32_t begin(struct kos_spi_device const& dev, uint32_t badge, unsigned char const* msg, size_t n)
        {
            int32_t rc = deadline_of(msg, n, &until_);
            if (rc != 0)
            {
                return rc;
            }
            held_ = dev;
            rc = kos_spi_begin(&held_, until_);
            if (rc == 0)
            {
                holder_ = badge;
            }
            return rc;
        }

        int32_t cs_find(uint32_t badge, unsigned char* msg, size_t n)
        {
            if (n == sizeof(struct kos_bus_req) or msg[n - 1u] != 0u)
            {
                return -KOS_EINVAL;
            }
            uint8_t cs = KOS_SPI_CS_NONE;
            int32_t const rc =
                kos_spi_cs_find(&bus_, reinterpret_cast<char const*>(msg + sizeof(struct kos_bus_req)), &cs);
            if (rc != 0)
            {
                return rc;
            }
            if (not select_granted(badge, cs))
            {
                return -KOS_EACCES;
            }
            msg[sizeof(struct kos_bus_rsp)] = cs;
            return sizeof(cs);
        }

        // A request of the client that holds the bus, on the device of its BEGIN whatever setting it names.
        int32_t serve_holder(struct kos_bus_req const& req, unsigned char* msg, size_t n)
        {
            if (req.op == KOS_BUS_OP_XFER)
            {
                return transfer(&held_, msg, n);
            }
            if (req.op == KOS_BUS_OP_END)
            {
                return release();
            }
            return -KOS_EINVAL;
        }

        int32_t serve_any(struct kos_bus_req const& req, uint32_t badge, unsigned char* msg, size_t n)
        {
            if (req.op == KOS_BUS_OP_CS_FIND)
            {
                return cs_find(badge, msg, n);
            }
            struct kos_spi_device_config cfg = {};
            cfg.hz = req.hz;
            cfg.cs = req.device;
            cfg.mode = req.mode;
            cfg.word_bits = req.word_bits;
            struct kos_spi_device dev = {};
            int32_t const rc = kos_spi_device_open(&dev, &bus_, &cfg);
            if (rc != 0)
            {
                return rc;
            }
            switch (req.op)
            {
                case KOS_BUS_OP_XFER:
                {
                    return transfer(&dev, msg, n);
                }
                case KOS_BUS_OP_CONFIG:
                {
                    memcpy(msg + sizeof(struct kos_bus_rsp), &dev.hz, sizeof(dev.hz));
                    return sizeof(dev.hz);
                }
                case KOS_BUS_OP_BEGIN:
                {
                    return begin(dev, badge, msg, n);
                }
                default:
                {
                    return -KOS_EPERM; // an END of nothing
                }
            }
        }

        // 0, or the refusal of a request that names no op of this bus, or one or a device its badge does not grant.
        int32_t admit(struct kos_bus_req* req, uint32_t badge, unsigned char const* msg, size_t n) const
        {
            if (n < sizeof(*req))
            {
                return -KOS_EINVAL;
            }
            memcpy(req, msg, sizeof(*req));
            if (req->proto != KOS_BUS_SPI or req->op > KOS_BUS_OP_CS_FIND or req->addr != 0u or req->nseg != 0u)
            {
                return -KOS_EINVAL;
            }
            bool const by_name = req->op == KOS_BUS_OP_CS_FIND;
            if ((not by_name and not select_granted(badge, req->device))
                or not kos_badge_grants(badge, kickos::bus::request_rights(*req, nullptr, 0u)))
            {
                return -KOS_EACCES;
            }
            return 0;
        }

        // Answers the request in `msg` in place. Returns the reply's length.
        size_t serve(uint32_t badge, unsigned char* msg, size_t n)
        {
            struct kos_bus_req req = {};
            int32_t rc = -KOS_EPERM;
            if (not held() or badge == holder_)
            {
                rc = admit(&req, badge, msg, n);
                if (rc == 0 and held())
                {
                    rc = serve_holder(req, msg, n);
                }
                else if (rc == 0)
                {
                    rc = serve_any(req, badge, msg, n);
                }
                // The client takes every failure as the end of its transaction.
                if (rc < 0 and held())
                {
                    (void)release();
                }
            }
            struct kos_bus_rsp rsp = {};
            rsp.status = static_cast<int16_t>(rc);
            if (rc > 0)
            {
                rsp.status = 0;
                rsp.len = static_cast<uint16_t>(rc);
            }
            memcpy(msg, &rsp, sizeof(rsp));
            return sizeof(rsp) + rsp.len;
        }

    public:
        void start(char const* name)
        {
            int32_t const opened = kos_spi_bus_open(&bus_, name, nullptr);
            if (opened != 0)
            {
                end(opened);
            }
        }

        [[noreturn]] void run(char const* path)
        {
            kos_cap_t every = KOS_CAP_NONE;
            int const served = kos_find_served(path, &every);
            if (served != 0)
            {
                end(served);
            }
            kos_cap_t hold = KOS_CAP_NONE;
            (void)kos_find_hold(path, &hold); // there is one where a use names a chip select, and only it holds the bus
            unsigned char msg[KOS_EP_MSG_MAX];
            kos_reply_t client = KOS_REPLY_NONE;
            size_t answer = 0u;
            while (true)
            {
                // Checked here and not left to the receive, which takes a message already queued past its deadline.
                if (held() and until_.ns <= kos_monotonic_now().ns)
                {
                    (void)release();
                }
                struct kos_reply_recv_opts opts;
                kos_reply_recv_opts_init(&opts, every, 0u, KOS_NEVER);
                if (held())
                {
                    // The other clients wait on the first endpoint, in the kernel's queue.
                    kos_reply_recv_opts_init(&opts, hold, 0u, until_);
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
                else if (n != -KOS_ETIMEDOUT and not kos::serve_transaction_failed(n))
                {
                    end(n);
                }
            }
        }

    private:
        struct kos_spi_bus bus_ = {};
        uint32_t holder_ = KOS_BADGE_NONE;
        kos_monotonic_t until_ = {}; // of the transaction
        struct kos_spi_device held_ = {}; // what kos_spi_begin was called with, so it stays in place
    };
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        end(-KOS_EINVAL);
    }
    Service service;
    service.start(argv[1]);
    service.run(argv[2]);
}
