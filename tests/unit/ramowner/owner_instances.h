// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A three-node posture, which the sim build's own definitions do not give. Included first by
// both TUs of the gate, so the table and the test see one instance count.

#ifndef KICKOS_TESTS_UNIT_RAMOWNER_OWNER_INSTANCES_H
#define KICKOS_TESTS_UNIT_RAMOWNER_OWNER_INSTANCES_H

#undef KICKOS_MULTI_INSTANCE
#define KICKOS_MULTI_INSTANCE 1
#define KICKOS_MAX_INSTANCES 3
#undef KICKOS_AMP_NODE
#define KICKOS_AMP_NODE 1
#undef KICKOS_NUM_CORES
#define KICKOS_NUM_CORES 3

#endif
