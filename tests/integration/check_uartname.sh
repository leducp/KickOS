#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The UART class's open by name: uartname opens the board's /dev/uart1 through the chip's engine
# and writes one line, which must come out of the emulator's second serial.
#
#   check_uartname.sh <image>

set -u
. "$(dirname "$0")/../lib/gate.sh"
IMAGE="${1:?usage: check_uartname.sh <image>}"
need_qemu_machine

scratch_dir
serial1_capture
run_image "$IMAGE"
assert_no_panic "a panic in uartname"
require_on_wire '[uartname] PASS' "uartname did not open /dev/uart1 and write its line"
serial1_out | grep -qxF 'uartname: by name' \
    || fail "the second serial carries no line written through /dev/uart1"
echo "PASS: /dev/uart1 opened by name and carried its line"
