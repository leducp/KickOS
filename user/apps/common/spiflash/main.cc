// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Reads a serial flash on /dev/spi0 through the SPI class: its JEDEC identity, then its first bytes,
// which it prints for whoever knows what the flash holds. SPIFLASH_LOCAL says that the task drives the
// controller itself, and not the packaged service.
//
// QEMU's flash is selected for good, so only the count of bytes ends a command there: the identity's
// after six, and a read's never, which makes it the last command.

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/apps/spi_own_line.h>
#include <kickos/driver/spi.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    constexpr uint8_t READ_IDENTITY = 0x9Fu;
    constexpr uint8_t READ_DATA = 0x03u;
    constexpr uint32_t ADDRESS = 0x0001F3u;
    constexpr uint32_t COMMAND_BYTES = 4u; // a command and its address
    constexpr uint32_t ID_BYTES = 3u;
    constexpr uint32_t DATA_BYTES = KOS_SPI_XFER_MAX - COMMAND_BYTES;
    constexpr uint32_t LINE_BYTES = 16u;

    constexpr uint32_t WORKING_HZ = 1000000u;
    constexpr uint32_t PAST_THE_FASTEST_HZ = 1000000000u;

    int g_fails = 0;

    void verdict(char const* what, bool ok, int32_t got)
    {
        char const* word = "PASS";
        if (not ok)
        {
            word = "FAIL";
            g_fails++;
        }
        char m[96];
        ksnprintf(m, sizeof(m), "[spiflash] %s %s (%d)\n", word, what, static_cast<int>(got));
        kos::print(m);
    }

    // `n` is LINE_BYTES at most.
    void hex(char const* what, uint8_t const* bytes, uint32_t n)
    {
        constexpr char DIGITS[] = "0123456789abcdef";
        char text[3u * LINE_BYTES + 1u] = {};
        for (uint32_t i = 0u; i < n; i++)
        {
            text[3u * i] = ' ';
            text[3u * i + 1u] = DIGITS[bytes[i] >> 4];
            text[3u * i + 2u] = DIGITS[bytes[i] & 0xFu];
        }
        char m[96];
        ksnprintf(m, sizeof(m), "[spiflash] %s%s\n", what, text);
        kos::print(m);
    }

    struct kos_spi_device_config device_at(uint32_t hz, uint8_t cs_policy)
    {
        struct kos_spi_device_config cfg = {};
        cfg.hz = hz;
        cfg.word_bits = 8u;
        cfg.cs_policy = cs_policy;
        return cfg;
    }

    void refused(char const* what, struct kos_spi_bus* bus, struct kos_spi_device_config const& cfg, int32_t want)
    {
        struct kos_spi_device dev = {};
        int32_t const rc = kos_spi_device_open(&dev, bus, &cfg);
        verdict(what, rc == want, rc);
    }

    int32_t whole(struct kos_spi_device* dev, uint8_t* buf, uint32_t len)
    {
        struct kos_bus_seg const seg = {static_cast<uint16_t>(len), 0u, 0u};
        return kos_spi_transfer(dev, &seg, 1u, buf, len);
    }

    // The identity at the head of a transaction of `len` bytes, the rest of which clocks zeros. The
    // transfer's own answer.
    int32_t identity(struct kos_spi_device* dev, uint32_t len, uint8_t* id)
    {
        uint8_t buf[24] = {READ_IDENTITY};
        struct kos_bus_seg const seg[] = {{1u, 0u, 0u}, {static_cast<uint16_t>(len - 1u), 0u, 0u}};
        int32_t const rc = kos_spi_transfer(dev, seg, 2u, buf, len);
        for (uint32_t i = 0u; i < ID_BYTES; i++)
        {
            id[i] = buf[1u + i];
        }
        return rc;
    }

    bool same(uint8_t const* a, uint8_t const* b, uint32_t n)
    {
        for (uint32_t i = 0u; i < n; i++)
        {
            if (a[i] != b[i])
            {
                return false;
            }
        }
        return true;
    }

    void read_data(struct kos_spi_device* dev)
    {
        uint8_t buf[KOS_SPI_XFER_MAX] = {READ_DATA, static_cast<uint8_t>(ADDRESS >> 16),
                                         static_cast<uint8_t>(ADDRESS >> 8), static_cast<uint8_t>(ADDRESS)};
        int32_t const rc = whole(dev, buf, sizeof(buf));
        verdict("read data", rc == KOS_SPI_XFER_MAX, rc);
        for (uint32_t i = 0u; i < DATA_BYTES; i += LINE_BYTES)
        {
            hex("data", buf + COMMAND_BYTES + i, LINE_BYTES);
        }
    }

    void run(struct kos_spi_bus* bus)
    {
        struct kos_spi_device dev = {};
        // A board that wires no chip select to this bus has its one device selected for good.
        uint8_t cs = KOS_BUS_CS_GPIO;
        int32_t hz = 0;
        {
            struct kos_spi_device_config const cfg = device_at(WORKING_HZ, cs);
            hz = kos_spi_device_open(&dev, bus, &cfg);
        }
        if (hz == -KOS_ENOTSUP)
        {
            cs = KOS_BUS_CS_NONE;
            struct kos_spi_device_config const cfg = device_at(WORKING_HZ, cs);
            hz = kos_spi_device_open(&dev, bus, &cfg);
        }
        verdict("device open at 1000000 Hz", hz > 0 and hz <= static_cast<int32_t>(WORKING_HZ), hz);
        if (hz <= 0)
        {
            return;
        }

        struct kos_spi_device_config cfg = device_at(WORKING_HZ, cs);
        cfg.mode = KOS_BUS_MODE_LSB_FIRST;
        refused("least significant bit first refused", bus, cfg, -KOS_ENOTSUP);
        refused("the block's own chip select refused", bus, device_at(WORKING_HZ, KOS_BUS_CS_HW), -KOS_ENOTSUP);
        refused("a rate under the slowest refused", bus, device_at(1u, cs), -KOS_ENOTSUP);
        refused("no rate refused", bus, device_at(0u, cs), -KOS_EINVAL);

        // 20 bytes: past the FIFO, twice.
        uint8_t id[ID_BYTES] = {};
        int32_t rc = identity(&dev, 20u, id);
        verdict("identity in 20 bytes", rc == 20, rc);
        hex("identity", id, sizeof(id));

        // Under half the FIFO, where the hardware raises no interrupt. The last two make up the six bytes
        // of the first on a flash nothing deselects.
        uint8_t few[3] = {READ_IDENTITY};
        rc = whole(&dev, few, sizeof(few));
        verdict("identity in 3 bytes", rc == 3 and same(few + 1, id, sizeof(few) - 1u), rc);
        uint8_t rest[3] = {};
        rc = whole(&dev, rest, 1u);
        verdict("one byte", rc == 1, rc);
        rc = whole(&dev, rest, sizeof(rest));
        verdict("three bytes", rc == 3, rc);

        cfg = device_at(PAST_THE_FASTEST_HZ, cs);
        cfg.mode = KOS_BUS_MODE_CPOL | KOS_BUS_MODE_CPHA; // a serial flash takes mode 3 as mode 0
        hz = kos_spi_device_open(&dev, bus, &cfg);
        verdict("device open at the fastest", hz > static_cast<int32_t>(WORKING_HZ), hz);
        uint8_t again[ID_BYTES] = {};
        rc = identity(&dev, 8u, again);
        verdict("the same identity at the fastest", rc == 8 and same(id, again, sizeof(id)), rc);
        read_data(&dev);
    }
}

int main(int, char**)
{
    struct kos_spi_bus bus = {};
#if SPIFLASH_LOCAL
    struct kos_spi_bus_config cfg = {};
    int32_t const line = kickos::apps::spi_own_line(&cfg);
    verdict("own line", line == 0, line);
    int32_t rc = kos_spi_bus_open(&bus, "/dev/spi0", &cfg);
    verdict("bus open", rc == 0, rc);
#else
    int32_t rc = kos_spi_bus_connect(&bus, "/dev/spi0");
    verdict("bus open", rc == 0, rc);
#endif
    if (rc == 0)
    {
        run(&bus);
        rc = kos_spi_bus_close(&bus);
        verdict("bus close", rc == 0, rc);
        rc = kos_spi_bus_close(&bus);
        verdict("second close", rc == 0, rc);
    }
    if (g_fails != 0)
    {
        kos::print("[spiflash] FAIL\n");
        exit(1);
    }
    kos::print("[spiflash] PASS\n");
    return 0;
}
