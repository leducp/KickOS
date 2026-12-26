#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A linked image whose program header is damaged: the check that ends every image link refuses a
# bad field and names it. The boot refuses a program that is not from the kernel's build, more
# declarations than the pools hold, and more programs.
#
#   check_damaged_image.sh <image> <nm> <tools dir>

set -u
. "$(dirname "$0")/../lib/gate.sh"

usage="usage: check_damaged_image.sh <image> <nm> <tools dir>"
elf="${1:?$usage}"
nm="${2:?$usage}"
tools="${3:?$usage}"
here="$(dirname "$0")"
need_qemu_machine

scratch_dir

id="$("$nm" "$elf" | awk '$3 == "__kickos_build_id" || $3 == "___kickos_build_id" { print $1; exit }')"
[ -n "$id" ] || fail "$elf states no build id"

damage() { # <in> <out> <field> <xor>
    python3 -B "$here/damage_header.py" "$tools" "$id" "$@" || fail "no header to damage in $1"
}

check() { # <image> [<program>...]
    said="$(python3 -B "$tools/image_check.py" "$nm" "$@" 2>&1)"
}

# x86_64's image is no ELF file, and its ELF twin is what the link checks.
image="$elf"
if [ -f "$elf.elf" ]; then
    image="$elf.elf"
fi
# Where each program is a link of its own, the check reads the programs'.
set --
if [ -f "$elf.kimg/image0.elf" ]; then
    for program in "$elf.kimg"/image[0-9]*.elf; do
        set -- "$@" "$program"
    done
fi

check "$image" "$@" || fail "the check refuses the image as it was linked: $said"
source="$image"
if [ $# -gt 0 ]; then
    source="$1"
    shift
fi
for row in "version VERSION" "needs NEEDS" "decl_count DECLS"; do
    field="${row% *}"
    rule="${row#* }"
    damage "$source" "$TMP/checked" "$field" 1
    if [ "$source" = "$image" ]; then
        check "$TMP/checked"
    else
        check "$image" "$TMP/checked" "$@"
    fi && fail "the check accepts a header whose $field is damaged"
    case "$said" in
        *"image "*"($rule: "*) ;;
        *) fail "a damaged $field is not refused by $rule: $said" ;;
    esac
done

# A core with bit-band aliases says so to the link's check of declared devices as to the kernel.
case "$QEMU_MACHINE" in
    mps2-an505) ;;
    mps2-*) "$nm" "$image" | grep -q ' __kickos_bitband_present$' \
        || fail "the image does not tell its link that the core has bit-band aliases" ;;
esac

boot_refuses() { # <panic> <what the boot would run>
    run_image "$TMP/$(basename "$elf")"
    has "KERNEL PANIC: $1" || fail "the boot ran $2"
}

damage "$elf" "$TMP/$(basename "$elf")" build_id 1
boot_refuses "a program is not from the kernel's build" "a program that is not from the kernel's build"
short_pool() { # <task_count or decl_count> <less by>
    python3 -B "$here/damage_header.py" "$tools" --pool "$nm" "$image" "$elf" \
        "$TMP/$(basename "$elf")" "$@" || fail "no pool count to damage"
}
short_pool decl_count 1
boot_refuses "more declarations than the task pool holds" "more declarations than the pools hold"
short_pool task_count all
boot_refuses "more programs than the task pool holds" "more programs than the pools hold"

echo "PASS: a damaged program header is refused, by the link's check and by the boot"
exit 0
