<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The KickOS Reference

The **code-synced technical reference**: what KickOS does, exactly. Terse, invariant-first.
The contract for this tier: **the code is the source of truth -- if a page and the code
disagree, the page is a bug.** A diff that changes observable behavior must update the page
in the same change. (The *how & why* narrative lives one tier up, in `../book/`; this tier is
what you consult to check the exact contract. The Book links in here; here we cite the code
and, for hardware facts, the TRM section.)

## Pages
- **`architecture.md`** -- the kernel's design and the arch/chip seam: design pillars,
  scheduler model, user/kernel split, memory domains, driver/interrupt model, C++ and
  build decisions. The structural contract the per-ISA/per-chip pages instantiate.
- **`invariants.md`** -- the invariants a change must not break (the checklist a review runs).
- **`style.md`** -- the house style: layout, language rules, corpus rules and what earns a
  comment. There is no formatter; this page is the contract.
- **`process.md`** -- how the project works: tests and static gates, CI, the bench, commits and
  closing a milestone.
- **`porting.md`** -- the arch-seam contract: how to add a board / chip / ISA, and what each
  `arch_*` entry point must guarantee.
- **`console.md`** -- the console model: polled vs buffered ring, the sync (panic) path, the
  arch forwarding seam.
- **`ipc-call-reply.md`** -- the synchronous call/reply contract: the reply
  address, `KOS_SYS_CALL`/`KOS_SYS_REPLY_RECV`, `struct kos_recv`, the priority-donation funnel, the death matrix, and the documented
  limits.
- **`bus-service.md`** -- the SPI/I2C bus-service wire ABI over call/reply: `kos_bus_req`, the deadline,
  `kos_bus_seg`, the answers, the inline budget, the payload, the deadlines, the chip selects and the addresses a client may name, and the `spi` and `i2c`
  programs.
- **`dma.md`** -- the memory a device reads and writes by itself: what the composition states, what
  `kos_dma_get` gives, where it comes from on each kind of board, and the limits.
- **`ethernet.md`** -- the Ethernet class: raw frames copied or lent, how a wait misses none, the link, interrupt
  coalescing, and what the owner of a port is trusted with.
- **`gpio.md`** -- the GPIO class: what a program writes, what each chip has, and what the holder of a port's
  window can reach beside its own pins.
- **`telemetry.md`** -- the trace wire-format: the record layout, the pure encoders/decoders,
  and the golden-vector source of truth.
- **`bench.md`** -- the bench chain (`../../tools/bench/`): the flash-and-capture order per
  board class, the refusals, the image coverage rule, and the boundary between what
  the repo knows about a board and what only one rig knows -- the gitignored rig config.
  What is on the bench right now is answered by `../../tools/bench/bench-present.sh` and is
  written down nowhere.
- **`boards.md`** -- per-board reference: pins, console, LED, flash backend, and per-target
  quirks. The source of truth for "how board X is wired", with a summary HW-validated indicator
  per board, plus what CI gates per ISA and the cross-toolchain convention. Flashing *how-to* is in `../flashing.md`.
