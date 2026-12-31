// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The request the driver witnesses' drivers serve: a call carrying nothing, answered with how many
// requests this instance has answered, 1 to SERVED.

#ifndef KICKOS_TESTS_INTEGRATION_DRIVER_WITNESS_SERVE_H
#define KICKOS_TESTS_INTEGRATION_DRIVER_WITNESS_SERVE_H

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

namespace driver_witness
{
    constexpr uint32_t SERVED = 5u;

    // Answers SERVED requests on `ep`, then returns 0, or the errno of the call that failed.
    inline int serve(char const* path)
    {
        kos_cap_t ep = KOS_CAP_NONE;
        int const found = kos_find_served(path, &ep);
        if (found != 0)
        {
            return -found;
        }
        uint32_t served = 0u;
        while (served < SERVED)
        {
            struct kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
            int32_t const n = kos_reply_recv(KOS_REPLY_NONE, nullptr, kos_call_lens_pack(0u, 0u), &opts);
            if (n < 0)
            {
                return -n;
            }
            // A plain send waits for no answer.
            if (opts.info.reply_to == KOS_REPLY_NONE)
            {
                continue;
            }
            uint32_t const answer = served + 1u;
            int const rc = kos_reply(opts.info.reply_to, &answer, sizeof(answer));
            if (rc == 0)
            {
                served = answer;
            }
            // The caller's timed call expired after this request was taken: it calls again.
            else if (rc != -KOS_ESRCH)
            {
                return -rc;
            }
        }
        return 0;
    }
}

#endif
