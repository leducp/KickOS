// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A far record's token carries 16 bits of the count of its deaths, and the reply address a server
// keeps carries 48: an address kept while the record died and seated again until the token came
// round is still refused.

#include <kickos/ampwindow.h>
#include <kickos/irqlock.h>
#include <kickos/reply.h>
#include <kickos/sched.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "amp_hold_seam.h"
#include "kseam_test.h"
#include "syscall_internal.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr uint32_t WRAP = 1u << 16;
            constexpr uint32_t PEER = 1;

            using StaleReply = KSeam;
        }

        TEST_F(StaleReply, a_far_address_kept_until_its_record_s_token_comes_round_is_refused)
        {
            Thread* const server = seat_pool(1, 20);
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            amp::window_init();
            amp::calls_open();
            amp::ReplyTag const tag = {0x0A0B0C0Du, 0x1234u};
            uint8_t const who = reply_who(server->call_id);
            uint32_t record = 0;
            kos_reply_t kept = KOS_REPLY_NONE;
            {
                IrqLock lock;
                uint32_t const first = amp::inbound_seat(PEER, 0u, tag, KOS_BADGE_NONE);
                ASSERT_NE(first, amp::FAR_RECORD_NONE);
                kept = amp::inbound_take(first, who);
                record = first;
                for (uint32_t i = 0; i < WRAP; i++)
                {
                    amp::inbound_forget(record);
                    record = amp::inbound_seat(PEER, 0u, tag, KOS_BADGE_NONE);
                }
                ASSERT_EQ(record, first) << "fixture: the token names the record's new occupant";
                ASSERT_NE(amp::inbound_take(record, who), kept);
            }
            amp::Ring const& back = amp::ring_for(amp::Class::REPLY, PEER, 0u);
            uint32_t const head = back.head.v[0].load();
            uint8_t const answer[2] = {1u, 2u};
            EXPECT_EQ(endpoint_reply(kept, reinterpret_cast<uintptr_t>(answer), sizeof(answer)),
                      -KOS_ESRCH);
            EXPECT_EQ(back.head.v[0].load(), head)
                << "the kept address answered a stranger's far call";
            EXPECT_NE(amp::inbound_at(record), nullptr) << "the stranger's record was released";
        }

        // The address the record will have is no secret: a server counts its own calls.
        TEST_F(StaleReply, a_far_call_no_thread_received_yet_has_no_one_to_answer_it)
        {
            amp::window_init();
            amp::calls_open();
            amp::ReplyTag const tag = {0x0A0B0C0Du, 0x1234u};
            constexpr uint8_t TAKER = 2u;
            IrqLock lock;
            uint32_t record = amp::inbound_seat(PEER, 1u, tag, KOS_BADGE_NONE);
            ASSERT_NE(record, amp::FAR_RECORD_NONE);
            kos_reply_t const before = amp::inbound_take(record, TAKER);
            uint8_t taker = 0;
            ASSERT_EQ(amp::inbound_of(before, &taker), record);
            ASSERT_EQ(taker, TAKER);
            amp::inbound_forget(record);
            record = amp::inbound_seat(PEER, 1u, tag, KOS_BADGE_NONE);
            kos_reply_t const guessed = before + (1ull << 16);
            EXPECT_EQ(amp::inbound_of(guessed, &taker), amp::FAR_RECORD_NONE);
            EXPECT_EQ(amp::inbound_take(record, TAKER), guessed) << "fixture: a wrong guess";
            amp::inbound_forget(record);
        }
    }
}
