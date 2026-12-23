# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The runtime clock retune from an app holding AUTH_PSTATE: the console, the monotonic clock and the
# timer across MAX to LOW and back. Judged from a silicon capture, no emulator moving its CPU clock.
add_executable(clockretune main.cc)
kickos_app_system(clockretune COMPOSITION system.yaml)
kickos_emit_image(clockretune)
kickos_app_judge(clockretune tests/integration/check_clockretune.sh)
