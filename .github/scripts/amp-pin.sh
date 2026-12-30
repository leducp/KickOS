#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Posture pin for an AMP preset, read from the RESOLVED partition.
#
# usage: amp-pin.sh <build-dir> <expected node index> <shared|own> <expected node count>
#                   <cached|uncached>
#
# Every AMP test is registered by a CMake clause keyed on the posture, so a preset that lost it
# does not FAIL those tests, it stops registering them, and ctest passes on a run that covered
# the plain arm64 posture under another name.
#
# Non-circular by construction: the expected values are LITERALS the caller states, and the file
# read is the partition's own generated description rather than anything that derives with the
# posture.
#
# The width is pinned for the same reason: KICKOS_AMP_NODES defaults to the core count, so a
# preset that lost its stated width fails nothing. It registers every test and passes them all
# over a NARROWER partition under the wider one's name. So is the window's memory type: a preset that
# lost KICKOS_TEST_AMP_WINDOW_UNCACHED passes every test over a cached one.

set -eu

BUILD="${1:?usage: amp-pin.sh <build-dir> <node-index> <shared|own> <node-count> <cached|uncached>}"
WANT_NODE="${2:?}"
WANT_POSTURE="${3:?}"
WANT_NODES="${4:?}"
WANT_WINDOW="${5:?}"

PORTS="$BUILD/generated/include/kickos/config/amp_ports.h"
[ -f "$PORTS" ] || { echo "amp-pin: $PORTS was not generated: this build has no partition"; exit 1; }

read_def() { # <macro>
    sed -n "s/^#define $1 \\(.*\\)\$/\\1/p" "$PORTS" | tail -1
}

COUNT="$(read_def KICKOS_AMP_PORT_COUNT)"
SELF="$(read_def KICKOS_AMP_SELF_NODE)"

if [ -z "$COUNT" ] || [ "$((COUNT))" -eq 0 ]; then
    echo "amp-pin: $BUILD states 0 partition crossing(s): every AMP test de-registers here and"
    echo "         this step would re-run the plain arm64 posture under another name"
    exit 1
fi
if [ "$((SELF))" -ne "$((WANT_NODE))" ]; then
    echo "amp-pin: $BUILD is built as node $SELF and this step needs node $WANT_NODE."
    echo "         A partition whose peer is a second node ZERO links, boots, and passes every"
    echo "         arm that runs on node 0 (docs/reference/porting.md, 'One kernel over several cores')."
    exit 1
fi

CFG="$BUILD/generated/.config"
[ -f "$CFG" ] || { echo "amp-pin: no resolved Kconfig at $CFG"; exit 1; }
OWN="$(sed -n 's/^CONFIG_KICKOS_AMP_OWN_IMAGE=\(.*\)$/\1/p' "$CFG" | tail -1)"
case "$WANT_POSTURE" in
    own)
        [ "$OWN" = 1 ] || { echo "amp-pin: $BUILD is not the own-image posture (OWN_IMAGE='$OWN')"; exit 1; }
        ;;
    shared)
        [ "$OWN" = 0 ] || { echo "amp-pin: $BUILD is not the shared-image posture (OWN_IMAGE='$OWN')"; exit 1; }
        ;;
    *)
        echo "amp-pin: unknown posture '$WANT_POSTURE'"; exit 1 ;;
esac

NODES="$(sed -n 's/^CONFIG_KICKOS_AMP_NODES=\(.*\)$/\1/p' "$CFG" | tail -1)"
if [ -z "$NODES" ] || [ "$((NODES))" -ne "$((WANT_NODES))" ]; then
    echo "amp-pin: $BUILD holds $NODES node(s) and this step needs $WANT_NODES."
    echo "         KICKOS_AMP_NODES defaults to the core count, so a lost width registers every"
    echo "         test and passes it while covering a narrower partition under this name."
    exit 1
fi

case "$(read_def KICKOS_AMP_WINDOW_UNCACHED)" in
    0) WINDOW=cached ;;
    1) WINDOW=uncached ;;
    *) echo "amp-pin: $PORTS states no KICKOS_AMP_WINDOW_UNCACHED"; exit 1 ;;
esac
if [ "$WINDOW" != "$WANT_WINDOW" ]; then
    echo "amp-pin: $BUILD maps its window $WINDOW and this step needs it $WANT_WINDOW."
    exit 1
fi

echo "amp-pin: $BUILD is node $SELF of $NODES in a $WANT_POSTURE-image partition naming $COUNT crossing(s) over a $WINDOW window"
