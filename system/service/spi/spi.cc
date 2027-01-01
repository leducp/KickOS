// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI bus service, a program: spi <the bus> <the path it serves>. It opens the one and serves
// <kickos/sys/bus.h> on the other. Each request carries the setting of its device and names a chip select its
// client's badge grants. It ends, with the errno as its status, where it cannot start.

#include <kickos/driver/spi.h>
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
    static_assert(KOS_SPI_CS_NONE == KOS_BADGE_SELECT_BITS - 1u,
                  "the last of a badge's chip selects stands for none");

    // Of a request with a deadline.
    constexpr size_t FRAMING = sizeof(struct kos_bus_req) + sizeof(kos_monotonic_t);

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
            if (n < FRAMING)
            {
                return -KOS_EINVAL;
            }
            return kos_request_deadline(msg + sizeof(struct kos_bus_req), KOS_SPI_SERVED_DEADLINE_MAX_MS, until);
        }

        // `*data` is the length of what an answer carries behind its result.
        int32_t transfer(struct kos_spi_device* dev, unsigned char* msg, size_t n, size_t* data)
        {
            kos_monotonic_t until;
            int32_t rc = deadline_of(msg, n, &until);
            if (rc != 0)
            {
                return rc;
            }
            uint32_t const len = static_cast<uint32_t>(n - FRAMING);
            unsigned char* const bytes = msg + KOS_ANSWER_DATA;
            memmove(bytes, msg + FRAMING, len);
            rc = kos_spi_transfer(dev, bytes, bytes, len, until);
            if (rc != 0)
            {
                return rc;
            }
            *data = len;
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

        int32_t cs_find(uint32_t badge, unsigned char const* msg, size_t n)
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
            return cs;
        }

        // A request of the client that holds the bus, on the device of its BEGIN whatever setting it names.
        int32_t serve_holder(struct kos_bus_req const& req, unsigned char* msg, size_t n, size_t* data)
        {
            if (req.op == KOS_BUS_OP_XFER)
            {
                return transfer(&held_, msg, n, data);
            }
            if (req.op == KOS_BUS_OP_END)
            {
                return release();
            }
            return -KOS_EINVAL;
        }

        int32_t serve_any(struct kos_bus_req const& req, uint32_t badge, unsigned char* msg, size_t n,
                          size_t* data)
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
                    return transfer(&dev, msg, n, data);
                }
                case KOS_BUS_OP_CONFIG:
                {
                    return static_cast<int32_t>(dev.hz);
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
            size_t data = 0u;
            int32_t rc = -KOS_EPERM;
            if (not held() or badge == holder_)
            {
                rc = admit(&req, badge, msg, n);
                if (rc == 0 and held())
                {
                    rc = serve_holder(req, msg, n, &data);
                }
                else if (rc == 0)
                {
                    rc = serve_any(req, badge, msg, n, &data);
                }
                // The client takes every failure as the end of its transaction.
                if (rc < 0 and held())
                {
                    (void)release();
                }
            }
            return kos_answer_put(msg, rc, data);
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
            struct kos_server s;
            kos_server_open(&s, path);
            kos_cap_t const every = s.in.ep;
            kos_cap_t hold = KOS_CAP_NONE;
            (void)kos_find_hold(path, &hold); // there is one where a use names a chip select, and only it holds the bus
            unsigned char msg[KOS_EP_MSG_MAX];
            while (true)
            {
                // Checked here and not left to the receive, which takes a message already queued past its deadline.
                if (held() and until_.ns <= kos_monotonic_now().ns)
                {
                    (void)release();
                }
                s.in.until = KOS_NEVER;
                s.in.ep = every;
                if (held())
                {
                    // The other clients wait on the first endpoint, in the kernel's queue.
                    s.in.until = until_;
                    s.in.ep = hold;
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
