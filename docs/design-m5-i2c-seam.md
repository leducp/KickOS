<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# I2C engines not written yet: the K64F and the XMC4800

> **Status: ACTIVE.** The class and the RX72M engine are built: the contract is
> `user/include/kickos/driver/i2c.h` and `reference/bus-service.md`. This page keeps what the manuals and
> datasheets say about the two engines still to write, and about the devices that will test them. Section
> numbers are kept from the first version.

## 2. Three controllers, one transaction

A segment list with repeated START runs as one transaction on all three. How hard the driver works
differs.

| | K64F (I2C) | RX72M (RIICa) | XMC4800 (USIC in I2C mode) |
|---|---|---|---|
| where a transaction lives | nowhere: a sequence of control-register edges | two command bits and a one-byte buffer with a shadow | a queue of opcode words (RM 18.5.4, Table 18-13) |
| depth | 1 byte | 2 bytes | up to 64 words, shared by the module's two channels |
| direction | software, `C1.TX` | hardware, from the address bit | in each opcode |
| wakeups for a 6-byte read | about ten | a few | one |

The XMC4800 fixes ACK or NACK when the opcode is queued, and has neither a hardware timeout nor a
bus-busy bit. The K64F's SMBus `SLT` timeout is off at reset.

The bit clock is set differently on each. The K64F has a table of 64 dividers times a multiplier (RM Table
51-2). The XMC4800 has a chain of dividers and a symbol of 10 or 25 time quanta, with a floor on the
peripheral clock, so it may have to refuse a rate.

## 4. A held SCL has two causes

Our driver was late, or the device is stretching the clock on purpose. The bus looks the same. Inside the
controller, the K64F and the RX72M tell them apart: a flag still set and not served is ours, a clear flag
with the transfer incomplete is the device. The XMC4800 cannot: a queue that ran dry looks like a device
that stretches.

## 5. What a grant isolates

- **XMC4800:** a USIC module, not a channel. The two channels share the FIFO memory, and the registers
  that divide it sit in each channel's own window, so one channel can overlap the other's storage and no
  MPU region sees it. The service requests and the clock gate are the module's too. Two buses that must not
  trust each other take two modules.
- **RX72M:** the MPU checks the CPU alone. A DTC or DMAC channel can reach another controller's data
  register.
- **K64F:** the I2C registers are alone in a 4 KiB AIPS slot.

## 6. Not known

- **K64F, when a repeated START may be asked for.** The manual says it works while the part is the master,
  lists a mistimed one among the causes of lost arbitration, and never says what mistimed means. A driver
  preempted between the acknowledged register address and the repeated START may hit it. Settle it on
  silicon.
- **K64F, open drain.** Selecting the I2C pin function does not turn it on. The port control register bit
  must be set.

## 8. The K64F's first device: the FXOS8700CQ

On the FRDM-K64F: I2C0 on PTE24 and PTE25, address 0x1D, two interrupt lines (board user guide). From the
datasheet, Rev 8.0:

- `WHO_AM_I` at 0x0D reads 0xC7. 0xC4 is a preproduction part.
- Almost every configuration register can be written only in standby, one bit of `CTRL_REG1`.
- A sample is six bytes from 0x01: three axes, 14 bits, left justified, high byte first.
- A register read needs the repeated START. The register pointer goes back to 0x00 on a STOP.
- The software reset does not acknowledge the byte that commands it, so that one transaction ends in a
  NACK. The part then needs 1 ms with no bus traffic.
- 400 kHz at most, and it never stretches the clock.
- Not known: whether a STOP then a START may replace the repeated START, which the datasheet does not say; and
  the errata sheet it points at for the reset is not on file, so do not settle the reset from the datasheet.

## 9.4 Recovering a stuck bus

The usual cure is nine or more SCL pulses with SDA high. The RX72M's controller can send them. The K64F's
and the XMC4800's cannot: their engine must turn the pins back to GPIO and pulse them itself, so its task
must hold the pins.

## 11. Devices that push the class

- **M24M02E-F, a 2 Mbit EEPROM, answers at five addresses:** four for its array, whose top address bits sit
  in the device address, and one for its identification page. A write on one
  address makes all five NACK for up to 4 ms.
- **The same part has a read that can write.** Its lock-status instruction answers in the ACK of one data
  byte. A plain STOP after that byte starts a write of it into the identification page. The safe end is a
  repeated START then a STOP: a zero-length write segment last.
- **VEML7700, a light sensor, states a lowest bus rate.** Nothing in the class carries one.
- **A PMBus fan controller's fault log** is 255 bytes in one block that cannot be split, over the 212-byte
  budget of one message. It needs a buffer shared with the service, which the wire has no field for. The part also answers a read past its
  length with a fault, then stops answering until an alert-response cycle.
- **A slot at address 0x00 reaches every device that answers the general call,** and the SHT3x resets on it.
  The service must refuse the reserved addresses at CONFIG, unless the board grants them.
- **SHT3x:** use its commands that do not stretch the clock. They hold the bus about 0.6 ms instead of 15 ms.
- **SDP600:** it always stretches, and states only a typical time. A deadline for it is a guess with margin:
  keep it off a bus shared with a device that needs a short wait.
