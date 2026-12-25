<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickOS: current state

The working note from one session to the next: where we are, what comes next in order, and what no
command can tell. What a command answers (`git log`, `ctest`, a grep) is not written here. Open work is
in `TODO.md`, the numbers in `roadmap.md`, what each board has shown in `docs/reference/boards.md`, the
docs map in `docs/README.md`.

A line leaves this file when it stops being true, and git keeps it:
`git log -p -S'<a phrase of the line>' -- STATE.md` finds the commit that removed it.

## Where we are

**M11, the driver era, is open. M11.1 to M11.6.2 and M11.8 to M11.8.2 landed.** M10 is closed, and the silicon runs it still
owed are in `TODO.md`, one list per chip.

The order from here:

1. The shorter IPC round trip, then the entries of `TODO.md`, *Cuts*, one pull request at a time.
2. M11.8.3 to M11.8.6, the steps after M11.8.2. The last three start the plan for creating tasks.
3. M11.9, then M11.9.1 to M11.9.3, the rest of that plan.
4. M11.7 (the clock service) and M11.10 (MMU placement), once the maintainer has answered the decision
   lists of their designs.
5. One pull request per chip, one at a time.

M11 has run on `rx72m`, `xmc4800-relax`, `esp32c6-wroom`, `esp32-wroom`, `f411disco`, `frdmk64f`,
`pizero2350` and `picopi`, with no regression, and UART receive on the last three and on `rx72m`. Not run
yet: I2C past the open, and `teensy41`.

A design or a review is checked against `docs/constitution.md`.

## What a green run does not show

Each line is a gap that is still open and that `TODO.md` does not hold.

**No machine we have can show it.** The rule comes from the manual, and only review or a static gate
holds it.

- **rv64, the store-to-load fence between unmasking and raising a line.** QEMU orders memory more
  strongly than the ISA allows, so an image without the fence passes every test. The `barrier`
  image rule checks that it is there, not that it stands on the right side of its store.
- **rv64, the TLB invalidate after an unmap.** Removing the per-page one left every test green: QEMU's
  TLB is not the one the ISA describes.
- **rv64, the machine-mode boot steps.** On QEMU, writing `satp` Bare, clearing `mstatus.MPV`, fencing
  after the PMP write and delegating misaligned accesses change nothing.
- **arm64, the timer and stack-pointer order at boot.** An image without the barriers boots on every
  emulated board. The `arm64_entry` image rule checks that they are there, not that they are enough.
- **GICv3, the wait for a disable to take effect.** QEMU completes the write at once, so the wait never
  loops.
- **x86_64, the page-attribute table the kernel reads.** The firmware leaves it at its power-up value, so
  a kernel using a constant instead of the register would pass.

**A capture is owed, or covers one case only.**

- `esp32c6-wroom-amp2`: node 1's images ran only as node 0's peer. Its `cxxtest` and `libcmix` are
  linked and never run.
- `esp32c6-wroom`: the UART flush waits for an idle code taken from the ESP32's manual, because the C6's
  prints none. One capture shows it, at 115200 baud and the reset idle count.
- `esp32c6-wroom`: the cost of a flash cache miss is known for eight aliases, not for sixteen.
- `esp32c6-wroom`: the base address of LP_APM0 comes from ESP-IDF, not from the manual. Reading its date
  register cannot tell it from an alias of HP_APM.
- No test calls `quick_exit`, or `exit()` in a task where another thread is already cancelled.
- A divide by zero inside the prebuilt C and C++ libraries traps on ARMv7-M. Nobody checked their
  divisions.

**The measurement does not exist.**

- Nothing measures the time spent with interrupts masked. `userbench` measures from user space only.
- The longest lock hold of an instance watch is an estimate fitted on QEMU runs, not a measurement.

## Traps

- **A clock error shows only against an outside clock.** The ESP32-C6 clock once ran four times slow with
  every test green. The capture tools stamp each line on the host, and `wallclock` compares.
- **One green run of a multi-core image proves little.** A lost wake shows as a rare hang. Give the number
  of runs, taken on a quiet machine.
- **A test that fails only under load may be a statement about the host.** Find out which before changing
  the kernel.
- **No randomised soak stands in for a race a test cannot force.** A test that fails now and then reads
  like a broken one. Use a host test, or state the gap.
- **Silicon results older than M4.5.2 do not count.** The fleet was built without optimisation until then,
  and that hid at least one timing bug.
- **The doc gate checks that a path and a name exist, not that the name is in that file.** After moving a
  symbol, search the docs for the old file.
- **`rx72m`'s flasher sometimes times out with `E4000003`.** The next run passed each time. The cause is
  unknown, and a pass that meets it ends incomplete.

## A commit hash is never a record

No commit hash goes in this file. A milestone is squashed before it merges, so a hash written down during
the work names a commit that no longer exists. A branch is not an archive either.

So a citation carries its own content: it names the milestone, what was measured, and the numbers. A
result is valid for a source tree, and the tree survives the squash.

## Rebase and merge

Comparing the diffs before and after a rebase shows that no line was lost. It does not show that a rule
stated over a whole file still holds. After each rebase, read again every file both sides changed. Two
changes that never touch the same line can still break such a rule, or leave a reference to a section the
other side renumbered.

The `spike/*` branches are never merged.
