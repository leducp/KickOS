/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * The CV1800B's own startup.S, assembled as node 1 of a partition over its two cores: 32 MiB for node
 * 0, 30 for node 1 and the 2 MiB window above them. No board configures that partition. Only the boot
 * table is read (tests/integration/gates/hello.cmake), so nothing links this object.
 */

#undef KICKOS_AMP_NODE
#undef KICKOS_AMP_NODES
#undef KICKOS_AMP_OWN_IMAGE
#undef KICKOS_AMP_WINDOW_UNCACHED
#define KICKOS_AMP_NODE            1
#define KICKOS_AMP_NODES           2
#define KICKOS_AMP_OWN_IMAGE       1
#define KICKOS_AMP_WINDOW_UNCACHED PAIR_WINDOW_UNCACHED
#define KICKOS_AMP_NODE_ID         1
#define KICKOS_AMP_PARTITION_BASE  0x80000000
#define KICKOS_AMP_IMAGE_OFFSET    0x2000000
#define KICKOS_AMP_IMAGE_SIZE      0x1E00000
#define KICKOS_AMP_SLICES_SIZE     0x3E00000
#define KICKOS_AMP_SHARED_SIZE     0x200000
#define KICKOS_AMP_USER_SHARE_SIZE 0x100000

#include <startup.S>
