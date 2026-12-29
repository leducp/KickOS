# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The shared doorbell park, poll and turn wait, instantiated from
# arch/include/kickos/arch/doorbell_protocol.h over a host part, at two kernel cores.
kickos_add_unit_test(NAME doorbell_templates TEST_PREFIX plain.
  SOURCES seam.cc park.cc poll.cc
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/include"
  POSTURE KICKOS_NUM_CORES=2 KICKOS_KERNEL_CORES=2 KICKOS_DOORBELL_CORES=2
          KICKOS_MULTICORE_MODEL_SHARED=1)

# The same park in a KICKOS_WITNESS_DOORBELL kernel, which the doorbell witness drives into the
# lock's acquire loop.
kickos_add_unit_test(NAME doorbell_templates_witness TEST_PREFIX witness.
  SOURCES seam.cc park.cc poll.cc
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/include"
  POSTURE KICKOS_NUM_CORES=2 KICKOS_KERNEL_CORES=2 KICKOS_DOORBELL_CORES=2
          KICKOS_MULTICORE_MODEL_SHARED=1 KICKOS_WITNESS_DOORBELL=1)

kickos_add_unit_test(NAME doorbell_service
  SOURCES seam.cc service.cc "${PROJECT_SOURCE_DIR}/arch/common/doorbell_protocol.cc"
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/include"
  POSTURE KICKOS_NUM_CORES=2 KICKOS_KERNEL_CORES=2 KICKOS_DOORBELL_CORES=2
          KICKOS_MULTICORE_MODEL_SHARED=1)

# The same source on an own-image AMP node: the raise and the payload service, and no cell. It
# has no part header, service_fence or poll, so a rendezvous left in that build does not compile.
kickos_add_unit_test(NAME doorbell_own_image
  SOURCES own_image.cc "${PROJECT_SOURCE_DIR}/arch/common/doorbell_protocol.cc"
  POSTURE KICKOS_NUM_CORES=1 KICKOS_KERNEL_CORES=1 KICKOS_DOORBELL_CORES=2
          KICKOS_MULTICORE_MODEL_SHARED=0 KICKOS_AMP_NODE=1 KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_NODES=2 KICKOS_AMP_NODE_ID=0 KICKOS_AMP_SELF_CORE=0)
