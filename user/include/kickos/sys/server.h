// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The loop of a program that serves a path, over the receive of <kickos/sys.h>. The program keeps its loop, its
// buffer and its message format (<kickos/sys/request.h> has one ready):
//
//     struct kos_server s;
//     kos_server_open(&s, "/svc/thing");
//     while (1)
//     {
//         kos_server_next(&s, msg, sizeof(msg));
//         if (s.client != KOS_REPLY_NONE)
//         {
//             s.answer = serve(s.in.badge, msg, s.in.len); // writes the answer in `msg`, returns its length
//         }
//     }
//
// To answer before the next turn, kos_reply(s.client, ...), then set `client` to KOS_REPLY_NONE. To answer
// later, keep a copy of `client` and what you need of `msg`, and set `client` to KOS_REPLY_NONE: kos_reply
// says who may answer then, and until when.

#ifndef KICKOS_SYS_SERVER_H
#define KICKOS_SYS_SERVER_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/sys.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct kos_server
{
    struct kos_recv in; // `ep`, `until` and `event` are what each turn receives under. They stay until the program
                        // changes them, a deadline that has passed too. The rest is what the last turn brought
    kos_reply_t client; // whom the next turn answers, KOS_REPLY_NONE for nobody
    size_t answer;      // the length of that answer
};

// Serves `path`, with no deadline and no event. Where the composition does not give this task the path, the
// program ends, with the errno as its status.
void kos_server_open(struct kos_server* s, char const* path);

// Answers s->client with the first s->answer bytes of `msg`, then receives into `msg` at most `size` bytes, which
// KOS_EP_MSG_MAX bounds: a longer message is cut. Returns with a message (s->in.message, of s->in.len bytes),
// with bits of s->in.event (s->in.bits), with both, or past s->in.until with none. s->client is then who called,
// nobody for a plain send, and s->answer is 0.
// A thread that is cancelled ends here. Any other refusal of the receive ends the program, whichever thread it
// came to, with the errno as its status.
void kos_server_next(struct kos_server* s, void* msg, size_t size);

// The deadline a request carries at `at`, the bytes of a kos_monotonic_t at any alignment. 0 with it in
// `*until`, -KOS_EINVAL where it is more than `max_ms` from now, -KOS_ETIMEDOUT where it has passed.
int32_t kos_request_deadline(void const* at, uint32_t max_ms, kos_monotonic_t* until);

#ifdef __cplusplus
}
#endif

#endif
