// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// fails <device> <path>: a driver that cannot start. Its composition gives it no such device, so it
// ends with an errno before its first receive.

#include "serve.h"

#include <stdio.h>

int main(int, char** argv)
{
    if (kos_window_addr(kos_grant_mmio(argv[1])) == nullptr)
    {
        printf("fails: no device %s, ending with %d\n", argv[1], KOS_EACCES);
        return KOS_EACCES;
    }
    return driver_witness::serve(kos_grant_endpoint(argv[2]));
}
