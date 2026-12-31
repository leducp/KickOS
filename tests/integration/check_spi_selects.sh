#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of a chip-select witness (<kickos/apps/spi_selects.h>): two clients of one
# SPI service, the board's chip select given to the first alone. The owner opens and transfers on it, the
# intruder opens a device with none and is refused the owner's on a CONFIG and on a transfer, and no
# panic. The clients run in their own order, so only the intruder's verdict is read as the last.
#
#   KOS_CAPTURE=<log> check_spi_selects.sh <board-build> <kickos-source> <cmake> <tag>

set -u
. "$(dirname "$0")/../lib/gate.sh"

TAG="${4:-}"
case "$TAG" in
    xmcselects|k64selects)
        ;;
    *)
        fail "usage: KOS_CAPTURE=<log> check_spi_selects.sh <build> <source> <cmake> <xmcselects|k64selects>"
        ;;
esac
judge_capture "$TAG"

if has_e "^\[$TAG\] .*FAIL"; then
    jfail error "the witness reported a failure"
fi
for _case in 'owner finds its chip select by name' 'owner opens its chip select' 'owner transfers on its chip select' 'intruder opens a device with none'; do
    jafter case 1 "[$TAG] $_case: PASS (rc=" "case $_case" part
done
jafter refused-name 1 "[$TAG] intruder is refused the name of the owner's: PASS (rc=-13)" \
    "the intruder's search for the owner's chip select refused -KOS_EACCES"
jafter refused 1 "[$TAG] intruder is refused the owner's chip select: PASS (rc=-13)" \
    "the intruder's CONFIG of the owner's chip select refused -KOS_EACCES"
jafter refused-xfer "$AT" "[$TAG] intruder is refused a transfer on it: PASS (rc=-13)" \
    "the intruder's transfer on it refused -KOS_EACCES"
jafter verdict "$AT" "[$TAG] PASS" "the intruder's verdict"
echo "PASS: $TAG refused the second client the first one's chip select"
