// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// XMC4800/USIC0-CH1 SSC silicon validation through the SPI class <kickos/driver/spi.h>, run by the
// task's entry over the grants its composition hands it. Built BOTH WAYS from this one source: in
// `xmcssc_local` (XMCSSC_LOCAL) the client owns the channel window and its line and links the local
// engine, and in `xmcssc` the same calls marshal onto the packaged xmcssc service endpoint. The
// data path is the engine's internal loop-back (DX0 = own transmitter), so every byte echoes with
// no external SPI device on the bench.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/libc/fmt.h>

#include <kickos/apps/spi_loopback.h>
#include <kickos/driver/spi.h>

#include <stdint.h>
#include <stdlib.h>

#if !KICKOS_HAVE_MPU
#error "xmcssc requires enforcement: build the board's base variant, not its flat one"
#endif

namespace
{
    // The single device on the bench's bus; a slot is per device and stays < KOS_BUS_DEV_MAX.
    constexpr uint8_t SPI_SLOT = 0u;

#if XMCSSC_LOCAL
    constexpr uint32_t U0C1_WINDOW = 0x200u;
#endif

    // The client body, IDENTICAL in both builds below the bus config it is handed.
    int run_client(struct kos_spi_bus_config const* bcfg_in)
    {
        struct kos_spi_bus_config bcfg = *bcfg_in;
        struct kos_spi_bus bus;
        int32_t const brc = kos_spi_bus_open(&bus, "/dev/spi0", &bcfg);
        kickos::apps::spi_loopback::Run run("xmcssc");
        run.report("bus open", brc, true);

        // hz = 0 is the only rate this channel accepts: its baud profile is fixed at bring-up
        // and BRG also pins the clock polarity and phase, so kos_spi_device_open reports the
        // rate it read back rather than echoing a request it could not honour.
        struct kos_spi_device_config dcfg;
        dcfg.hz = 0u;
        dcfg.slot = SPI_SLOT;
        dcfg.mode = 0u; // SPI mode 0, MSB first
        dcfg.word_bits = 8u;
        dcfg.cs_policy = KOS_BUS_CS_HW; // hardware MSLS/SELO0, held across the frame
        dcfg.cs_index = 0u;             // SELO0, the channel's only CS line
        dcfg.rsv[0] = 0u;
        dcfg.rsv[1] = 0u;
        dcfg.rsv[2] = 0u;

        struct kos_spi_device dev;
        int32_t const hz = kos_spi_device_open(&dev, &bus, &dcfg);
        {
            char s[80];
            ksnprintf(s, sizeof(s), "[xmcssc] device open rc=%d achieved=%lu Hz\n",
                      static_cast<int>(hz), static_cast<unsigned long>(dev.hz));
            kos::print(s);
        }
        int32_t open_rc = 0;
        if (hz <= 0)
        {
            open_rc = -1;
        }
        run.report("device open", open_rc, true);
        run.transfers(&dev);

        // The API's own ceiling: refused, in every implementation, without clocking.
        {
            unsigned char buf[8] = {0};
            struct kos_bus_seg seg = {static_cast<uint16_t>(KOS_SPI_XFER_MAX + 1), 0u, 0u};
            int32_t const n =
                kos_spi_transfer(&dev, &seg, 1u, buf, static_cast<uint32_t>(KOS_SPI_XFER_MAX) + 1u);
            int32_t rc = 0;
            if (n != -KOS_EINVAL)
            {
                rc = -1;
            }
            run.report("oversized transfer refused", rc, true);
        }
        return run.verdict();
    }
}

int main(int, char**)
{
    struct kos_spi_bus_config bcfg;
    bcfg.notify_bit = 0;
#if XMCSSC_LOCAL
    // The client owns the channel: the window and the USIC0 line its composition grants, and a
    // notification it binds the line to.
    kos_window_t const window = kos_grant_mmio("/raw/usic0/ch1");
    kos_line_t const line = kos_grant_irq("irq");
    uintptr_t const win = reinterpret_cast<uintptr_t>(kos_window_addr(window));
    if (win == 0u or kos_window_size(window) < U0C1_WINDOW or line.cap == KOS_CAP_NONE)
    {
        kos::print("[xmcssc] ERROR: no /raw/usic0/ch1 window or irq line\n");
        exit(1);
    }
    kos_cap_t note = KOS_CAP_NONE;
    int rc = kos_notify_create(&note);
    if (rc == 0)
    {
        rc = kos_notify_bind(note);
    }
    if (rc == 0)
    {
        rc = kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, line.cap, note, 0, nullptr);
    }
    if (rc != 0)
    {
        char e[64];
        ksnprintf(e, sizeof(e), "[xmcssc] ERROR: the line's notification rc %d\n", rc);
        kos::print(e);
        exit(1);
    }
    bcfg.irq = line.cap;
    bcfg.notify = note;
    bcfg.irq_index = line.index;
#else
    bcfg.irq = KOS_CAP_NONE;
    bcfg.notify = KOS_CAP_NONE;
    bcfg.irq_index = 0u;
#endif
    exit(run_client(&bcfg));
}
