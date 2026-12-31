<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickCAT as the reality check of the driver APIs

> **Status: ACTIVE**, for M12. A first SPI backend was written on the KickCAT side against an older
> KickOS API. It compiled and never ran. This page keeps what that work settled and what it left open.
> Section numbers are kept from the first version.

KickCAT is brought back at the end of the driver era to judge the driver APIs. If it asks for an API
change, the API changes.

## 1. What exists

These are facts about the KickCAT repository, true when the work stopped:

- The SPI backend is `SPI.h` and `SPI.cc` in a `kickcat` folder under `lib/slave/driver`, over the `kos_spi_*`
  calls. `AbstractSPI`, `AbstractESC` and `Lan9252` are untouched.
- `OS/KickOS/Time.cc` binds the clock and the sleep.
- `os_types.h` takes its KickOS branch before the `__unix__` one, because the sim's host defines `__unix__` too.
- The K64F example (LAN9252 on the FRDM-K64F) never compiled: it stored a thread handle in an `int`.
- KickCAT passes a transmit and a receive pointer, and either may be null. `kos_spi_transfer` worked in one
  buffer then, so the backend copied and filled. It now takes the same two pointers.
- The slave's thread needs a stack of 16 KB.

## 2. The mismatch

`kickcat::AbstractSPI` lets the caller raise and drop the chip select around several transfers. A
LAN9252 register read does this:

    enableChipSelect();
    write(&cmd, CSR_CMD_HEADER_SIZE);   // 3 bytes: instruction and 16-bit address
    read(payload, size);                // chip select still asserted
    disableChipSelect();

In KickOS one call is one whole transaction. The chip select covers every segment of the call and
nothing is held between calls. A transaction now holds it (`reference/bus-service.md`, "A transaction of several
transfers").

## 3. The answer: the backend absorbs it, and neither interface moves

The chip-select calls are virtual, so a backend decides what they mean:

- `enableChipSelect()` starts a segment list and touches no hardware.
- `transfer()` that only writes appends a segment.
- `transfer()` that reads sends the whole list, this segment included, as one `kos_spi_transfer`,
  because the caller's buffer must be full when it returns.
- `disableChipSelect()` sends what is still pending, for a bracket that only wrote.

A read followed by another transfer in the same bracket cannot be expressed. The backend throws on it.
The LAN9252 path has none. A real driver that needs it would be the reason to move the interface.

One consequence: a write inside a bracket puts no byte on the wire until the list is sent. A device
with a timing rule between two phases of one transaction would notice.

The two interfaces do not meet in one place. `AbstractSPI::open()` takes a string and a client of the
service holds a capability, so the application must hand it over by a call outside the interface.

## 4. What is not a constraint

The largest LAN9252 transfer is about 67 bytes: the FIFOs are 32 bytes, a register
write carries at most 64, and the 1024-byte mailbox is already cut to FIFO size. `KOS_SPI_SERVED_LEN_MAX`
holds it easily, and a bus of the task's own has no limit. Do not raise `KOS_EP_MSG_MAX` for KickCAT.

## 4.1 Open: the cost of a polled register

`Lan9252::readData` is three brackets for one 4-byte register: write the command, poll until the busy bit
clears, read the data. Through a service each poll is an IPC round trip. The slave states no cycle time,
so nothing is known to miss a deadline; what is at risk is throughput. Measure first. Then:

- drive the bus from the slave's own task, with no service: `TODO.md`'s SPI scenario already gives the
  slave a bus of its own;
- a poll-until operation on the bus wire, which puts a loop in the driver;
- several transactions in one request;
- move the LAN9252 register layer behind the endpoint, as a driver of its own.

## 5. Many slaves in one run

`KICKOS_SIM_INSTANCES` runs each simulated board in a process of its own, so a slave's state, its console
and its driver are its own, and each output line names its board. The bus between them is planned for M12
and not built: KickCAT's network simulator holds the network, and the state of each emulated ESC is a block of
shared memory, which the simulator reads and writes on the network's side and the board on its own. One
lock guards each block, and a board killed while it holds one must not stop the network.

## 6. A slave that returns to INIT

A master that restarts takes a running slave back to INIT, and the slave then raised
`INVALID_MAILBOX_CONFIGURATION`, having checked its mailbox in the middle of the reset. The fix belongs in
the slave's state machine. A retry in the master hides it.
