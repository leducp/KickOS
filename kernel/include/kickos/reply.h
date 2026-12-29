// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_REPLY_H
#define KICKOS_REPLY_H

#include <stdint.h>

#include <kickos/config/pool_abi.h> // KICKOS_THREAD_SLOT_CEILING (generated)
#include <kickos/sys/abi.h>         // kos_reply_t

namespace kickos
{
    // A reply address is its caller's Thread::call_id: the caller's pool slot plus one in the low
    // byte, and above it the count of the calls that slot ever made, whoever held it. A call from
    // another kernel has REPLY_FAR in the low byte and names its record (amp::inbound_take).
    constexpr uint32_t REPLY_FAR = 0xFFu;
    constexpr kos_reply_t REPLY_CALL_STEP = 0x100u;
    static_assert(KICKOS_THREAD_SLOT_CEILING < REPLY_FAR,
                  "every pool slot plus one must fit the low byte below REPLY_FAR");

    constexpr uint8_t reply_who(kos_reply_t reply_to)
    {
        return static_cast<uint8_t>(reply_to);
    }
}

#endif
