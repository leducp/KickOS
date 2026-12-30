#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Gate on the configure-time refusals of an AMP partition (cmake/amp_share.cmake): a partition no
# memory of the chip holds, and over its user share a
# share past the region every node writes, an uncached share where the kernel's view has no type
# of its own, and a share no one region describes, and of several instances sharing one image's
# heap with no address space between them, each refusal PAIRED WITH A CONTROL.
#
# The module is driven in SCRIPT MODE against the SAME functions the build calls.
#
#   tests/static/check_amp_share.sh <src-dir> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

if [ "$#" -ne 2 ]; then
    fail "usage: check_amp_share.sh <src-dir> <cmake>"
fi
SRC="$(cd "$1" && pwd)" || fail "no source tree at $1"
CMAKE="$2"

MODULE="$SRC/cmake/amp_share.cmake"
[ -f "$MODULE" ] || fail "no module at $MODULE, so every arm below would test nothing"
command -v "$CMAKE" >/dev/null 2>&1 || [ -x "$CMAKE" ] || fail "cmake not executable: $CMAKE"

grep -q 'kickos_amp_share_check' "$SRC/cmake/amp_partition.cmake" \
    || fail "cmake/amp_partition.cmake does not call kickos_amp_share_check, so the refusals
    this gate exercises are wired to nothing"
grep -q '^kickos_multi_instance_heap_check(' "$SRC/CMakeLists.txt" \
    || fail "CMakeLists.txt does not call kickos_multi_instance_heap_check, so the multi-instance
    refusal this gate exercises is wired to nothing"
grep -q 'kickos_amp_share_granule_check' "$SRC/cmake/amp_partition.cmake" \
    || fail "cmake/amp_partition.cmake does not call kickos_amp_share_granule_check, so the
    granule refusal this gate exercises is wired to nothing"

grep -q 'kickos_amp_partition_fit_check' "$SRC/cmake/amp_partition.cmake" \
    || fail "cmake/amp_partition.cmake does not call kickos_amp_partition_fit_check, so the fit
    refusal this gate exercises is wired to nothing"

scratch_dir

DRIVER="$TMP/drive.cmake"
cat >"$DRIVER" <<EOF
list(APPEND CMAKE_MODULE_PATH "$SRC/cmake")
include(amp_share)
kickos_amp_share_check(SHARE "\${AS_SHARE}" WINDOW "\${AS_WINDOW}" UNCACHED "\${AS_UNCACHED}"
                       TRANSLATES "\${AS_TRANSLATES}" ORIGIN "the fixture")
kickos_amp_share_granule_check(SHARE "\${AS_SHARE}" BASE "\${AS_BASE}" MIN_REGION "\${AS_MIN}"
                               POW2 "\${AS_POW2}" ORIGIN "the fixture")
message(STATUS "SHARE-ACCEPTED")
EOF

# <share> <window> <uncached> <translates> <base> <min_region> <pow2>
rc_of() {
    "$CMAKE" "-DAS_SHARE=$1" "-DAS_WINDOW=$2" "-DAS_UNCACHED=$3" "-DAS_TRANSLATES=$4" \
        "-DAS_BASE=$5" "-DAS_MIN=$6" "-DAS_POW2=$7" -P "$DRIVER" >"$TMP/out" 2>&1
}

# <label> <phrase the refusal must name> <rc_of arguments...>
expect_refusal() {
    _label="$1"
    _phrase="$2"
    shift 2
    if rc_of "$@"; then
        fail "$_label: ($*) was ACCEPTED. $(cat "$TMP/out")"
    fi
    if grep -q 'SHARE-ACCEPTED' "$TMP/out"; then
        fail "$_label: the module reached its accept marker despite failing"
    fi
    # cmake wraps a message, so the phrase is matched across its lines.
    tr -s ' \n' '  ' <"$TMP/out" >"$TMP/flat"
    grep -q "$_phrase" "$TMP/flat" && grep -q 'the fixture' "$TMP/flat" \
        || fail "$_label: refused, but not saying why or naming the configuration to fix. Got:
    $(cat "$TMP/out")"
    echo "amp_share: REFUSED $_label ($*)"
}

# <label> <rc_of arguments...>
expect_accept() {
    _label="$1"
    shift
    if ! rc_of "$@"; then
        fail "$_label: ($*) was REFUSED and should not be. $(cat "$TMP/out")"
    fi
    grep -q 'SHARE-ACCEPTED' "$TMP/out" \
        || fail "$_label: exited 0 without reaching the accept marker, so this control asserts
    nothing"
    echo "amp_share: accepted $_label ($*)"
}

NOTHING='leaves the kernel nothing'
expect_refusal "one byte past the window" "$NOTHING" 0x200001 0x200000 OFF ON 0x48000000 0 0
expect_refusal "the whole window" "$NOTHING" 0x200000 0x200000 OFF ON 0x48000000 0 0
# The control: one byte inside, which is the one clause that differs.
expect_accept "one byte short" 0x1FFFFF 0x200000 OFF ON 0x48000001 0 0
expect_accept "the top half" 0x100000 0x200000 OFF ON 0x48100000 0 0
# No share, the default, at any window.
expect_accept "no share" 0x0 0x8000 OFF OFF 0x2007C000 32 0

# The kernel's own view takes the share's type only where it translates.
expect_refusal "uncached on a region unit" 'does not translate' 0x4000 0x8000 ON OFF 0x2007C000 32 0
expect_accept "uncached, translating" 0x200000 0x400000 ON ON 0x48200000 0 0
expect_accept "cached on a region unit" 0x4000 0x8000 OFF OFF 0x2007C000 32 0

# One region of the unit: a granule multiple on a base+limit unit, a power of two on its own
# alignment on a pow2 one.
REGION='no one region'
expect_refusal "a part granule" "$REGION" 0x4010 0x8000 OFF OFF 0x2007BFF0 32 0
expect_accept "whole granules" 0x4020 0x8000 OFF OFF 0x2007BFE0 32 0
expect_refusal "pow2 unit, not a power" "$REGION" 0x3000 0x8000 OFF OFF 0x4087D000 8 1
expect_refusal "pow2 unit, misaligned" "$REGION" 0x4000 0x8000 OFF OFF 0x4087A000 8 1
expect_accept "pow2 unit, aligned power" 0x4000 0x8000 OFF OFF 0x4087C000 8 1

FIT_DRIVER="$TMP/drive_fit.cmake"
cat >"$FIT_DRIVER" <<EOF
list(APPEND CMAKE_MODULE_PATH "$SRC/cmake")
include(amp_share)
kickos_amp_partition_fit_check(BASE "\${AF_BASE}" SLICES "\${AF_SLICES}" WINDOW "\${AF_WINDOW}"
                               MEMORIES \${AF_MEMORIES} ORIGIN "the fixture")
message(STATUS "SHARE-ACCEPTED")
EOF

# <accept|refuse> <label> <base> <slices> <window>, against two memories with a gap between them.
fit() {
    if "$CMAKE" "-DAF_BASE=$3" "-DAF_SLICES=$4" "-DAF_WINDOW=$5" \
           "-DAF_MEMORIES=low=0x20000000:0x10000;dram=0x80000000:0x4000000" -P "$FIT_DRIVER" \
           >"$TMP/out" 2>&1; then
        [ "$1" = accept ] || fail "$2: ($3 $4 $5) was ACCEPTED"
        grep -q 'SHARE-ACCEPTED' "$TMP/out" || fail "$2: exited 0 without reaching the accept marker"
        echo "amp_share: accepted $2 ($3 $4 $5)"
        return 0
    fi
    tr -s ' \n' '  ' <"$TMP/out" >"$TMP/flat"
    [ "$1" = refuse ] || fail "$2: ($3 $4 $5) was REFUSED and should not be. $(cat "$TMP/out")"
    grep -q 'no memory of the chip holds it' "$TMP/flat" && grep -q 'the fixture' "$TMP/flat" \
        && grep -q 'dram \[0x80000000, 0x84000000)' "$TMP/flat" \
        || fail "$2: refused, but not saying why, or naming neither the chip's memory nor the
    configuration to fix. Got: $(cat "$TMP/out")"
    echo "amp_share: REFUSED $2 ($3 $4 $5)"
}
fit accept "the whole of a memory" 0x80000000 0x3C00000 0x400000
fit refuse "one page past its end" 0x80000000 0x3C01000 0x400000
fit refuse "slices that fit and a region above them that does not" 0x80000000 0x4000000 0x400000
fit refuse "one page before its base" 0x7FFFF000 0x1000000 0x400000
fit refuse "a memory the chip has not" 0x40000000 0x1000000 0x400000
fit accept "inside the other memory" 0x20000000 0x8000 0x8000
fit refuse "from one memory into the gap" 0x20008000 0x8000 0x8000

MI_DRIVER="$TMP/drive_mi.cmake"
cat >"$MI_DRIVER" <<EOF
list(APPEND CMAKE_MODULE_PATH "$SRC/cmake")
include(amp_share)
kickos_multi_instance_heap_check(MULTI "\${MI_MULTI}" TRANSLATES "\${MI_TRANSLATES}"
                                 ORIGIN "the fixture")
message(STATUS "SHARE-ACCEPTED")
EOF

# <multi> <translates>
mi_rc_of() {
    "$CMAKE" "-DMI_MULTI=$1" "-DMI_TRANSLATES=$2" -P "$MI_DRIVER" >"$TMP/out" 2>&1
}

if mi_rc_of ON 0; then
    fail "several instances over one region image were ACCEPTED. $(cat "$TMP/out")"
fi
tr -s ' \n' '  ' <"$TMP/out" >"$TMP/flat"
grep -q 'no lock would serialise them' "$TMP/flat" && grep -q 'the fixture' "$TMP/flat" \
    || fail "the multi-instance refusal did not say why or name the configuration. Got:
    $(cat "$TMP/out")"
echo "amp_share: REFUSED several instances over one region image"
for _mi in "OFF 0" "ON 1"; do
    # shellcheck disable=SC2086
    mi_rc_of $_mi || fail "multi-instance control ($_mi) was REFUSED. $(cat "$TMP/out")"
    grep -q 'SHARE-ACCEPTED' "$TMP/out" \
        || fail "multi-instance control ($_mi) exited 0 without reaching the accept marker"
    echo "amp_share: accepted multi-instance control ($_mi)"
done

echo "amp_share: OK"
