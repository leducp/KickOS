// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The init arm's main: it takes what the init sends and never ends by itself.

#include <kickos/kos.h>
#include <kickos/sys.h>

int main(int, char**)
{
    char byte = 0;
    while (true)
    {
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, KOS_SPAWN_DELEGATED_CAP0, KOS_RECV_NO_INFO, KOS_NEVER);
        (void)kos_reply_recv(KOS_REPLY_NONE, &byte, kos_call_lens_pack(0, sizeof(byte)), &opts);
    }
}
