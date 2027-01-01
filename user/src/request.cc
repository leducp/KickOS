// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/sys/request.h>

#include <kickos/sys/errno.h>

int32_t kos_request_call(kos_cap_t ep, void* msg, size_t len, size_t size, kos_monotonic_t until, size_t* data)
{
    if (data != nullptr)
    {
        *data = 0u;
    }
    int32_t const got = kos_call(ep, msg, len, size, until);
    if (got < 0)
    {
        return got;
    }
    int32_t result = 0;
    if (static_cast<size_t>(got) < sizeof(result))
    {
        return -KOS_EIO;
    }
    memcpy(&result, msg, sizeof(result));
    if (data != nullptr)
    {
        *data = static_cast<size_t>(got) - sizeof(result);
    }
    return result;
}
