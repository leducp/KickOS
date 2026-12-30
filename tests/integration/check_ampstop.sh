#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Boots a partition whose nodes stop one after the other, by a panic or an ordered shutdown, and
# asserts that each node still running saw it: its parked callers ended with -KOS_EPIPE, its later
# calls were refused, its sleeping watcher was woken, its kernel printed the stop once, and it went on; and that the last node took
# the send each other left behind. The emulator ends with the last node, so a node that hangs or
# takes the machine with it fails here too, and it ends with that node's own status, which it gives
# only once it has seen the others stop.
#
# <mute> lists the nodes with no console, comma-separated: a panic there prints nothing, and the
# node's tasks write through node 0's relay, so what they say once node 0 stopped reaches nobody. The
# status alone speaks for such a node then.
#
# usage: check_ampstop.sh <unused.elf> <cmake> <build-dir> <artefact> <nodes> <last> [<mute>]

set -u
here="$(dirname "$0")"
. "$here/../lib/gate.sh"
: "${QEMU_TIMEOUT:=60}"

: "${1:?usage: check_ampstop.sh <unused.elf> <cmake> <build> <artefact> <nodes> <last> [<mute>]}"
CMAKE="${2:?}"
BUILD="${3:?}"
ART="${4:?}"
NODES="${5:?}"
LAST="${6:?}"
MUTE="${7:-}"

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

is_mute() { # <node>
    case ",$MUTE," in
        *",$1,"*) return 0 ;;
        *) return 1 ;;
    esac
}

# Whether <node>'s words reach a console once <victim> has stopped, and every node above it.
heard() { # <node> <victim>
    ! is_mute "$1" || [ "$2" -ne 0 ]
}

panics=0
if [ "$NODES" -eq 2 ]; then
    if [ "$LAST" -eq 0 ] && ! is_mute 1; then
        panics=1
    fi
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
        if heard "$LAST" "$victim"; then
            said "node $LAST did not take the send of node $victim" \
                "^ampstop: node $LAST took the send node $victim left, and no call\$"
        fi
        node=0
        lines=0
        while [ "$node" -lt "$NODES" ]; do
            if { [ "$node" -lt "$victim" ] || [ "$node" -eq "$LAST" ]; } && ! is_mute "$node"; then
                lines=$((lines + 1))
            fi
            if { [ "$node" -lt "$victim" ] || [ "$node" -eq "$LAST" ]; } && heard "$node" "$victim"; then
                said "node $node did not outlive node $victim" \
                    "^ampstop: node $node outlived node $victim: [0-9]+ parked callers ended, later ones refused\$"
                said "node $node's watcher was not told that node $victim stopped" \
                    "^ampstop: node $node's watcher was told that node $victim stopped\$"
            fi
            node=$((node + 1))
        done
        seen="$(printf '%s\n' "$ALL" | grep -cE "^KickOS: node $victim stopped\$")"
        [ "$seen" -eq "$lines" ] || fail "$seen kernel(s) printed that node $victim stopped and $lines should have"
    fi
    victim=$((victim - 1))
done
if heard "$LAST" 0; then
    said "node $LAST never reached its end" "^ampstop: node $LAST is the last\$"
fi
# user/apps/common/ampstop/rows.h, LAST_STATUS.
want=$((40 + LAST))
[ "$RC" -eq "$want" ] || fail "the emulator ended with status $RC, not node $LAST's own $want"
echo "PASS: node $LAST outlived the other $((NODES - 1))"
