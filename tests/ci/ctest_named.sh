#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Run one ctest selection once, and fail where ctest alone would pass: a test it must hold is no
# longer registered, or a test was skipped.
#
# usage: ctest_named.sh [--only] <names> <ctest argument>...
#          e.g. ctest_named.sh '^sysdefault$|uaccess' --preset qemu -LE tree
#
# <names> is a `|` list, each alternative a regex that must match a test of the selection. The
# whole selection runs, or with --only the tests the list matches. An empty list requires nothing.
#
# --no-tests=error answers an entirely empty selection alone, so `ctest -R 'live|GONE'` runs
# `live` and exits 0. An alternative matches a substring, so a test renamed from `lock` to
# `lockheld` is still found under its old name.
#
# Every skip here is a tool the machine lacks, an emulator, a debugger or a shell, which a CI job
# installs. ctest counts one as a success.

set -u

_usage="usage: ctest_named.sh [--only] <names> <ctest argument>..."
_only=0
if [ "${1:-}" = "--only" ]; then
    _only=1
    shift
fi
if [ "$#" -lt 2 ] || { [ "$_only" -eq 1 ] && [ -z "$1" ]; }; then
    echo "FAIL: $_usage" >&2
    exit 1
fi
_list="$1"
shift

_tmp="$(mktemp -d)" || exit 1
trap 'rm -rf "$_tmp"' EXIT

# A disabled test is listed with a note after its name, and does not run.
ctest "$@" -N | sed -n 's/^ *Test *#[0-9]*: //p' | grep -v ' (Disabled)$' > "$_tmp/tests"

# Split on '|' alone, with globbing off so a '*' is not expanded against the working directory.
_oldifs="$IFS"
IFS='|'
set -f
for _name in $_list; do
    if [ -z "$_name" ]; then
        echo "FAIL: [$_list] has an empty alternative, which every test matches" >&2
        exit 1
    fi
    if ! grep -qE -e "$_name" "$_tmp/tests"; then
        echo "FAIL: [$_name] matches no test of this selection. It was renamed, or the condition
  around its registration is now false" >&2
        exit 1
    fi
done
IFS="$_oldifs"
set +f

if [ "$_only" -eq 1 ]; then
    set -- "$@" -R "$_list"
fi
{
    ctest "$@" --no-tests=error --output-on-failure 2>&1
    echo "$?" > "$_tmp/rc"
} | tee "$_tmp/log"
_rc="$(cat "$_tmp/rc")"
if [ "$_rc" -eq 0 ] && grep -qF '***Skipped' "$_tmp/log"; then
    echo "FAIL: a test above was SKIPPED, which ctest reports as a success" >&2
    exit 1
fi
exit "$_rc"
