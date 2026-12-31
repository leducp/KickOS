# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
# shellcheck shell=sh
#
# What a capture of the ampping partition shows on any pair whose node 0 has the console and relays node 1's
# output, for that board's judge to source after gate.sh. OUT is the boot judged; each finding is bad's, its
# token first.

# The one line matching <ere>, or a finding.
one() { # <ere> <token> <what>
  _n="$(printf '%s\n' "$OUT" | grep -cE "$1")"
  if [ "$_n" -ne 1 ]; then
    bad "$2: $3: $_n line(s) match '$1', not one"
    return 1
  fi
  return 0
}

ampping_rounds() {
  one '^ampping: node 1 serves port 3$' relay "node 1's announcement through node 0's relay"

  _faults="$(printf '%s\n' "$OUT" | grep -c '=== THREAD FAULT ===')"
  if [ "$_faults" -ne 0 ]; then
    bad "fault: $_faults thread fault(s) in the judged boot, where none is expected"
  fi

  one '^ampping: 2 of 2 node app\(s\) alive on the port the partition names, own row 1$' \
      alive "both node apps alive"
  one '^ampping: node 0 calls node 1 port 3$' call "node 0's call line"
  for _n in 1 2 3 4; do
    one "^  ping $_n -> pong $((_n + 1)) from node 1 \\(4 byte\\(s\\)\\)\$" round "round $_n"
  done
  if one '^ampping: node 1 answered 4 round\(s\), its own record says [0-9]+$' served "node 1's record"; then
    _served="$(printf '%s\n' "$OUT" | sed -n 's/^ampping: node 1 answered 4 round(s), its own record says \([0-9]*\)$/\1/p')"
    if [ "$_served" -lt 4 ]; then
      bad "served: node 1's own record says $_served, not four"
    fi
  fi
  one '^ampping: node 0 done, 4 round\(s\) across the partition$' done "node 0 done"

  _panics="$(printf '%s\n' "$OUT" | grep -cE "$KOS_PANIC_RE")"
  if [ "$_panics" -ne 0 ]; then
    bad "panic: a panic or fault banner in the judged boot"
  fi
}
