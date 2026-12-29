// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The rights a request of a bus service needs (<kickos/sys/bus_rights.h>).

#include <kickos/sys/bus.h>
#include <kickos/sys/bus_rights.h>
#include <kickos/sys/rights.h>

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    TEST(BusRights, an_i2c_transfer_needs_write_for_a_write_segment_and_read_for_a_read_one)
    {
        struct kos_bus_req req = {};
        req.proto = KOS_BUS_I2C;
        req.op = KOS_BUS_OP_XFER;
        req.nseg = 2u;
        struct kos_bus_seg const write_read[2] = {{1u, 0u, 0u}, {2u, KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP, 0u}};
        struct kos_bus_seg const read_only[1] = {{2u, KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP, 0u}};
        uint32_t const needed = kickos::bus::request_rights(req, write_read, 2u);
        EXPECT_EQ(needed, static_cast<uint32_t>(KOS_RIGHT_WRITE | KOS_RIGHT_READ));
        EXPECT_FALSE(kos_badge_grants(1u | KOS_RIGHT_READ, needed)) << "a read-only client wrote a register";
        EXPECT_TRUE(kos_badge_grants(1u | KOS_RIGHT_READ, kickos::bus::request_rights(req, read_only, 1u)));
        req.op = KOS_BUS_OP_CONFIG;
        uint32_t const config = kickos::bus::request_rights(req, nullptr, 0u);
        EXPECT_FALSE(kos_badge_grants(1u | KOS_RIGHT_READ | KOS_RIGHT_WRITE, config))
            << "a client without `config` set a profile";
    }
}
