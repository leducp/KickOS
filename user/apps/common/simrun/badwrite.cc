// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A sim program that gives the wire a byte it may not read.

#include <kickos/arch/host.h>

#include <stdio.h>

int main(int, char**)
{
    printf("badwrite: writing from an address nothing is at\n");
    kickos_host_write(reinterpret_cast<void const*>(0x10), 1);
    printf("badwrite: went on\n");
    return 0;
}
