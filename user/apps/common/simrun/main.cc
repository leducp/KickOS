// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A sim program that runs until the run is stopped.

#include <kickos/kos.h>

#include <stdio.h>

#include <chrono>

int main(int, char**)
{
    printf("simrun: running\n");
    while (true)
    {
        kos::sleep_for(std::chrono::seconds{1});
    }
}
