// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_PSCI_CONDUIT_H
#define KICKOS_PSCI_CONDUIT_H

// The conduit PSCI answers on for an armv8a kernel entered at EL1, as the system's composition
// states it over its board file.
#define KICKOS_PSCI_NONE 0
#define KICKOS_PSCI_HVC 1
#define KICKOS_PSCI_SMC 2
#ifdef __cplusplus
extern "C" unsigned char const kickos_psci_el1;
#else
extern unsigned char const kickos_psci_el1;
#endif

#endif
