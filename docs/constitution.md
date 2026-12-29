<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The KickOS constitution: how we decide

`reference/architecture.md` says what KickOS is, and `reference/style.md` what its code looks like.
This page says how a choice is made when both leave one open. A design, a review and a disagreement
are checked against it. Each article gives the rule, the question to ask, and one real case.

## 1. A low layer states limits, never opinions

The kernel, then the driver engines, then the compose tool, refuse only what they cannot do. What they
judge unwise, they allow, and return the facts to the caller who can judge. We give a floor, not a ceiling.

*Ask:* is this refusal a limit or an opinion?

*Case:* a UART engine once refused a baud rate more than 2 percent off. It could run that rate. It now
runs the nearest one and returns it, and the caller decides. It still refuses a rate its divider cannot
reach.

## 2. The hardware is the floor

If a controller can do something, its engine supports it. "Not supported" is for what the controller
cannot do, never for what we did not write. It does not ask us to imitate in software what the
controller lacks.

*Ask:* does the manual say it can?

*Case:* the STM32F411 samples a bit 8 times instead of 16 to go faster, so its engine does too. It has no
mark or space parity, so its engine refuses them.

## 3. Refuse rather than pretend

A protection the hardware cannot give is refused, in plain words, at build or at boot. It is never
granted in name only. A grant covers the smallest unit the hardware can enforce.

*Ask:* if this quietly did not hold, who would find out, and when?

*Case:* on the RP2350, a table that gives one core's console to the other stops the boot. It does not
leave the console with two owners.

## 4. What can live outside the kernel does

The kernel gives mechanisms: scheduling, IPC, protection, interrupts, time. Drivers, services and
policy are ordinary tasks. A driver waits on its interrupt, and the wait is the driver's, never the
kernel's.

*Ask:* what breaks if this moves to a task?

*Case:* the kernel runs no DMA engine and stops none when a task dies. The driver resets its own device
when it starts again.

## 5. The integrator decides

The person who builds the system owns its priorities, its placement and its safety. KickOS guarantees
what it says and documents the worst case. It does not protect people from their own choices.

*Ask:* does this protect the system, or a user from their own configuration?

*Case:* a very high priority task may starve everything else. That is documented, not refused.

## 6. Make a developer feel at home

Where a common convention exists, we follow it. An error code means what POSIX means by it. If no POSIX
code fits, we add our own rather than bend one.

*Ask:* what would Linux return here?

*Case:* opening a device you hold no grant for answers `EACCES`, as `open()` does on a file you may not
read.

## 7. Inside, no code without a use. Outside, no missing floor

Within KickOS, code lands with the first thing that uses it: no option, layer or flexibility kept for
later. What KickOS offers is the other way round. A user cannot use what does not exist, so what the
hardware can do and a usable system needs is built before anyone asks, with a test as its first user. A
design never closes the door on what comes later: storage, files, networking.

*Ask:* who would miss this, our own code or a user?

*Case:* flags for I2C controllers not yet supported were cut, because only our own code would have read
them. Opening a UART by its name stayed when nothing in the tree did it, and a test became its first user.

## 8. No budget for our own bugs

We do not add margins, checks or recovery for KickOS being wrong. Tests find those bugs, and we fix them.
A margin for a fault inside the fault handler needs another one behind it, without end.

*Ask:* can this happen if our own code is right?

*Case:* a service does not check the table our own tool generated for it.

## 9. Every test can fail, at the right level

A computation has a unit test. A behaviour runs on a target. A test reads what the system says about
itself, reaches its case the way the system would, and is shown failing before it is trusted.

*Ask:* what would make this test go red?

*Case:* no test drives a debugger or reads an emulator's log. One log counter passed on one emulator
version and failed on the next.

## 10. C first, assembly where C cannot

Each line of assembly needs a reason C cannot meet: entering and leaving an exception, running with no
stack or before the MMU, one special register. "Faster" is a reason only with a measurement. Assembly
is hard to read, to debug and to learn from.

*Ask:* can C say this?

*Case:* the RISC-V interrupt controller's atomics were assembly. The compiler emits the same
instructions from C.

## 11. One truth, and the shortest path to it

A fact lives in one place, and the rest is generated from it or points to it. One shared path is better
than a special case per board. Smaller is better when the guarantee is the same.

*Ask:* if this fact changes, how many places must change?

*Case:* a device's registers, lines and pins are written once, in its chip file.

## 12. The composition says what is allowed, the code says what it wants

The composition gives each task its rights: its devices, its paths, its priorities. The code names the one
thing it wants, and gets that thing or an error. A call never picks another way on its own. What it costs is
written where it is declared: a message to another task, a wait, a device shared with others.

*Ask:* can something happen here that the person who wrote this line did not ask for?

*Case:* opening a UART once gave either the task's own controller or another task's service, whichever the
composition had. Now one call opens the task's own and another connects to a service. Each answers an error
when the composition does not allow it.

## When two articles pull apart

- **Isolation comes first.** A refusal that keeps one task out of another's memory or device is a limit
  (3), never an opinion (1).
- **The floor is what users reach.** What a supported controller can do is offered (2), whether or not our
  own code uses it. How we build it inside stays as small as its use (7).
- **A measurement beats an argument.** When two readings are both reasonable, measure.

## Changing it

These articles are the maintainer's to change. A decision that contradicts one changes the page in the
same pull request, so the page never describes a rule we no longer follow. Writing our own code, never
copying another project's, is not an article: it is the founding condition, in
`reference/architecture.md` ("Licensing & clean-room discipline").
