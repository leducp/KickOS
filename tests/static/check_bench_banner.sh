#!/usr/bin/env bash
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The bench chain's banner reader (tools/bench/banner.sh) over planted logs: the label it reads
# out of the banner, what it recovers out of a damaged one, and the identity rows a USB device
# console opens with (identity_verdict): a good capture is accepted, a missing or wrong row is
# refused, and a capture of an image that prints no rows, of another build, or of another image
# of the same build and commit, the same second's included, is refused.

set -u
. "$(dirname "$0")/../lib/gate.sh"

require_repo_root
scratch_dir
rc=0
. tools/bench/banner.sh

# <file> <title> <commit row>: a boot banner as the console prints it, then one app line.
boot() {
    {
        printf '\r\n'
        printf '%s\r\n' "$2"
        printf '   board   f411disco\r\n   arch    armv7m\r\n   cpu     cortex-m4\r\n'
        printf '   mpu     off\r\n   sched   tickless\r\n'
        printf '%s\r\n' "$3"
        printf '   heap    1 KiB available\r\n\r\n[reclaimwit] console reclaim + terminate drain witness\r\n'
    } >> "$1"
}
PROSE='   KickOS 0.5.1  -  microkernel RTOS'

# <name> <expected label> [expected-commit argument]: banner_label's answer over the planted log.
label_is() {
    _li=$(banner_label "$TMP/$1" "${3:-}")
    if [ "$_li" != "$2" ]; then
        bad "the banner reader reads [$_li] out of the planted '$1' log, not [$2]"
    fi
}

boot "$TMP/prose" "$PROSE" '   commit  6c3ce8c7'
label_is prose 6c3ce8c7
boot "$TMP/centred" '                  KickOS unknown' '   commit  6c3ce8c7'
label_is centred 6c3ce8c7
boot "$TMP/prosedirty" "$PROSE" '   commit  6c3ce8c7-dirty'
label_is prosedirty 6c3ce8c7-dirty
boot "$TMP/prosetag" "$PROSE" '   commit  v0.5.1-3-g6c3ce8c7'
label_is prosetag v0.5.1-3-g6c3ce8c7
# Damage: a row that lost its word, and a row that lost all but its hash. Each is recovered as a
# bare hash whose -dirty cannot be confirmed.
boot "$TMP/damaged" "$PROSE" '   c 6c3ce8c7'
label_is damaged 6c3ce8c7-UNVERIFIED
boot "$TMP/bare" "$PROSE" '6c3ce8c7'
label_is bare 6c3ce8c7-UNVERIFIED
boot "$TMP/nolabel" "$PROSE" '   commit  '
label_is nolabel ''
# A log is held to the commit the image was built at: another one, or the same one with other edits, is refused.
own_log_is() { # <name> <label> <accepted|refused>
    _ol=accepted
    banner_verdict "$TMP/$1" "$2" > "$TMP/why" || _ol=refused
    [ "$_ol" = "$3" ] || bad "the '$1' log is $_ol as a capture of an image built at $2: $(cat "$TMP/why")"
}
own_log_is prose 6c3ce8c7 accepted
own_log_is prosedirty 6c3ce8c7-dirty accepted
own_log_is prosetag v0.5.1-3-g6c3ce8c7 accepted
own_log_is prose 7d4df9d8 refused
own_log_is prose 6c3ce8c7-dirty refused
own_log_is prosedirty 6c3ce8c7 refused
# A label pieced together from a damaged row, or from hex that is no commit at all, refuses nothing.
own_log_is damaged 6c3ce8c7-dirty accepted
own_log_is damaged 7d4df9d8 accepted
own_log_is bare 7d4df9d8 accepted
own_log_is nolabel 7d4df9d8 accepted
# A last boot that lost its commit row is not credited with the boot before it.
boot "$TMP/rowlessprose" "$PROSE" '   commit  6c3ce8c7'
boot "$TMP/rowlessprose" "$PROSE" ''
label_is rowlessprose 6c3ce8c7-UNVERIFIED
# A title cut short, last in the capture, is no boot.
boot "$TMP/cuttitle" "$PROSE" '   commit  6c3ce8c7'
printf '                   KickOS 0' >> "$TMP/cuttitle"
label_is cuttitle 6c3ce8c7
boot "$TMP/suffixed" '                KickOS 0.10.0-rc1' '   commit  v0.10.0-rc1'
label_is suffixed v0.10.0-rc1
if [ "$KOS_BANNER_TITLE_ERE" != "$BANNER_TITLE_ERE" ]; then
    bad "tests/lib/gate.sh and tools/bench/banner.sh read a banner title by different expressions"
fi

# --- the identity verdict over planted captures -------------------------------------------------
DIAG=include/kickos/diag.h
BUILT='2026-10-06 05:23:30 +0200'
STAMP='usbcdcwit Oct  6 2026 05:23:30 +0200'
OTHER='conreclaim Oct  6 2026 05:23:30 +0200'
# <name> <log body>: the planted capture, CRLF as the bench records it.
plant() {
    printf '%s' "$2" | sed 's/$/\r/' > "$TMP/$1.log"
}
# <name> [<app stamp>]: the verdict over the planted <name> for picopi at 0123abcd-dirty,
# $VERSION or 0.5.1, built at $BUILT, its app stamped $STAMP unless another is given.
verdict() {
    identity_verdict "$TMP/$1.log" "$DIAG" "${VERSION:-0.5.1}" picopi 0123abcd-dirty "$BUILT" "${2-$STAMP}"
}
accepted() { # <name> [<app stamp>]
    verdict "$@" > "$TMP/why" || bad "the good capture '$1' is refused: $(cat "$TMP/why")"
}
refused() { # <name> <word in the refusal> [<app stamp>]
    local name=$1 word=$2
    shift 2
    if verdict "$name" "$@" > "$TMP/why"; then
        bad "the capture '$name' is accepted"
    elif ! grep -qF -e "$word" "$TMP/why"; then
        bad "the capture '$name' is refused, but not for '$word': $(cat "$TMP/why")"
    fi
}
APP='[usbcdcwit] accepted=8192 of 8192 err=0 maxzero=3
[usbcdcwit] PASS (sustained output past a full ring)
'
T='                   KickOS 0.5.1'
B='   board   picopi'
U="   build   $BUILT"
P="   app     $STAMP"
C='   commit  0123abcd-dirty'

plant good "
$T
$B
$U
$P
$C
$APP"
accepted good
plant noapp "
$T
$B
$U
$C
$APP"
accepted noapp ''
# The title is read by its name and version alone, whatever decorates them.
plant decorated "
== KickOS 0.5.1 ==
$B
$U
$P
$C
$APP"
accepted decorated
plant noversion "
                   KickOS
$B
$U
$P
$C
$APP"
refused noversion 'no identity rows'
plant stale-then-good "
$T
$B
$U
$P
   commit  77aa77aa
[usbcdcwit] PASS (sustained output past a full ring)

$T
$B
$U
$P
$C
$APP"
accepted stale-then-good

plant notitle "
$B
$U
$P
$C
$APP"
refused notitle 'no identity rows'
plant noboard "
$T
$U
$P
$C
$APP"
refused noboard 'row 2'
plant nobuild "
$T
$B
$P
$C
$APP"
refused nobuild 'row 3'
plant noapprow "
$T
$B
$U
$C
$APP"
refused noapprow 'row 4'
plant nocommit "
$T
$B
$U
$P
$APP"
refused nocommit 'row 5'
plant clean "
$T
$B
$U
$P
   commit  0123abcd
$APP"
refused clean 'row 5'
plant otherboard "
$T
   board   pizero2350
$U
$P
$C
$APP"
refused otherboard 'row 2'
plant otherversion "
                   KickOS 0.5.0
$B
$U
$P
$C
$APP"
refused otherversion 'row 1'
# Another build of the same commit: the image flashed before this build's.
plant otherbuild "
$T
$B
   build   2026-10-06 04:58:02 +0200
$P
$C
$APP"
refused otherbuild 'row 3'
# Another image of the same build and commit: the app the board ran before this one.
plant otherimage "
$T
$B
$U
   app     conreclaim Oct  6 2026 05:22:47 +0200
$C
[selftest] 1..12
"
refused otherimage 'row 4'
# Another image compiled in the same second as the flashed one.
plant sametime "
$T
$B
$U
   app     $OTHER
$C
[conreclaim] PASS
"
refused sametime 'row 4'
# An image with an app stamp where the flashed one has none.
plant appless "
$T
$B
$U
$P
$C
$APP"
refused appless 'row 4' ''
# The version the banner prints, untagged and tagged with a suffix.
plant untagged "
                   KickOS unknown
$B
$U
$P
$C
$APP"
VERSION=unknown accepted untagged
plant unknownx "
                   KickOS unknownX
$B
$U
$P
$C
$APP"
VERSION=unknown refused unknownx 'no identity rows'
plant rc "
                 KickOS 0.10.0-rc1
$B
$U
$P
$C
$APP"
VERSION=0.10.0-rc1 accepted rc
VERSION=0.10.0 refused rc 'row 1'
plant cuttitle "
$T
$B
$U
$P
$C
$APP
                   KickOS 0"
accepted cuttitle
plant good-then-stale "
$T
$B
$U
$P
$C
$APP
$T
$B
$U
$P
   commit  77aa77aa
$APP"
refused good-then-stale 'row 5'
# What an image printed before the rows existed: the app's own commit line and nothing else.
plant oldimage "
[usbcdcwit] commit 0123abcd-dirty
$APP"
refused oldimage 'no identity rows'

if [ "$rc" -eq 0 ]; then
    echo "PASS: the banner reader takes the label out of the banner, recovers a damaged row as"
    echo "  unverified, and holds a USB console's identity rows to the build they name"
fi
exit "$rc"
