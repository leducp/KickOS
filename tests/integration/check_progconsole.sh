#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The uart program and two clients of it, for progconsole (user/apps/common/progconsole). The reader, which
# holds `read` alone, must be told of bytes and read one, and the writer, which holds `write` alone, must
# never be told of a byte.
#
#   check_progconsole.sh <image> typed     under QEMU, the program being the console: every line after the
#                                          kernel's banner reaches the wire through it, and this gate types
#                                          one byte once the writer asks for it. The emulated transmitter
#                                          refuses no byte, so no write is cut short.
#   check_progconsole.sh <image> loopback  on the sim: the writer's own bytes come back, and one of its
#                                          writes must be cut short, then it must be told of room.

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${QEMU_TIMEOUT:=30}"
_usage="usage: check_progconsole.sh <image> typed|loopback"
elf="${1:?$_usage}"
[ -f "$elf" ] || fail "no image at $elf"

# Opened read-write: a write-only open of a pipe the emulator has left blocks for good.
FED=0
type_then_last_line() { # <log>
    if [ "$FED" -eq 0 ] && grep -q -F -e '[progconsole] type now' "$1"; then
        printf 'K' 1<>"$TMP/u.in"
        FED=1
    fi
    grep -q -E '^\[progconsole\] (PASS|ERROR)' "$1"
}

_short=""
case "${2:?$_usage}" in
    typed)
        need_qemu_machine
        need_qemu
        scratch_dir
        mkfifo "$TMP/u.in" "$TMP/u.out" || fail "mkfifo failed in $TMP"
        QEMU_EXTRA="${QEMU_EXTRA:-} -monitor none -chardev pipe,id=kosu,path=$TMP/u,logfile=/dev/stdout,logappend=on -serial chardev:kosu"
        KOS_POLL_UNTIL=type_then_last_line
        poll_image "$elf" '^\[progconsole\]'
        ;;
    loopback)
        run_image "$elf"
        _short="write: a long write cut short, then told of room"
        ;;
    *) fail "$_usage" ;;
esac
assert_no_panic "a panic in progconsole"
if has_e '\[progconsole\] ERROR|failed to start'; then
    fail "progconsole reported a failure"
fi
printf '%s\n' "$OUT" | grep -qxF '[progconsole] PASS' || fail "progconsole did not reach its last line"
for _arm in "read: a write refused" "read: a read taken" "read: of a byte received" \
            "write: a read refused" "write: written" "$_short" "write: told of no byte received"; do
    # Not whole: the two clients share the wire, so one's line may start behind the other's bytes.
    printf '%s\n' "$OUT" | grep -qF "[progconsole] ok - $_arm" || fail "no line for '$_arm'"
done
echo "PASS: the uart program tells each client only what its right lets it know"
