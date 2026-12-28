#!/usr/bin/env bash
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Start an app from RAM on a board that boots through U-Boot, writing nothing to storage: the
# development counterpart of flash.sh. The work is tools/uboot-load.py's, which runs under uv.
#
# Usage:
#   tools/load.sh <board> [app] [uboot-load.py options]     # app defaults to hello
# Env knobs:
#   FLASH_PORT=/dev/ttyUSB0   the U-Boot console     DRY_RUN=1  print, don't run
#   FLASH_BUILD, FLASH_IMAGE  as for flash.sh
set -euo pipefail
FL_ROOT=$(cd "$(dirname "$0")/.." && pwd); . "$FL_ROOT/tools/flash-common.sh"
say() { printf 'load: %s\n' "$*" >&2; }
[ $# -ge 1 ] || die "usage: tools/load.sh <board> [app] [uboot-load.py options]"
board=$1; shift
app=hello
case "${1:-}" in
    ""|-*) ;;
    *) app=$1; shift ;;
esac
FL_LOAD=1 flash_resolve "$board" "$app"
case "$FL_ARCH" in
    armv8a|rv64imac) ;;
    *) die "'$FL_BOARD' ($FL_ARCH) does not boot through U-Boot; use tools/flash.sh" ;;
esac
have uv || die "uv not on PATH (https://docs.astral.sh/uv/)"
port=$(pick_port) || die "no serial device; set FLASH_PORT to the U-Boot console"
run uv run --quiet --script "$FL_ROOT/tools/uboot-load.py" --port "$port" "$@" "$FL_ELF"
