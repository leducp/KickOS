// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Talks through the I2C class to a device on a second controller of the chip (target.cc), over two
// jumper wires, and asks the device what it saw. I2CLOOP_LOCAL 1 drives the bus itself, and 0 has the
// `i2c` program do it. Each rate has its own verdict. The errors run at
// 100 kHz, ahead of 400 kHz, which the pads' weak pull-ups may not carry.

#include "loop.h"

#if I2CLOOP_LOCAL
#include <kickos/apps/i2c_own_bus.h>
#endif
#include <kickos/driver/i2c.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace
{
    constexpr int64_t TRANSFER_MS = 100;
    constexpr int64_t SHORT_MS = 5;
    constexpr int64_t ANSWER_MS = 1000;
    constexpr uint32_t SHORT = 8u;

    struct kos_i2c_bus g_bus;
    kos_cap_t g_target = KOS_CAP_NONE;
    int g_steps = 0;
    int g_errors = 0;
    int64_t g_took_us = 0;
    uint32_t g_xferred = 0;

    void check(char const* what, int got, int want)
    {
        g_steps++;
        if (got == want)
        {
            printf("[i2cloop] %d %s\n", g_steps, what);
            return;
        }
        printf("[i2cloop] ERROR: %d %s: got %d, want %d\n", g_steps, what, got, want);
        g_errors++;
    }

    void check_that(char const* what, bool holds)
    {
        check(what, static_cast<int>(holds), 1);
    }

    void open_bus()
    {
#if I2CLOOP_LOCAL
        check("the bus opens", kickos::apps::i2c_own_bus(&g_bus, "/dev/i2c0"), 0);
#else
        check("the bus connects", kos_i2c_bus_connect(&g_bus, "/svc/i2c"), 0);
#endif
    }

    // `count` bytes no two of which are alike in a row, from `seed` on.
    void pattern(uint8_t* bytes, uint32_t count, uint8_t seed)
    {
        for (uint32_t i = 0u; i < count; i++)
        {
            bytes[i] = static_cast<uint8_t>(seed + i * 37u);
        }
    }

    // The target's report on what it did since it was last armed; a request of ARM* arms it.
    loop::Report ask(uint32_t op, uint8_t const* supply, uint32_t count)
    {
        union
        {
            loop::Request request;
            loop::Report report;
        } m;
        memset(&m, 0, sizeof(m));
        m.request.op = op;
        m.request.count = count;
        for (uint32_t i = 0u; i < count; i++)
        {
            m.request.bytes[i] = supply[i];
        }
        int32_t const rc = kos_call(g_target, &m, sizeof(m.request), sizeof(m.report),
                                    kos_after(kos_monotonic_now(), kos_ms(ANSWER_MS)));
        loop::Report answer = {};
        answer.rc = rc;
        if (rc == static_cast<int32_t>(sizeof(m.report)))
        {
            answer = m.report;
        }
        if (answer.rc != 0)
        {
            check("the target answers", answer.rc, 0);
        }
        return answer;
    }

    int32_t transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg, uint8_t* buf,
                     uint32_t len, int64_t ms)
    {
        g_xferred = 0u;
        kos_monotonic_t const from = kos_monotonic_now();
        int32_t const rc = kos_i2c_transfer(d, seg, nseg, buf, len, kos_after(from, kos_ms(ms)), &g_xferred);
        g_took_us = (kos_monotonic_now().ns - from.ns) / 1000;
        return rc;
    }

    int32_t one_way(struct kos_i2c_device* d, uint8_t flags, uint8_t* buf, uint32_t len, int64_t ms = TRANSFER_MS)
    {
        struct kos_bus_seg seg = {};
        seg.len = static_cast<uint16_t>(len);
        seg.flags = static_cast<uint8_t>(flags | KOS_BUS_SEG_STOP);
        return transfer(d, &seg, 1u, buf, len, ms);
    }

    // A transfer that answered `rc` for `want` and put `bytes` on the wire, its addresses among them. The
    // wire may only be slower than the reported rate: a controller whose clock is not the one the chip
    // states is caught here.
    void went(char const* what, int32_t rc, uint32_t want, struct kos_i2c_device const* d, uint32_t bytes)
    {
        check(what, rc, static_cast<int>(want));
        if (rc != static_cast<int32_t>(want))
        {
            printf("[i2cloop]   it counted %u bytes in %d us\n", static_cast<unsigned>(g_xferred),
                   static_cast<int>(g_took_us));
            return;
        }
        int64_t const least_us = static_cast<int64_t>(bytes) * 9 * 1000000 / static_cast<int64_t>(d->hz);
        printf("[i2cloop]   %u bytes at %u Hz: %d us, %d us at least\n", static_cast<unsigned>(bytes),
               static_cast<unsigned>(d->hz), static_cast<int>(g_took_us), static_cast<int>(least_us));
        check_that("no faster than the rate it reports", g_took_us >= least_us);
    }

    bool open_device(struct kos_i2c_device* d, uint16_t addr, uint32_t hz)
    {
        struct kos_i2c_device_config cfg = {};
        cfg.addr = addr;
        cfg.hz = hz;
        int32_t const rate = kos_i2c_device_open(d, &g_bus, &cfg);
        check_that("a device opens", rate > 0);
        return rate > 0;
    }

    void write_of(struct kos_i2c_device* d, uint32_t len, char const* name)
    {
        uint8_t buf[loop::LONGEST];
        pattern(buf, len, static_cast<uint8_t>(len));
        (void)ask(loop::ARM, nullptr, 0u);
        went(name, one_way(d, 0u, buf, len), len, d, len + 1u);
        loop::Report const seen = ask(loop::REPORT, nullptr, 0u);
        check("the target heard as many", static_cast<int>(seen.heard), static_cast<int>(len));
        check_that("byte for byte", memcmp(seen.bytes, buf, len) == 0);
        check("and lost none", static_cast<int>(seen.lost), 0);
    }

    void read_of(struct kos_i2c_device* d, uint32_t len, char const* name)
    {
        uint8_t supply[loop::LONGEST];
        uint8_t buf[loop::LONGEST] = {};
        pattern(supply, len, static_cast<uint8_t>(len + 1u));
        (void)ask(loop::ARM, supply, len);
        went(name, one_way(d, KOS_BUS_SEG_RD, buf, len), len, d, len + 1u);
        check_that("the bytes the target supplied", memcmp(supply, buf, len) == 0);
    }

    void write_then_read(struct kos_i2c_device* d)
    {
        uint8_t supply[4];
        uint8_t buf[5] = {0x0Du};
        pattern(supply, sizeof(supply), 0x81u);
        (void)ask(loop::ARM, supply, sizeof(supply));
        struct kos_bus_seg seg[2] = {};
        seg[0].len = 1u;
        seg[1].len = sizeof(supply);
        seg[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
        went("a write then a read", transfer(d, seg, 2u, buf, sizeof(buf), TRANSFER_MS), sizeof(buf), d,
             sizeof(buf) + 2u);
        loop::Report const seen = ask(loop::REPORT, nullptr, 0u);
        check_that("the target heard the write", seen.heard == 1u and seen.bytes[0] == 0x0Du);
        check("with no STOP ahead of the read", static_cast<int>(seen.stops_before_read), 0);
        check_that("the bytes the target supplied", memcmp(supply, buf + 1, sizeof(supply)) == 0);
    }

    // The steps of one rate. Returns how many failed.
    int at_rate(uint32_t hz)
    {
        int const before = g_errors;
        struct kos_i2c_device d;
        if (open_device(&d, loop::ADDRESS, hz))
        {
            write_of(&d, SHORT, "a write of 8 bytes");
            read_of(&d, SHORT, "a read of 8 bytes");
            write_then_read(&d);
            write_of(&d, loop::LONGEST, "a write past the FIFO");
            read_of(&d, loop::LONGEST, "a read past the FIFO");
        }
        return g_errors - before;
    }

    void free_again(struct kos_i2c_device* d)
    {
        uint8_t buf[2] = {0x55u, 0xAAu};
        (void)ask(loop::ARM, nullptr, 0u);
        check("the bus is free again", one_way(d, 0u, buf, sizeof(buf)), sizeof(buf));
        check("the target heard it", static_cast<int>(ask(loop::REPORT, nullptr, 0u).heard), sizeof(buf));
    }

    kos_monotonic_t soon()
    {
        return kos_after(kos_monotonic_now(), kos_ms(TRANSFER_MS));
    }

#if not I2CLOOP_LOCAL
    // A device the composition names to nobody, and so out of reach through the service.
    void refused(uint32_t hz)
    {
        struct kos_i2c_device_config cfg = {};
        cfg.addr = loop::UNNAMED;
        cfg.hz = hz;
        struct kos_i2c_device d;
        check("an address no use names", kos_i2c_device_open(&d, &g_bus, &cfg), -KOS_EACCES);
    }
#endif

    int errors(uint32_t hz)
    {
        int const before = g_errors;
        struct kos_i2c_device here;
        struct kos_i2c_device nobody;
        if (not open_device(&here, loop::ADDRESS, hz) or not open_device(&nobody, loop::NOBODY, hz))
        {
            return g_errors - before;
        }
#if not I2CLOOP_LOCAL
        refused(hz);
#endif
        uint8_t buf[4] = {0x01u, 0x02u, 0x03u, 0x04u};
        (void)ask(loop::ARM, nullptr, 0u);
        check("a probe finds the target", kos_i2c_probe(&here, soon()), 1);
        check("a probe of an absent address", kos_i2c_probe(&nobody, soon()), 0);
        check("a write to it", one_way(&nobody, 0u, buf, sizeof(buf)), -KOS_ENXIO);
        check("with nothing counted", static_cast<int>(g_xferred), 0);
        check("a read from it", one_way(&nobody, KOS_BUS_SEG_RD, buf, sizeof(buf)), -KOS_ENXIO);
        free_again(&here);

        (void)ask(loop::ARM_REFUSE, nullptr, 0u);
        check("a refused data byte", one_way(&here, 0u, buf, sizeof(buf)), -KOS_EIO);
        check_that("with no more counted than it took", g_xferred <= 1u);
        free_again(&here);

        uint8_t const slow[4] = {0x5Au, 0xC3u, 0x0Fu, 0x99u};
        (void)ask(loop::ARM_SLOW, slow, sizeof(slow));
        check("a target that stretches the clock", one_way(&here, KOS_BUS_SEG_RD, buf, sizeof(buf)), sizeof(buf));
        check_that("is waited for", g_took_us >= static_cast<int64_t>(loop::SLOW_MS) * 1000);
        check_that("and answers", memcmp(slow, buf, sizeof(slow)) == 0);

        (void)ask(loop::ARM_MUTE, nullptr, 0u);
        check("a target that never lets the clock go",
              one_way(&here, KOS_BUS_SEG_RD, buf, sizeof(buf), SHORT_MS), -KOS_ETIMEDOUT);
        printf("[i2cloop]   it returned after %d us, for a deadline of %d us\n", static_cast<int>(g_took_us),
               static_cast<int>(SHORT_MS * 1000));
        check("with nothing counted", static_cast<int>(g_xferred), 0);
        check("the next transfer on a held bus", one_way(&here, 0u, buf, sizeof(buf)), -KOS_EBUSY);
        printf("[i2cloop]   it returned after %d us\n", static_cast<int>(g_took_us));
        check_that("does not wait for its deadline", g_took_us < TRANSFER_MS * 1000 / 10);
        free_again(&here);

        check("the bus closes", kos_i2c_bus_close(&g_bus), 0);
        open_bus();
        if (open_device(&here, loop::ADDRESS, hz))
        {
            free_again(&here);
        }
        return g_errors - before;
    }

    void verdict(char const* what, int failed)
    {
        if (failed == 0)
        {
            printf("[i2cloop] %s: every step passed\n", what);
            return;
        }
        printf("[i2cloop] %s: %d steps failed\n", what, failed);
    }
}

int main(int, char**)
{
    g_target = kos_grant_endpoint("/svc/target");
    check("the target is on the bus", ask(loop::ARM, nullptr, 0u).rc, 0);
    open_bus();
    if (g_errors != 0)
    {
        printf("[i2cloop] FAIL\n");
        return 1;
    }
    int const standard = at_rate(100000u);
    int const failures = errors(100000u);
    int const fast = at_rate(400000u);
    check("the bus closes", kos_i2c_bus_close(&g_bus), 0);

    verdict("100 kHz", standard);
    verdict("the errors", failures);
    verdict("400 kHz", fast);
    if (g_errors != 0)
    {
        printf("[i2cloop] FAIL\n");
        return 1;
    }
    printf("[i2cloop] PASS (%d steps)\n", g_steps);
    return 0;
}
