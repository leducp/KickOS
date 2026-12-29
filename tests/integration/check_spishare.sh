#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# spishare (user/apps/common/spishare) under QEMU: four tasks read one flash on a served SPI bus, each in
# transactions the others must wait for, and one of them drives a second bus itself. The flash counts bytes
# alone, so one byte clocked inside another task's transaction makes an identity wrong.
#
#   check_spishare.sh <image>

set -u
. "$(dirname "$0")/../lib/gate.sh"
elf="${1:?usage: check_spishare.sh <image>}"
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
scratch_dir
head -c 2097152 /dev/urandom > "$TMP/flash"
QEMU_EXTRA="${QEMU_EXTRA:-} -drive if=none,id=kosflash,format=raw,file=$TMP/flash -device m25p16,drive=kosflash"

run_image "$elf"
printf '%s\n' "$OUT"
assert_no_panic "a panic in spishare"
printf '%s\n' "$OUT" | grep -qxF '[spishare] PASS' || fail "spishare did not pass"

# Twenty rounds for each of the three clients, three for the slave, and nobody left out.
_full="$(printf '%s\n' "$OUT" | grep -c '^\[spishare\] client: 20 good, 0 bad, [0-9]* waited, rc 0$')" || _full=0
[ "$_full" -eq 3 ] || fail "$_full of the 3 clients read every identity"
printf '%s\n' "$OUT" | grep -q '^\[spishare\] client: 3 good, 0 bad, ' || fail "the slave did not read the flash"
printf '%s\n' "$OUT" | grep -q '^\[spishare\] PASS own bus, 100 cycles, ' || fail "the slave's own bus did not run"
_waited="$(printf '%s\n' "$OUT" | sed -n 's/^\[spishare\] client: .* bad, \([0-9]*\) waited.*/\1/p' | awk '{ n += $1 } END { print n + 0 }')"
[ "$_waited" -gt 0 ] || fail "no client ever waited for another's transaction, so nothing was shared"
echo "PASS: 63 identities read whole by four tasks, $_waited of them after a wait for another task's transaction"
