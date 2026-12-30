// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// late <path>: a driver whose device settles for longer than a client's call waits. Then it serves five
// requests and returns.

#include "clients.h"
#include "serve.h"

namespace
{
    constexpr int64_t SETTLE_MS = 3 * driver_witness::CALL_WAIT_MS;
}

int main(int, char** argv)
{
    kos_sleep_for(kos_ms(SETTLE_MS));
    return driver_witness::serve(kos_grant_endpoint(argv[1]));
}
