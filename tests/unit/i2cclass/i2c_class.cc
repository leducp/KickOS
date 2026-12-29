// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The refusals every backend of the I2C class <kickos/driver/i2c.h> shares, the order they come
// in, and its probe over a recording transfer.

#include <kickos/driver/i2c.h>

#include <kickos/sys/errno.h>

#include <stdint.h>

#include <gtest/gtest.h>

namespace
{
    constexpr uint32_t PLAIN = 0u;
    constexpr kos_monotonic_t NOW = {1000000000};
    constexpr kos_monotonic_t SOON = {1000000000 + 5000000};

    // What kos_i2c_probe handed kos_i2c_transfer, and what that answers.
    struct Transfer
    {
        struct kos_bus_seg seg = {};
        uint8_t nseg = 0u;
        uint32_t len = 0u;
        kos_monotonic_t until = {};
        int32_t answer = 0;
    };
    Transfer g_transfer;

    struct kos_i2c_device_config well_formed()
    {
        struct kos_i2c_device_config cfg = {};
        cfg.hz = 100000u;
        cfg.addr = 0x50u;
        return cfg;
    }

    struct Request
    {
        struct kos_i2c_bus bus = {};
        struct kos_i2c_device device = {};
        struct kos_bus_seg seg[2] = {};
        unsigned char buf[4] = {};
        uint8_t nseg = 2u;
        uint32_t len = 3u;
        uint32_t xferred = 77u;

        // One register-address byte written, then two bytes read.
        Request()
        {
            bus.regs = 0x40000000u;
            bus.ep = KOS_CAP_NONE;
            device.bus = &bus;
            seg[0].len = 1u;
            seg[1].len = 2u;
            seg[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
        }

        int32_t check(kos_monotonic_t until)
        {
            return kos_i2c_transfer_check(&device, seg, nseg, buf, len, until, NOW, &xferred);
        }
    };
}

TEST(I2cClass, bus_open_refuses_a_malformed_config)
{
    struct kos_i2c_bus_config cfg = {};
    EXPECT_EQ(kos_i2c_bus_cfg_check("/dev/i2c0", &cfg), 0);
    EXPECT_EQ(kos_i2c_bus_cfg_check(nullptr, &cfg), -KOS_EINVAL);
    EXPECT_EQ(kos_i2c_bus_cfg_check("/dev/i2c0", nullptr), -KOS_EINVAL);
    cfg.notify_bit = 31u;
    EXPECT_EQ(kos_i2c_bus_cfg_check("/dev/i2c0", &cfg), 0);
    cfg.notify_bit = 32u;
    EXPECT_EQ(kos_i2c_bus_cfg_check("/dev/i2c0", &cfg), -KOS_EINVAL);
}

TEST(I2cClass, device_open_refuses_a_malformed_config)
{
    struct kos_i2c_device_config const cfg = well_formed();
    EXPECT_EQ(kos_i2c_device_cfg_check(&cfg, PLAIN), 0);
    EXPECT_EQ(kos_i2c_device_cfg_check(nullptr, PLAIN), -KOS_EINVAL);

    struct kos_i2c_device_config slot = cfg;
    slot.slot = KOS_BUS_DEV_MAX;
    EXPECT_EQ(kos_i2c_device_cfg_check(&slot, PLAIN), -KOS_EINVAL);

    struct kos_i2c_device_config rsv = cfg;
    rsv.rsv[3] = 1u;
    EXPECT_EQ(kos_i2c_device_cfg_check(&rsv, PLAIN), -KOS_EINVAL);

    struct kos_i2c_device_config mode = cfg;
    mode.mode = 0x02u;
    EXPECT_EQ(kos_i2c_device_cfg_check(&mode, PLAIN), -KOS_EINVAL);

    struct kos_i2c_device_config general_call = cfg;
    general_call.addr = 0u;
    EXPECT_EQ(kos_i2c_device_cfg_check(&general_call, PLAIN), -KOS_EINVAL);

    struct kos_i2c_device_config wide = cfg;
    wide.addr = 0x80u;
    EXPECT_EQ(kos_i2c_device_cfg_check(&wide, PLAIN), -KOS_EINVAL) << "past 7 bits with no 10-bit mode";

    struct kos_i2c_device_config ten = cfg;
    ten.mode = KOS_BUS_ADDR_10BIT;
    ten.addr = 0x400u;
    EXPECT_EQ(kos_i2c_device_cfg_check(&ten, KOS_I2C_ENGINE_ADDR_10BIT), -KOS_EINVAL) << "past 10 bits";

    struct kos_i2c_device_config no_rate = cfg;
    no_rate.hz = 0u;
    EXPECT_EQ(kos_i2c_device_cfg_check(&no_rate, PLAIN), -KOS_EINVAL);
}

TEST(I2cClass, device_open_refuses_what_the_engine_cannot_express)
{
    struct kos_i2c_device_config ten = well_formed();
    ten.mode = KOS_BUS_ADDR_10BIT;
    ten.addr = 0x3FFu;
    EXPECT_EQ(kos_i2c_device_cfg_check(&ten, PLAIN), -KOS_ENOTSUP);
    EXPECT_EQ(kos_i2c_device_cfg_check(&ten, KOS_I2C_ENGINE_ADDR_10BIT), 0);

    struct kos_i2c_device_config fast = well_formed();
    fast.hz = KOS_I2C_HZ_MAX;
    EXPECT_EQ(kos_i2c_device_cfg_check(&fast, PLAIN), 0);
    fast.hz = KOS_I2C_HZ_MAX + 1u;
    EXPECT_EQ(kos_i2c_device_cfg_check(&fast, PLAIN), 0) << "a ceiling over the class's is rounded down";
    fast.hz = 0xFFFFFFFFu;
    EXPECT_EQ(kos_i2c_device_cfg_check(&fast, PLAIN), 0);
    EXPECT_EQ(KOS_I2C_HZ_MAX, 1000000) << "Fast-mode Plus";
}

TEST(I2cClass, device_open_answers_malformed_before_unsupported)
{
    struct kos_i2c_device_config cfg = well_formed();
    cfg.mode = KOS_BUS_ADDR_10BIT;
    EXPECT_EQ(kos_i2c_device_cfg_check(&cfg, PLAIN), -KOS_ENOTSUP);
    cfg.rsv[0] = 1u;
    EXPECT_EQ(kos_i2c_device_cfg_check(&cfg, PLAIN), -KOS_EINVAL);
}

TEST(I2cClass, transfer_passes_a_well_formed_request_and_zeroes_the_count)
{
    Request r;
    EXPECT_EQ(r.check(SOON), 0);
    EXPECT_EQ(r.xferred, 0u);

    Request probe;
    probe.nseg = 1u;
    probe.len = 0u;
    probe.seg[0].len = 0u;
    probe.seg[0].flags = KOS_BUS_SEG_STOP;
    EXPECT_EQ(probe.check(SOON), 0) << "the address-only probe";
}

TEST(I2cClass, transfer_refuses_a_malformed_segment_list)
{
    Request r;
    EXPECT_EQ(kos_i2c_seg_check(nullptr, r.nseg, r.len), -KOS_EINVAL);
    EXPECT_EQ(kos_i2c_seg_check(r.seg, 0u, 0u), -KOS_EINVAL);
    EXPECT_EQ(kos_i2c_seg_check(r.seg, r.nseg, r.len + 1u), -KOS_EINVAL) << "the lengths do not add up";

    struct kos_bus_seg many[KOS_I2C_SEG_MAX + 1] = {};
    many[KOS_I2C_SEG_MAX].flags = KOS_BUS_SEG_STOP;
    EXPECT_EQ(kos_i2c_seg_check(many, KOS_I2C_SEG_MAX + 1, 0u), -KOS_EINVAL);
    many[KOS_I2C_SEG_MAX - 1].flags = KOS_BUS_SEG_STOP;
    EXPECT_EQ(kos_i2c_seg_check(many, KOS_I2C_SEG_MAX, 0u), 0);

    struct kos_bus_seg big = {};
    big.len = KOS_I2C_XFER_MAX + 1;
    big.flags = KOS_BUS_SEG_STOP;
    EXPECT_EQ(kos_i2c_seg_check(&big, 1u, big.len), -KOS_EINVAL);
    big.len = KOS_I2C_XFER_MAX;
    EXPECT_EQ(kos_i2c_seg_check(&big, 1u, big.len), 0);

    Request flag;
    flag.seg[0].flags = 0x80u;
    EXPECT_EQ(flag.check(SOON), -KOS_EINVAL);
    Request rsv;
    rsv.seg[0].rsv = 1u;
    EXPECT_EQ(rsv.check(SOON), -KOS_EINVAL);
    Request empty_read;
    empty_read.seg[1].len = 0u;
    empty_read.len = 1u;
    EXPECT_EQ(empty_read.check(SOON), -KOS_EINVAL);
    Request no_stop;
    no_stop.seg[1].flags = KOS_BUS_SEG_RD;
    EXPECT_EQ(no_stop.check(SOON), -KOS_EINVAL);
    EXPECT_EQ(no_stop.xferred, 0u) << "written on a refusal too";
}

TEST(I2cClass, transfer_refuses_a_malformed_request)
{
    Request r;
    EXPECT_EQ(kos_i2c_transfer_check(&r.device, r.seg, r.nseg, r.buf, r.len, SOON, NOW, nullptr), -KOS_EINVAL);

    Request far;
    kos_monotonic_t const late = {NOW.ns + (int64_t)KOS_I2C_DEADLINE_MAX_MS * 1000000 + 1};
    EXPECT_EQ(far.check(late), -KOS_EINVAL);
    EXPECT_EQ(far.check(KOS_NEVER), -KOS_EINVAL);
    kos_monotonic_t const edge = {NOW.ns + (int64_t)KOS_I2C_DEADLINE_MAX_MS * 1000000};
    EXPECT_EQ(far.check(edge), 0);

    Request no_buf;
    EXPECT_EQ(kos_i2c_transfer_check(&no_buf.device, no_buf.seg, no_buf.nseg, nullptr, no_buf.len, SOON, NOW,
                                     &no_buf.xferred),
              -KOS_EINVAL);

    Request no_device;
    EXPECT_EQ(kos_i2c_transfer_check(nullptr, no_device.seg, no_device.nseg, no_device.buf, no_device.len, SOON,
                                     NOW, &no_device.xferred),
              -KOS_EINVAL);

    Request no_bus;
    no_bus.device.bus = nullptr;
    EXPECT_EQ(no_bus.check(SOON), -KOS_EBADF);

    Request closed;
    closed.bus.regs = 0u;
    EXPECT_EQ(closed.check(SOON), -KOS_EBADF);
    closed.bus = {};
    EXPECT_EQ(closed.check(SOON), -KOS_EBADF) << "a zeroed bus";
    closed.nseg = 0u;
    EXPECT_EQ(closed.check(SOON), -KOS_EBADF) << "a closed handle outranks the segments";
    EXPECT_EQ(closed.xferred, 0u);
}

TEST(I2cClass, transfer_answers_a_passed_deadline_last)
{
    Request r;
    EXPECT_EQ(r.check(NOW), -KOS_ETIMEDOUT);
    EXPECT_EQ(r.check(KOS_POLL), -KOS_ETIMEDOUT);

    r.bus.regs = 0u;
    EXPECT_EQ(r.check(NOW), -KOS_EBADF) << "a closed bus outranks the deadline";
}

extern "C" int32_t kos_i2c_transfer(struct kos_i2c_device*, struct kos_bus_seg const* seg, uint8_t nseg,
                                    unsigned char* buf, uint32_t len, kos_monotonic_t until, uint32_t* xferred)
{
    g_transfer.seg = seg[0];
    g_transfer.nseg = nseg;
    g_transfer.len = len;
    g_transfer.until = until;
    EXPECT_NE(buf, nullptr);
    *xferred = 0u;
    return g_transfer.answer;
}

TEST(I2cClass, probe_is_one_address_only_write)
{
    Request r;
    g_transfer = {};
    EXPECT_EQ(kos_i2c_probe(&r.device, SOON), 1) << "the address was acknowledged";
    EXPECT_EQ(g_transfer.nseg, 1u);
    EXPECT_EQ(g_transfer.len, 0u);
    EXPECT_EQ(g_transfer.seg.len, 0u);
    EXPECT_EQ(g_transfer.seg.flags, KOS_BUS_SEG_STOP);
    EXPECT_EQ(g_transfer.until.ns, SOON.ns);
}

TEST(I2cClass, probe_answers_absent_for_an_address_nack_alone)
{
    Request r;
    g_transfer = {};
    g_transfer.answer = -KOS_ENXIO;
    EXPECT_EQ(kos_i2c_probe(&r.device, SOON), 0);
    g_transfer.answer = -KOS_EBUSY;
    EXPECT_EQ(kos_i2c_probe(&r.device, SOON), -KOS_EBUSY) << "a held line is not an absent device";
}
