#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# What an archive holding kernel text may not reference, where a translating backend splits
# the image in two. Two legs over the same archives.
#
# NO GOT REFERENCE (readelf -rW). A static link has ONE .got, a GOT slot is reached by adrp
# like anything else, and the halves are 2^40 apart: a .got with users in both cannot be placed
# at all. virt_arm64.ld gives it to the app, so the kernel side must want none. Under the small
# code model a WEAK EXTERN is what emits one, and whether one is emitted is a property of the
# toolchain rather than of the source. The code model is scoped per TU (kickos_split_image_tu,
# cmake/kickos.cmake) and this leg is the only thing that says the list is still complete: a
# reach across the halves fails the link loudly, while a GOT reference is silent until some
# later change forces the .got to be placed. The fix is that TU's source path added to the
# kickos_split_image_tu() call for the target that built the archive, never a relaxation here
# and never a de-typed declaration: a weak extern is the chip<->kernel contract for a window a
# chip may not carve.
#
# NO ADDRESS OF THE TRANSLATED HALF BEFORE THE MMU (the same dump). A chip links .text.init and
# .rodata.init where they load, and what a compiler places there runs untranslated, where any
# other linked address names nothing yet: a relocation there that stores an address whole (a
# table of pointers, a literal of the large code model) is refused unless it is against one of
# the two sections. Assembly is not read: it subtracts the offset itself.
#
# NO NAME OF THE APP'S RUNTIME (nm). memcpy, memset, strlen and the formatter are called from
# BOTH halves, and a global symbol has one value: kernel-side, and EL0's call is a high address
# it cannot reach; app-side, and the kernel calls text that carries privileged-execute-never.
# So the kernel links its own copies under the kickos/kruntime.h names. Most kernel-side
# references have no call in the .cc at all: the COMPILER emits them, from `ThreadAttr attr;`
# or `*d = Domain{}`, and kickos_privatise_runtime() rewrites them after `ar` through the maps
# cmake/kernel_runtime*.syms. A hit on a mapped name means the rewrite did not reach this
# archive; the fix is a kickos_privatise_runtime() call for the target that built it, or the
# missing name in the map, never a de-typed construction. The names refused are every map's
# left column, plus RUNTIME below, plus every name opening with a HELPERS prefix: an atomic
# builtin compiles to a call of a libgcc or libatomic helper, which has no kernel twin, so the
# kernel spells each atomic it needs inline (kickos/arch/atomic_*.h).
#
# NO C++ ALLOCATION OPERATOR (nm), on every backend: no reference to operator new or delete
# (_Znw*, _Zna*, _Zdl*, _Zda*). Where the kernel links alone its link takes no C++ library
# (tools/image-link.py), so such a reference fails that link; where the kernel and the program
# share one link, as on the sim, the program's libstdc++ would answer it with a heap allocation
# from kernel context, and this leg is what refuses it. --alloc-only runs this leg alone.
#
# SCOPE: the archives that hold kernel text (kernel, arch, chip). kickos_lib is app-side and
# NOT scanned, and a region backend serves both privilege levels from one text mapping and has
# no split to protect, so it runs --alloc-only over the kernel's archives, kickos_lib included.
#
# TWO PROPERTIES OF readelf's OUTPUT ARE LOAD-BEARING, and both are checked rather than
# assumed.
#
#   -W       without it readelf truncates the type column to 17 characters, and
#            R_AARCH64_LD64_GOT_LO12_NC comes out as R_AARCH64_LD64_GO, which does not hold
#            the substring this gate matches on: half the GOT relocation types would go
#            unseen. The wide column header is what says the flag took effect, so its
#            absence is refused. The match is a SUBSTRING for the same reason: the other
#            half, R_AARCH64_ADR_GOT_PAGE, truncates to R_AARCH64_ADR_GOT, so a pattern
#            anchored on a full relocation name matches nothing.
#
#   LC_ALL=C the host binutils is localised. Under a French locale readelf prints
#            `Fichier:` where `File:` is parsed, while leaving the TYPE column untranslated,
#            so the hits are still reported and only the part naming WHICH member is
#            silently empty. A hit no `File:` line attributes is therefore refused in its
#            own right.
#
# usage: check_kernel_got.sh [--alloc-only] <readelf> <nm> <archive>...

set -eu
. "$(dirname "$0")/../lib/gate.sh"

ALLOC_ONLY=0
if [ "${1:-}" = --alloc-only ]; then
    ALLOC_ONLY=1
    shift
fi

if [ "$#" -lt 3 ]; then
    echo "usage: $0 [--alloc-only] <readelf> <nm> <archive>..." >&2
    exit 2
fi

READELF="$1"
NM="$2"
shift 2
command -v "$READELF" >/dev/null 2>&1 || fail "readelf not found: $READELF"
command -v "$NM" >/dev/null 2>&1 || fail "nm not found: $NM"

scratch_dir

GOT_ERE='_GOT'
BOOT_ABS_ERE='_(ABS(64|32|16)|MOVW_[US]ABS_G[0-3](_NC|_S)?)$'
WIDE_LIT="Symbol's Name"

# The app runtime's names, closed and independent of the maps, so a name dropped from a map is
# still refused while the rewrite of it stops. The ones no map carries no compiler emits or have
# no kernel twin: a hit is an explicit call to correct in the source, or a toolchain change worth
# a human reading. The RX ABI prefixes every C identifier with an underscore, so both spellings.
RUNTIME='memcpy memset memmove memcmp strlen strnlen bcmp bzero __memcpy_chk __memset_chk
kvsnprintf ksnprintf __clzdi2 __ctzdi2'
HELPERS='__aarch64_cas __aarch64_swp __aarch64_ld __atomic_ __sync_'
ALLOC='_Znw _Zna _Zdl _Zda __Znw __Zna __Zdl __Zda'

SYMS_DIR="$(dirname "$0")/../../cmake"
: > "$TMP/banned"
for _m in "$SYMS_DIR"/kernel_runtime*.syms; do
    [ -r "$_m" ] || fail "no runtime map under $SYMS_DIR, so the nm leg refuses nothing"
    awk '!/^#/ && NF == 2 { print $1 }' "$_m" >> "$TMP/banned"
done
grep -qx 'memset' "$TMP/banned" \
    || fail "cmake/kernel_runtime.syms maps no memset, so the map was misread and a name it
      adds beyond RUNTIME is not refused"
for _b in $RUNTIME; do
    printf '%s\n_%s\n' "$_b" "$_b" >> "$TMP/banned"
done
BANNED="$(sort -u "$TMP/banned" | tr '\n' ' ')"
if [ "$ALLOC_ONLY" -eq 1 ]; then
    BANNED=""
    HELPERS=""
fi

# `File: <archive>(<member>)` is what attributes a record to its object. The record ends
# `<name> + <addend>`, so the name is three fields from the end.
scan_rel() { # <relocation-output> <archive-label> <hits-append>
    grep -qF "$WIDE_LIT" "$1" \
        || fail "the relocation dump for $2 carries no wide column header, so the type column
      is truncated to 17 characters and R_AARCH64_LD64_GOT_LO12_NC comes out as
      R_AARCH64_LD64_GO, which no longer holds the substring this gate matches. Pass -W, and
      keep LC_ALL=C so the header is not translated instead."
    awk -v arch="$2" -v got="$GOT_ERE" -v abs="$BOOT_ABS_ERE" '
    /^File: / {
        member = $2
        sub(/^.*\(/, "", member)
        sub(/\)$/, "", member)
        next
    }
    /^Relocation section / {
        boot = (member !~ /[.]S[.]o(bj)?$/ && $3 ~ /^.[.]rela[.](text|rodata)[.]init.$/)
        next
    }
    $1 ~ /^[0-9a-f]+$/ && $3 ~ /^R_/ {
        total++
        name = "?"
        if (NF >= 7) { name = $(NF - 2) }
        if (boot && $3 ~ abs && name !~ /^[.](text|rodata)[.]init$/) { printf "BOOTABS %s(%s) %s %s\n", arch, member, $3, name }
        if ($3 !~ got) { next }
        if (member == "") { printf "NOFILE %s %s %s\n", arch, $3, name }
        printf "GOT %s(%s) %s %s\n", arch, member, $3, name
    }
    END { printf "RELS %d\n", total + 0 }' "$1" >> "$3"
}

# nm -A prefixes each line with `<path>:<member>:`, and an UNDEFINED symbol has no address, so
# the record is exactly three fields: prefix, `U` (or `w`, which binds the same way), name. The
# member is the LAST colon-separated field, so a build path holding a colon does not shift it.
scan_refs() { # <symfile> <archive label> <hits-append>
    awk -v ban="$BANNED" -v pre="$HELPERS" -v alloc="$ALLOC" -v arch="$2" '
    BEGIN {
        n = split(ban, b, " ")
        for (i = 1; i <= n; i++) { bad[b[i]] = 1 }
        np = split(pre, h, " ")
        na = split(alloc, a, " ")
    }
    NF == 3 && ($2 == "U" || $2 == "w") {
        total++
        loc = $1
        sub(/:$/, "", loc)
        k = split(loc, p, ":")
        op = 0
        for (i = 1; i <= na && !op; i++) { op = (index($3, a[i]) == 1) }
        if (op) {
            printf "ALLOC %s(%s) %s\n", arch, p[k], $3
            next
        }
        hit = ($3 in bad)
        for (i = 1; i <= np && !hit; i++) { hit = (index($3, h[i]) == 1) }
        if (!hit) { next }
        printf "RUNTIME %s(%s) %s\n", arch, p[k], $3
    }
    END { printf "REFS %d\n", total + 0 }' "$1" >> "$3"
}

# --- the planted controls, one per leg ----------------------------------------
# Forged tool output in the tools' own record shapes, so what they prove is the reader, never
# the invocation. Each holds one reference to report beside its near miss, and the answer is
# compared whole: a hit attributed to the wrong member or symbol is a wrong answer too.
{
    printf 'File: libkickos_kernel.a(aspace.cc.obj)\n\n'
    printf "Relocation section '.rela.text' at offset 0x100 contains 2 entries:\n"
    printf "    Offset             Info             Type               Symbol's Value  Symbol's Name + Addend\n"
    printf '0000000000000010  0000006e0000011b R_AARCH64_LD64_GOT_LO12_NC 0000000000000000 kickos_chip_window + 0\n'
    printf '0000000000000014  0000006e00000113 R_AARCH64_ADR_PREL_PG_HI21 0000000000000000 kos_got_table + 0\n'
    printf '0000000000000018  0000006e00000101 R_AARCH64_ABS64        0000000000000000 kos_table + 0\n'
    printf "\nRelocation section '.rela.rodata.init' at offset 0x200 contains 3 entries:\n"
    printf '0000000000000010  0000006e00000101 R_AARCH64_ABS64        0000000000000000 kos_names + 0\n'
    printf '0000000000000000  0000000500000101 R_AARCH64_ABS64        0000000000000000 .rodata.init + 8\n'
    printf '0000000000000008  0000000500000115 R_AARCH64_ADD_ABS_LO12_NC 0000000000000000 .rodata.init + 0\n'
    printf '\nFile: libkickos_kernel.a(startup.S.obj)\n\n'
    printf "Relocation section '.rela.text.init' at offset 0x100 contains 1 entry:\n"
    printf '0000000000000000  0000000500000101 R_AARCH64_ABS64        0000000000000000 _estack + 0\n'
} > "$TMP/ctl.rel"
cat > "$TMP/ctl.sym" <<'EOF'
weird:path/libkickos_kernel.a:task.cc.obj:                 U memset
libkickos_kernel.a:kstring.cc.obj:0000000000000000 T memset
libkickos_kernel.a:tls.cc.obj:                 U kmemset
libkickos_kernel.a:sync.cc.obj:                 U __aarch64_cas4_acq_rel
libkickos_kernel.a:sync.cc.obj:                 U __aarch64_swp4_acq_rel
libkickos_kernel.a:sync.cc.obj:                 U __aarch64_ldadd4_acq_rel
libkickos_kernel.a:sync.cc.obj:                 U __atomic_compare_exchange_4
libkickos_kernel.a:sync.cc.obj:                 U __sync_val_compare_and_swap_4
libkickos_kernel.a:sync.cc.obj:                 U kickos__atomic_fence
libkickos_kernel.a:pool.cc.obj:                 U _Znwj
libkickos_kernel.a:pool.cc.obj:                 U _ZdaPvm
libkickos_kernel.a:pool.cc.obj:                 U __ZdlPvj
libkickos_kernel.a:pool.cc.obj:                 U _Z5dlnewv
EOF
_alloc_want='ALLOC libkickos_kernel.a(pool.cc.obj) _Znwj
ALLOC libkickos_kernel.a(pool.cc.obj) _ZdaPvm
ALLOC libkickos_kernel.a(pool.cc.obj) __ZdlPvj
REFS 12'
: > "$TMP/ctl.hits"
if [ "$ALLOC_ONLY" -eq 1 ]; then
    _want="$_alloc_want"
else
    scan_rel "$TMP/ctl.rel" libkickos_kernel.a "$TMP/ctl.hits"
    _want="GOT libkickos_kernel.a(aspace.cc.obj) R_AARCH64_LD64_GOT_LO12_NC kickos_chip_window
BOOTABS libkickos_kernel.a(aspace.cc.obj) R_AARCH64_ABS64 kos_names
RELS 7
RUNTIME libkickos_kernel.a(task.cc.obj) memset
RUNTIME libkickos_kernel.a(sync.cc.obj) __aarch64_cas4_acq_rel
RUNTIME libkickos_kernel.a(sync.cc.obj) __aarch64_swp4_acq_rel
RUNTIME libkickos_kernel.a(sync.cc.obj) __aarch64_ldadd4_acq_rel
RUNTIME libkickos_kernel.a(sync.cc.obj) __atomic_compare_exchange_4
RUNTIME libkickos_kernel.a(sync.cc.obj) __sync_val_compare_and_swap_4
$_alloc_want"
fi
scan_refs "$TMP/ctl.sym" libkickos_kernel.a "$TMP/ctl.hits"
[ "$(cat "$TMP/ctl.hits")" = "$_want" ] || {
    sed 's/^/      /' "$TMP/ctl.hits" >&2
    fail "the readers answered the above for the planted dumps rather than one GOT reference
      and one address stored whole in .rodata.init in aspace.cc.obj, one memset in task.cc.obj, one atomic helper per prefix in sync.cc.obj
      and three allocation operators in pool.cc.obj, so a real reference would go unreported
      or be blamed on the wrong object"
}

# --- the archives -------------------------------------------------------------
: > "$TMP/hits"
for A in "$@"; do
    [ -f "$A" ] || fail "archive not found: $A"
    # Positive control: every archive here carries relocated code, so a run that saw no
    # relocation record or no text symbol read nothing.
    if [ "$ALLOC_ONLY" -eq 0 ]; then
        tool_out "$TMP/rel" '^[0-9a-f]+[[:space:]]+[0-9a-f]+[[:space:]]+R_' "$READELF" -rW "$A"
        scan_rel "$TMP/rel" "$(basename "$A")" "$TMP/hits"
    fi
    tool_out "$TMP/sym" '[[:space:]][TtWw][[:space:]]' "$NM" -A "$A"
    scan_refs "$TMP/sym" "$(basename "$A")" "$TMP/hits"
done

rels="$(awk '/^RELS /{ t += $2 } END { print t + 0 }' "$TMP/hits")"
refs="$(awk '/^REFS /{ t += $2 } END { print t + 0 }' "$TMP/hits")"
[ "$ALLOC_ONLY" -eq 1 ] || [ "$rels" -gt 0 ] || fail "no relocation record in any of the $# archive(s) given: wrong
      readelf, wrong files, or a link model this gate cannot read (guard would pass vacuously)"
[ "$refs" -gt 0 ] || fail "no undefined symbol in any of the $# archive(s) given: wrong nm,
      wrong files, or a link model this gate cannot read (guard would pass vacuously)"

rc=0
if grep -q '^NOFILE ' "$TMP/hits"; then
    awk '/^NOFILE /{ printf "        %s emits %s against %s\n", $2, $3, $4 }' "$TMP/hits" >&2
    bad "a GOT reference was found and no File: line attributes it to a member, so the object
      that emits it cannot be named. Either LC_ALL is not C and readelf printed a translated
      header, or the input is not an archive."
fi
if grep -q '^GOT ' "$TMP/hits"; then
    awk '/^GOT /{ printf "        %s emits %s against %s\n", $2, $3, $4 }' "$TMP/hits" >&2
    bad "archive(s) holding kernel text emit GOT references. A static link has one .got and it
      belongs to the app's half, which kernel text may not reach. Add the object's source to
      the kickos_split_image_tu() call for the target that built this archive."
fi
if grep -q '^BOOTABS ' "$TMP/hits"; then
    awk '/^BOOTABS /{ printf "        %s emits %s against %s\n", $2, $3, $4 }' "$TMP/hits" >&2
    bad "compiled code that runs before the MMU is on holds the linked address of something
      outside .text.init and .rodata.init, which names nothing there. Keep what it reads at
      file scope in .rodata.init, and no table of pointers to anything else."
fi
if grep -q '^RUNTIME ' "$TMP/hits"; then
    awk '/^RUNTIME /{ printf "        %s names %s\n", $2, $3 }' "$TMP/hits" >&2
    bad "archive(s) holding kernel text name the APP's runtime. Kernel text runs from the
      privileged half and may not call app text, which carries privileged-execute-never.
      Either the target that built this archive has no kickos_privatise_runtime() call
      (cmake/kickos.cmake), or the name is missing from cmake/kernel_runtime.syms, or it is
      an explicit call in the source that should read the kickos/kruntime.h name instead. An
      atomic helper is a builtin's call, which the inline form in kickos/arch/atomic_*.h
      replaces."
fi
if grep -q '^ALLOC ' "$TMP/hits"; then
    awk '/^ALLOC /{ printf "        %s names %s\n", $2, $3 }' "$TMP/hits" >&2
    bad "archive(s) holding kernel text name a C++ allocation operator. The kernel allocates
      from no heap: use a static object, a pool or a placement form instead."
fi
[ "$rc" -eq 0 ] || exit 1

if [ "$ALLOC_ONLY" -eq 1 ]; then
    echo "PASS: $# archive(s) holding kernel text, $refs undefined reference(s) with none to a
  C++ allocation operator"
    exit 0
fi
echo "PASS: $# archive(s) holding kernel text, $rels relocation record(s) with no GOT reference
  and no address of the translated half in code that runs before the MMU,
  $refs undefined reference(s) with none to the app runtime, an atomic helper or a C++
  allocation operator"
