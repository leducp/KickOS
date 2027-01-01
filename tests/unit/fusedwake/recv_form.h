// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_TESTS_UNIT_FUSEDWAKE_RECV_FORM_H
#define KICKOS_TESTS_UNIT_FUSEDWAKE_RECV_FORM_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/sys/abi.h>

#include "syscall_internal.h"

namespace kickos::testfix
{
    // A receive on `ep` until `until`, accepting no bit, its OUT half holding what no receive writes.
    inline struct kos_recv recv_on(kos_cap_t ep, kos_monotonic_t until)
    {
        struct kos_recv r = {};
        r.until = until;
        r.ep = ep;
        r.reply_to = ~KOS_REPLY_NONE;
        r.badge = 0xDEADDEADu;
        r.bits = 0xDEADDEADu;
        r.len = 0xDEADDEADu;
        r.message = 0xDEADDEADu;
        return r;
    }

    // Where a parked receiver keeps the OUT half of `r` (Thread::ipc.recv_out).
    inline uintptr_t out_of(struct kos_recv const* r)
    {
        return reinterpret_cast<uintptr_t>(r) + RECV_OUT_AT;
    }

    inline int32_t reply_recv(kos_reply_t reply_to, void* buf, size_t reply_len, size_t recv_cap,
                              struct kos_recv* r)
    {
        return endpoint_reply_recv(reply_to, reinterpret_cast<uintptr_t>(buf),
                                   kos_call_lens_pack(reply_len, recv_cap),
                                   reinterpret_cast<uintptr_t>(r));
    }

    // The same answering as a send does: the bytes of the message, 0 for bits alone, or -KOS_E*. A 0
    // that brought neither is INT32_MIN.
    inline int32_t reply_recv_bytes(kos_reply_t reply_to, void* buf, size_t reply_len,
                                    size_t recv_cap, struct kos_recv* r)
    {
        int32_t const rc = reply_recv(reply_to, buf, reply_len, recv_cap, r);
        if (rc != 0)
        {
            return rc;
        }
        if (r->message == 0u and (r->bits == 0u or r->len != 0u))
        {
            return INT32_MIN;
        }
        return static_cast<int32_t>(r->len);
    }

    inline int32_t recv_bytes(void* buf, size_t cap, struct kos_recv* r)
    {
        return reply_recv_bytes(KOS_REPLY_NONE, buf, 0u, cap, r);
    }
}

#endif
