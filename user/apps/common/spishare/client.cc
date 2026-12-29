// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client of the shared bus: fan control, IMU reading or fan safety, as its task says. Each reads the flash
// again and again, in transactions that sleep with the bus held, so that the others wait for them.

#include "spishare.h"

int main(int, char**)
{
    spishare::Eeprom eeprom;
    eeprom.identities(20u, 2);
    eeprom.report();
    return 0;
}
