// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The driver witness's client of the driver fails.
// fails never serves: its calls wait while fails can be restarted, then are refused.

#include "clients.h"

int main(int, char**)
{
    driver_witness::call_while_served("/svc/fails", "fails");
}
