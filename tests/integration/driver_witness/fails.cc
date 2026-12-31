// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// fails <device> <path>: a driver that cannot start. Its composition gives it no such device, so it
// ends with an errno before its first receive.

#include "serve.h"

#include <stdio.h>

int main(int, char** argv)
{
    struct kos_window window;
    if (kos_find_device(argv[1], &window) != 0)
    {
        printf("fails: no device %s, ending with %d\n", argv[1], KOS_EACCES);
        return KOS_EACCES;
    }
    return driver_witness::serve(argv[2]);
}
