// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One form for the answers of a service, which its clients call with kos_request_call. An answer is that of a
// system call: an int32_t result, 0 or more, or a negative -KOS_E*, and behind it the data, as long as the message
// goes on. The request is for the two to define. Native endianness: no message leaves the machine.

#ifndef KICKOS_SYS_REQUEST_H
#define KICKOS_SYS_REQUEST_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <kickos/sys.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
    KOS_ANSWER_DATA = 4 // where the data of an answer starts
};

// Writes `result` in the first 4 bytes of `msg`, in front of the `data` bytes that are already at KOS_ANSWER_DATA.
// Returns the length of the answer.
static inline size_t kos_answer_put(void* msg, int32_t result, size_t data)
{
    memcpy(msg, &result, sizeof(result));
    return sizeof(result) + data;
}

// Calls `ep` with the first `len` bytes of `msg` and takes the answer into `msg`, at most `size` bytes, a longer one
// cut.
// Returns the result the service gave, or what kos_call refused, or -KOS_EIO for an answer with no result.
// `*data`, where `data` is not null, is the length of the data at KOS_ANSWER_DATA: a failed result may have some
// too, and a call that failed has none.
int32_t kos_request_call(kos_cap_t ep, void* msg, size_t len, size_t size, kos_monotonic_t until, size_t* data);

// Nonzero where `until` is more than `max_ms` from now, KOS_NEVER included.
static inline int kos_deadline_too_far(kos_monotonic_t until, uint32_t max_ms)
{
    return until.ns > kos_monotonic_now().ns + (int64_t)max_ms * 1000000;
}

#ifdef __cplusplus
}
#endif

KOS_STATIC_ASSERT(sizeof(int32_t) == KOS_ANSWER_DATA, "the data follows the result (wire ABI)");
KOS_STATIC_ASSERT(sizeof(kos_monotonic_t) == 8, "a deadline is 8 bytes in a request (wire ABI)");

#endif
