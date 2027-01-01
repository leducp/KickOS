#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The refusals of a system target, each an image
# built out of tree against the build's installed package (tests/lib/system_link), which must
# fail naming its rule:
#
#   check_system_link.sh <kickos-build> <kickos-source> <cmake> <arm>
#
#   none      KickOS::kernel with no system target: the link names kickos_link_one_system_target,
#             and no undefined symbol of the chip script's comes first
#   two       two system targets: the symbol is defined twice
#   program   a composition naming a program no target defines: the configure names it
#   library   a composition naming the uart program in a project with a library of that name: the
#             configure says that KickOS ships one and who takes its name
#   stack     a stack at KICKOS_MIN_STACK_SIZE in an image with a thread-local object: the
#             thread-local assert
#   arena     a stack the chip file's arena holds and the linked image's does not: the arena assert
#   heap      a `heap` past what the image carves for it: the heap assert, or where each task's
#             window carves its heap, one past the board's RAM: the arena replay
#   noheap    a system target whose link defines no heap: the assert tying the heap to it
#   refused   a task above the build's priority range: the configure fails with the tool's line,
#             and says the tool refused it
#   notool    a host tool that cannot run: the configure fails saying so
#   nocc      a project that does not enable C: kickos_compose refuses it at configure
#   rerun     no arm of the link: an unchanged configure does not run the host tool, and a
#             changed composition, or a changed default under a composition naming no board, does
#   capture   an image holding a live object in each section only the kernel supplies: the link
#             names each an unplaced orphan; and where the final link places the images, an image
#             holding one in .text.init links with it in its own code span
#
# Every composition is the package's default one with one field changed, so each arm differs
# from a system the build itself links by that field alone.

set -u
. "$(dirname "$0")/../lib/gate.sh"

USAGE="usage: check_system_link.sh <kickos-build> <kickos-source> <cmake> none|two|program|library|stack|arena|heap|noheap|refused|notool|nocc|rerun|capture"
KICKOS_BUILD="${1:?$USAGE}"
KICKOS_SRC="${2:?$USAGE}"
CMAKE="${3:?$USAGE}"
ARM="${4:?$USAGE}"

scratch_dir

"$CMAKE" --install "$KICKOS_BUILD" --prefix "$TMP/prefix" >/dev/null || fail "cmake --install failed"
package_toolchain "$TMP/prefix"
KICKOS_TOOLCHAIN=$(sed -n 's/^KICKOS_TOOLCHAIN:PATH=//p' "$KICKOS_BUILD/CMakeCache.txt")
[ -n "$KICKOS_TOOLCHAIN" ] || fail "the build's cache names no KICKOS_TOOLCHAIN"
export KICKOS_TOOLCHAIN
NINJA="$(sed -n 's/^CMAKE_MAKE_PROGRAM:[^=]*=//p' "$KICKOS_BUILD/CMakeCache.txt")"
BOARD="$(sed -n 's/^KICKOS_BOARD:[A-Z]*=//p' "$KICKOS_BUILD/CMakeCache.txt")"
PACKAGE="$TMP/prefix/lib/cmake/KickOS"
MANIFEST="$PACKAGE/manifest.yaml"
DEFAULT="$PACKAGE/boards/$BOARD/composition.yaml"
[ -f "$DEFAULT" ] || fail "the package installs no default composition at $DEFAULT"

manifest_number() { # <key>: the manifest's `<key>: <n>`, decimal or hexadecimal
    _mn="$(sed -n "s/^ *$1: *\\(0x[0-9a-fA-F]*\\|[0-9]*\\) *\$/\\1/p" "$MANIFEST" | head -n 1)"
    [ -n "$_mn" ] || fail "$MANIFEST states no $1"
    printf '%d' "$_mn"
}

# The default composition with the line matching <ere> replaced by <line>; the substitution must
# change exactly one line, or the arm would build the default.
COMPOSITION="$TMP/composition.yaml"
edited() { # <ere> <line>
    sed -E "s|$1|$2|" "$DEFAULT" > "$COMPOSITION"
    [ "$(diff "$DEFAULT" "$COMPOSITION" | grep -c '^>')" -eq 1 ] \
        || fail "the $ARM arm's edit '$1' changed no single line of $DEFAULT"
}

configure() { # <probe arm> <composition> <build dir> [cmake argument]...
    _cf_arm="$1"
    _cf_composition="$2"
    _cf_dir="$3"
    shift 3
    "$CMAKE" -S "$KICKOS_SRC/tests/lib/system_link" -B "$_cf_dir" -G Ninja \
        -DCMAKE_MAKE_PROGRAM="$NINJA" -DCMAKE_TOOLCHAIN_FILE="$PACKAGE_TC" \
        -DCMAKE_PREFIX_PATH="$TMP/prefix" -DKICKOS_PROBE_ARM="$_cf_arm" \
        -DKICKOS_PROBE_COMPOSITION="$_cf_composition" "$@" >"$_cf_dir.configure.log" 2>&1 || {
        _cf_rc=$?
        # The log goes with the scratch directory, so a failure the arm did not expect would
        # otherwise say nothing about its cause. An arm that expects one reads the log itself.
        sed -n '/CMake Error/,$p' "$_cf_dir.configure.log" | sed -n '1,30p' >&2
        return "$_cf_rc"
    }
}

if [ "$ARM" = rerun ]; then
    cp "$DEFAULT" "$COMPOSITION"
    configure composed "$COMPOSITION" "$TMP/build" || fail "the default composition did not configure"
    grep -q 'kickos_compose(probe_system): emitted ' "$TMP/build.configure.log" \
        || fail "the first configure did not run the host tool"
    configure composed "$COMPOSITION" "$TMP/build" || fail "the second configure failed"
    grep -q 'kickos_compose(probe_system): .* and its inputs unchanged' "$TMP/build.configure.log" \
        || fail "an unchanged configure ran the host tool again"
    printf '# a comment the tool reads past\n' >> "$COMPOSITION"
    configure composed "$COMPOSITION" "$TMP/build" || fail "the edited composition did not configure"
    grep -q 'kickos_compose(probe_system): emitted ' "$TMP/build.configure.log" \
        || fail "a changed composition did not run the host tool again"
    grep -v '^board:' "$DEFAULT" > "$TMP/boardless.yaml"
    [ "$(grep -c '^board:' "$DEFAULT")" -eq 1 ] || fail "$DEFAULT names no single board to leave out"
    configure composed "$TMP/boardless.yaml" "$TMP/boardless" \
        || fail "the default composition naming no board did not configure"
    printf '# a comment the tool reads past\n' >> "$DEFAULT"
    configure composed "$TMP/boardless.yaml" "$TMP/boardless" \
        || fail "the composition naming no board did not configure over the edited default"
    grep -q 'kickos_compose(probe_system): emitted ' "$TMP/boardless.configure.log" \
        || fail "a changed default did not run the host tool again on a composition naming no board"
    echo "PASS: the host tool ran on the first configure and on a changed input, not on an unchanged one"
    exit 0
fi

PROBE_ARM=composed
EXPECT=""
ALSO=""
EXTRA=""
case "$ARM" in
    none)
        PROBE_ARM=none
        EXPECT='required symbol [^ ]*kickos_link_one_system_target. not defined' ;;
    two)
        PROBE_ARM=two
        cp "$DEFAULT" "$COMPOSITION"
        EXPECT='multiple definition of [^ ]*kickos_link_one_system_target' ;;
    program)
        edited '^( *program: *)main' '\1kickos_absent_program'
        EXPECT='which is no target of this project'
        ALSO='runs program .kickos_absent_program.' ;;
    library)
        PROBE_ARM=library
        edited '^( *program: *)main' '\1uart'
        EXPECT='runs program `uart`, a INTERFACE_LIBRARY; a program is an executable'
        ALSO='KickOS ships a program of that name, and this project.s own target takes the name' ;;
    stack)
        PROBE_ARM=tls
        edited '^( *stack: *)[0-9]+' "\\1$(manifest_number min_stack)"
        EXPECT="stack cannot hold its image's thread-local block" ;;
    arena)
        # S is the largest power of two that the chip file's arena base is aligned to and that
        # fits twice in that arena: admission places a stack of S, aligned to S, at base + S, and
        # it ends at or below the arena's end. The control image's linked arena starts past base
        # and ends below base + 2S, which is checked here, so the same stack lands at base + S or
        # later and ends past it.
        CHIP="$PACKAGE/$(sed -n 's/^  chip: *\(platform\/.*\)$/\1/p' "$MANIFEST" | head -n 1)"
        # The memory entry marked `arena: true`, one line whether written flow or block style.
        LINE="$(awk '/^memory:/ { m = 1; next } /^[^ #]/ { m = 0 } !m { next }
                     /^  [a-z]/ { if (e ~ /arena: *true/) { print e; exit } e = "" }
                     { e = e " " $0 } END { if (e ~ /arena: *true/) print e }' "$CHIP" | head -n 1)"
        BASE="$(printf '%s' "$LINE" | sed -n 's/.*base: *\(0x[0-9a-fA-F]*\|[0-9]*\).*/\1/p')"
        SIZE="$(printf '%s' "$LINE" | sed -n 's/.*size: *\(0x[0-9a-fA-F]*\|[0-9]*\).*/\1/p')"
        [ -n "$BASE" ] && [ -n "$SIZE" ] || fail "$CHIP states no arena base and size"
        BASE=$(printf '%d' "$BASE")
        SIZE=$(printf '%d' "$SIZE")
        [ "$(sed -n 's/^ *window_rule: *//p' "$MANIFEST")" = pow2 ] \
            || fail "the arena arm places its stack by the pow2 rule, which this build's manifest does not state"
        S=1
        while [ $((S * 4)) -le "$SIZE" ] && [ $((BASE % (S * 2))) -eq 0 ]; do
            S=$((S * 2))
        done
        cp "$DEFAULT" "$COMPOSITION"
        configure composed "$COMPOSITION" "$TMP/control" || fail "the control did not configure"
        "$CMAKE" --build "$TMP/control" >"$TMP/control.log" 2>&1 \
            || fail "the default composition did not link, so the arena arm has no control"
        NM="$(sed -n 's/^CMAKE_NM:FILEPATH=//p' "$TMP/control/CMakeCache.txt")"
        symbol() { # <name>: its value in the control image
            _sv="$("$NM" "$TMP/control/probe" | sed -n "s/^\([0-9a-fA-F]*\) . $1\$/\1/p")"
            [ -n "$_sv" ] || fail "the control image defines no $1"
            printf '%d' "0x$_sv"
        }
        RAM_START=$(symbol __kickos_ram_start)
        RAM_END=$(symbol __kickos_ram_end)
        edited '^( *stack: *)[0-9]+' "\\1$S"
        if [ "$RAM_END" -eq $((BASE + 2 * S)) ]; then
            # The image leaves that stack its place. Regions of S / 8, S / 4 and S / 2, placed ahead of
            # it, fill the chip file's arena from base + S / 8 to base + S. Past the image and the boot
            # stacks each of them moves up, and the last one takes the stack's place.
            BOOT_END=$((RAM_START + $(manifest_number idle_stack) + $(manifest_number root_stack)))
            [ "$BOOT_END" -gt $((BASE + S / 8)) ] \
                || fail "the control's boot stacks end at $BOOT_END, at or below $((BASE + S / 8)), so \
regions ahead of a stack of $S need not take its place on this board"
            printf '    maps: { /shm/a: rw, /shm/b: rw, /shm/c: rw }\nshared:\n' >>"$COMPOSITION"
            printf '  - { name: /shm/%s, size: %d, cache: cached }\n' a $((S / 8)) b $((S / 4)) \
                c $((S / 2)) >>"$COMPOSITION"
        else
            [ "$RAM_START" -gt "$BASE" ] && [ "$RAM_END" -lt $((BASE + 2 * S)) ] \
                || fail "the control's arena [$RAM_START, $RAM_END) does not start past $BASE and end \
at or below $((BASE + 2 * S)), so a stack of $S need not fail on this board"
        fi
        EXPECT="the arena cannot hold task .main.'s stack" ;;
    heap)
        if ls "$TMP"/prefix/lib/kickos/*.image.ld >/dev/null 2>&1; then
            # Each task's window carves its whole heap, so one past the board's RAM leaves the
            # arena no room.
            edited '^heap: *[0-9]+' 'heap: 268435456'
            EXPECT="the arena cannot hold idle's boot stack"
        else
            edited '^heap: *[0-9]+' 'heap: 1048576'
            EXPECT="1048576-byte heap of [^ ]*composition[.]yaml, its .heap., is more than"
        fi ;;
    noheap)
        PROBE_ARM=noheap
        cp "$DEFAULT" "$COMPOSITION"
        EXPECT="KICKOS_USER_HEAP_SIZE is not the [0-9]+-byte heap of [^ ]*composition[.]yaml, which" ;;
    nocc)
        PROBE_ARM=nocc
        cp "$DEFAULT" "$COMPOSITION"
        EXPECT='kickos_compose\(probe_system\): the project does not enable C' ;;
    refused)
        TOP="$(sed -n 's/^ *priority: *\[[0-9]*, *\([0-9]*\)\] *$/\1/p' "$MANIFEST" | head -n 1)"
        [ -n "$TOP" ] || fail "$MANIFEST states no priority range"
        edited '^( *priority: *)[0-9]+' "\\1$((TOP + 1))"
        EXPECT='composition.yaml:[0-9]+: scheduling.priority: '
        ALSO='kickos_compose\(probe_system\): the host tool refused' ;;
    notool)
        # A uv that runs nothing: the tool never reads the composition.
        cp "$DEFAULT" "$COMPOSITION"
        EXTRA=-DKICKOS_UV=/bin/false
        EXPECT='kickos_compose\(probe_system\): could not run the host tool'
        ALSO='uv and Python >=' ;;
    capture)
        # Every name a kernel-only selector of some board KEEPs. No image template or program
        # script places any of them, so every board refuses every one.
        CAPTURED='.isr_vector .fcf .boot_fcb .boot_ivt .boot_data .boot2 .image_def .init .fini .rvectors .fvectors .ofsm .vectors .amp_shared.chip'
        PROBE_ARM=capture
        cp "$DEFAULT" "$COMPOSITION"
        EXTRA="-DKICKOS_PROBE_SECTIONS=$(printf '%s' "$CAPTURED" | tr ' ' ';')"
        EXPECT='unplaced orphan section' ;;
    *)
        fail "$USAGE" ;;
esac

if [ -n "$EXTRA" ]; then
    configure "$PROBE_ARM" "$COMPOSITION" "$TMP/build" "$EXTRA"
else
    configure "$PROBE_ARM" "$COMPOSITION" "$TMP/build"
fi
CONFIGURED=$?
if [ "$ARM" = refused ] || [ "$ARM" = notool ] || [ "$ARM" = nocc ] || [ "$ARM" = program ] \
        || [ "$ARM" = library ]; then
    [ "$CONFIGURED" -ne 0 ] || fail "the $ARM arm configured"
    # CMake wraps its messages, at a place that moves with the length of the paths they name.
    tr -s '[:space:]' ' ' <"$TMP/build.configure.log" >"$TMP/build.configure.line"
    grep -qE "$EXPECT" "$TMP/build.configure.line" || {
        sed -n '/CMake Error/,$p' "$TMP/build.configure.log" | sed -n '1,20p' >&2
        fail "the configure failed without the tool's '$EXPECT' line (see above)"
    }
    if [ -n "$ALSO" ] && ! grep -qE "$ALSO" "$TMP/build.configure.line"; then
        sed -n '/CMake Error/,$p' "$TMP/build.configure.log" | sed -n '1,20p' >&2
        fail "the configure failed without '$ALSO' (see above)"
    fi
    echo "PASS: the $ARM arm failed the configure:"
    grep -oE "$EXPECT" "$TMP/build.configure.line" | sed -n '1p'
    exit 0
fi
[ "$CONFIGURED" -eq 0 ] || {
    sed -n '/CMake Error/,$p' "$TMP/build.configure.log" | sed -n '1,20p' >&2
    fail "the $ARM arm's probe did not configure, so its link witnesses nothing (see above)"
}
if "$CMAKE" --build "$TMP/build" >"$TMP/build.log" 2>&1; then
    fail "the $ARM arm's image linked"
fi
# ld wraps no line, so the message is matched on the line it wrote, and ninja's echo of the failed
# command, which names the required symbol too, matches none of these.
grep -qE "$EXPECT" "$TMP/build.log" || {
    sed -n '1,30p' "$TMP/build.log" >&2
    fail "the $ARM arm's link failed without '$EXPECT' (see above)"
}
# Each system target names KickOS::init's objects, which the link takes once, so only the
# symbols each system target emits collide: its table's and its declarations', its USB console
# mark's, and on a build carrying one its gate assignment's.
if [ "$ARM" = two ] && grep 'multiple definition' "$TMP/build.log" \
        | grep -qv 'definition of [^ ]*\(kickos_link_one_system_target\|kickos_table\|kickos_image_decls\|kickos_usb_device\|kickos_stdout_port\|kickos_panic_led\|kickos_psci_el1\|kickos_gate_rows\|kickos_gate_row_count\).'; then
    grep 'multiple definition' "$TMP/build.log" | sed -n '1,5p' >&2
    fail "the link took a system target's shared objects twice"
fi
if [ "$ARM" = none ] && grep -q 'referenced in expression' "$TMP/build.log"; then
    grep -m 1 'referenced in expression' "$TMP/build.log" >&2
    fail "the link stopped on a symbol of the chip script before it named its required one"
fi
if [ "$ARM" = capture ]; then
    for _cs in $CAPTURED; do
        grep -qF "unplaced orphan section \`$_cs'" "$TMP/build.log" || {
            grep -E 'error|overflow' "$TMP/build.log" | sed -n '1,20p' >&2
            fail "an image's $_cs is not refused as an orphan: a kernel selector placed it (see above)"
        }
    done
    echo "PASS: every kernel-only section name an image held was refused:"
    grep -F 'unplaced orphan section' "$TMP/build.log" | sed -n '1,3p'
    # An embedding package links each image on its own, so no kernel selector sees its sections.
    if [ -n "$(find "$TMP/prefix" -name '*.program.ld' | head -n 1)" ]; then
        exit 0
    fi
    configure capture "$COMPOSITION" "$TMP/absorbed" -DKICKOS_PROBE_SECTIONS=.text.init \
        || fail "the .text.init probe did not configure"
    "$CMAKE" --build "$TMP/absorbed" >"$TMP/absorbed.log" 2>&1 || {
        sed -n '1,30p' "$TMP/absorbed.log" >&2
        fail "an image holding .text.init did not link (see above)"
    }
    NM="$(sed -n 's/^CMAKE_NM:FILEPATH=//p' "$TMP/absorbed/CMakeCache.txt")"
    "$NM" "$TMP/absorbed/probe" > "$TMP/absorbed.nm" || fail "nm could not read the probe"
    # nm pads every address of one image to one width, so "x" prefixed addresses compare as
    # strings in address order.
    _outside="$(awk '$3 ~ /^_*kickos_probe_section_0$/ { copy[++nc] = "x" $1 }
                     $3 ~ /^_*__kickos_image[0-9]+_code_start$/ {
                         n = $3; sub(/^_*__kickos_image/, "", n); sub(/_code_start$/, "", n)
                         lo[n] = "x" $1 }
                     $3 ~ /^_*__kickos_image[0-9]+_code_end$/ {
                         n = $3; sub(/^_*__kickos_image/, "", n); sub(/_code_end$/, "", n)
                         hi[n] = "x" $1 }
                     END {
                         if (nc == 0) { print "none"; exit }
                         for (i = 1; i <= nc; i++) {
                             inside = 0
                             for (n in lo) {
                                 if ((n in hi) && copy[i] >= lo[n] && copy[i] < hi[n]) { inside = 1 }
                             }
                             if (!inside) { printf "%s ", substr(copy[i], 2) }
                         }
                     }' "$TMP/absorbed.nm")"
    [ "$_outside" != none ] || fail "the probe holds no copy of its .text.init object"
    [ -z "$_outside" ] \
        || fail "an image's .text.init lies outside every image code span, at $_outside: a kernel selector placed it"
    echo "PASS: an image's .text.init linked inside its own code span"
    exit 0
fi
echo "PASS: the $ARM arm's link failed naming its rule:"
grep -m 1 -E "$EXPECT" "$TMP/build.log"
