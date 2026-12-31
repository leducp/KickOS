// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The sensor task for the XMC4800 Relax Kit: a CLIENT of the SPI bus service and the SERVER of
// /svc/sensor. Its "measurement" is a counter clocked through the bus's internal loopback, which
// is what lets this example run on a bare Relax Kit. It holds no authority, no device window
// and no line: the bus service owns the channel, and the composition is the only place that
// says so.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/driver/spi.h>

#include "sample.h"

#include <stdint.h>

namespace
{
    // Mode 0, hardware chip select: the only profile the XMC SSC channel accepts, its rate
    // and clock phase being fixed when the service brings the channel up.
    constexpr char SENSOR[] = "selo0"; // the chip select, as the board file names it

    // The loopback returns what was sent, so a counter stands in for a changing reading.
    uint32_t measure(struct kos_spi_device* dev, uint32_t counter, bool* ok)
    {
        unsigned char const sent[4] = {
            static_cast<unsigned char>(counter >> 0),
            static_cast<unsigned char>(counter >> 8),
            static_cast<unsigned char>(counter >> 16),
            static_cast<unsigned char>(counter >> 24),
        };
        unsigned char buf[sizeof(sent)] = {};
        // The bus serves other tasks too, so the deadline is mandatory: it covers the wait for our turn.
        kos_monotonic_t const until = kos_after(kos_monotonic_now(), kos_ms(100));
        *ok = kos_spi_transfer(dev, sent, buf, sizeof(buf), until) == 0;
        return (static_cast<uint32_t>(buf[0]) << 0) |
               (static_cast<uint32_t>(buf[1]) << 8) |
               (static_cast<uint32_t>(buf[2]) << 16) |
               (static_cast<uint32_t>(buf[3]) << 24);
    }
}

int main(int, char**)
{
    // Delegated by the init before this task ran; the name is the path the composition
    // declares. A name this task was not given is refused with -KOS_EACCES, and one the composition
    // does not have with -KOS_ENOENT.
    kos_cap_t served = KOS_CAP_NONE;
    // Declared shared memory, mapped by the init before this task ran, never by hand.
    struct kos_window shared;
    if (kos_find_served("/svc/sensor", &served) != 0 or kos_find_memory("/shm/history", &shared) != 0
        or shared.size < sizeof(history))
    {
        return 0;
    }
    auto const hist = static_cast<history*>(shared.address);

    struct kos_spi_bus bus;
    struct kos_spi_device dev;
    struct kos_spi_device_config dcfg = {};
    dcfg.mode = 0u;
    // Two levels: the bus, which another task serves here, then one device on it, with its own
    // chip select and profile. A failure is a dead sensor: returning ends the task, and
    // the restart policy in the composition decides what happens next.
    if (kos_spi_bus_connect(&bus, "/dev/spi0") != 0)
    {
        return 0;
    }
    if (kos_spi_cs_find(&bus, SENSOR, &dcfg.cs) != 0)
    {
        return 0;
    }
    // dev.hz is then the clock rate the device will actually run at.
    if (kos_spi_device_open(&dev, &bus, &dcfg) != 0)
    {
        return 0;
    }

    uint32_t counter = 0;
    struct kos_reply_recv_opts opts;
    kos_reply_t reply = KOS_REPLY_NONE;
    struct sample s = {};
    while (true)
    {
        kos_reply_recv_opts_init(&opts, served, 0u, KOS_NEVER);
        int32_t const n = kos_reply_recv(reply, &s, kos_call_lens_pack(sizeof(s), 0u), &opts);
        reply = KOS_REPLY_NONE;
        if (kos::serve_transaction_failed(n))
        {
            continue;
        }
        if (n < 0)
        {
            return 0;
        }
        reply = opts.info.reply_to;

        bool ok = false;
        s.value = measure(&dev, counter++, &ok);
        s.error = -KOS_EIO;
        if (ok)
        {
            s.error = 0;
            history_append(hist, s.value);
        }
    }
}
