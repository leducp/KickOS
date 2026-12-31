// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// XMC4800/USIC0-CH1 SSC silicon validation through the SPI class <kickos/driver/spi.h>, run by the
// task's entry over the grants its composition hands it: in `xmcssc` a use of the `spi`
// program's /dev/spi0, in `xmcssc_own` (XMCSSC_LOCAL) the channel's window and its line. The data path is the
// engine's internal loop-back (DX0 = own transmitter), so every byte echoes with no external SPI
// device on the bench. In `xmcssc_own` a std::thread, passed nothing, reads the channel's
// configuration register through the task's window, as main does.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/libc/fmt.h>

#include <kickos/apps/spi_loopback.h>
#include <kickos/driver/spi.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if XMCSSC_LOCAL
#include <thread>
#endif

#if !KICKOS_HAVE_MPU
#error "xmcssc requires enforcement: build the board's base variant, not its flat one"
#endif

namespace
{
    // The client body, the same in both builds but for its last transfer.
    int run_client(kickos::apps::spi_loopback::Run& run, struct kos_spi_bus& bus)
    {
        // hz = 0 is the only rate this channel accepts: its baud profile is fixed at bring-up
        // and BRG also pins the clock polarity and phase, so kos_spi_device_open reports the
        // rate it read back rather than echoing a request it could not honour.
        struct kos_spi_device_config dcfg = {};
        dcfg.hz = 0u;
        dcfg.cs = 0u; // the board row's selo0, held across the frame
        dcfg.mode = 0u; // SPI mode 0, MSB first
        dcfg.word_bits = 8u;

        struct kos_spi_device dev;
        int32_t const open_rc = kos_spi_device_open(&dev, &bus, &dcfg);
        {
            char s[80];
            ksnprintf(s, sizeof(s), "[xmcssc] device open rc=%d achieved=%lu Hz\n",
                      static_cast<int>(open_rc), static_cast<unsigned long>(dev.hz));
            kos::print(s);
        }
        run.report("device open", open_rc, true);
        run.transfers(&dev);

#if XMCSSC_LOCAL
        // More than a served bus takes, with no deadline.
        {
            constexpr uint32_t LONG = 1000u;
            static unsigned char sent[LONG];
            static unsigned char got[LONG];
            for (uint32_t i = 0u; i < LONG; i++)
            {
                sent[i] = static_cast<unsigned char>((i >> 8) ^ i);
            }
            int32_t const rc = kos_spi_transfer(&dev, sent, got, LONG, KOS_NEVER);
            run.report("long transfer", rc, memcmp(sent, got, LONG) == 0);
        }
#else
        // Refused without clocking.
        {
            static unsigned char const big[KOS_SPI_SERVED_LEN_MAX + 1] = {};
            int32_t rc = 0;
            if (kos_spi_transfer(&dev, big, nullptr, sizeof(big), kickos::apps::spi_loopback::soon()) != -KOS_EMSGSIZE)
            {
                rc = -1;
            }
            run.report("oversized transfer refused", rc, true);
        }
#endif
        return run.verdict();
    }

#if XMCSSC_LOCAL
    constexpr uintptr_t CCFG_OFFSET = 0x04u; // RM Table 18-20: read-only, a bit for each protocol the channel has

    uint32_t ccfg()
    {
        uintptr_t const win = reinterpret_cast<uintptr_t>(kickos::apps::device("/raw/usic0/ch1").address);
        if (win == 0u)
        {
            return 0u;
        }
        return *reinterpret_cast<uint32_t volatile*>(win + CCFG_OFFSET);
    }

    // Static: a thread's stack is its own.
    uint32_t g_sibling_ccfg = 0;

    void sibling_read(kickos::apps::spi_loopback::Run& run)
    {
        std::thread sibling([] { g_sibling_ccfg = ccfg(); });
        sibling.join();
        uint32_t const mine = ccfg();
        run.report("std::thread reads the channel", 0, mine != 0 and g_sibling_ccfg == mine);
    }
#endif
}

int main(int, char**)
{
    kickos::apps::spi_loopback::Run run("xmcssc");
    struct kos_spi_bus bus = {};
#if XMCSSC_LOCAL
    run.report("bus open", kos_spi_bus_open(&bus, "/dev/spi0", nullptr), true);
    sibling_read(run);
#else
    run.report("bus connect", kos_spi_bus_connect(&bus, "/dev/spi0"), true);
#endif
    exit(run_client(run, bus));
}
