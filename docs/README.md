<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickOS documentation -- map & conventions

Entry point for the docs. Read this first to know **where things live**. The docs are two
tiers plus supporting material:

- **`book/`** -- *the how & why* (narrative + teaching), and
- **`reference/`** -- *the what, exactly* (code-synced technical reference).

The split is deliberate: the Book explains and teaches and is stable across refactors; the
Reference states the exact contract and is a bug when it drifts from the code. The Book links
into the Reference for detail; the Reference links back for context and cites the code/TRM.

## Where things live

### `../STATE.md` -- current state (start here)
Where the milestone stands, what comes next in order, what a green run does not show, and the traps.
It carries no history and no task list; it links out instead.

### `constitution.md` -- how we decide
One page: the rules a design, a review and a disagreement are checked against, each with the question to
ask and one real case. What KickOS is stays in `reference/architecture.md`.

### `book/` -- The KickOS Book (how & why + teaching)
The durable narrative: what KickOS is, why it is built this way, and a teach-how-a-microkernel-
works text (prereq: minimal C/C++ + compile/link/flash; Tanenbaum as the further-reading spine).
Concept chapters stand on their own; KickOS-specific chapters explain the design and point into
the Reference for exact contracts. Start at `book/README.md`. **Not** code-synced 1:1: a
concept does not become a bug when the code is refactored.

### `reference/` -- The KickOS Reference (code-synced)
The exact technical contract; **the code wins, drift is a bug.** Start at `reference/README.md`.
Covers `architecture.md` (kernel design + arch/chip seam), `invariants.md`, `porting.md`
(arch-seam contract), `console.md`, `telemetry.md` (wire-format), `boards.md` (per-board wiring),
`ipc-call-reply.md` (the synchronous call/reply transport), and `bus-service.md` (the SPI/I2C
service wire contract carried over it).

### State & roadmap -- where we are / what's next
**The re-grounding path is three files, in this order.** Stop as soon as you have what you came
for; nothing below is a prerequisite for reading the Reference.

1. **`../STATE.md`**: current state (above). Usually enough on its own.
2. **`../TODO.md`**: the open work only: the questions that wait for a ruling, then the work by
   subject, and what each board still needs.
3. **`../roadmap.md`**: what each milestone is, and the only place a milestone number is assigned.

Per-board wiring, and which chip is proven by what evidence, is `reference/boards.md`, not any of
the above.

### `design-*.md` -- working notes
A note designs work that `../roadmap.md` still plans. It is deleted when the work lands: how things are
goes to `reference/`, and a lasting lesson to the Book. A reference page keeps one line for an idea
refused for a reason that would stop someone from proposing it again.

- **`design-driver-era-scope.md`**: clock selection and the clock service, GPIO, DMA.
- **`design-m5-i2c-seam.md`**: the K64F and XMC4800 I2C engines, and the devices that test the class.
- **`design-m5-kickcat-reality-check.md`**: KickCAT over the driver APIs (M12).
- **`design-mmu-era-exploration.md`**: the i.MX 8M Plus as two nodes, A53 and M7.
- **`design-m10-composition.md`**: not a plan but a contract. It holds the chip, board and composition files, the
  admission rules, the emitted table and the init. No reference page holds it yet.

### How-to / ops
- **`flashing.md`** -- flash-tool backends + the non-J-Link paths. (Per-target wiring is
  `reference/boards.md`; this box is the tooling.)

### Archived records -- in git, not in the tree
Closed-milestone records (raw console captures, the bench numbers behind them, step logs and
implementation records) left the tree in M10.6.1 and live in its history. A page cites one as
archived `<name>`. `git log --diff-filter=D -1 --format=%h -- docs/archive` names the commit that
removed them; read a record from that commit's parent, `git show <commit>^:docs/archive/<name>`.
**Never in the re-grounding path**: do not read them to find out where the project is.

## Conventions (how the docs are kept)

- **State, not path.** Docs describe the *current* design/state; they do **not** narrate the
  sequence of fixes/commits that produced it (that's git). No "we first did X, then changed to Y".
  A milestone/task ledger is roadmap, not architecture; it belongs in `../TODO.md`.
- **Terse, invariant-first comments** (same rule in code): explain hidden constraints/contracts,
  not what the code plainly says.
- **Prose is regenerable, a measurement is not.** A stale prose record is **deleted**: anyone
  reading the code can regenerate it, and git holds the old text. A **measurement** cost bench time
  and some are permanently unreproducible (the Due unit is retired, no real STM32F103C8 exists, no
  micro:bit unit is recorded), so a capture a page relies on is **copied into the page that cites it**,
  never rewritten, and older ones are read from history as the archived records are. No page names
  a commit hash: branches are squashed along the way.
- **Spikes are ephemeral.** A design *spike* is scratch that lets one pass explore a path for the
  next to implement. When the code lands, the spike is **deleted + squashed out of history**, and
  its durable teaching is rewritten as a **Book chapter** (spike -> Book, never a lingering doc).
- **Two sync contracts.** The **Reference** is code-synced: if a page and the code disagree, the
  code wins and the page is a bug. The **Book** is durable narrative: reviewed occasionally, not
  pinned to each diff.
- **ASCII only.** Plain ASCII in docs and code: a comma or a single `-` for an em dash, `->` not
  arrow, straight quotes, "section"/"microkernel" not the glyphs. A doubled hyphen is never
  punctuation in code; `reference/style.md` states the rule and a gate holds it.
- **Code style** is `reference/style.md`: layout, language rules, corpus rules, and what earns a
  comment. There is no formatter.
