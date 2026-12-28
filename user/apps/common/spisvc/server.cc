// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An SPI bus with no controller behind it: it answers each byte with its complement, at half the rate
// asked. The two calls of the class that serve_one makes are this program's own.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/spi_service.h>

#include <stdint.h>

extern "C"
{
    int32_t kos_spi_device_open(struct kos_spi_device* d, struct kos_spi_bus* b,
                                struct kos_spi_device_config const* cfg)
    {
        d->bus = b;
        return static_cast<int32_t>(cfg->hz / 2u);
    }

    int32_t kos_spi_transfer(struct kos_spi_device*, struct kos_bus_seg const*, uint8_t, unsigned char* buf,
                             uint32_t len)
    {
        for (uint32_t i = 0u; i < len; i++)
        {
            buf[i] = static_cast<unsigned char>(~buf[i]);
        }
        return static_cast<int32_t>(len);
    }
}

int main(int, char**)
{
    constexpr uint32_t EVERY_SLOT_AND_RIGHT = 0xFFFFFFFFu;
    kos_cap_t const ep = kos_grant_endpoint("/svc/spi");
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
    kickos::spi::SlotTable slots;
    struct kos_spi_bus bus = {};
    unsigned char msg[KOS_EP_MSG_MAX];
    while (true)
    {
        opts.info.reply_cap = KOS_CAP_NONE;
        long const n = kos_reply_recv(KOS_CAP_NONE, msg, kos_call_lens_pack(0u, sizeof(msg)), &opts);
        if (n < 0 or opts.info.reply_cap == KOS_CAP_NONE)
        {
            continue;
        }
        size_t const len = kickos::spi::serve_one(&bus, slots, EVERY_SLOT_AND_RIGHT, msg, static_cast<size_t>(n));
        (void)kos_reply(opts.info.reply_cap, msg, len);
    }
}
