// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A program with one undefined operation, a shift by the width of its operand, which a UBSan build of
// the sim stops at.

#include <kickos/kos.h>

#include <stdio.h>

int main(int, char**)
{
    int volatile width = 32;
    printf("ubsanwit: shifting at %p\n", reinterpret_cast<void*>(&main));
    int volatile const shifted = 1 << width;
    printf("ubsanwit: went on with %d\n", shifted);
    return 0;
}
