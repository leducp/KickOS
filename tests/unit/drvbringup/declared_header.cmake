# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The header kickos_add_driver generates from a driver's declaration, for a host test of a driver
# whose chip the host build does not configure:
#   cmake -DROOT=<repo root> -DDECLARATION=<the driver's CMakeLists.txt> -DOUT=<header> -P <this>
cmake_minimum_required(VERSION 3.24)
include("${ROOT}/cmake/driver_geometry.cmake")
include("${ROOT}/cmake/driver_metadata.cmake")

function(kickos_add_driver name)
  kickos_driver_metadata(${name} _packaged _json _header ${ARGN})
  file(WRITE "${OUT}" "${_header}")
endfunction()

include("${DECLARATION}")
