// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client of the SPI class <kickos/driver/spi.h> on a bus whose output is looped back to its
// input: transfers that must read back what they sent. FAIL is a refused open or a transfer that was
// refused or did not end, MISMATCH a completed one that read back the wrong bytes.

#ifndef KICKOS_APPS_SPI_LOOPBACK_H
#define KICKOS_APPS_SPI_LOOPBACK_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

#include <kickos/driver/spi.h>

namespace kickos::apps::spi_loopback
{
    // A deadline that either kind of bus takes.
    inline kos_monotonic_t soon()
    {
        return kos_after(kos_monotonic_now(), kos_ms(KOS_SPI_SERVED_DEADLINE_MAX_MS));
    }

    class Run
    {
    public:
        explicit Run(char const* tag)
            : tag_(tag)
        {
        }

        // <rc> is 0 for a step that did what it had to, <echoed> whether the right bytes came back.
        void report(char const* label, int32_t rc, bool echoed)
        {
            char s[96];
            if (rc != 0)
            {
                fails_++;
                ksnprintf(s, sizeof(s), "[%s] %s: FAIL (rc=%d)\n", tag_, label,
                          static_cast<int>(rc));
            }
            else if (not echoed)
            {
                mismatches_++;
                ksnprintf(s, sizeof(s), "[%s] %s: MISMATCH\n", tag_, label);
            }
            else
            {
                ksnprintf(s, sizeof(s), "[%s] %s: PASS\n", tag_, label);
            }
            kos::print(s);
        }

        void transfers(struct kos_spi_device* dev)
        {
            {
                unsigned char const pattern[] = {0xA5u, 0x3Cu, 0x00u, 0xFFu};
                int32_t rc = 0;
                bool echoed = true;
                for (unsigned i = 0; i < sizeof(pattern) and rc == 0; i++)
                {
                    unsigned char got = static_cast<unsigned char>(~pattern[i]);
                    rc = kos_spi_transfer(dev, &pattern[i], &got, 1u, soon());
                    if (got != pattern[i])
                    {
                        echoed = false;
                    }
                }
                report("single-byte loopback", rc, echoed);
            }

            // Longer than the K64F's 4-word transmit FIFO, so its refill loop runs.
            {
                unsigned char const tx[5] = {0x11u, 0x22u, 0x33u, 0x44u, 0x55u};
                unsigned char rx[sizeof(tx)] = {};
                int32_t const rc = kos_spi_transfer(dev, tx, rx, sizeof(tx), soon());
                report("multi-byte loopback", rc, memcmp(rx, tx, sizeof(tx)) == 0);
            }

            // Nothing to send: zeros go out.
            {
                unsigned char const zeros[4] = {};
                unsigned char rx[sizeof(zeros)] = {0xA5u, 0xA5u, 0xA5u, 0xA5u};
                int32_t const rc = kos_spi_transfer(dev, nullptr, rx, sizeof(rx), soon());
                report("zero-tx loopback", rc, memcmp(rx, zeros, sizeof(rx)) == 0);
            }

            {
                unsigned char const tx[7] = {0x03u, 0x00u, 0x64u, 0u, 0u, 0u, 0u};
                unsigned char buf[sizeof(tx)];
                memcpy(buf, tx, sizeof(tx));
                int32_t const rc = kos_spi_transfer(dev, buf, buf, sizeof(buf), soon());
                report("one buffer both ways", rc, memcmp(buf, tx, sizeof(tx)) == 0);
            }

            // The chip select stays down from the first transfer to the kos_spi_end.
            {
                unsigned char const tx[7] = {0x03u, 0x00u, 0x64u, 0x5Au, 0xC3u, 0x0Fu, 0xF0u};
                constexpr uint32_t COMMAND = 2u;
                unsigned char rx[sizeof(tx) - COMMAND] = {};
                int32_t rc = kos_spi_begin(dev, soon());
                if (rc == 0)
                {
                    rc = kos_spi_transfer(dev, tx, nullptr, COMMAND, soon());
                    int32_t const tail = kos_spi_transfer(dev, tx + COMMAND, rx, sizeof(rx), soon());
                    int32_t const ended = kos_spi_end(dev);
                    if (rc == 0)
                    {
                        rc = tail;
                    }
                    if (rc == 0)
                    {
                        rc = ended;
                    }
                }
                report("two transfers in a transaction", rc, memcmp(rx, tx + COMMAND, sizeof(rx)) == 0);
            }
        }

        // Prints the verdict of every step reported. Returns the task's exit status.
        int verdict() const
        {
            char const* text = "PASS (the SPI bus echoes tx == rx)";
            int status = 0;
            if (fails_ != 0)
            {
                text = "FAIL (see per-case lines above)";
                status = 1;
            }
            else if (mismatches_ != 0)
            {
                text = "MISMATCH (every transfer completed, rx != tx)";
                status = 1;
            }
            char s[80];
            ksnprintf(s, sizeof(s), "[%s] loopback %s\n", tag_, text);
            kos::print(s);
            return status;
        }

    private:
        char const* tag_;
        int fails_ = 0;
        int mismatches_ = 0;
    };
}

#endif
