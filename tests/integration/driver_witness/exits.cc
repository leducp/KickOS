// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// exits <path>: a driver that serves five requests per instance, then returns.

#include "serve.h"

int main(int, char** argv)
{
    return driver_witness::serve(kos_grant_endpoint(argv[1]));
}
