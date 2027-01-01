// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The one argument word that carries both message lengths of KOS_SYS_CALL, KOS_SYS_CALL_REG and
// KOS_SYS_REPLY_RECV. For the stubs, the kernel and a test that issues the trap itself: a program
// passes its lengths to the calls of <kickos/sys.h>.

#ifndef KICKOS_SYS_CALL_LENS_H
#define KICKOS_SYS_CALL_LENS_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/sys/abi.h>

#define KOS_CALL_LEN_BITS 9
#define KOS_CALL_LEN_MASK ((1u << KOS_CALL_LEN_BITS) - 1u)
KOS_STATIC_ASSERT((unsigned)KOS_EP_MSG_MAX < KOS_CALL_LEN_MASK,
                  "KOS_EP_MSG_MAX must stay strictly below the packed field's saturation value");

// Saturates at the field width: a masked 512 would arrive as 0 and become a silent zero-length
// call, while a saturated 511 is still above KOS_EP_MSG_MAX.
static inline uintptr_t kos_call_len_field(size_t len)
{
    if (len > (size_t)KOS_CALL_LEN_MASK)
    {
        return (uintptr_t)KOS_CALL_LEN_MASK;
    }
    return (uintptr_t)len;
}
static inline uintptr_t kos_call_lens_pack(size_t send_len, size_t recv_cap)
{
    return (kos_call_len_field(recv_cap) << KOS_CALL_LEN_BITS) | kos_call_len_field(send_len);
}
static inline size_t kos_call_lens_send(uintptr_t packed)
{
    return (size_t)(packed & KOS_CALL_LEN_MASK);
}
static inline size_t kos_call_lens_recv(uintptr_t packed)
{
    return (size_t)((packed >> KOS_CALL_LEN_BITS) & KOS_CALL_LEN_MASK);
}

#endif
