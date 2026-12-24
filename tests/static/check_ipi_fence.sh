#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# arch_ipi_fence's barrier, read out of the LINKED IMAGE. Nothing follows the plain calls from
# amp::window_init and from the raise path, and QEMU's TCG models no store buffer, so a barrier
# deleted, weakened to one half of an acquire/release pair, or optimised away leaves every arm
# in the tree green.
#
# The barrier owed is a FULL one: the publication and the seat read are a store then a
# load, and so are the peer's seating and its drain. Release and acquire order the OPPOSITE
# direction and leave store-then-load free, which is the one a store buffer reorders. With one
# side unbarriered both may read the older value, and the message stands with no notice and no
# later scan.
#
# x86_64 owes its barrier in another body and of another kind: the send is a WRMSR to an x2APIC
# register, which may complete before the request it announces is visible (apic_doorbell_send).
# There the barrier is a sequence of fences and must stand ahead of the send.
#
# REFUSED: a body with no barrier at all, a body carrying a weaker barrier where the full one is
# owed, and a body this reader cannot decode. AN EMPTY CORPUS IS A FAILURE.
#
# usage: check_ipi_fence.sh <elf> <nm> <objdump> <full-barrier> <refused-barriers> [<symbol> <send>]
#   <full-barrier>      the operand the full barrier carries here, e.g. `ish` or `rw,rw`, or with
#                       <send> the fences in order, `mfence,lfence`
#   <refused-barriers>  the weaker ones, space-separated, e.g. `ishld ishst`
#   <symbol>            the body that owes it, arch_ipi_fence by default
#   <send>              the instruction the barrier must precede

set -eu
. "$(dirname "$0")/../lib/gate.sh"

_usage="usage: check_ipi_fence.sh <elf> <nm> <objdump> <full-barrier> <refused-barriers> [<symbol> <send>]"
elf="${1:?$_usage}"
nm="${2:?$_usage}"
objdump="${3:?$_usage}"
full="${4:?$_usage}"
refused="${5:-}"

SYM="${6:-arch_ipi_fence}"
send="${7:-}"
SYM_FLOOR=100

[ -f "$elf" ] || fail "no image at $elf"
[ -x "$nm" ] || fail "no nm at $nm; the symbol table cannot be read out of the image"
[ -x "$objdump" ] || fail "no objdump at $objdump; there is no instruction stream to decode"

scratch_dir

# --- the reader ---------------------------------------------------------------
# One record: the barrier's operand, and how many instructions the body holds. The operand is
# what separates a full barrier from a half, so a mnemonic-only reader would see neither. With
# send= set, the record is the fences ahead of the first send instead.
# HALF A PROGRAM: `seen` and the body scope come from gate.sh's scoped_body, which reads
# tests/lib/objdump_scope.awk ahead of this file.
cat > "$TMP/reader.awk" <<'AWK'
{
    text = $0
    sub(/^[^:]*:[ \t]*/, "", text)
    sub(/[ \t]*\/\/.*$/, "", text)
    sub(/[ \t]*#.*$/, "", text)
    mnem = text
    sub(/[ \t].*$/, "", mnem)
    ops = text
    sub(/^[^ \t]*[ \t]*/, "", ops)
    gsub(/[ \t]/, "", ops)
    n++
    if (send != "") {
        if (mnem == send) { sent = 1 }
        if (!sent && mnem ~ /^[lms]fence$/) { bar = bar sep mnem; sep = "," }
        next
    }
    if ((mnem == "dmb" || mnem == "fence") && bar == "") { bar = ops; if (bar == "") bar = "-" }
}
END {
    if (!seen) { print "NOSYM"; exit }
    if (n == 0) { print "NOINSN"; exit }
    if (send != "" && !sent) { print "NOSEND " n; exit }
    if (bar == "") { print "NOBARRIER " n; exit }
    print "BARRIER " bar " " n
}
AWK

read_body() { # <listing> <symbol>
    scoped_body "$TMP/reader.awk" "$1" "$2" -v send="$send"
}

plant_barrier() { # <barrier>
    if [ -z "$send" ]; then
        printf '    1000:\tdmb\t%s\n' "$1"
        return
    fi
    for _pb in $(echo "$1" | tr ',' ' '); do
        printf '    1000:\t%s\n' "$_pb"
    done
}

plant() { # <file> <symbol> <barrier or ->
    {
        echo "0000000000001000 <$2>:"
        if [ "$3" != - ]; then
            plant_barrier "$3"
        fi
        if [ -n "$send" ]; then
            printf '    1010:\t%s\n' "$send"
        fi
        printf '    1014:\tret\n'
    } > "$1"
}

# --- the reader's controls, before the image is read --------------------------
# In the shape the invocation below produces (--no-show-raw-insn): a control carrying the
# raw-bytes column would read its first byte group as the mnemonic.
plant "$TMP/ctl_full" "$SYM" "$full"
plant "$TMP/ctl_gone" "$SYM" -
plant "$TMP/ctl_other" somebody_else "$full"

_p="$(read_body "$TMP/ctl_full" "$SYM")"
case "$_p" in
    "BARRIER $full "*) : ;;
    *) fail "the reader did not find a planted full barrier (got '$_p')" ;;
esac
_p="$(read_body "$TMP/ctl_gone" "$SYM")"
case "$_p" in
    NOBARRIER*) : ;;
    *) fail "the reader did not report a planted body whose barrier was DELETED (got '$_p').
  That is the case this gate exists for, so a reader that cannot see it proves nothing." ;;
esac
ctl_dead_reader "$(read_body "$TMP/ctl_other" "$SYM")" \
    "a listing defining another symbol would read as this one's clean body"

for _bad in $refused; do
    plant "$TMP/ctl_half" "$SYM" "$_bad"
    _p="$(read_body "$TMP/ctl_half" "$SYM")"
    case "$_p" in
        "BARRIER $_bad "*) : ;;
        *) fail "the reader did not read back a planted '$_bad' operand (got '$_p')" ;;
    esac
done
if [ -n "$send" ]; then
    {
        echo "0000000000001000 <$SYM>:"
        plant_barrier "$full"
    } > "$TMP/ctl_nosend"
    _p="$(read_body "$TMP/ctl_nosend" "$SYM")"
    case "$_p" in
        NOSEND*) : ;;
        *) fail "the reader did not report a planted body with no '$send' (got '$_p')" ;;
    esac
    plant "$TMP/ctl_after" "$SYM" -
    plant_barrier "$full" >> "$TMP/ctl_after"
    _p="$(read_body "$TMP/ctl_after" "$SYM")"
    case "$_p" in
        NOBARRIER*) : ;;
        *) fail "the reader took a barrier planted AFTER the send for one ahead of it (got '$_p')" ;;
    esac
fi
echo "== control: the reader reports a full barrier, a deleted one, a foreign symbol, and"
echo "   each of the weaker barriers this arch refuses"

# --- the image ----------------------------------------------------------------
# Through tool_out, not a bare pipe into wc -l: piped, a crashing nm would leave wc -l
# reporting 0 with exit 0, and the floor check below would blame a small image rather than nm.
tool_out "$TMP/nm_defined" "^[0-9a-fA-F]+ [A-Za-z] " "$nm" --defined-only "$elf"
defined="$(wc -l < "$TMP/nm_defined" | tr -d ' ')"
[ "$defined" -ge "$SYM_FLOOR" ] || fail "nm reported only $defined defined symbol(s) in $elf,
  below the floor of $SYM_FLOOR: the symbol table was not read, whatever it printed"

"$objdump" -d --no-show-raw-insn "$elf" > "$TMP/listing" \
    || fail "objdump could not disassemble $elf"

verdict="$(read_body "$TMP/listing" "$SYM")"
case "$verdict" in
    NOSYM)
        fail "$elf defines no $SYM. It is reached through a plain call that no callgraph gate
  follows, so an image without it is exactly the silent deletion this gate exists to refuse." ;;
    NOINSN)
        fail "$SYM decodes to no instruction in $elf" ;;
    NOSEND*)
        fail "$SYM carries no '$send' in $elf ($verdict), so nothing here shows what its barrier precedes" ;;
    NOBARRIER*)
        [ -z "$send" ] || fail "$SYM carries NO fence ahead of its '$send' in $elf ($verdict).
  The interrupt may then reach a core before the request it announces, and no run in this tree
  can tell: QEMU delivers it only after the store."
        fail "$SYM carries NO barrier instruction in $elf ($verdict).
  The store-then-load pairing a node's bring-up rests on is unordered without it, and no run in
  this tree can tell: QEMU models no store buffer, so every arm resting on the pairing stays
  green. See arch_ipi_fence in arch/include/kickos/arch/arch.h." ;;
esac

got="$(echo "$verdict" | cut -d' ' -f2)"
count="$(echo "$verdict" | cut -d' ' -f3)"
if [ -z "$send" ]; then
    for _bad in $refused; do
        [ "$got" != "$_bad" ] || fail "$SYM carries a ONE-DIRECTIONAL barrier '$got' in $elf.
  Release and acquire order the opposite direction to the one this pairing needs and leave
  store-then-load free, which is the direction a store buffer reorders."
    done
fi
[ "$got" = "$full" ] || fail "$SYM carries barrier '$got', and this arch owes '$full'"

echo "PASS: $SYM carries a full '$got' barrier in a body of $count instruction(s)"
