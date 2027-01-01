<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The SPI / I2C bus-service contract

The exact wire contract a client and an unprivileged bus driver exchange 1:1 over a
`kos_call` endpoint (`ipc-call-reply.md` is the transport). Code source of truth:
`user/include/kickos/sys/bus.h` (the requests), `user/include/kickos/sys/request.h` (the answers), `user/include/kickos/driver/spi.h` (the SPI CLASS this
protocol serialises), `system/driver/front/spi_front.cc` (the opens of a bus the task drives itself),
`user/src/spi_connect.cc` (the connect to a served bus, and its calls), `user/src/spi_calls.cc` (the calls on
either), `system/service/spi/spi.cc` (the `spi` program, which serves a bus), for I2C
`user/include/kickos/driver/i2c.h`, `system/driver/front/i2c_front.cc`, `user/src/i2c_connect.cc`, `user/src/i2c_calls.cc`
and `system/service/i2c/i2c.cc` in the same parts, and the engines `spi_dspi.cc`,
`spi_usic.cc`, `spi_pl022.cc` and `spi_dw_ssi.cc` under `system/driver/`. If a page and the code disagree, the page
is the bug.

## Layering

A bus transaction is one `kos_call`: the client frames a request in a stack buffer, calls,
and reads the reply back from the SAME buffer (call is in-place). The kernel copies the
bounded payload between the two domains; the driver runs the transaction under its own
MMIO grant and `kos_reply`s the result. There are TWO status channels, and they are
distinct:

- **`kos_call`'s return** -- the kernel-level outcome (delivery, `ECONNREFUSED`,
  `EPIPE`, `ENOTSUP`, ...),
  per `ipc-call-reply.md`. A transfer and a begin of the SPI class wait their turn, a restartable driver being
  away included, until their deadline, when the kernel ends the call with `-KOS_ETIMEDOUT`. A device open and
  the search for a chip select wait however long that takes. The call is refused `-KOS_ECONNREFUSED` once no receiver can come. A
  driver that dies holding the request answers `-KOS_EPIPE`, and the client cannot tell whether the
  transfer clocked.
- **The result of the answer** -- the SERVICE-level outcome (the driver's own), only
  meaningful once `kos_call` returned `>= 0`.

`kos_request_call` makes the call and gives the one or the other, so a client sees one negative code.

## Wire structs

Fixed-width, naturally aligned, no compiler pragmas; native endianness (the payload is
kernel-copied within one machine and never crosses a link). Sizes are locked by
`static_assert` in the header.

    struct kos_bus_req            // 12 bytes -- every request starts here
    {
        uint8_t  proto;           // enum kos_bus_proto: KOS_BUS_SPI=0 / KOS_BUS_I2C=1
        uint8_t  op;              // enum kos_bus_op: XFER=0 / CONFIG=1 / BEGIN=2 / END=3 / CS_FIND=4, the last three SPI's
        uint8_t  device;          // SPI: the chip select, or KOS_SPI_CS_NONE (15); I2C: 0
        uint8_t  nseg;            // I2C XFER: 1 .. KOS_BUS_SEG_MAX (8); else 0
        uint32_t hz;              // the device's setting: target clock, rounded DOWN
        uint16_t addr;            // I2C 7/10-bit address (width in mode); SPI 0
        uint8_t  mode;            // enum kos_bus_mode
        uint8_t  word_bits;       // SPI frame size, 0 for 8
    };

    kos_monotonic_t               // 8 bytes -- the deadline, behind the header of an XFER and of an SPI BEGIN, and of no other op

    struct kos_bus_seg            // 4 bytes -- nseg of these follow the deadline of an I2C XFER
    {
        uint16_t len;             // bytes clocked in this segment
        uint8_t  flags;           // enum kos_bus_seg_flags (I2C phase controls)
        uint8_t  rsv;
    };

An answer is that of a system call (`<kickos/sys/request.h>`): an `int32_t` result, 0 or more, or a negative `-KOS_E*`,
then the data, as long as the message goes on.

| op | result | data |
|---|---|---|
| `XFER`, SPI | the bytes of the transfer | the bytes that came in, as many |
| `XFER`, I2C | the bytes of the transfer, writes and reads | the bytes of the segments that read, one after the other |
| `XFER`, I2C, refused or failed by the engine | the error | a `uint32_t`: the payload bytes that went through before |
| `CONFIG` | the rate in hertz | none |
| `CS_FIND` | the number of the chip select | none |
| `BEGIN`, `END` | 0 | none |

Every other refusal is an error with no data.

Enums (`bus.h`): `KOS_BUS_SEG_MAX = 8`; `KOS_BUS_SEG_RD = 1<<0` / `KOS_BUS_SEG_STOP = 1<<1`; mode
bits `CPOL=1<<0` / `CPHA=1<<1` / `LSB_FIRST=1<<2` (SPI) and `ADDR_10BIT=1<<0` (I2C -- overlaps CPOL;
distinct protos). `proto` is a sanity tag: a driver rejects a mismatch with `-KOS_EINVAL`.

## Framing and the inline budget

A transfer is `kos_bus_req` (12 B) + the deadline (8 B) + the payload bytes, all in one message capped by
`KOS_EP_MSG_MAX` (256). For SPI that leaves 236 B of data, `KOS_SPI_SERVED_LEN_MAX`. The class refuses a longer
transfer on a served bus with `-KOS_EMSGSIZE`, before it sends anything. A longer exchange under one chip select is a
transaction of several transfers. A bus the task drives itself has no limit: its bytes go in no message. There is
no shared-buffer path. An I2C transfer has its segments too, 8 * 4 B at most, so on a served bus it is 204 B at most,
`KOS_I2C_SERVED_LEN_MAX`, its reads included, and a longer one is `-KOS_EMSGSIZE` too. On an own bus the width of
`kos_bus_seg.len` is the one limit: 65535 B in a segment, and eight of those in a transfer.

A client must size `recv_cap` (its `kos_call` reply capacity) at least
`KOS_ANSWER_DATA + expected_rx`, and for an I2C transfer at least `KOS_ANSWER_DATA + 4`, which holds the count of
a failed one.

## The payload

- **SPI** clocks full duplex: the payload is the bytes to send, and the reply carries as many that came in. There are no
  segments. A caller with nothing to send, `tx` null, has zeros in the message, and one that wants nothing
  back, `rx` null, drops the bytes of the reply.
- **I2C** treats each segment as one addressed phase: START + the request's
  address + direction (`KOS_BUS_SEG_RD` set = read, absent = write) + `len`
  bytes. `KOS_BUS_SEG_STOP` closes the transaction after that segment; its absence means a
  repeated START into the next segment. Only write segments carry inline request bytes;
  read segments carry none. The reply rx bytes are the read-segment data concatenated.

## SPI

One transfer is one chip-select period, unless it is inside a transaction. A command followed by its answer, as a
LAN9252 wants it, is one transfer of both lengths: the command, then as many bytes of any value as the answer has.
Or it is two transfers in a transaction, the first with no `rx` and the second with no `tx`.

## I2C

The canonical register access is a write-then-read: `nseg = 2`, segment 0
`{ len = reg-addr bytes, flags = 0 }` (write), segment 1
`{ len = n, flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP }` (read-then-STOP), with a repeated
START between them (STOP absent on segment 0). A NACK aborts the transaction and surfaces
as a negative result whose data is the count of the bytes transferred before the NACK,
a lower bound that never over-counts. No CS concept exists on I2C. Two controllers have an engine: the RX72M's dedicated RIICa block
(`system/driver/rx72m/i2c/riic.cc`) and the DW_apb_i2c of the CV1800B (`system/driver/dw_i2c/dw_i2c.cc`),
of which any chip that has the block can take the engine. They differ where the class leaves it to the
controller:

| | RIICa | DW_apb_i2c on the CV1800B |
|---|---|---|
| a bus held at open | nine SCL pulses and a STOP, then `-KOS_EBUSY` | not seen: it reads no line and clocks no pulse. The first transfer is `-KOS_EBUSY` |
| an address with no byte behind it | sent | not sent: a probe is a read of one byte that is dropped, and any other zero-length segment is `-KOS_ENOTSUP` |
| `xferred` at a NACK | exact | a lower bound: the FIFO is emptied with no count |
| 10-bit addresses | yes | yes |
| fastest rate | 1 MHz on RIIC0, 400 kHz on the others | 400 kHz |
| past `until`, at 100 kHz | 0.3 ms at most | 5 ms at most, 2 for a single segment |

The many-modes blocks the SPI services use (XMC USIC IIC mode, RX SCI
simple-I2C) can carry it too, and there mode-select resolves inside the class, not the wire.

**Rights.** A transfer needs `write` if any segment writes and `read` if any reads, or it is `-KOS_EACCES`
(`kickos::bus::request_rights`, `<kickos/sys/bus_rights.h>`). `KOS_BUS_OP_CONFIG` asks for a rate and changes nothing, so it
needs no right. **A client with `read` alone can use only the devices that answer without being told a register**:
reading a register first writes its number. The presence probe is a write too. On the DesignWare
controller it reads one byte on the wire and drops it, so **a client with `write` alone can cause a read there**, which matters
for a device where a read changes something.

**A failed transfer brings no byte back.** An aborted transaction discards whatever an earlier read
segment had already stored, because the transaction and not the segment is the unit the client asked for.
The data of its answer is the count alone.

**The count is PAYLOAD bytes.** A segment's address byte is not payload and is never
included, and neither is the byte the NACK refused: the count is the position OF the NACK,
so a NACK in the address phase lands on a segment boundary. A datasheet describing three acknowledged bytes before
the refusal (a device-select byte plus two address bytes) therefore corresponds to a count of 2.
The same count is what a local engine hands back through the `xferred` out-parameter of
`kos_i2c_transfer`.

**A zero-length WRITE segment is legal; a zero-length READ segment is not.** The zero-length
write is the address-only presence probe: the address byte is clocked and its acknowledgement
is the whole result, which is the acknowledge-polling idiom a part needs to report the end of
an internal write cycle. A zero-length read has no meaning, there being no way to address a
device for reading and then clock nothing, and `kos_i2c_seg_check` refuses it. **The SPI side
points the other way**, so this section is the authority for I2C: `kos_spi_transfer` refuses
a zero-length transfer (`len == 0`), and a service written from the SPI template will
refuse the probe unless it reads this.

> **An address NACK is `-KOS_ENXIO` and a data NACK is `-KOS_EIO`.** `kos_i2c_transfer` in
> `user/include/kickos/driver/i2c.h` lists every code. A bus service serialising this contract
> answers the same code.
>
> **An SPI controller that stops moving bytes is `-KOS_EIO`**, and `-KOS_ETIMEDOUT` is the caller's deadline
> alone: the answer says which of the two came first. The K64F DSPI engine ends a
> transfer once `KICKOS_POLL_SPIN_MAX` (1,000,000) polls plus one frame's bus clocks, its CTAR
> delays included, have moved no byte. It halts the module, waits as many polls at most for it to stop, flushes both
> FIFOs and releases the chip select, and the next transfer starts the module again. The XMC USIC engine waits for
> each word's receive event at most one worst-case frame at the device's achieved rate plus
> 10 ms; past that it stops the channel, puts the chip select idle and answers `-KOS_EIO`. The PL022 and
> DW_apb_ssi engines wait at most the time of eight frames plus 10 ms for the next bytes, counted from the last
> ones they received, then stop the block, release the chip select and answer `-KOS_EIO`. A frame a PL022
> still holds goes out at the head of the next transfer, before any chip select falls. The DW_apb_ssi drops
> its own when it is disabled.

**What an I2C service does not carry.** One request is one list of segments to one address, and the bus is not held
between two requests: there is no begin and no end. A device that needs several requests with nothing between them
(a secure element's session), or one transaction to several addresses (a PMBus group command), is driven through the
class by a task with its own bus. So is a scan: a client reaches only the addresses the composition names, so a task
that looks for devices owns the bus (`user/apps/common/i2cscan/`). A client of a device that remembers a register
pointer or a command between transactions writes it again on every access.

## Chip selects

**A device names a chip select of the board.** `kos_spi_device_config.cs` is its place in the
`chip_selects` of the bus's row in the board file, 0 for the first, or `KOS_SPI_CS_NONE` for a device that
nothing selects. Whether that line is a GPIO or the controller's own is a fact of the board file, so no client
says it. An engine refuses `-KOS_ENOTSUP` one the board does not wire to its bus.

`kos_spi_cs_find(&bus, "PTC4", &cs)` gives that place for the name the board file has. It answers 0, or `-KOS_ENOENT`
for a name that is not among the chip selects of the bus. On a served bus the service answers, from the board row of the
bus it opened, and says `-KOS_EACCES` for a chip select the caller's use does not name.

- **A GPIO**, on the K64F DSPI, the PL022 and the DW_apb_ssi. The board file names the pin, `chip_selects:
  [PTC4]`. The task that serves the bus holds the window of each port a chip select is on, beside its
  controller's: `devices: [/raw/dspi0, /raw/gpio/2]`. The build names the one that is missing, whatever program
  serves it. A task holds four windows at most (`KICKOS_MAX_THREAD_WINDOWS`), one of them the controller's, so
  the chip selects of one bus are on three ports at most. Each of those ports is then closed to every other
  task. On the RP2040 and the RP2350 one window drives every pin: `devices: [/raw/spi0, /raw/sio_gpio]`.
- **The controller's own line**, on the XMC USIC. The chip file lists the lines a channel has,
  `select_lines: [selo0, ...]`, and the board file names one, `chip_selects: [selo0]`. No pin is spent.
- **None.** A board that wires no chip select, as the QEMU MPS2 ones, or a loopback with no device.

The DSPI's own lines cannot be used: they have no release without a clock, so the end of a transaction would
clock one more byte. Neither can the PL022's: the block raises its own between two frames when `CPHA` is 0, and
whenever its transmit FIFO runs dry (RP2040 datasheet 4.4.3.10 and 4.4.3.11). The DW_apb_ssi's does both too
(4.10.9.1.3, and measured on the CV1800B).

## What a client may name

**A path a program serves is a bus where a use of it names chip selects, for SPI, or addresses, for I2C.** One path
has one or the other (`form.inapplicable`). Where the server is the `i2c` program, each use
names `addresses` (`form.missing`) and none `chip_selects`; where it is another program KickOS ships, none names
`addresses`. A program of your own serves what it likes: its path is a bus only where a use of it names chip selects or
addresses, so a driver that holds an I2C device may also serve a protocol of its own.

An SPI bus is the device of the board that the server holds in its `devices`, and none for a program that makes its own. Where it holds several,
its `args` name the one it serves, and admission refuses a server whose `args` do not name just one
(`driver.chip-select`).

**A client reaches the chip selects its BADGE names, and no other.** Its use names them as the board file does:

    uses: [{ path: /dev/spi0, chip_selects: [PTC4], rights: [transfer] }]

`chip_selects: [none]` is a device nothing selects. Several tasks may name the same chip select, and share its
device. Admission refuses a use that names none where another use of the same path does (`form.missing`), and a
chip select that the board does not wire to that bus (`driver.chip-select`). Where no use names any, the path is
no bus: the `spi` program then answers every request `-KOS_EACCES`. The `spi` program tells its clients
nothing by a notification, so a `watches` of the path it serves never wakes.

**An I2C client reaches the addresses its use names**, and the other tasks and the service's own `args` name none:

    uses: [{ path: /svc/i2c, addresses: [0x68], rights: [read, write] }]

A use of the `i2c` program states its `rights` (`form.missing`), of `read` and `write` alone (`form.inapplicable`).

**An empty list names nothing.** With `rights: []`, `chip_selects: []` or `addresses: []` the client has no right, or
reaches no device, and the service answers `-KOS_EACCES` to each request that needs one. An I2C client with no right may still ask for
a rate (`KOS_BUS_OP_CONFIG`), which needs none.

One up to `0x7F` is a 7-bit address, and one from `0x80` to `0x3FF` a 10-bit one. A 10-bit address under `0x80` cannot be named:
its device needs a task with its own bus. Several tasks may name the same address. The uses of one path name 16 different
ones at most between them. Admission refuses the 17th, address 0 and one past `0x3FF` (`form.range`). The service finds
them with one call, `kos_find_addresses(path, &addresses, &count)`, which reads the table the composition is emitted as.

The badge (`<kickos/sys/rights.h>`) holds, from bit 0:

- for SPI, bit `d` for the board's chip select `d`, 15 of them, and bit 15 for `none`; for I2C, bit `d` for the `d`-th
  address of that list;
- the client's number among the uses of that bus, from 1, in 8 bits. Two clients with the same chip selects
  and rights so hold two badges, and the service knows which one holds the bus;
- one bit per right. A bus service checks one for SPI, `transfer`, which every op needs, so a use without
  `rights: [transfer]` is refused every op, and `write` and `read` for I2C, by the segments of a transfer.

The init mints each client's copies with `kos_endpoint_badge` from the endpoints it keeps `HANDOUT` on,
delegates them `SIGNAL` only, and closes its own once the task holds them. A client cannot pass its copy on,
a task's create refusing a source without `CAP_TRANSFER`, and a copy cannot mint another badge.

A chip select or an address outside the caller's badge, or a missing right, is `-KOS_EACCES`, whatever the op.

## One setting per task and device

**Each request carries the setting of its device**: rate, mode and word size. The service turns it into
controller words for that request and keeps nothing, so:

- a task never clocks a device on another task's setting, both naming the same chip select included;
- a service that restarted serves the next transfer with no new `kos_spi_device_open`;
- the number of clients and devices costs the service no memory.

The price is that work once per transfer outside a transaction, and once per transaction inside one. The PL022
engine asks the kernel for its clock, one system call, and divides twice for any rate from 1/512 of the clock up.
The DSPI engine asks too, and tries eight dividers. The DW_apb_ssi engine asks and divides once for its divider.

`KOS_BUS_OP_CONFIG` is `kos_spi_device_open` on a served bus: the service checks the request's setting and
answers the bit clock it gives, rounded DOWN, as its result. It stores nothing and touches no register. No highest speed and no mode is enforced: what suits a
device is its clients' to know.

What is per device depends on where the controller keeps each field, because the task that drives it is UNPRIVILEGED:

- **K64F DSPI0** -- rate, CPOL/CPHA and bit order are all in `CTAR0`, inside the granted window once AIPS
  slot 44 is open, so all are per device. A device opened at `hz == 0` is refused `-KOS_EINVAL` before the
  clock is asked: `CTAR0` holds the last transfer's setting. The RX72M RIICa engine refuses it the same way,
  through `kos_i2c_device_cfg_check`.
- **XMC4800 USIC0-CH1** -- word size, bit order and the chip select are in `SCTR`/`PCR` and are per device.
  Rate (`FDR`, `BRG`) and CPOL/CPHA (`BRG.SCLKCFG`) are NOT: those registers are write-privileged-only at the
  bus and an unprivileged store to them is silently discarded (measured on silicon: archived
  `M4_unprivileged_root_record.md` section 9, `user/apps/xmc4800-relax/pvprobe`). `kos_spi_bus_open` fixes
  them, and every device on that bus shares one rate and mode 0, so the engine REFUSES (`-KOS_ENOTSUP`) any
  non-zero `hz` and any `CPOL`/`CPHA` bit rather than dropping them. `hz == 0` asks for the rate the channel
  is already programmed to, which it reads back out of FDR + BRG.
- **PL022** (RP2040, RP2350, QEMU MPS2) -- rate, CPOL/CPHA and word size are in `SSPCR0` and
  `SSPCPSR` and are per device. The rate is the block's clock over an even number from 2 to 254, times
  1 to 256: off 125 MHz, from 62.5 MHz down to 1922 Hz. The engine takes the fastest one at or under
  the request, and refuses (`-KOS_ENOTSUP`) a request under the slowest. Frames are 4 to 8 bits: the
  part goes to 16, and the class buffer has one byte per frame. `LSB_FIRST` is `-KOS_ENOTSUP`: the part
  sends the most significant bit first only. `hz == 0` is refused `-KOS_EINVAL`, as on the K64F.
- **DW_apb_ssi** (CV1800B) -- the same three are in `CTRLR0` and `BAUDR` and are per device. The rate is the
  block's clock over an even number from 4 to 65534: off 187.5 MHz, from 46.875 MHz, the most the chip
  carries, down to 2861 Hz. What it refuses is what the PL022 engine does.

## Deadlines

**Every SPI transfer and every transaction takes a deadline**, an instant of the one monotonic clock. It covers the wait
for the bus, then the bytes.

**On an own bus it is the caller's alone.** Any deadline goes, `KOS_NEVER` included, and any length. Nobody else waits
for that bus. An SPI engine still ends a transfer whose controller stopped (`-KOS_EIO`, above).

**On a served bus it is mandatory**, because the other clients wait meanwhile. One more than
`KOS_SPI_SERVED_DEADLINE_MAX_MS` (1000) out, `KOS_NEVER` included, is `-KOS_EINVAL`, for a transfer of one byte as for the
longest. The class checks it, and the service again, since a client may write its messages itself. The service runs its
bus as an own one, where nothing else would refuse it. The deadline travels with the request: a service gives up on
the bytes when its client does.

**Inside a transaction the earlier deadline holds**, the transfer's or the transaction's. So a transfer there may take
`KOS_NEVER` on both kinds of bus. On a served bus the service alone applies the transfer's own, and the call
itself waits to the deadline of the transaction: both sides then agree on whether the transaction goes on.

**`kos_i2c_transfer` takes one too**, and follows the same rule: any deadline on an own bus, and on a served one
`KOS_I2C_SERVED_DEADLINE_MAX_MS` (1000) out at most, which the class and the service both check. But no I2C engine
ends a transfer by itself: it cannot tell a device that stretches the clock from one that holds it for good. So on an
own bus `KOS_NEVER` waits for such a device until the thread is cancelled. On a served bus the deadline travels with
the request, as an instant of the one monotonic clock, and covers the wait for a turn too. The service runs the
transfer under it, so a client that gives up does not leave the service, and every client behind it, waiting on that
device. A request whose deadline passed in the queue is answered `-KOS_ETIMEDOUT` with the bus untouched. So the
longest a client keeps the others waiting is its deadline, plus the engine's cleanup (the table above), and the
recovery of a held bus.

An SPI deadline meets a transfer in one of two ways, and the answer is `-KOS_ETIMEDOUT` in both:

- **Before it starts.** The transfer is never clocked. A begin is refused in the same way, its wait for an
  earlier transfer's frames included.
- **While it runs.** The controller is stopped, the chip select released and the bus freed. The device has seen a part
  of the bytes, and what it sent is lost. The engines that wait for an interrupt stop at the deadline itself. The K64F
  one polls, and reads the clock once in 256 polls. Its module then ends the frame in its shifter, so it stops
  that much later. A module that never ends it, its clock gone, is given up after the bound that answers `-KOS_EIO`
  elsewhere.

The PL022 keeps up to eight frames of a transfer that failed, which it cannot drop: the next transfer or begin
clocks them out first, with no chip select asserted. The DW_apb_ssi drops its own when it is disabled.

**A device with no chip select** (`KOS_SPI_CS_NONE`) sees every clock. After `-KOS_ETIMEDOUT` or `-KOS_EIO` it may be in
the middle of a word, and on a PL022 it takes the frames left over too. Its user must bring it back in step.

## A transaction of several transfers

    kos_spi_begin(&flash, until);
    kos_spi_transfer(&flash, ...);
    kos_spi_transfer(&flash, ...);
    kos_spi_end(&flash);

The chip select stays asserted from the first clock to the end, and no other client's bytes come between.
`until` bounds the whole of it, the wait for the bus included. `kos::SpiTransaction` is the same as a C++ scope.
The calls work on an own bus too.

**How the service holds the bus.** The init gives the server of a bus a second endpoint, the HOLD endpoint, and
each client a copy of it under the badge of its use. `kos_find_hold(path, &hold)` finds it, on both sides.
`KOS_BUS_OP_BEGIN` comes on the first endpoint. From then to the `KOS_BUS_OP_END` or the deadline, the service
receives on the hold endpoint alone, with the deadline of the transaction as the deadline of its receive. The
requests of the other clients stay in the kernel's queue on the first endpoint, in its priority order, neither
copied nor answered. A call on the hold endpoint always has a deadline, so nobody waits there for good.

**What it costs the others.** A client waits, whatever its priority, for the longest transaction of any other
client: its deadline, 1000 ms at most, and what the engine takes to stop. A transfer alone costs them its bytes, and
its deadline at most. The longest is 236 bytes, 1888 bit clocks and what the controller leaves between two bytes:
about 2 ms at 1 MHz and 20 ms at 100 kHz. **A client that asks for a slow clock makes the others wait** longer, to its
deadline. After a transfer that stopped on a PL022, the next one also waits for the eight frames the block keeps, 50 ms at
its slowest clock. The priority of a waiting client is lent to the service, never to
the holder, so a task between the two in priority can use up the holder's time. The deadline bounds that too.

| Case | Answer |
|---|---|
| a second begin on the same bus handle | `-KOS_EDEADLK` |
| an end with no begin | `-KOS_EPERM` |
| a transfer to another device, a search for a chip select, a device open or a bus close meanwhile | `-KOS_EBUSY` |
| a transfer or the end past the deadline | `-KOS_ETIMEDOUT`; the bus is free |
| a transfer running at the deadline | `-KOS_ETIMEDOUT` at the deadline, and the bus is free |
| a transfer that runs into a deadline of its own | `-KOS_ETIMEDOUT`, and the transaction is over |
| a transfer refused for its arguments | that refusal, and the transaction goes on |
| a transfer after one that failed | the code of the one that failed, nothing clocked |
| a request on the hold endpoint by a client that does not hold the bus | `-KOS_EPERM`, and the holder goes on |
| a holder that dies | the others get the bus at its deadline |
| a thread that ends inside its transaction, and another of its task | `-KOS_EDEADLK` from a begin, until a `kos_spi_end` on the same device handle |
| the same, where it ended inside a transfer | `-KOS_ECANCELED` from the next transfer, nothing clocked, and from the end |
| a service that dies with a transfer in hand | `-KOS_EPIPE` |
| a service that dies between two transfers, and another client holds the bus on the new one | `-KOS_EPIPE`, at once |
| a service that dies between two transfers, and nobody does | `-KOS_ETIMEDOUT`, at the deadline of the transaction |
| a call on a second handle of the same path, in the same task | it waits as another client does |
| a path whose uses name no chip select, so with no hold endpoint | `-KOS_ENOTSUP` from the begin |

The service says `-KOS_EPERM` to whoever does not hold the bus. The class turns it into `-KOS_EPIPE` for a client
that had begun: the service that knew it is gone.

A transaction ends at its first failure, because the device has seen a part of a command: the rest must not reach
it as a new one. The state is in the class (`user/src/spi_calls.cc`), the same on both kinds of bus, and the
service runs its own bus through it.

**On an own bus nothing runs between two calls.** A chip select held past the deadline is released by the next
transfer or by the end.

**A thread that is cancelled or killed on an own bus** may end in the middle of a transfer: a cancelled thread ends
at its next system call, and on many chips a read of the clock is one. The chip select is then still asserted, and the
controller may still run. The rule is that the next use puts it right. A transfer or a begin, to any device of the bus,
first clears the controller and releases every chip select, so the next device sees its own bytes alone and two chip
selects are never asserted together. A close releases them too. Nothing does before that. Where the thread was inside a
transaction, no transfer, begin or close releases anything: only `kos_spi_end` on the device handle of that transaction
does.

| Engine | What it finds left | What it does |
|---|---|---|
| K64F DSPI | the chip selects | stops the module at the end of the byte in hand and clears both FIFOs, as for every transfer, then releases them |
| PL022 | the chip selects, and `SR.BSY` | releases them, then waits for the frames left to go out |
| DW_apb_ssi | `SER` set, which is clear at rest | releases them and disables the block |
| XMC USIC | `TCSR.TDEN` set or `PSR.MSLS` set, both clear at rest | stops the channel and starts it again |

A thread whose wait answered `-KOS_ECANCELED` releases the chip select itself, with stores alone. The USIC then ends the
word in its shifter first. The program `spi` is not concerned: no client can cancel its thread, and a client that ends
loses its own transaction alone.

**What each engine does.** It offers three steps, `select`, `clock` and `release` (`spi_engine.h`), and a
transfer alone is the three in turn. The K64F, PL022 and DW_apb_ssi engines assert the GPIO in `select`. The XMC USIC keeps
its line asserted between two transfers too: with `PCR.FEM` set, MSLS stays active while the transmit buffer
is empty, and software ends the frame by clearing `PSR.MSLS` (RM V1.3, 18.4.3.6, p.18-94 and 18-95). Its line
falls with the first word, not at the begin.

## Service-side discipline (invariant)

**Every call is answered on EVERY loop path.** A malformed request (bad `proto` / `op`
/ `nseg`, segment lengths exceeding the message, a deadline cut short or too far out) gets an immediate
answer of `-KOS_EINVAL`, an I2C transfer longer than `KOS_I2C_SERVED_LEN_MAX`, whose reply might not
fit the wire, one of `-KOS_EMSGSIZE`, and a chip select or an address outside the caller's badge, or a right the op
needs that its badge lacks, one of `-KOS_EACCES`. A call left unanswered parks the client forever (until the
driver dies). The service loop is the one of `<kickos/sys/server.h>` ([ipc-call-reply.md](ipc-call-reply.md), *The
library of a server*): `kos_server_next` brings a message; if the `client` of the `struct kos_server` is then
`KOS_REPLY_NONE` it is a plain send (not this protocol) -- ignore; otherwise run the class transaction under the MMIO
grant and leave the answer for the next turn.

## The `spi` program

A bus is served by `spi`, a program KickOS ships (`system/service/spi/spi.cc`), on every chip that has an SPI
engine. On the others the configure refuses the composition that names it. Its first argument is the bus it
opens, a `/dev/spi` name of the board file, and its second the path it serves:

```yaml
tasks:
  - name: sensors
    program: spi
    args: [/dev/spi0, /svc/sensors]
    devices: [/raw/spi0, /raw/sio_gpio]
    accepts: [coarse_gate]
    watches: [/dev/spi0]
    serves: /svc/sensors
    priority: 12
    budgets: { threads: 1 }
  - name: main
    program: main
    priority: 5
    uses: [{ path: /svc/sensors, chip_selects: [GPIO17], rights: [transfer] }]
```

- `devices` holds the controller and the port of each chip select.
- `watches` names the bus. That gives the task every interrupt line the chip file states for it. The engine of
  the K64F polls, so there it is left out.
- `lines` chooses among those lines. The XMC4800 needs it where USIC0 carries the console too: the six lines of
  the module serve both channels, and `lines: { irq: /raw/usic0/sr1 }` beside the watch takes one. The engine
  routes its events to the first line of the module that the task holds.
- `budgets: { threads: 1 }` is not required. It is all the program uses.
- `cores`, naming one core, is needed on a build of several kernel cores, as for any task that takes a line.
- Nothing is linked by hand: a composition that says `program: spi` gets the program, with the chip's engine.

It is one thread and one loop: receive a request, run it on the bus, and send the answer with the receive of the
next one. While a transfer waits for its interrupt, the requests that come stay in the kernel's queue. It is a
thin transport over the SPI class: the bus it opened is its own, so each class call it makes goes to the engine.

What it does in the cases that are not a transfer:

- **It cannot start.** It ends, and its exit status is the errno: 13 for a device or a port its task does not
  hold, or for no `watches` of the bus where the engine needs its interrupt, 2 for a name no board row carries,
  22 for a missing argument.
- **A client's buffer is refused by the kernel** (`-KOS_EFAULT`). The loop goes on to the next request.
- **A plain send** is dropped. Only a call is a request.
- **It is started again.** The engine's open resets the controller and releases every chip select, and the program
  kept nothing of its clients.

Its only state is the open transaction: the holder's badge, the deadline and the device it began with. The
holder's transfers run on that device, whatever setting they name: the class refuses another device before it
sends, and a client that goes round the class misleads itself alone. The program reads the clock before each
receive of a transaction, since a receive takes a message already queued without looking at its deadline.

**A bus of your own.** The program reaches its bus through `kos_spi_bus_open` alone, so a program made of its
source and another definition of that call serves a bus in software (`user/apps/common/spihold/`). A program may
also speak the protocol itself, with `<kickos/sys/bus.h>` and nothing else (`user/apps/common/spisvc/server.cc`). A
new controller is an engine written against `system/driver/front/spi_engine.h` and built with
`kickos_add_class_engines(spi ...)`.

## The `i2c` program

`i2c` (`system/service/i2c/i2c.cc`) is the same for I2C, on every chip that has an I2C engine:

```yaml
tasks:
  - name: i2c
    program: i2c
    args: [/dev/i2c0, /svc/i2c]
    devices: [/raw/riic1]
    watches: [/dev/i2c0]
    serves: /svc/i2c
    priority: 12
    budgets: { threads: 1 }
  - name: motion
    program: main
    priority: 5
    uses: [{ path: /svc/i2c, addresses: [0x68], rights: [read, write] }]
```

It is one endpoint and one loop, and keeps nothing between two requests: each carries the address and the rate of its device,
its deadline and its whole list of segments. So a service that was started again goes on with the devices its
clients opened before, and a new client costs it no memory. It ends with the errno as its status where it cannot start, as
`spi` does, but for a bus a device holds.

**A bus a device holds.** The request that finds it is answered `-KOS_EBUSY`, and then the program closes the bus and
opens it again, which runs the line recovery of the engines that have one. Where the open fails, the next request tries
again, once, and is answered what the open answered; a device open is one too. So the client only tries again, and
the program neither ends nor spins, nor does it end for a bus that is held as it starts. On a bus with a second
master that recovery can clock SCL in the middle of the other's transfer, so such a bus is for a task that owns it.

**The client** connects in place of opening, and the calls after it are the same:

```c
struct kos_i2c_bus bus;
struct kos_i2c_device imu;
struct kos_i2c_device_config const cfg = {.hz = 400000, .addr = 0x68};
kos_i2c_bus_connect(&bus, "/svc/i2c");  // an own bus: kos_i2c_bus_open(&bus, "/dev/i2c0", NULL)
kos_i2c_device_open(&imu, &bus, &cfg);  // KOS_BUS_OP_CONFIG, the real rate in imu.hz
kos_i2c_transfer(&imu, seg, 2, buf, len, until, &moved);  // KOS_BUS_OP_XFER
```

Neither call tries the other, and the event of an own bus is what it is for SPI (below).

A new controller is an engine in the chip's folder, which an `i2c_engine.h` there names `kickos::i2c::engine`, built with
`kickos_add_class_engines(i2c ...)`. A program made of this one's source and another `kos_i2c_bus_open` serves a bus in
software (`user/apps/common/i2cshare/`).

`i2cloop` talks to a second controller of the Milk-V Duo through the program, and `i2cloop_own` on a bus of its own.
`i2cshare` runs the program over a bus in software, so it needs no controller and no wire, and runs on boards as on the emulated
ones. It is built where a fault kills its thread alone (`KICKOS_FAULT_OUTCOME` is `thread-kill`): two clients that each reach their own
device and not the other's, a device that holds the bus, and a service that dies and is started again.

## The client side is the CLASS, not a wrapper (`<kickos/driver/spi.h>`)

There is no separate client API. A task calls the SPI class, and says which of two kinds each bus is:

- **an own bus**, `kos_spi_bus_open(&bus, name, NULL)`: the task drives the board device `name` itself. The
  chip's engine runs the transfer in the calling thread, with no message. An
  engine that waits for its interrupt takes the event the lines of the bus raise, which the task's `watches` give them. The
  open arms its lines before it starts the controller, and takes no bit of the notification. A program that
  attached the line itself gives its own event, `cfg.event`. The open answers `-KOS_ENOENT` for a name
  no SPI device of the board has, and `-KOS_EACCES` for one whose controller the task does not hold, or does not
  watch where the engine needs it. An engine that polls needs no `watches`.
- **a served bus**, `kos_spi_bus_connect(&bus, path)`: another task drives it, and each call is a message of
  this protocol to that task's endpoint. The path is any path a task serves a bus under. It answers
  `-KOS_EACCES` for a path of the composition the task has no use of, one it serves itself included, and
  `-KOS_ENOENT` for a path nobody serves.

Neither tries the other. A program written for one kind, in a composition that gives it the other, gets the
error at its first call, and never a bus that works in a way it did not ask for: shared with other tasks,
with an IPC round trip in each call, or with an interrupt line nobody bound.

One program may hold both kinds at once, and the calls after the open or the connect are the same. A
function that is handed an open bus works on either, within the limits of a served one:

```c
struct kos_spi_bus flash = {0};
struct kos_spi_bus sensors = {0};
kos_spi_bus_open(&flash, "/dev/spi0", NULL);  // the composition gives the task /raw/spi4
kos_spi_bus_connect(&sensors, "/dev/spi1");   // the composition gives it a use of the path
```

The open or the connect stores in the handle a pointer to a constant table of functions, the engine's or the
proxy's, and each call goes through it. A handle whose pointer is null is closed, as a zero-initialised one
is: a call on it answers `-KOS_EBADF`, and a close 0.

A program carries only the side it names. One that opens a bus names the class,
`kickos_link_class_backends(<app> spi)` in its `CMakeLists.txt`, before its `KickOS::kernel` line. It then links
the archive of the chip's SPI engine, with the opens. On a chip with no SPI
engine that line stops the configure and says so, and without it the link fails on the missing
`kos_spi_bus_open`. A program that only connects names nothing: the connect and the calls are in the user
library, on every chip.

Four applications come as two images of one source, one that connects to the service and one that drives the
controller, as a macro says: `k64dspi` and `k64dspi_own`, `xmcssc` and `xmcssc_own`, `spiflash` and `spiflash_own`,
`spiloop` and `spiloop_own`. `spiboth` uses a bus of each kind in one image, with transfers of one between
the transfers of the other. The emulator attaches a flash to one of its five PL022 only, so `spiboth` drives
the flash's bus itself and `spiboth_swap` is served it; the other bus reads zeros. `spisvc` is a client of
a bus that a program serves, on a chip with an SPI engine or with none. `ssiloop` drives a DW_apb_ssi whose
output feeds its own input inside the block, so it needs no wire.

On a served bus the calls and the messages are 1:1:

| class call | request |
|---|---|
| `kos_spi_bus_connect` / `kos_spi_bus_close` | nothing on the wire: the controller's bring-up belongs to the task that holds its window, before it serves |
| `kos_spi_cs_find` | `KOS_BUS_OP_CS_FIND`, with the name and its final zero behind the header, replying one byte, the number |
| `kos_spi_device_open` | `KOS_BUS_OP_CONFIG`, replying the achieved bit clock |
| `kos_spi_transfer` | `KOS_BUS_OP_XFER`, in a transaction on the hold endpoint |
| `kos_spi_begin` / `kos_spi_end` | `KOS_BUS_OP_BEGIN` / `KOS_BUS_OP_END`, the second on the hold endpoint |

The wire has exactly those ops and the class exactly those calls on a served bus, so neither side can
express something the other cannot. A client holds a `SIGNAL`-bearing cap on each endpoint. A transfer alone and a
begin make their call with their own deadline, a transfer and an end inside a transaction with that of the
transaction, and a device open and a search with `KOS_NEVER`.

**Code handed an open bus runs on either kind within the limits of a served one**, which the class header names:
`KOS_SPI_SERVED_LEN_MAX` bytes in a transfer (236) and a deadline at most `KOS_SPI_SERVED_DEADLINE_MAX_MS` out. Code for a
bus of its own needs neither.

`spishare` has four tasks read one flash on a served bus while one of them drives another bus itself, and
`spihold` runs the cases of the table above on the `spi` program over an engine in software, on every emulated board.

## K64F DSPI0 -- the register map behind its engine

Everything below is instance-relative to `DSPI0_BASE = 0x4002_C000` (K64 Sub-Family RM Rev.4
Oct 2019, chapter 50), the whole window of `/raw/dspi0`. Reset values are the RM's
and they are load-bearing twice over: they are what the open must undo, and they are
what a read-back is compared against.

| Register | Offset | Reset | Fields the engine uses |
|---|---|---|---|
| `MCR` | `0x00` | `0000_4001h` | `MSTR` b31, `CONT_SCKE` b30, `DCONF` [29:28], `FRZ` b27, `MTFE` b26, `PCSSE` b25, `ROOE` b24, `PCSIS` [21:16], `DOZE` b15, `MDIS` b14, `DIS_TXF` b13, `DIS_RXF` b12, `CLR_TXF` b11, `CLR_RXF` b10, `SMPL_PT` [9:8], `HALT` b0 |
| `TCR` | `0x08` | `0000_0000h` | transfer counter |
| `CTAR0` | `0x0C` | `7800_0000h` | `DBR` b31, `FMSZ` [30:27], `CPOL` b26, `CPHA` b25, `LSBFE` b24, `PCSSCK` [23:22], `PASC` [21:20], `PDT` [19:18], `PBR` [17:16], `CSSCK` [15:12], `ASC` [11:8], `DT` [7:4], `BR` [3:0] |
| `SR` | `0x2C` | `0200_0000h` | `TCF` b31 (w1c), `TXRXS` b30 (**read-only**), `EOQF` b28 (w1c), `TFUF` b27 (w1c), `TFFF` b25 (w1c, resets **1**), `RFOF` b19 (w1c), `RFDF` b17 (w1c), `TXCTR` [15:12], `RXCTR` [7:4] |
| `RSER` | `0x30` | `0000_0000h` | `TCF_RE` b31, `EOQF_RE` b28, `TFUF_RE` b27, `TFFF_RE` b25, `TFFF_DIRS` b24, `RFOF_RE` b19, `RFDF_RE` b17, `RFDF_DIRS` b16 |
| `PUSHR` | `0x34` | `0000_0000h` | `CONT` b31, `CTAS` [30:28], `EOQ` b27, `CTCNT` b26, `PCS` [21:16], `TXDATA` [15:0] |
| `POPR` | `0x38` | `0000_0000h` | `RXDATA` [31:0], **read-only** (the frame is right-justified per `CTAR.FMSZ`; an 8-bit service masks `0xFF`) |
| `TXFR0..3` | `0x3C..0x48` | `0000_0000h` | TX FIFO shadow, read-only (debug visibility) |
| `RXFR0..3` | `0x7C..0x88` | `0000_0000h` | RX FIFO shadow, read-only (debug visibility) |

**`MCR` resets to `MDIS = 1, HALT = 1`**: the module boots DISABLED and HALTED. The open clears
`MDIS`, stops the module if a driver that died left it running, and clears both FIFOs (`CLR_TXF | CLR_RXF`).
`HALT` is released by a transfer alone. `PCSIS` bit 16 set
makes `PCS0` inactive-HIGH, which is what a CS-idle-high target wants. Both FIFOs are 4 entries
deep on SPI0, so `SR.TXCTR`/`SR.RXCTR` are how the engine paces a multi-word transfer.

**`HALT` stops the module at the end of the frame in its shifter**, whose byte still goes to the RX FIFO, and `SR.TXRXS`
reads 0 once it has stopped (RM Rev. 4, 50.4.1). While it runs, no other bit of `MCR` but `MDIS` may change (50.3.1). So
the engine sets `HALT`, waits for `TXRXS`, and only then clears the FIFOs, writes `CTAR0` or releases a chip select.

**`SR` flags are w1c and must be cleared BEFORE a line is re-armed.** An uncleared level
re-asserts on unmask and STORMS the line -- the same hazard the PIT `TIF` case teaches. `TXRXS` is
the exception: it is read-only status (RUNNING vs STOPPED), and setting `EOQF` auto-CLEARS it,
because end-of-queue stops the module. An `EOQ`-paced design therefore clears `EOQF` and lets the
next `PUSHR` restart the queue, which is exactly a request/response exchange. `EOQF` over `TCF` is
the reason: `TCF` fires per frame (N interrupts for an N-frame command) while `EOQ` marked on the
last frame fires ONCE per logical transfer, so the wake model does not change when a FIFO-burst
optimisation lands.

**Enable and reach**, all outside the granted window and therefore the kernel's:

| What | Register | Value |
|---|---|---|
| clock gate | `SIM_SCGC6` @ `0x4004_803C` | `SPI0` = bit **12** (RM 12.2.13) |
| bus supervisor-protect | `AIPS0_PACRF` @ `0x4000_0044` | slot 44, field 4 = bits `[15:12]`, `SP4` = bit **14**; the register resets to `0x4444_4444`, i.e. supervisor-only (RM 20.2.3) |
| NVIC | -- | IRQ **26**, vector **42**, `0x0000_00A8`; ONE vector for every DSPI0 source, so the enabled `RSER` bit alone decides what wakes it |
| pins (ALT2 of PORTD) | `PORTD_PCR0..3` | `PTD0 = SPI0_PCS0`, `PTD1 = SPI0_SCK`, `PTD2 = SPI0_SOUT`, `PTD3 = SPI0_SIN` |

The `PACR` register and `SP` bit are DERIVED from the block base rather than tabled
(`slot_of`/`pacr_of`/`pacr_sp_bit`, `arch/arm/chip/mk64f/regs/aips.h`, `static_assert`-pinned);
the derivation itself is in `architecture.md` under *Memory domains*. `SIM_SCGC6` and `PORTD_PCRn`
stay privileged permanently and are the escalation surfaces: the first could ungate any
peripheral, the second could re-mux SPI onto or off arbitrary pins.

The chip file's window is **`0x40`** bytes: it covers `MCR..SR` and the `PUSHR`/`POPR` pair the transfer path uses.
The chip select is a **GPIO** the board file wires (`PTC4` on `frdmk64f`), not hardware `PCS0`: a `CONT` window of
the DSPI clocks a trailing dummy byte on release, which corrupts the writes to a LAN9252's mailbox. The transfer
path polls `SR.RXCTR` and does not use IRQ 26; the row above is the silicon fact.

**The two halves of the clock.** The engine takes the fastest rate its divider reaches at or under the one asked,
half the bus clock at most. Both halves last the same at every rate but those only the double baud rate bit
reaches with an odd prescaler (Table 50-2, *SPI SCK Duty Cycle*). Off the 60 MHz bus clock:

| rate | the two halves | the short one |
|---|---|---|
| 30 MHz | 50 and 50 percent | 17 ns |
| 20 MHz | 33 and 67 | 17 ns |
| 12 MHz | 40 and 60 | 33 ns |
| 8.57 MHz | 43 and 57 | 50 ns |

6.67, 4 and 2.86 MHz are split as 20, 12 and 8.57 MHz are. The table swaps the halves between `CPHA` 0 and 1, names
no `CPOL` and does not say which half is which, so take either as the short one in all four modes. A device whose
data sheet asks for a longer half is opened at a lower rate: at 20 MHz it must accept the short half of a 30 MHz
clock.

## The XMC4800's USIC engine

**The data path is the channel's internal loop-back** (DX0 = its own transmitter, RM 18.2.3.5): what a transfer
sends comes back, and no pin moves, `SELO0` included. A board that wires the channel to a device needs a change of
the engine.

**A frame ends where the software says**, not at a count of bits (`SCTR.FLE` = 63): `TCSR.SOF` marks its first word
and `TCSR.EOF` its last. `PCR.FEM` holds the select line in between, however late the next word is. On the board, a
frame of four words gives two edges of `MSLS` with `FEM` set, and eight with it clear, one pulse for each word.

**It is paced by the receive interrupt of each word.** The six interrupt lines of a USIC module serve its two
channels, and the engine routes its events to the first one the task holds.

## The PL022 engine

One engine (`system/driver/pl022spi/`) runs the Arm PL022 of the RP2040, the RP2350 and QEMU's MPS2
machines. The registers are in the RP2040 datasheet, 4.4.4.

**It is paced by the receive interrupt.** The block raises it at four frames in its receive FIFO, half of
the eight it holds. The engine keeps at most eight frames in flight, so the receive FIFO always has room
for them. It leaves the last four in the FIFO until all of them are there, so one more interrupt says that
the transfer is over.

**A transfer of one to three bytes sleeps instead.** It never fills half the FIFO, so it raises no receive
interrupt. The block has a receive timeout for this case, which comes only some time after the last byte,
and which the PL022 of QEMU 11.1 never raises. The engine sleeps for as long as the frames take, then
reads them.

**The chip select rises after the last clock edge.** The last byte is received before the clock goes back
to its idle level. The engine waits for the block's busy flag to clear, and no interrupt reports that
either, so it reads the flag between two short sleeps.

**QEMU's flash.** `-device m25p16` puts a serial flash on the PL022 at `0x40027000`, `/dev/spi0` on `qemu`,
`qemu-m3` and `qemu-m7`. It is selected for good, so only the number of bytes ends a command: six for the
identity, `0x9F`, and none for a read, `0x03`, which goes on to the next address for ever.
`tests/integration/check_spiflash.sh` reads one with the content the test wrote. QEMU attaches a device to
the first of the five controllers it finds, whatever `bus=` says, so the four others can have none.
`/dev/spi1` is one of those, at `0x40025000`.

## The DW_apb_ssi engine

One engine (`system/driver/dw_ssi/`) runs the Synopsys DW_apb_ssi, which the CV1800B has four of. Another chip
with the block brings a `regs/dw_ssi.h` and the block's clock, as the engine's header comment states. How the
block behaves is in the RP2040 datasheet, 4.10, whose flash controller is the same one.

**Every transfer sleeps on the receive interrupt**, one of a single byte too. The interrupt comes at four
frames in the receive FIFO, half of the eight the datasheet gives it, or at the whole of a shorter transfer: the
level is a register. As with the PL022, at most eight frames are in flight and the last ones are read together.

**The block is enabled for as long as a chip select is asserted, and no longer.** Its clock and frame registers
take a write only while it is disabled, so `select` writes the device's setting first. It then stays enabled
between two transfers of a transaction, so nothing disturbs its clock output there. `release` raises the chip
select, then disables it. A disable stops the clock at once and empties both FIFOs, which is also how the engine
ends a transfer that no longer moves. The clock output rests at the idle level of the last device either way.

**A chip select's port is found through the task's grant of it**, the chip translating addresses. Any thread
of the task may open the bus.

## Neutrality

Nothing in the wire names a FIFO depth, a CTAR, a PCS count, a shift unit or the kind of a chip select: those
are engine-internal or the board file's. What still differs between controllers is what they REFUSE: the
XMC service takes no rate and no mode, and the PL022 and the DW_apb_ssi no bit order.

## Cross-references

- The call/reply transport + its error codes: `ipc-call-reply.md`.
- The GPIO-CS direct-MMIO reasoning: `../book/the-fast-path-is-the-capability-gpio-direct-mmio.md`.
