// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the tasks of duoswitch tell each other.

#ifndef KICKOS_USER_APPS_MILKV_DUO_DUOSWITCH_SHARED_H
#define KICKOS_USER_APPS_MILKV_DUO_DUOSWITCH_SHARED_H

#include <kickos/sys/atomic.h>

#include <stdint.h>

namespace duoswitch
{
    using Word = kickos::Atomic<uint32_t, kickos::Order::ACQUIRE | kickos::Order::RELEASE>;

    // /shm/meet, which both nodes map: each writes `here` at its own number, and node 0 the rest as it ends.
    struct Meet
    {
        Word here[2];
        Word arms;
        Word failures;
        Word ended;
    };

    constexpr uint32_t LIVES = 3u; // `restart` in node1.yaml, and the first

    // The slave address of an I2C controller, by datasheet 12.1.7, which only a reset of the block brings back.
    constexpr uint32_t IC_SAR = 0x08u;
    constexpr uint32_t AFTER_RESET = 0x55u;
    constexpr uint32_t LEFT = 0x2Au;

    // /shm/lives, between the driver that dies and the main of its node.
    struct Lives
    {
        Word wanted;       // lives that main lets begin
        Word over;         // those that reached their crash
        Word found[LIVES]; // IC_SAR as each life got its controller
        Word left[LIVES];  // and as it left it
    };
}

#endif
