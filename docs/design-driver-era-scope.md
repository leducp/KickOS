<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# Driver era: the parts not built yet

> **Status: ACTIVE.** Clock selection and the clock service (M11.7), GPIO (M11.8.2, M11.8.3) and
> DMA. `roadmap.md` assigns the work. What is built is described in `reference/`. Section numbers
> are kept from the first version, because other files cite them.

## G4. Clock selection on more chips

`arch_cpu_clock_set` has a body on the XMC4800 and the K64F. Every other chip takes the fallback,
which returns 0. The order a body must follow is in `reference/porting.md` ("Clock retune").

A chip may decline. A body on a chip with one useful operating point adds a privileged sequence
nobody can test.

- **STM32F411:** feasible as a fixed set of rates: park on HSI, stop the PLL, rewrite N and P, relock.
- **RP2040:** feasible for `clk_sys`. TIMER runs on `clk_ref` and does not move, but `clk_peri`
  follows `clk_sys`, so the console baud must be derived again.

## G7. The clock service

One owner for the whole clock tree: PLL, dividers, muxes and the gates in the shared clock block.
The gates are counted there, so a branch that feeds two peripherals goes off only when both are idle.

- **Authority is a call, never a window.** A window over the clock block can ungate any peripheral
  and stop the kernel's own timer. The kernel keeps those registers, and a service bug is then a wrong
  policy that a restart repairs, not a flash or PLL fault.
- **The kernel keeps its own part:** it re-anchors its clock at a rate change, and does the steps that
  can hang the part (flash wait states, voltage, PLL relock).
- **A live rate change is a two-phase protocol.** Every driver whose clock derives from the changed
  one must stop its transfers, then derive its divider again. The drivers are separate tasks, so each
  notification is IPC: the protocol must bound how long a slow or dead driver can hold it, and a driver
  that calls the clock service from its own handler must not deadlock it.
- **The console is the first case.** Today the kernel refuses a retune while a driver owns the
  console (`kernel/time/clock_select.cc`). That refusal is where the protocol starts.
- Drivers do not need the standing service to start. They need their clock gated on at bring-up, which
  `arch_periph_enable` does.

## 3.4 DMA

A DMA engine is a bus master. It writes physical addresses, and the CPU's MPU never sees them. A
driver that programs one freely can reach kernel memory or another task's. A DMA controller is also
shared: its channels serve many peripherals.

Two shapes, by what the part has:

- **A bus-side unit that checks masters.** The chip file declares the unit, and the regions the
  master may reach are derived from the driver's grants, as a partition gate's are. The i.MX 8M Plus has
  the RDC (each master in a domain), the ESP32-C6 the TEE and APM (an access mode per master, the GDMA
  included), the K64F the SYSMPU (descriptors checked per master). The RP2350 has a DMA-side MPU and
  ACCESSCTRL's per-master masks, to confirm against the datasheet.
- **No such unit** (the i.MX RT1062, the STM32 parts). Either the kernel checks each descriptor
  against the caller's grants before it arms the channel, at the price of a call per transfer, or
  `KOS_AUTH_BUS_MASTER` stands alone between the holder and all of memory, and admission says so.

## 3.5 GPIO

**A pin is toggled by direct MMIO, never by a call.** The hot case is a chip select, which brackets
every transfer. A call costs about 100 to 200 cycles, so two of them add 1.4 to 3.4 us to a transfer
that may last 0.2 us. A call is fine at 1 kHz and below, and never inside a bus transaction. A kernel
toggle call was built and removed for this reason.

Can the set, clear and input registers be granted without the pin mux?

| chip | window without the mux | smallest honest grant |
| --- | --- | --- |
| XMC4800 (PMSAv7) | no: `OMR` (+0x04) and `IOCR0`-`IOCR12` (+0x10 to +0x1C) share one 32-byte region, and there is no bit-band at 0x48028000. The input register alone can be granted read-only | 64 bytes, the whole port with its mux: give the driver a port of its own |
| K64F (SYSMPU, AIPS) | no question to ask: GPIO is a crossbar slave that neither unit covers | none: every thread reaches every pin's data and direction. The mux stays privileged behind AIPS |
| RX72M (RX MPU) | yes: the `PODR` page (0x0008C020, 16 bytes) holds no `PDR`, `PMR` or `MPC` | 16 bytes, which hold the outputs of 16 ports. `PODR` has no set or clear alias, so a driver uses `BSET` and `BCLR`. Not checked on silicon |
| ESP32-C6 (PMP) | yes: 8 bytes over `W1TS`/`W1TC` (+0x08), with `IO_MUX` and `FUNCn_OUT_SEL` outside | 8 bytes, which reach the whole pin bank. Not checked on silicon |
| ESP32 (LX6) | no question to ask: no MPU and no privilege split | none |

Not built:

- **One class for every chip.** Its open answers a descriptor (set, clear and input addresses, and a
  mask) so that set, clear and read inline to one access on every chip. It fails at bring-up where a pin
  cannot be driven directly, so a driver never runs slowly in silence.
- **Waiting on a pin's edge or level.** A port's interrupt line is shared by its pins. The demultiplexer
  must not park on one subscriber while the line is masked, or a slow subscriber deafens the port. It
  keeps a sticky pending bit per subscriber, acknowledges the port's flag before it delivers, and never
  blocks on a send.
- **Giving a pin to a task already running.** Nothing needs it, and it changes the object model.
