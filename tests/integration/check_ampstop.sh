#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Boots a partition whose nodes stop one after the other, by a panic or an ordered shutdown, and
# asserts that each node still running saw it: its parked callers ended with -KOS_EPIPE, its later
# calls were refused, and it went on. The emulator ends with the last node, so a node that hangs or
# takes the machine with it fails here too.
#
# usage: check_ampstop.sh <unused.elf> <cmake> <build-dir> <artefact> <nodes> <last>

set -u
here="$(dirname "$0")"
. "$here/../lib/gate.sh"
: "${QEMU_TIMEOUT:=60}"

: "${1:?usage: check_ampstop.sh <unused.elf> <cmake> <build> <artefact> <nodes> <last>}"
CMAKE="${2:?}"
BUILD="${3:?}"
ART="${4:?}"
NODES="${5:?}"
LAST="${6:?}"

need_qemu_machine
target="amp_partition_ampstop_$LAST"
echo "== building $target =="
"$CMAKE" --build "$BUILD" --target "$target" >/dev/null 2>&1 || fail "$target did not build"
[ -f "$ART" ] || fail "no artefact at $ART after building $target"

scratch_dir
serial1_capture
run_image "$ART"
ALL="$(printf '%s\n%s\n' "$OUT" "$(serial1_out)")"
printf '%s\n' "$ALL"

said() { # <what> <extended regex>
    printf '%s\n' "$ALL" | grep -qE "$2" || fail "$1"
}

panics=0
if [ "$NODES" -eq 2 ]; then
    [ "$LAST" -ne 0 ] || panics=1
else
    panics=1
fi
seen="$(printf '%s\n' "$ALL" | grep -cE '^KERNEL PANIC: ampstop: this node stops')"
[ "$seen" -eq "$panics" ] || fail "$seen node(s) panicked and $panics should have"
# A crash tells the peers as well, so a node that crashes where it should shut down reads the same to them.
ends="$(printf '%s\n' "$ALL" | grep -cE "$KOS_PANIC_RE")"
[ "$ends" -eq "$panics" ] || fail "$ends crash line(s) and $panics should have been printed"

# Every node that has not stopped before the victim reports it.
victim=$((NODES - 1))
while [ "$victim" -ge 0 ]; do
    if [ "$victim" -ne "$LAST" ]; then
        said "node $victim did not answer node $LAST before it stopped" \
            "^ampstop: node $victim answers node $LAST\$"
        node=0
        while [ "$node" -lt "$NODES" ]; do
            if [ "$node" -lt "$victim" ] || [ "$node" -eq "$LAST" ]; then
                said "node $node did not outlive node $victim" \
                    "^ampstop: node $node outlived node $victim: [0-9]+ parked callers ended, later ones refused\$"
            fi
            node=$((node + 1))
        done
    fi
    victim=$((victim - 1))
done
said "node $LAST never reached its end" "^ampstop: node $LAST is the last\$"
[ "$RC" -eq 0 ] || fail "the emulator ended with status $RC, not the last node's 0"
echo "PASS: node $LAST outlived the other $((NODES - 1))"
