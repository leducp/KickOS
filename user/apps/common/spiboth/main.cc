// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Two SPI buses open at once with the same calls, one the task drives itself and one it is served:
// /dev/spi0, which has a serial flash on it, and /dev/spi1, which has nothing and reads zeros.
// SPIBOTH_SWAP says that the flash's bus is the served one.
//
// QEMU's flash is selected for good and a command on it ends at a count of bytes, so each command here is
// cut into several transfers with transfers of the other bus between them. A byte that went to the wrong
// bus moves the flash's answer.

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
    constexpr uint32_t LINE_BYTES = 16u;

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
        ksnprintf(m, sizeof(m), "[spiboth] %s %s (%d)\n", word, what, static_cast<int>(got));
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
        ksnprintf(m, sizeof(m), "[spiboth] %s%s\n", what, text);
        kos::print(m);
    }

    struct Bus
    {
        char const* name;
        bool own;
        struct kos_spi_bus bus = {};
        struct kos_spi_device device = {};

        int32_t reach()
        {
            if (not own)
            {
                return kos_spi_bus_connect(&bus, name);
            }
            struct kos_spi_bus_config cfg = {};
            int32_t const line = kickos::apps::spi_own_line(&cfg);
            verdict("own line", line == 0, line);
            return kos_spi_bus_open(&bus, name, &cfg);
        }

        bool open(uint32_t hz)
        {
            int32_t rc = reach();
            verdict(name, rc == 0, rc);
            if (rc != 0)
            {
                return false;
            }
            char const* kind = "served";
            if (own)
            {
                kind = "own";
            }
            char m[64];
            ksnprintf(m, sizeof(m), "[spiboth] %s is %s\n", name, kind);
            kos::print(m);

            struct kos_spi_device_config device_cfg = {};
            device_cfg.hz = hz;
            device_cfg.word_bits = 8u;
            device_cfg.cs = KOS_SPI_CS_NONE;
            rc = kos_spi_device_open(&device, &bus, &device_cfg);
            verdict("device open", rc > 0, rc);
            return rc > 0;
        }

        int32_t transfer(uint8_t* buf, uint32_t len)
        {
            struct kos_bus_seg const seg = {static_cast<uint16_t>(len), 0u, 0u};
            return kos_spi_transfer(&device, &seg, 1u, buf, len, kos_after(kos_monotonic_now(), kos_ms(500)));
        }
    };

    // The call of the other kind on each bus.
    void mismatches(char const* own, char const* served)
    {
        struct kos_spi_bus bus = {};
        struct kos_spi_bus_config const cfg = {};
        int32_t rc = kos_spi_bus_open(&bus, served, &cfg);
        verdict("an open of the served bus refused", rc == -KOS_EACCES, rc);
        rc = kos_spi_bus_connect(&bus, own);
        verdict("a connect to the own bus refused", rc == -KOS_ENOENT, rc);
    }

    // What the bus with no device answers to `len` bytes that are not zero.
    bool zeros(Bus& nothing, uint32_t len)
    {
        uint8_t buf[KOS_SPI_XFER_MAX];
        for (uint32_t i = 0u; i < len; i++)
        {
            buf[i] = static_cast<uint8_t>(READ_IDENTITY + i % 16u);
        }
        if (nothing.transfer(buf, len) != static_cast<int32_t>(len))
        {
            return false;
        }
        for (uint32_t i = 0u; i < len; i++)
        {
            if (buf[i] != 0u)
            {
                return false;
            }
        }
        return true;
    }

    // The identity command and its six bytes of answer, in three transfers.
    void identity(Bus& flash, Bus& nothing)
    {
        uint8_t command[1] = {READ_IDENTITY};
        uint8_t head[2] = {};
        uint8_t tail[4] = {};
        bool ok = flash.transfer(command, sizeof(command)) == 1;
        ok = zeros(nothing, 5u) and ok;
        ok = flash.transfer(head, sizeof(head)) == 2 and ok;
        ok = zeros(nothing, 1u) and ok;
        ok = flash.transfer(tail, sizeof(tail)) == 4 and ok;
        verdict("identity, the buses in turn", ok, 0);
        uint8_t const id[3] = {head[0], head[1], tail[0]};
        hex("identity", id, sizeof(id));
    }

    // One read of the flash's content, which never ends, a line at a time.
    void data(Bus& flash, Bus& nothing)
    {
        uint8_t command[4] = {READ_DATA, 0x00u, 0x01u, 0xF3u};
        bool ok = flash.transfer(command, sizeof(command)) == 4;
        constexpr uint32_t BETWEEN[] = {1u, 3u, 8u, 20u, KOS_SPI_XFER_MAX, 4u, 7u, 64u};
        for (uint32_t const len : BETWEEN)
        {
            ok = zeros(nothing, len) and ok;
            uint8_t line[LINE_BYTES] = {};
            ok = flash.transfer(line, sizeof(line)) == static_cast<int32_t>(sizeof(line)) and ok;
            hex("data", line, sizeof(line));
        }
        verdict("data, the buses in turn", ok, 0);
    }

    // The close of one bus ends its own device and leaves the other bus running.
    void closes(Bus& first, Bus& second)
    {
        uint8_t buf[5] = {};
        int32_t rc = kos_spi_bus_close(&first.bus);
        verdict("first close", rc == 0, rc);
        rc = first.transfer(buf, sizeof(buf));
        verdict("a transfer on the closed bus refused", rc == -KOS_EINVAL, rc);
        rc = second.transfer(buf, sizeof(buf));
        verdict("a transfer on the other bus", rc == static_cast<int32_t>(sizeof(buf)), rc);
        rc = kos_spi_bus_close(&second.bus);
        verdict("second close", rc == 0, rc);
    }
}

int main(int, char**)
{
#if SPIBOTH_SWAP
    Bus flash = {.name = "/dev/spi0", .own = false};
    Bus nothing = {.name = "/dev/spi1", .own = true};
    mismatches(nothing.name, flash.name);
#else
    Bus flash = {.name = "/dev/spi0", .own = true};
    Bus nothing = {.name = "/dev/spi1", .own = false};
    mismatches(flash.name, nothing.name);
#endif
    if (flash.open(1000000u) and nothing.open(5000000u))
    {
        identity(flash, nothing);
        data(flash, nothing);
        closes(flash, nothing); // the own bus first in one image, the served one first in the other
    }
    if (g_fails != 0)
    {
        kos::print("[spiboth] FAIL\n");
        exit(1);
    }
    kos::print("[spiboth] PASS\n");
    return 0;
}
