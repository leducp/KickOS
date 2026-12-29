// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The intruder of the two clients of the packaged k64dspi service (selects.h).

#include "selects.h"

#include <stdlib.h>

int main(int, char**)
{
    exit(kickos::apps::spi_selects::intruder(PROFILE));
}
