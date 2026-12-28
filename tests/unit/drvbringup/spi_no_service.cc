// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// No service, for a test of one SPI engine through the class: the caller holds no endpoint, so a call
// that reaches the proxy is the front's mistake.

#include "../../../system/driver/front/spi_proxy.h"

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

extern "C" kos_cap_t kos_grant_endpoint(char const*)
{
    return KOS_CAP_NONE;
}

namespace kickos::spi::proxy
{
    int32_t device_open(struct kos_spi_device*, struct kos_spi_bus*, struct kos_spi_device_config const*)
    {
        ADD_FAILURE() << "a device open went to a service";
        return -KOS_EIO;
    }

    int32_t transfer(struct kos_spi_device*, struct kos_bus_seg const*, uint8_t, unsigned char*, uint32_t)
    {
        ADD_FAILURE() << "a transfer went to a service";
        return -KOS_EIO;
    }
}
