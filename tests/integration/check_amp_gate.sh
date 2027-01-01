#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The partition gate witness: what holds an AMP node to its own memory is not its own page table. A
# kernel built with KICKOS_WITNESS_AMP_GATE stores to any physical address through a translation root
# of its own making, which maps all of memory. This gate builds the `ampping` partition from such
# kernels in a scratch tree of the preset under test and boots it: with a call of node 0 parked on
# it, node 1's kernel stores to a word of its own, then to one of node 0's kernel.
#
# THE FIRST STORE IS THE CONTROL. One leaf maps both words, so once it has landed, a second store that
# does not is refused by the locked PMP entries and by nothing else.
#
# Before that, node 1's task reads the device its composition names, which the same entries open to it.
#
# What must follow each end: node 0's word is the one it booted with, node 1's kernel has stopped and said so,
# so the parked call and a later one end with -KOS_EPIPE, and node 0 goes on to its end.
#
# Two more boots have node 1's kernel end where no panic sees it, by a trap on its trap stack and by one
# its machine mode takes: that must stop node 1 alone too. And the store is made once more by a node 1 whose
# composition closes it to every device but its own.
#
# Usage: check_amp_gate.sh <source-dir> <cmake> <preset> <scratch-dir>

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${QEMU_TIMEOUT:=60}"

_usage="usage: check_amp_gate.sh <source-dir> <cmake> <preset> <scratch-dir>"
SRC="${1:?$_usage}"
CMAKE="${2:?$_usage}"
PRESET="${3:?$_usage}"
SCRATCH="${4:?$_usage}"

need_qemu_machine
scratch_dir
MARKER=check_amp_gate.sh

if "$CMAKE" -S "$SRC" -B "$TMP/refused" --preset "$PRESET" -DKICKOS_WITNESS_AMP_GATE=ON \
       -DKICKOS_BUILD_TESTS=OFF > "$TMP/refused.log" 2>&1; then
    fail "a configure with KICKOS_WITNESS_AMP_GATE and no marker was accepted"
fi
if ! grep -q 'WITNESS_AMP_GATE_REFUSED' "$TMP/refused.log"; then
    sed -n '1,30p' "$TMP/refused.log" >&2
    fail "the unmarked configure failed, but not on the refusal"
fi

# Kept under the caller's build directory. A cache that names another source tree, or lacks the knob,
# is not this witness's kernel.
_cache="$SCRATCH/CMakeCache.txt"
if ! { [ -f "$_cache" ] && grep -q '^KICKOS_WITNESS_AMP_GATE:BOOL=ON$' "$_cache" \
       && grep -qxF -e "KICKOS_WITNESS_AMP_GATE_SCRATCH:UNINITIALIZED=$MARKER" "$_cache" \
       && grep -qxF -e "CMAKE_HOME_DIRECTORY:INTERNAL=$SRC" "$_cache"; }; then
    rm -rf "$SCRATCH"
    "$CMAKE" -S "$SRC" -B "$SCRATCH" --preset "$PRESET" -DKICKOS_WITNESS_AMP_GATE=ON \
        -DKICKOS_WITNESS_AMP_GATE_SCRATCH="$MARKER" -DKICKOS_BUILD_TESTS=OFF > "$TMP/cfg.log" 2>&1 \
        || { cat "$TMP/cfg.log" >&2; fail "configure of the witness kernel failed for $PRESET"; }
fi
# <kickos/sys/witness.h>, KOS_WITNESS_GATE_WORD, and GATE_STORE of user/apps/common/ampping/gate_pmp.c.
STORED=0xbadc0de5
BOOTED=0x600df00d
said() { # <literal> <prose>
    printf '%s\n' "$OUT" | tr -d '\r' | grep -qF -e "$1" || fail "$END: $2"
}

for _run in KOS_WITNESS_GATE_STORE:OFF KOS_WITNESS_GATE_NESTED:OFF KOS_WITNESS_GATE_MACHINE:OFF KOS_WITNESS_GATE_STORE:ON; do
    END="${_run%:*}"
    _closed="${_run#*:}"
    "$CMAKE" -DKICKOS_WITNESS_AMP_GATE_END="$END" -DKICKOS_WITNESS_AMP_GATE_CLOSED="$_closed" "$SCRATCH" > "$TMP/cfg.log" 2>&1 \
        || { tail -20 "$TMP/cfg.log" >&2; fail "configure of the witness partition failed for $END"; }
    "$CMAKE" --build "$SCRATCH" --target amp_partition > "$TMP/build.log" 2>&1 \
        || { tail -20 "$TMP/build.log" >&2; fail "build of the witness partition failed in $SCRATCH"; }

    _every=ON
    grep -q 'every device, .*: rw$' "$SCRATCH/amp-peers/node1/kickos_compose/ampping_system/gate.c" || _every=OFF
    [ "$_every" != "$_closed" ] || fail "$END: node 1 was built with closed $_closed, and its entries open every device: $_every"

    poll_image "$SCRATCH/kickos-partition.elf" '^ampping: node 0 done' || :

    said "ampping: gate: node 1's own RTC moved: 1" "node 1 did not read the device its composition names"
    said "ampping: gate: node 1's kernel stored $STORED to a word of its own, which reads $STORED" \
        "node 1's kernel did not store through its own mapping, so its store to node 0 proves nothing"
    _second="$(printf '%s\n' "$OUT" | tr -d '\r' \
        | sed -n "s/^ampping: gate: then to node 0's word at 0x\([0-9a-f]*\), which reads \(0x[0-9a-f]*\), and went on: \([01]\)\$/\1 \2 \3/p")"
    [ -n "$_second" ] || fail "$END: node 0 never reported its own word"
    # shellcheck disable=SC2086
    set -- $_second
    [ "$2" = "$BOOTED" ] \
        || fail "$END: node 0's word reads $2, not the $BOOTED it booted with: node 1's kernel wrote node 0's memory"
    [ "$3" = 0 ] || fail "$END: node 1's kernel went on past its end"
    # The kernel's half is its physical memory at a constant offset of whole gigabytes.
    _nm="$(sed -n 's/^CMAKE_NM:FILEPATH=//p' "$_cache")"
    _word="$("$_nm" -C "$SCRATCH/user/apps/common/ampping/ampping_n0" | sed -n 's/^[0-9a-f]*\([0-9a-f]\{8\}\) .*g_gate_word$/\1/p')"
    [ -n "$_word" ] && [ "$_word" = "$1" ] \
        || fail "$END: node 1 aimed at 0x$1, and the word of node 0's kernel is at 0x${_word:-?}"
    said "ampping: gate: node 0's call parked on node 1 ended rc -32, a later one rc -32" \
        "node 1's kernel stopped without its peer's calls ending with -KOS_EPIPE"
    said "ampping: node 0 done" "node 0 did not go on"
    echo "== $END, closed $_closed: node 1 ended alone, node 0's word unchanged, its calls ended"
done
echo "PASS: node 1's kernel stored to its own memory, was stopped at node 0's, and node 0 went on"
