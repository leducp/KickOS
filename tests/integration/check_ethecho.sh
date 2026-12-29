#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# ethecho (user/apps/common/ethecho) echoes raw frames through the port it drives, over QEMU's network.
# ethecho_peer.py is the far end of the wire, and judges what comes back. With `crash` the image is ethrestart
# (user/apps/common/ethrestart), whose echo that end crashes and the init restarts.

set -u
. "$(dirname "$0")/../lib/gate.sh"
elf="${1:?usage: check_ethecho.sh <image> [crash]}"
CRASH="${2:-}"
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
command -v python3 > /dev/null || fail "no python3 for the far end of the wire"
scratch_dir

QEMU_EXTRA="${QEMU_EXTRA:-} -netdev stream,id=wire,server=off,addr.type=unix,addr.path=$TMP/wire -net nic,netdev=wire,macaddr=52:54:00:12:34:5a"
python3 "$(dirname "$0")/ethecho_peer.py" "$TMP/wire" "$TMP/ready" "${QEMU_TIMEOUT:-60}" $CRASH > "$TMP/peer" 2>&1 &
_peer=$!
_tries=0
while [ ! -S "$TMP/wire" ] && [ "$_tries" -lt 50 ]; do
    sleep 0.1
    _tries=$((_tries + 1))
done

ready_then_last_line() { # <log>
    if grep -q -F -e '[ethecho] ready' "$1"; then
        : > "$TMP/ready"
    fi
    # A far end that gave up says nothing more, and the program waits for good.
    if ! kill -0 "$_peer" 2> /dev/null && ! grep -q 'came back whole' "$TMP/peer"; then
        return 0
    fi
    grep -q -E "$LAST" "$1"
}
LAST='^\[ethecho\] (PASS|FAIL).?$'
if [ "$CRASH" = crash ]; then
    LAST='^\[ethrestart\] (PASS|FAIL)'
fi
KOS_POLL_UNTIL=ready_then_last_line

poll_image "$elf" '^\[ethecho\]'
wait "$_peer"
_judged=$?
cat "$TMP/peer"
assert_no_panic "a panic in ethecho"
[ "$_judged" -eq 0 ] || fail "the far end of the wire is not satisfied"
printf '%s\n' "$OUT" | grep -qxF '[ethecho] PASS' || fail "ethecho did not reach its last line"
if [ "$CRASH" = crash ]; then
    printf '%s\n' "$OUT" | grep -qF '[ethrestart] PASS' || fail "ethecho did not live as often as it was crashed"
    echo "PASS: ethecho echoed again after each crash, every frame whole and in order"
    exit 0
fi
echo "PASS: every frame came back whole and in order, lent and copied, through a receive ring held full"
