// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the tasks of the spishare composition share: the flash every one of them reads, and the report each
// makes to main.

#ifndef KICKOS_USER_APPS_COMMON_SPISHARE_SPISHARE_H
#define KICKOS_USER_APPS_COMMON_SPISHARE_SPISHARE_H

#include <kickos/apps/given.h>
#include <kickos/driver/spi.h>
#include <kickos/sys.h>

#include <stdint.h>

namespace spishare
{
    constexpr uint32_t CLIENTS = 4u; // the slave, imu, safety and fan

    // The longest a client of this composition keeps the bus.
    constexpr int64_t HOLD_MS = 100;

    struct Report
    {
        uint32_t good;   // identities read whole
        uint32_t bad;    // the others
        uint32_t waited; // begins that waited for another client's transaction
        int32_t rc;      // the first refusal, or 0
    };

    inline kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_after(kos_monotonic_now(), kos_ms(ms));
    }

    // Reads the flash's identity, a command of one byte that the flash answers with six, `rounds` times,
    // each cut into three transfers of one transaction with a sleep between them. QEMU's flash is selected
    // for good and counts the bytes alone, so a byte another client clocks inside moves every answer after it.
    class Eeprom
    {
    public:
        Eeprom()
        {
            struct kos_spi_device_config cfg = {};
            cfg.hz = 1000000u;
            cfg.cs = KOS_SPI_CS_NONE;
            note(kos_spi_bus_connect(&bus_, "/dev/spi0"));
            note(kos_spi_device_open(&device_, &bus_, &cfg));
        }

        void identities(uint32_t rounds, int64_t pause_ms)
        {
            for (uint32_t i = 0u; i < rounds and report_.rc == 0; i++)
            {
                identity(pause_ms);
                kos_sleep_for(kos_ms(1));
            }
        }

        struct kos_spi_device* device()
        {
            return &device_;
        }

        // Tells main, once the caller is done with the bus.
        void report()
        {
            struct Report sent = report_;
            (void)kos_call(kickos::apps::endpoint("/svc/verdict"), &sent, sizeof(sent), sizeof(sent), KOS_NEVER);
        }

    private:
        void note(int32_t rc)
        {
            if (rc < 0 and report_.rc == 0)
            {
                report_.rc = rc;
            }
        }

        bool piece(uint8_t* buf, uint32_t len)
        {
            // The deadline of the transaction bounds it.
            int32_t const rc = kos_spi_transfer(&device_, buf, buf, len, KOS_NEVER);
            note(rc);
            return rc == 0;
        }

        void identity(int64_t pause_ms)
        {
            uint8_t command[1] = {0x9Fu};
            uint8_t head[2] = {};
            uint8_t tail[4] = {};
            kos_monotonic_t const asked = kos_monotonic_now();
            // Four clients: at most one transaction of each other one, and the caller's own.
            kos::SpiTransaction const held(device_, in_ms(4 * HOLD_MS));
            note(held.status());
            if (held.status() != 0)
            {
                return;
            }
            if (kos_monotonic_now().ns - asked.ns >= 1000000)
            {
                report_.waited++;
            }
            bool ok = piece(command, sizeof(command));
            kos_sleep_for(kos_ms(pause_ms));
            ok = piece(head, sizeof(head)) and ok;
            kos_sleep_for(kos_ms(pause_ms));
            ok = piece(tail, sizeof(tail)) and ok;
            if (ok and head[0] == 0x20u and head[1] == 0x20u and tail[0] == 0x15u)
            {
                report_.good++;
            }
            else
            {
                report_.bad++;
            }
        }

        struct kos_spi_bus bus_ = {};
        struct kos_spi_device device_ = {};
        struct Report report_ = {};
    };
}

#endif
