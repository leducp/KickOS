<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The i.MX 8M Plus: a kernel on the A53s and one on the M7

> **Status: EXPLORATORY.** Not scheduled. `roadmap.md` lists the port of the part's M7 among the
> unnumbered work of M11. The address-space work this note first explored is built; see
> `reference/architecture.md` and `reference/porting.md`.

The part has four Cortex-A53 with an MMU and one Cortex-M7 with an MPU. The plan is one kernel per
cluster, as two nodes of an AMP partition, talking through far calls
(`reference/ipc-call-reply.md`, "A FAR call"). The API above the shared window does not change. Below it,
three things differ from a partition of like cores.

- **The window is described by physical addresses.** The M7 sees it at a physical address and the A53
  through its own mapping, so nothing stored in it may be a pointer: offsets only.
- **The two clusters are not coherent.** Either the window is mapped uncached on the A53, or each
  side cleans before it publishes and invalidates before it reads. Measure both on silicon before
  choosing.
- **The doorbell is the Messaging Unit**, an interrupt behind the same doorbell seam.

**Starting the M7.** It runs from its tightly coupled memory, so something must first place its code
there. Then two writes start it: its initial vector table address into an IOMUXC general-purpose
register, and its enable bit in the reset controller. The A53 kernel can do both, so a hung M7 can be
restarted. That the boot loader starts it is a habit, not a constraint.

**Open:**

- Which side boots first. A53 first follows the boot loaders, M7 first gives a fast start. It decides
  who sets up the shared window and the doorbell.
- What enforces the boundary. The RDC can confine each cluster, and nothing programs it yet. Without
  it, a compromised kernel reaches the other node's memory.
- Whether the A53s run one shared kernel beside the M7's node. The part is both cases at once, and
  the partition build has only met one at a time.
- Whether RPMsg is needed. Between two KickOS nodes it is not. It is if a KickOS M7 must talk to a
  Linux A53.
