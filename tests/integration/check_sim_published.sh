#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# CI gate for the POST-PUBLISH console posture: run the selftest image whose composition names
# the uart program as `stdout` (user/apps/common/selftest/console.yaml.in; a task owns the
# "wire", see system/service/uart/uart.cc) and require the TAP stream to arrive over it, clean. Every other sim and QEMU selftest gate runs under
# `stdout: kernel`, where KOS_CAP_STDOUT is unseated and the endpoint route is never touched, so a
# handover that silences the whole test harness passes all of them.
#
# The suite says which route its own standard output took, which a run on the kernel's console
# answers otherwise: without it, a regression that skipped the publish would still pass here.
#
# usage: [EXPECT_SKIPS=...] [EXPECT_PARTIALS=...] [EXPECT_FAULTS=...] \
#        check_sim_published.sh <selftest image> <expected-arms>
# The EXPECT_* sets are read from the environment by check_tap_stream.sh.

set -eu
. "$(dirname "$0")/../lib/gate.sh"

APP="${1:?usage: check_sim_published.sh <selftest image> <expected-arms>}"
WANT_ARMS="${2:?usage: check_sim_published.sh <selftest image> <expected-arms>}"
[ -x "$APP" ] || fail "no selftest image at $APP"

# What the simulator's process does, and the end of its output.
stalled() {
    echo "== still running after $((ticks / 5)) s: state, host wait, CPU ticks (user, system), signals, output"
    for _st in /proc/"$APP_PID"/task/*; do
        read -r _st_line 2>/dev/null <"$_st/stat" || continue
        # shellcheck disable=SC2086
        set -- ${_st_line##*) }
        echo "thread ${_st##*/}: $1 $(cat "$_st/wchan" 2>/dev/null) ${12} ${13}"
        grep -E '^(Sig(Pnd|Blk)|ShdPnd|(non)?voluntary)' "$_st/status" 2>/dev/null || true
    done
    tail -n 5 "$LOG"
}

echo "== running selftest against the published console =="
scratch_dir
LOG="$TMP/run.log"
"$APP" >"$LOG" 2>&1 &
APP_PID=$!
KOS_CHILD_PID="$APP_PID"
ticks=0
# A run takes one or two seconds. One still alive after 20 says where it is, twice, before ctest
# kills this script at 60 with nothing said.
while kill -0 "$APP_PID" 2>/dev/null; do
    sleep 0.2
    ticks=$((ticks + 1))
    if [ "$ticks" -eq 100 ] || [ "$ticks" -eq 200 ]; then
        stalled
    fi
done
set +e
wait "$APP_PID"
RC=$?
set -e
KOS_CHILD_PID=""
OUT="$(cat "$LOG")"
printf '%s\n' "$OUT"

[ "$RC" -eq 0 ] || fail "selftest exited $RC (a failing test, or a truncated run)"

has_f "# tap route: stdout endpoint -> console driver (the composition's stdout)" \
  || fail "TAP did not take the published endpoint route"

# The stream verdict is check_tap_stream.sh's, so plan against case count against expected
# arms, the completion marker and the by-name permission sets stay in one place.
printf '%s\n' "$OUT" | "$(dirname "$0")/check_tap_stream.sh" sim_published "$WANT_ARMS"

echo "PASS: the full $WANT_ARMS-arm TAP stream is observable over a published userspace console"
