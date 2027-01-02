# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# What a round-robin slice is charged and who runs when it ends, taken on the host fixture.
# At the translating posture of tests/unit/deathspace: every switch is taken at once, and seating
# the address space is what it costs ahead of the slice.
kickos_add_unit_test(NAME rr_slice SOURCES rr_slice.cc
  LIBRARIES kickos_kseam_aspace_one)
target_link_options(rr_slice PRIVATE -Wl,--gc-sections)
