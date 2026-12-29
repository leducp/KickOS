#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# CI gate for the POST-PUBLISH console posture: run the selftest image whose composition names
# the uart program as `stdout` (user/apps/common/selftest/console.yaml.in; a task owns the
# "wire", see system/service/uart/uart.cc) and require the TAP stream to arrive over it, clean. Every other sim and QEMU selftest gate runs under
# `stdout: kernel`, where cap index 0 is unseated and the endpoint route is never touched, so a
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

echo "== running selftest against the published console =="
set +e
OUT="$("$APP" 2>&1)"
RC=$?
set -e
printf '%s\n' "$OUT"

[ "$RC" -eq 0 ] || fail "selftest exited $RC (a failing test, or a truncated run)"

has_f "# tap route: stdout endpoint -> console driver (the composition's stdout)" \
  || fail "TAP did not take the published endpoint route"

# The stream verdict is check_tap_stream.sh's, so plan against case count against expected
# arms, the completion marker and the by-name permission sets stay in one place.
printf '%s\n' "$OUT" | "$(dirname "$0")/check_tap_stream.sh" sim_published "$WANT_ARMS"

echo "PASS: the full $WANT_ARMS-arm TAP stream is observable over a published userspace console"
