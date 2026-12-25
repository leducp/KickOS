#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# ctest answers success for a test it skipped, and for a `-R` list of which one name matches
# nothing. tests/ci/ctest_named.sh fails on both. This check asserts:
#
#   the corpus   no step of .github/workflows/ci.yml runs ctest directly.
#
#   the instrument  ctest_named.sh fails on a missing name, on a skip and on a failure, and runs
#                its selection once. It is driven here against a planted `ctest` that prints
#                scripted tests; every CI step that calls it exercises the real one.
#
# It cannot say whether a name is registered on the preset that names it: only configuring that
# preset decides it, which is the CI job itself.
#
# Run from the repo root, no arguments, no build directory:
#   tests/static/check_ci_named_lists.sh

set -u
. "$(dirname "$0")/../lib/gate.sh"

require_repo_root

scratch_dir

CI_YML=".github/workflows/ci.yml"
HELPER="tests/ci/ctest_named.sh"

# About half the call sites the workflow carries. A scan that read a truncated file, or was
# pointed at the wrong path, would otherwise report a clean corpus.
CALL_FLOOR=14

[ -f "$CI_YML" ] || fail "$CI_YML is not here, so nothing below was checked"
[ -f "$HELPER" ] || fail "$HELPER is not here; the workflow names it at every list"
[ -x "$HELPER" ] || fail "$HELPER is not executable, so every CI step calling it dies on exec"

# --- the scan -------------------------------------------------------------------------------
scan_yaml() { # <yaml> <findings-out> <calls-out>
    sed -e 's/^[[:blank:]]*#.*$//' -e 's/[[:blank:]]#[[:blank:]].*$//' "$1" > "$TMP/commands"
    LC_ALL=C grep -nE '(^|[^[:alnum:]_/.-])ctest([[:blank:]]|$)' "$TMP/commands" > "$2"
    LC_ALL=C grep -cF 'ctest_named.sh' "$TMP/commands" > "$3"
    return 0
}

: > "$TMP/findings"
: > "$TMP/calls"
scan_yaml "$CI_YML" "$TMP/findings" "$TMP/calls"
CALLS="$(cat "$TMP/calls")"

# --- the controls ---------------------------------------------------------------------------
# The scanner, on a workflow planted with one direct run beside one helper call.
cat > "$TMP/ctl.yml" <<'CTL'
jobs:
  planted:
    steps:
      # ctest --preset sim
      - run: |
          tests/ci/ctest_named.sh 'hello|mpu_fault' \
            --preset qemu
          ctest --preset qemu -LE tree
CTL
: > "$TMP/ctl.findings"
: > "$TMP/ctl.calls"
scan_yaml "$TMP/ctl.yml" "$TMP/ctl.findings" "$TMP/ctl.calls"
[ "$(cat "$TMP/ctl.findings")" = "8:          ctest --preset qemu -LE tree" ] \
    || fail "the planted direct run was not the one finding on the control workflow, so the scan
      below reports absence and not cleanliness"
[ "$(cat "$TMP/ctl.calls")" -eq 1 ] \
    || fail "the control counted $(cat "$TMP/ctl.calls") helper call(s) against the one planted"

# The helper, driven against a planted ctest: `-N` lists the table's names, and a run prints each
# with its outcome and fails on a failed one.
mkdir "$TMP/bin"
cat > "$TMP/bin/ctest" <<'STUB'
#!/bin/sh
set -u
_dry=0
_sel=""
_prev=""
for _a in "$@"; do
    [ "$_prev" = "-R" ] && _sel="$_a"
    [ "$_a" = "-N" ] && _dry=1
    _prev="$_a"
done
[ "$_dry" -eq 1 ] || printf '%s\n' "$_sel" >> "$KOS_STUB_RAN"
_rc=0
while IFS='=' read -r _name _outcome; do
    if [ "$_dry" -eq 1 ]; then
        _note=""
        [ "$_outcome" = Disabled ] && _note=" (Disabled)"
        echo "  Test  #1: $_name$_note"
        continue
    fi
    printf '%s' "$_name" | grep -qE -e "$_sel" || continue
    echo "1/1 Test  #1: $_name ....   $_outcome    0.01 sec"
    [ "$_outcome" = '***Failed' ] && _rc=8
done < "$KOS_STUB_TABLE"
exit "$_rc"
STUB
chmod +x "$TMP/bin/ctest"
HELPER_ABS="$PWD/$HELPER"

# <prose> <expected 0 for pass / 1 for refusal> <expected run count> <table> <helper argument>...
drive() {
    _prose="$1"
    _want="$2"
    _runs="$3"
    printf '%b' "$4" > "$TMP/table"
    shift 4
    KOS_STUB_TABLE="$TMP/table"
    KOS_STUB_RAN="$TMP/ran"
    export KOS_STUB_TABLE KOS_STUB_RAN
    : > "$KOS_STUB_RAN"
    PATH="$TMP/bin:$PATH" "$HELPER_ABS" "$@" --test-dir "$TMP" > "$TMP/out" 2>&1
    _rc=$?
    if [ "$_want" -eq 0 ] && [ "$_rc" -ne 0 ]; then
        sed 's/^/      /' "$TMP/out" >&2
        fail "$_prose: the helper refused a run that owes it nothing"
    fi
    if [ "$_want" -eq 1 ] && [ "$_rc" -eq 0 ]; then
        sed 's/^/      /' "$TMP/out" >&2
        fail "$_prose: the helper exited 0"
    fi
    _got="$(wc -l < "$KOS_STUB_RAN" | tr -d ' ')"
    [ "$_got" -eq "$_runs" ] \
        || fail "$_prose: the helper ran the selection $_got time(s) against $_runs expected"
}

LIVE='hello=Passed\nmpu_fault=Passed\n'
drive "a live list" 0 1 "$LIVE" 'hello|mpu_fault'
drive "a missing name beside a live one" 1 0 "$LIVE" 'hello|reclaimwit_park'
drive "a missing name first" 1 0 "$LIVE" 'reclaimwit_park|hello'
drive "an empty alternative" 1 0 "$LIVE" 'hello||mpu_fault'
drive "a disabled test" 1 0 'hello=Disabled\n' 'hello'
drive "no name required" 0 1 "$LIVE" ''
drive "a skip of a test the list does not name" 1 1 "$LIVE"'uaccess=***Skipped\n' 'hello'
drive "a skip where no name is required" 1 1 'uaccess=***Skipped\n' ''
drive "a test named after a skip" 0 1 'aBlockSkipped=Passed\n' ''
drive "a failure" 1 1 'hello=***Failed\n' 'hello'
drive "the named tests alone" 0 1 "$LIVE"'uaccess=***Skipped\n' --only 'hello|mpu_fault'
drive "a skip among the named tests" 1 1 "$LIVE"'uaccess=***Skipped\n' --only 'uaccess'
drive "no test named alone" 1 0 "$LIVE" --only ''

# --- the verdict ----------------------------------------------------------------------------
[ "$CALLS" -ge "$CALL_FLOOR" ] \
    || fail "$CI_YML holds $CALLS ctest_named.sh call site(s), beneath the floor of $CALL_FLOOR:
      this is not the workflow, so a clean result below is a scan that read the wrong file"

echo "== checked $CALLS call site(s) in $CI_YML, and $HELPER against planted runs =="

if [ -s "$TMP/findings" ]; then
    sed 's/^/      /' "$TMP/findings" >&2
    echo "" >&2
    echo "FAIL: the line(s) above run ctest directly, which passes on a skipped test and on a name" >&2
    echo "      that matches nothing. Call $HELPER." >&2
    exit 1
fi

echo "PASS: every ctest run in $CI_YML goes through $HELPER, which refuses a missing name and a skip"
