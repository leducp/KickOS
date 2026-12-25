// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The headers a consumer reaches state the figures the libraries were built with. The out-of-tree
// gates add this file to examples/oot-app.

#include <kickos/config.h>
#include <kickos/config/cap_width.h>
#include <kickos/kos.h>

static_assert(KCAP_CHUNK_TARGET > KICKOS_CAP_FIRST_DYNAMIC,
              "the installed kickos/config/cap_width.h is the one the libraries were built with");
static_assert(KICKOS_BUDGET_THREADS == KICKOS_EXPECT_BUDGET_THREADS,
              "the installed provisioning is not the one the linked KickOS was built with");
static_assert(KICKOS_USER_STACK_SIZE == KICKOS_EXPECT_USER_STACK_SIZE,
              "the installed provisioning is not the one the linked KickOS was built with");
