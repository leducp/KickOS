// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client of the SPI class <kickos/driver/spi.h> on a bus whose output is looped back to its
// input: four transfers that must read back what they sent. FAIL is a refused open or a transfer
// that did not move every byte, MISMATCH a completed one that read back the wrong bytes.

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
    // 0 for a transfer that moved all <len> bytes, else nonzero: the count, or -1 for none.
    inline int32_t xfer_rc(int32_t n, size_t len)
    {
        if (n == static_cast<int32_t>(len))
        {
            return 0;
        }
        if (n == 0)
        {
            return -1;
        }
        return n;
    }

    // The furthest deadline the class takes.
    inline kos_monotonic_t deadline()
    {
        return kos_after(kos_monotonic_now(), kos_ms(KOS_SPI_DEADLINE_MAX_MS));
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
                struct kos_bus_seg seg = {1u, 0u, 0u};
                int32_t rc = 0;
                bool echoed = true;
                for (unsigned i = 0; i < sizeof(pattern) and rc == 0; i++)
                {
                    unsigned char buf[1] = {pattern[i]};
                    rc = xfer_rc(kos_spi_transfer(dev, &seg, 1u, buf, 1u, deadline()), 1u);
                    if (buf[0] != pattern[i])
                    {
                        echoed = false;
                    }
                }
                report("single-byte loopback", rc, echoed);
            }

            // Longer than the K64F's 4-word transmit FIFO, so its refill loop runs.
            {
                unsigned char const tx[5] = {0x11u, 0x22u, 0x33u, 0x44u, 0x55u};
                struct kos_bus_seg const seg = {static_cast<uint16_t>(sizeof(tx)), 0u, 0u};
                echo("multi-byte loopback", dev, &seg, 1u, tx, sizeof(tx));
            }

            {
                unsigned char const tx[4] = {0u, 0u, 0u, 0u};
                struct kos_bus_seg const seg = {static_cast<uint16_t>(sizeof(tx)), 0u, 0u};
                echo("zero-tx loopback", dev, &seg, 1u, tx, sizeof(tx));
            }

            // The class returns EVERY full-duplex byte, so the read phase is the tail of the same
            // buffer.
            {
                unsigned char const tx[7] = {0x03u, 0x00u, 0x64u, 0u, 0u, 0u, 0u};
                struct kos_bus_seg const seg[2] = {{3u, 0u, 0u}, {4u, 0u, 0u}};
                echo("two-segment transaction (one CS bracket)", dev, seg, 2u, tx, sizeof(tx));
            }

            // The chip select stays down from the first transfer to the kos_spi_end.
            {
                unsigned char const tx[7] = {0x03u, 0x00u, 0x64u, 0x5Au, 0xC3u, 0x0Fu, 0xF0u};
                struct kos_bus_seg const seg[2] = {{2u, 0u, 0u}, {5u, 0u, 0u}};
                unsigned char buf[sizeof(tx)];
                memcpy(buf, tx, sizeof(tx));
                int32_t rc = kos_spi_begin(dev, deadline());
                if (rc == 0)
                {
                    rc = xfer_rc(kos_spi_transfer(dev, &seg[0], 1u, buf, 2u, deadline()), 2u);
                    int32_t const tail = xfer_rc(kos_spi_transfer(dev, &seg[1], 1u, buf + 2, 5u, deadline()), 5u);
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
                report("two transfers in a transaction", rc, memcmp(buf, tx, sizeof(tx)) == 0);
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
        static constexpr size_t ECHO_MAX = 8;

        void echo(char const* label, struct kos_spi_device* dev, struct kos_bus_seg const* seg,
                  uint8_t segs, unsigned char const* tx, size_t len)
        {
            unsigned char buf[ECHO_MAX];
            memcpy(buf, tx, len);
            int32_t const n = kos_spi_transfer(dev, seg, segs, buf, static_cast<uint32_t>(len), deadline());
            report(label, xfer_rc(n, len), memcmp(buf, tx, len) == 0);
        }

        char const* tag_;
        int fails_ = 0;
        int mismatches_ = 0;
    };
}

#endif
