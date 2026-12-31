// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A service endpoint badge, from bit 0: what a client of a bus may name, in KOS_BADGE_SELECT_BITS; the client's
// number on that path, so that no two clients hold one badge; then one right per bit. On an SPI bus it names chip
// selects, bit d for the d-th of the board's row and the last bit for no chip select at all, and on an I2C bus
// addresses, bit d for the d-th of kos_find_addresses. A standard output has the number 0, in every task.
//
// THE ONE LIST: tools/manifest/genmanifest.py parses it as text, so keep each X(NAME, name, bit) on its
// own line and each KOS_BADGE_*_BITS a plain `<n>u`.

#ifndef KICKOS_SYS_RIGHTS_H
#define KICKOS_SYS_RIGHTS_H

#include <stdint.h>

#define KOS_BADGE_SELECT_BITS 16u
#define KOS_BADGE_CLIENT_BITS 8u

#define KOS_RIGHTS(X)          \
    X(WRITE, write, 0)         \
    X(READ, read, 1)           \
    X(CONTROL, control, 2)     \
    X(CONFIG, config, 3)       \
    X(TRANSFER, transfer, 4)

#define KOS_RIGHT_ENUMERATOR(NAME, name, bit) \
    KOS_RIGHT_##NAME = 1u << (KOS_BADGE_SELECT_BITS + KOS_BADGE_CLIENT_BITS + (bit)),

enum kos_right
{
    KOS_RIGHTS(KOS_RIGHT_ENUMERATOR) KOS_RIGHT_NONE = 0u
};

#undef KOS_RIGHT_ENUMERATOR

// Nonzero when `badge` holds every right of `rights`, each a KOS_RIGHT_* or an OR of them.
static inline int kos_badge_grants(uint32_t badge, uint32_t rights)
{
    return (badge & rights) == rights;
}

#endif
