// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the selftest's far-call arms and the peers that answer them agree on
// (user/apps/common/ampping/main_echo.c and main_mortal.c). Each node has a line of its own in the
// partition region `/shm/share`, at its index times AMP_SHARE_LINE.

#ifndef KICKOS_APPS_AMP_ECHO_H
#define KICKOS_APPS_AMP_ECHO_H

#include <stdint.h>

#define AMP_SHARE_LINE 64u

// An echo peer's line, by byte offset. Its first word is written before the first receive, so a
// caller the peer has answered reads it: the mark, or AMP_SHARE_DIRTY where a RISC-V peer's
// sleep wrote below the sp it was made from.
#define AMP_SHARE_MARK(node) (0x53480000u | (uint32_t)(node))
#define AMP_SHARE_DIRTY(node) (0x53440000u | (uint32_t)(node))
// The calls the peer has received.
#define AMP_SEEN_WORD 4u
// The sends the peer has received.
#define AMP_SENT_WORD 12u

// Node 0's line, by byte offset: the sequence of the held call it releases.
#define AMP_HOLD_WORD 8u

// The first byte of a call that asks for more than its echo; the second is its sequence.
// Answered once node 0 stores the sequence at AMP_HOLD_WORD, or after AMP_HOLD_NS.
#define AMP_HOLD_MARK 0xD0u
// Sets the wall clock a day ahead, then is held as an AMP_HOLD_MARK call is, and answered with the
// set's code in its third byte and whether node 0's store came in its fourth.
#define AMP_WALL_MARK 0xD1u
// Answered at once, and the peer then stays off its receive as for an AMP_HOLD_MARK call.
#define AMP_BUSY_MARK 0xD2u
// Never answered: the peer ends its node by an ordered shutdown.
#define AMP_STOP_MARK 0xD3u
// Received by the peer's main and answered by a second thread of its task, which writes this mark
// in the third byte too. The first byte is 0 where that thread did not start or was refused.
#define AMP_POOL_MARK 0xD5u
#define AMP_HOLD_NS (2000ull * 1000ull * 1000ull)

// The mortal peer: it echoes calls with their third byte replaced by its instance's life, the
// count of its starts stored at AMP_LIVES_WORD of its node's line. A call marked AMP_DIE_MARK is
// answered; the instance then waits for its kernel to take one more message, stores how many it
// took at AMP_TAKEN_WORD, and ends AMP_LINGER_NS later.
#define AMP_MORTAL_PORT 7u
#define AMP_MORTAL_NAME "/amp/7"
#define AMP_DIE_MARK 0xD4u
#define AMP_LIVES_WORD 16u
#define AMP_TAKEN_WORD 20u
#define AMP_LINGER_NS (200ull * 1000ull * 1000ull)

#endif
