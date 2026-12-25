# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Configure against an installed package. For a board, add the toolchain file it ships:
#   cmake -S . -B build -DCMAKE_PREFIX_PATH=<prefix> \
#     -DCMAKE_TOOLCHAIN_FILE=<prefix>/lib/cmake/KickOS/toolchain-<target>.cmake

cmake_minimum_required(VERSION 3.24)
project(kickos_oot_app LANGUAGES C CXX ASM)

find_package(KickOS REQUIRED)

add_executable(oot_app main.cc)
target_link_libraries(oot_app PRIVATE KickOS::kickos KickOS::system_default)
kickos_emit_image(oot_app)
