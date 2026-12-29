// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_DRIVER_SERVED_H
#define KICKOS_DRIVER_SERVED_H

#include <kickos/sys/abi.h> // kos_cap_t

#include <stdint.h>

namespace kickos::driver
{
    // The capability of the calling task's use of `path`, or -KOS_EACCES for a path of the composition
    // the task has no use of, one it serves itself included, or -KOS_ENOENT for a path of none.
    int32_t served_endpoint(char const* path);
    // The capability of that use on the second endpoint of a bus service, which it takes a transaction on,
    // or KOS_CAP_NONE.
    kos_cap_t hold_endpoint(char const* path);
}

#endif
