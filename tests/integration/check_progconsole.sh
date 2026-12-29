#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A program that is the console of its system, for progconsole (user/apps/common/progconsole) under QEMU:
# every line after the kernel's banner reaches the wire through it. This gate types one byte once the
# writer asks for it. The reader, which holds `read` alone, must be told of it and read it, and the
# writer, which holds `write` alone, must be told of room and never of the byte.
#
#   check_progconsole.sh <image>

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${QEMU_TIMEOUT:=30}"
elf="${1:?usage: check_progconsole.sh <image>}"
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
scratch_dir

mkfifo "$TMP/u.in" "$TMP/u.out" || fail "mkfifo failed in $TMP"
QEMU_EXTRA="${QEMU_EXTRA:-} -monitor none -chardev pipe,id=kosu,path=$TMP/u,logfile=/dev/stdout,logappend=on -serial chardev:kosu"

# Opened read-write: a write-only open of a pipe the emulator has left blocks for good.
FED=0
type_then_last_line() { # <log>
    if [ "$FED" -eq 0 ] && grep -q -F -e '[progconsole] type now' "$1"; then
        printf 'K' 1<>"$TMP/u.in"
        FED=1
    fi
    grep -q -E '^\[progconsole\] (PASS|ERROR)' "$1"
}
KOS_POLL_UNTIL=type_then_last_line

poll_image "$elf" '^\[progconsole\]'
assert_no_panic "a panic in progconsole"
if has_e '\[progconsole\] ERROR|failed to start'; then
    fail "progconsole reported a failure"
fi
printf '%s\n' "$OUT" | grep -qxF '[progconsole] PASS' || fail "progconsole did not reach its last line"
for _arm in "read: a write refused" "read: a read taken" "read: of a byte received" \
            "write: a read refused" "write: a long write cut short" "write: told of room" \
            "write: told of no byte received"; do
    # Not whole: the two clients share the wire, so one's line may start behind the other's bytes.
    printf '%s\n' "$OUT" | grep -qF "[progconsole] ok - $_arm" || fail "no line for '$_arm'"
done
echo "PASS: a program is the console, and tells each client only what its right lets it know"
