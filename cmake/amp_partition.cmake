# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The AMP partition as the build reads it, at CONFIGURE time. genconfig.py validates the partition
# and derives this image's part of it; what is left here needs the chip's facts or is the build
# graph's.
#
# It must stay include()d at directory scope: the root file and everything under it read the
# variables it sets, and a function scope would not export them.
#
# The tasks' share as C reads it (<kickos/config/amp_ports.h>): zero where the image is no
# own-image node or the partition states none.
set(KICKOS_AMP_USER_SHARE_ADDR 0x0)
set(KICKOS_AMP_USER_SHARE_BYTES 0x0)
# The memory type of the whole window, derived: 1 is uncached. The option is for the test of an
# uncached window on an emulator, whose cores are coherent. Nothing asks for a cached one.
set(KICKOS_AMP_WINDOW_UNCACHED 0)
if(KICKOS_AMP_NODE)
  option(KICKOS_TEST_AMP_WINDOW_UNCACHED "Map the AMP window uncached where the cores are coherent" OFF)
  include(amp_share)
  if(KICKOS_AMP_OWN_IMAGE)
    string(REPLACE "," ";" _amp_cores "${KICKOS_AMP_NODE_CORES}")
  else()
    math(EXPR _amp_last_core "${KICKOS_NUM_CORES} - 1")
    set(_amp_cores 0 ${_amp_last_core})
  endif()
  kickos_amp_window_type(KICKOS_AMP_WINDOW_UNCACHED CORES ${_amp_cores}
                         COHERENT "${KICKOS_CHIP_COHERENT_CORES}"
                         FORCED "${KICKOS_TEST_AMP_WINDOW_UNCACHED}"
                         OWN_IMAGE "${KICKOS_AMP_OWN_IMAGE}" TRANSLATES "${KICKOS_HAVE_ASPACE}"
                         MEMORY_TYPE "${KICKOS_CHIP_MEMORY_TYPE}" CHIP "${KICKOS_CHIP}"
                         ORIGIN "${KICKOS_DEFCONFIG}")
endif()
add_compile_definitions(KICKOS_AMP_WINDOW_UNCACHED=${KICKOS_AMP_WINDOW_UNCACHED})
if(KICKOS_AMP_NODE AND KICKOS_AMP_OWN_IMAGE)
  set(_amp_user_share "${KICKOS_AMP_USER_SHARE_SIZE}")
  kickos_amp_partition_fit_check(BASE "${KICKOS_AMP_PARTITION_BASE}" SLICES "${KICKOS_AMP_SLICES_SIZE}"
                                 WINDOW "${KICKOS_AMP_SHARED_SIZE}" MEMORIES ${KICKOS_CHIP_MEMORIES}
                                 ORIGIN "${KICKOS_DEFCONFIG}")
  kickos_amp_share_check(SHARE "${_amp_user_share}" WINDOW "${KICKOS_AMP_SHARED_SIZE}"
                         ORIGIN "${KICKOS_DEFCONFIG}")
  math(EXPR KICKOS_AMP_USER_SHARE_ADDR
       "${KICKOS_AMP_PARTITION_BASE} + ${KICKOS_AMP_SLICES_SIZE} + ${KICKOS_AMP_SHARED_SIZE} \
        - ${_amp_user_share}"
       OUTPUT_FORMAT HEXADECIMAL)
  kickos_amp_share_granule_check(SHARE "${_amp_user_share}" BASE "${KICKOS_AMP_USER_SHARE_ADDR}"
                                 MIN_REGION "${KICKOS_CHIP_REGION_GRANULE}"
                                 POW2 "${KICKOS_CHIP_REGION_POW2}" ORIGIN "${KICKOS_DEFCONFIG}")
  math(EXPR KICKOS_AMP_USER_SHARE_BYTES "${_amp_user_share}" OUTPUT_FORMAT HEXADECIMAL)

  add_compile_definitions(KICKOS_AMP_NODE_CORE_LIST={${KICKOS_AMP_NODE_CORES}}
                          KICKOS_AMP_SLICE_LIST={${KICKOS_AMP_SLICE_LIST}}
                          KICKOS_AMP_CONSOLE_UART_LIST={${KICKOS_AMP_CONSOLE_UART_LIST}})
  add_compile_definitions(KICKOS_AMP_SELF_CORE=${KICKOS_AMP_SELF_CORE})
  # The geometry reaches a chip's startup ASSEMBLY too: its translation tables map the
  # partition.
  add_compile_definitions(
    KICKOS_AMP_PARTITION_BASE=${KICKOS_AMP_PARTITION_BASE}
    KICKOS_AMP_IMAGE_OFFSET=${KICKOS_AMP_IMAGE_OFFSET}
    KICKOS_AMP_IMAGE_SIZE=${KICKOS_AMP_IMAGE_SIZE}
    KICKOS_AMP_SLICES_SIZE=${KICKOS_AMP_SLICES_SIZE}
    KICKOS_AMP_SHARED_SIZE=${KICKOS_AMP_SHARED_SIZE}
    KICKOS_AMP_USER_SHARE_SIZE=${_amp_user_share}
    KICKOS_AMP_NODE_ID=${KICKOS_AMP_NODE_ID}
    KICKOS_AMP_RESET_OWNER=${KICKOS_AMP_RESET_OWNER}
    KICKOS_AMP_TEXT_BASE=${KICKOS_AMP_TEXT_BASE}
    KICKOS_AMP_TEXT_SHARE=${KICKOS_AMP_TEXT_SHARE})
  # The fingerprint covers the Kconfig half alone: two images differing only in a cache entry
  # that is no Kconfig symbol, KICKOS_KERNEL_DATA_RESERVE among them, carry the same one.
  # build-partition.sh covers that half by configuring every peer from node 0's cache entries.
  add_link_options("LINKER:--defsym=kickos_amp_config_fp_hi=0x${KICKOS_AMP_CONFIG_FP_HI}"
                   "LINKER:--defsym=kickos_amp_config_fp_lo=0x${KICKOS_AMP_CONFIG_FP_LO}")
  # The window's type is derived from no Kconfig symbol, so the merge compares it beside the
  # fingerprint: each kernel maps the window by its own image's.
  add_link_options("LINKER:--defsym=kickos_amp_window_uncached=${KICKOS_AMP_WINDOW_UNCACHED}")
  message(STATUS
    "KickOS: AMP node ${KICKOS_AMP_NODE_ID} of ${KICKOS_AMP_NODES} on core "
    "${KICKOS_AMP_SELF_CORE}, map ${KICKOS_AMP_NODE_CORES}, kconfig "
    "${KICKOS_AMP_CONFIG_FP_HI}${KICKOS_AMP_CONFIG_FP_LO}, window uncached "
    "${KICKOS_AMP_WINDOW_UNCACHED}")
endif()

if(KICKOS_AMP_NODE)
  math(EXPR _amp_port_far "${KICKOS_AMP_PORT_COUNT} - ${KICKOS_AMP_PORT_LOCAL}")
  message(STATUS
    "KickOS: AMP node ${KICKOS_AMP_SELF_NODE} derives ${KICKOS_AMP_PORT_LOCAL} local port(s) and "
    "${_amp_port_far} far endpoint(s) from KICKOS_AMP_PORTS='${KICKOS_AMP_PORTS}'")
endif()
