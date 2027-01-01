#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# KICKOS_SIM_INSTANCES boards in one run of a sim image, each in a process of its own.
#
# FIFTY boards run one app to its end, and each prints what a lone board does: the comparison is
# against a one-board run of the SAME image, not a fixed expected list, so it asserts that company
# changed nothing. The same payload then runs with the uart program for its console, whose lines
# reach the one standard output through another path, and cxxtest, which throws and allocates, by
# sixteen, its timed arms sharing the PC's cores.
#
# A run ends with the first failing board's status, and leaves no process behind: a board whose
# program ends with one, a board killed, a process refused at the start, and a run told to end.
#
# usage: check_sim_boards.sh <sched_exit> <sched_exit_served> <cxxtest> <libc_exit> <simrun> <simrun_badwrite>

set -eu
. "$(dirname "$0")/../lib/gate.sh"

[ "$#" -eq 6 ] || fail "usage: check_sim_boards.sh <sched_exit> <sched_exit_served> <cxxtest> <libc_exit> <simrun> <simrun_badwrite>"
for _image in "$@"; do
    [ -x "$_image" ] || fail "no image at $_image"
done
SCHED_EXIT="$1"
SERVED="$2"
CXXTEST="$3"
EXITS_3="$4"
SIMRUN="$5"
BADWRITE="$6"

scratch_dir

# <image> <boards>: a lone run into one.log and one of <boards> into many.log, which end alike.
run_both() {
    set +e
    KICKOS_SIM_INSTANCES=1 timeout "${SIM_TIMEOUT:-60}" "$1" > "$TMP/one.log" 2>&1
    RC_ONE=$?
    KICKOS_SIM_INSTANCES="$2" timeout "${SIM_TIMEOUT:-60}" "$1" > "$TMP/many.log" 2>&1
    RC_MANY=$?
    set -e

    if [ "$RC_ONE" -eq 124 ]; then
        fail "the lone run of $1 timed out"
    fi
    if [ "$RC_MANY" -eq 124 ]; then
        fail "the run of $2 boards of $1 timed out"
    fi
    if [ "$RC_MANY" -ne "$RC_ONE" ]; then
        tail -5 "$TMP/many.log" >&2
        fail "status $RC_MANY for $2 boards of $1, $RC_ONE for one"
    fi
    if grep -qvE '^\[[0-9]+\] ' "$TMP/many.log"; then
        grep -vE '^\[[0-9]+\] ' "$TMP/many.log" | head -5 >&2
        fail "output that names no board"
    fi
    require_nonempty "$TMP/one.log" "the lone run of $1 printed nothing to compare against"
    if grep -qE '^\[[0-9]+\] ' "$TMP/one.log"; then
        grep -E '^\[[0-9]+\] ' "$TMP/one.log" | head -5 >&2
        fail "a lone board tagged its output"
    fi
}

# <image> <boards> <filter>: every board's lines, through <filter>, are the lone board's.
same_as_alone() {
    run_both "$1" "$2"
    "$3" < "$TMP/one.log" > "$TMP/ref.txt"
    _sa_i=0
    while [ "$_sa_i" -lt "$2" ]; do
        sed -n "s/^\\[$_sa_i\\] //p" "$TMP/many.log" | "$3" > "$TMP/board.txt"
        if ! diff -u "$TMP/ref.txt" "$TMP/board.txt" > "$TMP/delta.txt"; then
            head -30 "$TMP/delta.txt" >&2
            fail "board $_sa_i of $2 did not run $1 as it does alone"
        fi
        _sa_i=$((_sa_i + 1))
    done
    echo "== $2 boards of $(basename "$1") each ran as one does alone =="
}

same_as_alone "$SCHED_EXIT" 50 cat
# The kernel and the console program write in turn, and the turns are the clock's.
same_as_alone "$SERVED" 50 sort
same_as_alone "$CXXTEST" 16 cat
grep -q '^ALL PASS' "$TMP/one.log" || fail "cxxtest did not pass, so sixteen of it say nothing"

# The boards' processes under the run <pid>, one per line.
boards_of() {
    pgrep -P "$1" || true
}

# <description> <expected status> <pid> <boards' pids>: the run ended so, and so did every board.
ended() {
    _e_n=0
    while kill -0 "$3" 2>/dev/null && [ "$(ps -o stat= -p "$3" | cut -c1)" != Z ]; do
        _e_n=$((_e_n + 1))
        if [ "$_e_n" -ge 300 ]; then
            # shellcheck disable=SC2086
            kill -9 "$3" $4 2>/dev/null || true
            fail "$1: the run still goes on after 30 s"
        fi
        sleep 0.1
    done
    set +e
    wait "$3"
    _e_rc=$?
    set -e
    [ "$_e_rc" -eq "$2" ] || fail "$1: the run ended with $_e_rc, not $2"
    for _e_pid in $4; do
        if kill -0 "$_e_pid" 2>/dev/null; then
            kill -9 "$_e_pid"
            fail "$1: board process $_e_pid outlived the run"
        fi
    done
    echo "== $1: status $2, no board left =="
}

start_three() {
    # Emptied here: the run does it as it starts, and the count below may read the lines of the run before.
    : > "$TMP/three.log"
    KICKOS_SIM_INSTANCES=3 "$SIMRUN" > "$TMP/three.log" 2>&1 &
    RUN=$!
    _st_n=0
    while [ "$(grep -c 'simrun: running' "$TMP/three.log")" -lt 3 ]; do
        _st_n=$((_st_n + 1))
        [ "$_st_n" -lt 300 ] || fail "three boards of simrun did not start"
        sleep 0.1
    done
    BOARDS="$(boards_of "$RUN")"
    [ "$(printf '%s\n' "$BOARDS" | wc -l)" -eq 3 ] || fail "three boards run as: $BOARDS"
}

# A bad pointer is the program's own fault, as on a board, on a lone board and beside others.
for _count in 1 2; do
    set +e
    KICKOS_SIM_INSTANCES="$_count" timeout "${SIM_TIMEOUT:-60}" "$BADWRITE" > "$TMP/bad.log" 2>&1
    RC=$?
    set -e
    [ "$RC" -eq 139 ] || fail "$_count boards of a program that writes from a bad address ended with $RC"
    [ "$(grep -c "THREAD FAULT.*'main' killed" "$TMP/bad.log")" -eq "$_count" ] \
        || fail "a program that writes from a bad address is not faulted on each of $_count boards"
done
echo "== a write from a bad address is its program's fault =="

run_both "$EXITS_3" 3
[ "$RC_MANY" -eq 3 ] || fail "libc_exit ended with $RC_MANY, so no board failed"
set +e
KICKOS_SIM_INSTANCES=3 env --ignore-signal=CHLD "$EXITS_3" > "$TMP/many.log" 2>&1
RC=$?
set -e
[ "$RC" -eq 3 ] || fail "started by a program that ignores SIGCHLD, a run of failing boards ended with $RC"
echo "== a failing board's status is the run's =="

# simrun never ends by itself: a board the killed one leaves behind is told to end below.
start_three
kill -9 "$(printf '%s\n' "$BOARDS" | sed -n 2p)"
kill -TERM "$RUN"
ended "a board killed" 137 "$RUN" "$BOARDS"
grep -q '^\[KickOS\] board 1: ended by signal 9$' "$TMP/three.log" \
    || fail "the run does not name the board a signal ended"

start_three
kill -TERM "$RUN"
ended "a run told to end" 0 "$RUN" "$BOARDS"
[ "$(grep -c '^\[[0-2]\] \[KickOS\] halted\.$' "$TMP/three.log")" -eq 3 ] \
    || fail "a run told to end did not tell each of its three boards"

start_three
kill -KILL "$RUN"
set +e
wait "$RUN" 2>/dev/null
set -e
_n=0
for _pid in $BOARDS; do
    while kill -0 "$_pid" 2>/dev/null; do
        _n=$((_n + 1))
        if [ "$_n" -ge 300 ]; then
            # shellcheck disable=SC2086
            kill -9 $BOARDS 2>/dev/null || true
            fail "board process $_pid outlived a killed run"
        fi
        sleep 0.1
    done
done
echo "== a run killed leaves no board =="

# The process limit binds no superuser.
if [ "$(id -u)" -ne 0 ]; then
    set +e
    KICKOS_SIM_INSTANCES=3 prlimit --nproc=1 "$SIMRUN" > "$TMP/refused.log" 2>&1
    RC=$?
    set -e
    [ "$RC" -eq 1 ] || fail "a run whose boards were refused a process ended with $RC"
    grep -q '^\[KickOS\] board 0: no process for it' "$TMP/refused.log" \
        || fail "the run does not name the board refused a process"
    echo "== a board refused a process fails the run =="
fi

for _bad in 0 -1 two 3x ''; do
    set +e
    KICKOS_SIM_INSTANCES="$_bad" "$SCHED_EXIT" > "$TMP/bad.log" 2>&1
    RC=$?
    set -e
    [ "$RC" -eq 1 ] || fail "KICKOS_SIM_INSTANCES='$_bad' ended with $RC"
    grep -q 'is no count of boards' "$TMP/bad.log" || fail "KICKOS_SIM_INSTANCES='$_bad' is refused without a word"
done
echo "PASS: several boards in one run"
