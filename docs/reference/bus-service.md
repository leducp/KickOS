<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The SPI / I2C bus-service contract

The exact wire contract a client and an unprivileged bus driver exchange 1:1 over a
`kos_call` endpoint (`ipc-call-reply.md` is the transport). Code source of truth:
`user/include/kickos/sys/bus.h` (the wire ABI), `user/include/kickos/driver/spi.h` (the SPI CLASS this
protocol serialises), `system/driver/front/spi_open.cc` (the opens of a bus the task drives itself),
`user/src/spi_connect.cc` (the connect to a served bus, and its calls), `user/src/spi_calls.cc` (the calls on
either), `user/include/kickos/sys/spi_service.h`
(the transport), `system/driver/mk64f/k64dspi/k64dspi.cc`, `system/driver/xmc4800/xmcssc/xmcssc.cc` and
`system/driver/pl022spi/pl022spi.cc` (the three SPI services) and their engines `spi_dspi.cc`,
`spi_usic.cc` and `spi_pl022.cc`. If a page and the code disagree, the page is the bug.

## Layering

A bus transaction is one `kos_call`: the client frames a request in a stack buffer, calls,
and reads the reply back from the SAME buffer (call is in-place). The kernel copies the
bounded payload between the two domains; the driver runs the transaction under its own
MMIO grant and `kos_reply`s the result. There are TWO status channels, and they are
distinct:

- **`kos_call`'s return** -- the kernel-level outcome (delivery, `ECONNREFUSED`,
  `EPIPE`, `EMFILE`, ...),
  per `ipc-call-reply.md`. The class calls with `KOS_NEVER`, so it waits for as long
  as a receiver can still come, a restartable driver included, and is refused
  `-KOS_ECONNREFUSED` once none can. A driver that dies holding the request answers
  `-KOS_EPIPE`, and the client cannot tell whether the transfer clocked.
- **`kos_bus_rsp.status`** -- the SERVICE-level outcome (the driver's own result), only
  meaningful once `kos_call` returned `>= 0`.

## Wire structs

Fixed-width, naturally aligned, no compiler pragmas; native endianness (the payload is
kernel-copied within one machine and never crosses a link). Sizes are locked by
`static_assert` in the header.

    struct kos_bus_req            // 12 bytes -- every request starts here
    {
        uint8_t  proto;           // enum kos_bus_proto: KOS_BUS_SPI=0 / KOS_BUS_I2C=1
        uint8_t  op;              // enum kos_bus_op:    KOS_BUS_OP_XFER=0 / KOS_BUS_OP_CONFIG=1
        uint8_t  device;          // device slot, < KOS_BUS_DEV_MAX (4) (CS index / I2C addr slot)
        uint8_t  nseg;            // 1 .. KOS_BUS_SEG_MAX (8)
        int32_t  region_cap;      // -1 = inline payload follows; else granted region (DEFERRED)
        uint32_t offset;          // byte offset into the region (region path); 0 inline
    };

    struct kos_bus_seg            // 4 bytes -- nseg of these follow the header
    {
        uint16_t len;             // bytes clocked in this segment
        uint8_t  flags;           // enum kos_bus_seg_flags (I2C phase controls)
        uint8_t  rsv;
    };

    struct kos_bus_rsp            // 4 bytes -- reply header; rx bytes follow
    {
        int16_t  status;          // 0, or a negative KOS_E*-taxonomy service error
        uint16_t len;             // rx bytes following
    };

    struct kos_bus_cfg            // 12 bytes -- op == KOS_BUS_OP_CONFIG payload
    {
        uint32_t hz;              // target clock; driver rounds DOWN, replies achieved hz
        uint16_t addr;            // I2C 7/10-bit address (width in mode); SPI 0
        uint8_t  mode;            // enum kos_bus_mode
        uint8_t  word_bits;       // SPI frame size (8 default)
        uint8_t  cs_policy;       // enum kos_bus_cs_policy
        uint8_t  cs_index;        // HW PCS/SELO line index, or the driver's GPIO pin slot
        uint8_t  rsv[2];
    };

Enums (`bus.h`): `KOS_BUS_SEG_MAX = 8`; `KOS_BUS_DEV_MAX = 4`;
`KOS_BUS_SEG_RD = 1<<0` / `KOS_BUS_SEG_STOP = 1<<1`;
`KOS_BUS_CS_NONE=0` / `CS_HW=1` / `CS_GPIO=2`; mode bits `CPOL=1<<0` / `CPHA=1<<1` /
`LSB_FIRST=1<<2` (SPI) and `ADDR_10BIT=1<<0` (I2C -- overlaps CPOL; distinct protos).
`proto` is a sanity tag: a driver rejects a mismatch with `status = -KOS_EINVAL`.

## Framing and the inline budget

A request is `kos_bus_req` (12 B) + `nseg * kos_bus_seg` (4 B each) + the inline payload
bytes, all in one message capped by `KOS_EP_MSG_MAX` (256). Worst-case framing is
12 + 8*4 = 44 B, leaving 212 B of inline data. The SPI service and the class both cap a
transfer at that 212 B (`KOS_SPI_XFER_MAX`) whatever its segment count, and refuse a longer one
with `-KOS_EINVAL`. This covers every first consumer (LAN9252 CSR ops are <= 7 B; sensor/EEPROM
traffic is tens of bytes).

The inline path is selected by **`region_cap == -1`**. The region path (a granted shared
buffer named by `region_cap` + `offset`, lifting the byte bound) is DEFERRED: the fields
exist in the struct so it lands later without an ABI break, and a driver returns
`status = -KOS_ENOSYS` for any `region_cap != -1` today.

A client must size `recv_cap` (its `kos_call` reply capacity) at least
`sizeof(kos_bus_rsp) + expected_rx`.

## The segment model

`nseg` segments follow the header, then the inline payload:

- **SPI** clocks full duplex, so every segment shifts `len` bytes in BOTH directions and
  CS spans the whole message (no per-segment SPI flag is defined). The inline request
  bytes are the tx bytes for every segment concatenated; the reply rx bytes are the
  full-duplex data for all segments concatenated (same total length).
- **I2C** treats each segment as one addressed phase: START + the `device` slot's
  configured address + direction (`KOS_BUS_SEG_RD` set = read, absent = write) + `len`
  bytes. `KOS_BUS_SEG_STOP` closes the transaction after that segment; its absence means a
  repeated START into the next segment. Only write segments carry inline request bytes;
  read segments carry none. The reply rx bytes are the read-segment data concatenated.

## SPI

Full-duplex `transfer(tx, rx, len)` is `nseg = 1`. The coherent command+payload shape a
length-sensitive target needs (e.g. LAN9252) is `nseg = 2` under ONE CS bracket: a write
phase then a read phase. `word_bits > 8` frames require each `seg.len` to be a whole-word
multiple (native word layout).

## I2C (wire contract only: no I2C bus service ships yet)

The canonical register access is a write-then-read: `nseg = 2`, segment 0
`{ len = reg-addr bytes, flags = 0 }` (write), segment 1
`{ len = n, flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP }` (read-then-STOP), with a repeated
START between them (STOP absent on segment 0). A NACK aborts the transaction and surfaces
as a negative `kos_bus_rsp.status` with `len` = bytes actually transferred before the NACK,
a lower bound that never over-counts. No CS concept exists on I2C. The one controller realised in tree is the RX72M's
dedicated RIICa block (`system/driver/rx72m/i2c/riic.cc`), a local engine behind the I2C class
front rather than a service. The many-modes blocks the SPI services use (XMC USIC IIC mode, RX SCI
simple-I2C) can carry it too, and there mode-select resolves inside the class, not the wire.

**An I2C service checks its client's rights as the contract below states** (*Device slots*):
`KOS_BUS_OP_CONFIG` needs `config`, and a transfer needs `write` if any segment writes and `read`
if any reads, so a client holding `read` alone cannot write a register. Its driver declares
`RIGHTS read write config`, and it checks them with `kickos::bus::request_rights`
(`<kickos/sys/bus_rights.h>`), whose I2C arm is that rule; no service calls it yet.

**`kos_bus_rsp.len` is read against the SIGN of `status`, and an error reply carries no
payload.** On the error path (`status < 0`) the reply carries NO rx bytes and `len` is the
bytes transferred before the failure; a reader must branch on the sign of `status` before
sizing any copy. The two readings of that field, "rx bytes following" and "bytes transferred
before the NACK", disagree outright on a write-only transaction, where three bytes can be
transferred with no rx byte to follow. The consequence is deliberate rather than overlooked:
an aborted transaction discards whatever an earlier read segment had already stored, because
the transaction and not the segment is the unit the client asked for, and the alternative
costs the 4-byte reply header a second count it has no room for.

**The count is PAYLOAD bytes.** A segment's address byte is not payload and is never
included, and neither is the byte the NACK refused: the count is the position OF the NACK,
so a NACK in the address phase lands on a segment boundary. A datasheet describing three acknowledged bytes before
the refusal (a device-select byte plus two address bytes) therefore corresponds to `len` = 2.
The same count is what a local engine hands back through the `xferred` out-parameter of
`kos_i2c_transfer`.

**A zero-length WRITE segment is legal; a zero-length READ segment is not.** The zero-length
write is the address-only presence probe: the address byte is clocked and its acknowledgement
is the whole result, which is the acknowledge-polling idiom a part needs to report the end of
an internal write cycle. A zero-length read has no meaning, there being no way to address a
device for reading and then clock nothing, and `kos_i2c_seg_check` refuses it. **The SPI side
points the other way**, so this section is the authority for I2C: `kos_spi_seg_check` refuses
a whole zero-length transfer (`len == 0`), and a service written from the SPI template will
refuse the probe unless it reads this.

> **An address NACK is `-KOS_ENXIO` and a data NACK is `-KOS_EIO`.** `kos_i2c_transfer` in
> `user/include/kickos/driver/i2c.h` lists every code. A bus service serialising this contract
> puts the same code in `kos_bus_rsp.status`.
>
> **An SPI controller that stops moving bytes is `-KOS_EIO`**: the client
> named no deadline, so `KOS_ETIMEDOUT` would name one it never set. The K64F DSPI engine ends a
> transfer once `KICKOS_POLL_SPIN_MAX` (1,000,000) polls plus one frame's bus clocks, its CTAR
> delays included, have moved no byte, with the module halted, both FIFOs flushed and the chip
> select released, and the next transfer starts the module again. The XMC USIC engine waits for
> each word's receive event at most one worst-case frame at the device's achieved rate plus
> 10 ms; past that it stops the channel, puts the chip select idle and answers `-KOS_EIO`. The PL022
> engine waits at most the time of eight frames plus 10 ms for the next bytes, counted from the last
> ones it received, then stops the block, releases the chip select and answers `-KOS_EIO`. A frame the
> block still holds goes out at the head of the next transfer, before any chip select falls.

**What a bus service does not carry.** One request is one transaction to one address. A device that needs
several transactions with nothing between them (a secure element's session), or one transaction to several
addresses (a PMBus group command), is driven through the class by the task that owns the controller. A
client of a device that remembers a register pointer or a command between transactions writes it again on
every access.

## Chip-select policy (SPI, driver-internal)

CS is chosen per DEVICE in `kos_bus_cfg.cs_policy` and `cs_index`, which the slot's owner sends in
its CONFIG; the client never drives CS itself. The service picks a mechanism it can realise on
its controller:

- **`CS_HW`** -- the controller's own chip-select line spanning the message. The XMC USIC
  service holds MSLS/SELO0 across the software-paced multi-word frame via `PCR.FEM = 1`
  (Frame End Mode) + `SCTR.FLE = 63` (software SOF/EOF govern the frame end), so the line
  does not drop between TBUF refills. A DSPI HW-PCS `CONT` window is the K64F equivalent,
  but its release clocks a trailing dummy byte -- HW CS on DSPI is for per-frame-CS-tolerant
  devices only.
- **`CS_GPIO`** -- a software GPIO the driver owns, asserted before the first clock and
  released after the last drain (the coherent-transaction answer). The K64F DSPI engine and the
  PL022 engine drive the chip select the device's `cs_index` names among those the board file wires to its
  bus, each a handle of the GPIO class (`gpio.md`), whose set and clear are one store. The service's task
  holds the window of each port a chip select is on, after its controller's: `devices: [/raw/dspi0, /raw/gpio/2]`.
  The build names the one that is missing. A thread holds four windows at most (`KICKOS_MAX_THREAD_WINDOWS`), one
  of them the controller's, so the chip selects of one bus are on three ports at most. Each of those ports is then
  closed to every other task.
  On the RP2040 and the RP2350 one window drives every pin: `devices: [/raw/spi0, /raw/sio_gpio]`.
- **`CS_NONE`** -- no chip-select managed.

The PL022 engine refuses `CS_HW` with `-KOS_ENOTSUP`. The block pulses its own chip select high between
two frames when `CPHA` is 0, and raises it whenever its transmit FIFO runs dry (RP2040 datasheet
4.4.3.10 and 4.4.3.11), so it cannot hold one transaction together.

## Device slots

`kos_bus_req.device` names one of `KOS_BUS_DEV_MAX` (4) slots on that bus -- the multi-drop
case, a flash on slot 0 and a sensor on slot 1. A service keeps ONE folded profile per slot
and re-applies the named slot's profile at the head of every transfer, because a controller
has a single live profile register set (DSPI `CTAR0`/`MCR`; USIC `SCTR`/`PCR`): a slot table
that were only written at CONFIG time would still let the last CONFIG win.

**A client reaches the slots its BADGE names, and no other.** Each client of a bus holds a copy of
the service endpoint carrying a badge (`kos_endpoint_badge`, `ipc-call-reply.md`, *The sender's
badge*), and its low bits are its slot mask: bit `d` grants slot `d`. The service reads the badge out
of the `kos_recv_info` of every request and checks `req.device` against it
(`kickos::spi::slot_granted`) before it acts on the request's op, so a client
naming a slot outside its mask is refused whatever it sends, and an unbadged client reaches no
slot at all. The device byte still selects the profile: the badge decides who may name it.

**A SLOT IS A PROFILE ITS OWNER NAMES AND CONFIGURES, NOT AN ISOLATED PHYSICAL DEVICE.** The owner
picks the chip select in its CONFIG, so two slot owners can select the same physical device;
isolating mutually untrusting owners needs the device grant `TODO.md` plans for M11, where the
slot's chip select comes from the board and composition rather than from the client.

The composition hands out the masks. A use of a path whose server is a bus names its slots,
`uses: [{ path: /dev/spi0, slots: [0], rights: [transfer, config] }]`; admission refuses a use of a
bus that names none, a
slot past the slots the driver declares (`kickos_add_driver(... SLOTS 4)`, `KICKOS_DRIVER_SLOTS`,
which the service asserts equal to `KOS_BUS_DEV_MAX`, at most `KOS_BADGE_SLOT_BITS`), and a slot
two clients name
(`ownership.slot`). The init mints each client's copy with `kos_endpoint_badge` from the endpoint
it keeps `HANDOUT` on, delegates it `SIGNAL` only, and closes its own copy once the spawn holds
it, so it keeps no client's badge. A client cannot pass its copy on, spawn-time delegation
refusing a source without `CAP_TRANSFER`, and a copy cannot mint another badge. Several devices
behind one client are several slots of its mask; several mutually untrusting clients on one bus
each hold slots of their own.

**A client does what its badge's RIGHTS allow.** Above the slot mask, the badge carries one bit
per right of `<kickos/sys/rights.h>` (`kos_endpoint_badge`, `ipc-call-reply.md`, *The sender's
badge*). A bus service checks them with `kickos::bus::request_rights` and `kos_badge_grants`
right after the slot: `KOS_BUS_OP_CONFIG` needs `config`; an SPI `KOS_BUS_OP_XFER` needs
`transfer`; an I2C one needs `write` for any segment that writes and `read` for any that reads.
The driver declares the rights it checks (`kickos_add_driver(... RIGHTS transfer config)`), a use
names the ones it holds, `uses: [{ path: /dev/spi0, slots: [0], rights: [transfer] }]`, and must
name them: admission refuses a use naming none (`driver.rights-missing`), an empty list, and a
right the driver does not declare (`driver.right`).

Refusals: `device >= KOS_BUS_DEV_MAX` is `status = -KOS_EINVAL`; a slot outside the caller's
badge, or a right the op needs that the badge does not carry, is `-KOS_EACCES`, on
`KOS_BUS_OP_CONFIG` and `KOS_BUS_OP_XFER` alike; and a
`KOS_BUS_OP_XFER` naming a granted slot that has had no `KOS_BUS_OP_CONFIG` yet is
`-KOS_EINVAL` -- there is no profile to apply, and a service must never clock a device on another
device's profile.

## The `KOS_BUS_OP_CONFIG` op

Stores the profile for `kos_bus_req.device`; the service re-applies it before every transfer
naming that slot. The driver folds `{hz, mode, word_bits}` into its controller registers
(DSPI CTAR, USIC BRG/FDR + SCTR, ...), re-derives dividers from `KOS_SYS_PERIPH_CLOCK_HZ`
(base-keyed, never a baked-in clock), rounds the bit clock DOWN, and replies the ACHIEVED hz
truthfully. Wire shape of the reply: a `kos_bus_rsp` header (`status = 0`, `len = 4`)
immediately followed by a 4-byte `uint32_t` achieved-hz value. Every SPI service emits exactly
this.

What is actually per-device depends on where the controller keeps each field, because the
driver thread is UNPRIVILEGED:

- **K64F DSPI0** -- rate, CPOL/CPHA, word size and bit order are ALL in `CTAR0`, inside the
  granted window once AIPS slot 44 is open, so all four are per-device. A device opened at
  `cfg.hz == 0` is refused `-KOS_EINVAL` before the clock is asked: `CTAR0` holds the last
  transferred slot's profile, so the live rate is another device's. The RX72M RIICa engine
  refuses `cfg.hz == 0` the same way, through `kos_i2c_device_cfg_check`.
- **XMC4800 USIC0-CH1** -- word size, bit order and the CS framing are in `SCTR`/`PCR` and
  are per-device. Rate (`FDR`, `BRG`) and CPOL/CPHA (`BRG.SCLKCFG`) are NOT: those registers
  are write-privileged-only at the bus and an unprivileged store to them is silently
  discarded (measured on silicon: archived `M4_unprivileged_root_record.md` section 9,
  `user/apps/xmc4800-relax/pvprobe`). `kos_spi_bus_open` fixes them, and every device on that
  bus shares one rate and mode 0, so the engine REFUSES (`-KOS_ENOTSUP`) any non-zero `cfg.hz`
  and any `CPOL`/`CPHA` bit rather than dropping them. `cfg.hz == 0` asks for the rate the
  channel is already programmed to, which it reads back out of FDR + BRG.

- **PL022** (RP2040, RP2350, QEMU MPS2) -- rate, CPOL/CPHA and word size are in `SSPCR0` and
  `SSPCPSR` and are per-device. The rate is the block's clock over an even number from 2 to 254, times
  1 to 256: off 125 MHz, from 62.5 MHz down to 1922 Hz. The engine takes the fastest one at or under
  the request, and refuses (`-KOS_ENOTSUP`) a request under the slowest. Frames are 4 to 8 bits: the
  part goes to 16, and the class buffer has one byte per frame. `LSB_FIRST` is `-KOS_ENOTSUP`: the part
  sends the most significant bit first only. `cfg.hz == 0` is refused `-KOS_EINVAL`, as on the K64F.

Re-applying costs 2 register writes on XMC and 3 on K64F per transfer -- orders of magnitude
under one SPI byte time -- so no dirty-tracking of the live slot is worth its state.

## Service-side discipline (invariant)

**The reply cap is consumed on EVERY loop path.** A malformed request (bad `proto` / `op`
/ `nseg`, segment lengths exceeding the message, a reply that would not fit the wire, a
`region_cap != -1`) gets an immediate `kos_reply` carrying `status = -KOS_EINVAL` (or
`-KOS_ENOSYS` for the region path), and a slot outside the caller's badge, or a right the op
needs that its badge lacks, one carrying `-KOS_EACCES`. A leaked reply cap parks the client forever (until the
driver dies). The service loop is: `kos_reply_recv` a request, reading the `kos_recv_info`
nested in its opts; if `reply_cap` is `KOS_CAP_NONE` it is a plain send (not this protocol) --
ignore;
otherwise run the class transaction under the MMIO grant and answer a `kos_bus_rsp` on the
next pass.

## The transport (`<kickos/sys/spi_service.h>`)

The service is a THIN TRANSPORT over the SPI class and there is no engine interface and no
template: `kickos::spi::serve_loop(bus)` blocks on the delegated WAIT recv cap
(`KOS_SPAWN_DELEGATED_CAP0`), drops plain sends (no reply cap), and hands every call to
`serve_one` with the badge its `kos_recv_info` carried, which parses the `kos_bus_req` / `seg` /
`cfg` framing, enforces the inline budget, refuses a slot the badge does not grant and an op
whose right it does not carry, routes
`req.device` to its slot, calls the class, and builds the `kos_bus_rsp` reply OVER the
request in the loop's one buffer, ALWAYS answering a length (the invariant above: an arm
answering zero would leak the reply capability). The LOOP completes the call, on the
`KOS_SYS_REPLY_RECV` that takes the next request, and returns when its receive fails
(`n < 0`) so the driver thread can exit and let root respawn. `-KOS_EFAULT`, a copy a client's
buffer refused, is the exception: the loop goes on to the next call. The loop serves
one call at a time, so a call waits behind every call queued ahead of it, each bounded only by
its own transfer. **The wire is
unchanged**: the same `kos_bus_rsp` and the same payload, composed in a different buffer. It owns the slot store (`kickos::spi::SlotTable`, a `serve_loop`
local, so per-slot state costs driver STACK and no `.bss`) and nothing else.

The slot store holds one `kos_spi_device` HANDLE per slot, and every transfer names its handle:
with one live profile register set, a transfer that did not name its device would silently clock
on the previous one's profile, which is exactly the bug the slots fix. The class it calls is the
image's own: the driver thread opened its bus by window, so each call goes to the engine, the one a
task that drives a bus itself runs too. `k64dspi`, `xmcssc` and `pl022spi` are the services in the tree.
A new bus driver writes an engine against `system/driver/front/spi_engine.h`, builds it with
`system/driver/front/spi_open.cc` and calls `serve_loop`.

## The bring-up (`<kickos/sys/driver_service.h>`)

A bus service's whole bring-up is `kickos::driver::bring_up<desc>(start)` over a
`constexpr Descriptor` authored in the driver's own TU, which is also the only TU that sees the
chip's register directory, run by the service task's entry thread, the descriptor's thread 0. The
descriptor is checked in the build, by that call: one that breaks a leg of `valid()`, or that is
not a constant, does not compile.
The task's create has already claimed its IRQ lines (the ones its composition binds) into that
thread and attached each to the ONE notification the init made for the start (line `i` on BIT
`i`), seated its MMIO window on it, and delegated the endpoint, the notification and its doorbell
copy at the places the entry thread's layout states. `bring_up` spawns every other thread into
the task with its cap list, `caps[i]` landing at child cap index `KOS_SPAWN_DELEGATED_CAP0 + i`,
then runs thread 0's body; a failing step traps the driver thread. A thread that routes its device's events onto one of the device's lines, as
`xmcssc` programs a USIC channel's INPR, takes `KOS_DRV_ARG_INSTANCE` and reads
`lines[0].index`, line 0's index among its device's lines, which the engine is handed as
`kos_spi_bus_config::irq_index`. A driver's badge space therefore starts at bit `line_count`, and leg L13 refuses
a doorbell badge below it: a badge inside the lines' range would read as a device interrupt. A bus takes
the `KOS_DRV_EP_RETAIN` posture: the init keeps SIGNAL, TRANSFER and HANDOUT on the endpoint, so
it can delegate a narrowed copy per client, and never receives; a failing step traps the driver
thread and never exits it. The per-class bring-up is
the engine's open, on the thread that holds the window: `kos_spi_bus_open_window` muxes the pins the
board file wires to its DSPI there, reading the generated `board_devices.h`. The task holds those
pins because it holds the DSPI they are wired to.

## The client side is the CLASS, not a wrapper (`<kickos/driver/spi.h>`)

There is no separate client API. A task calls the SPI class, and says which of two kinds each bus is:

- **an own bus**, `kos_spi_bus_open(&bus, name, &cfg)`: the task drives the board device `name` itself. The
  chip's engine runs the transfer in the calling thread, with no message. It answers `-KOS_ENOENT` for a name
  no SPI device of the board has, and `-KOS_EACCES` for one whose controller the task does not hold.
- **a served bus**, `kos_spi_bus_connect(&bus, path)`: another task drives it, and each call is a message of
  this protocol to that task's endpoint. The path is any path a task serves a bus under. It answers
  `-KOS_EACCES` for a path of the composition the task has no use of, one it serves itself included, and
  `-KOS_ENOENT` for a path nobody serves.

Neither tries the other. A program written for one kind, in a composition that gives it the other, gets the
error at its first call, and never a bus that works in a way it did not ask for: shared with other tasks,
with an IPC round trip in each call, or with an interrupt line nobody bound.

One program may hold both kinds at once, and the calls after the open or the connect are the same. A
function that is handed an open bus works on either:

```c
struct kos_spi_bus flash = {0};
struct kos_spi_bus sensors = {0};
kos_spi_bus_open(&flash, "/dev/spi0", &cfg);  // the composition gives the task /raw/spi4
kos_spi_bus_connect(&sensors, "/dev/spi1");   // the composition gives it a use of the path
```

The open or the connect stores in the handle a pointer to a constant table of functions, the engine's or the
proxy's, and each call goes through it. A handle whose pointer is null is closed, as a zero-initialised one
is: a call on it answers `-KOS_EINVAL`, and a close 0.

A program carries only the side it names. One that opens a bus names the class,
`kickos_link_class_backends(<app> spi)` in its `CMakeLists.txt`, before its `KickOS::kernel` line. It then links
the archive of the chip's packaged SPI driver, which has the opens and the engine. On a chip with no SPI
engine that line stops the configure and says so, and without it the link fails on the missing
`kos_spi_bus_open`. A program that only connects names nothing: the connect and the calls are in the user
library, on every chip.

Four applications come as two images of one source, one that connects to the service and one that drives the
controller, as a macro says: `k64dspi` and `k64dspi_own`, `xmcssc` and `xmcssc_own`, `spiflash` and `spiflash_own`,
`spiloop` and `spiloop_own`. `spiboth` uses a bus of each kind in one image, with transfers of one between
the transfers of the other. The emulator attaches a flash to one of its five PL022 only, so `spiboth` drives
the flash's bus itself and `spiboth_swap` is served it; the other bus reads zeros. `spisvc` is a client of
a bus that a program serves, on a chip with an SPI engine or with none.

On a served bus the calls and the messages are 1:1:

| class call | request |
|---|---|
| `kos_spi_bus_connect` / `kos_spi_bus_close` | nothing on the wire: the peripheral's lifecycle belongs to whoever holds its window grant, and the driver thread performs it before `serve_loop` |
| `kos_spi_device_open` | `KOS_BUS_OP_CONFIG`, replying the achieved bit clock |
| `kos_spi_transfer` | `KOS_BUS_OP_XFER` |

The wire has exactly those two ops and the class exactly those calls on a served bus, so neither side can
express something the other cannot. `kos_bus_req.device` is the slot, which is
`kos_spi_device_config.slot`; a transfer naming a slot no `CONFIG` opened is refused. A client
holds a `SIGNAL`-bearing cap on the service endpoint; any thread may call, root included. A call
takes a deadline (`ipc-call-reply.md`), but the SPI class calls name none, so the class calls
with `KOS_NEVER`: a transfer parks its caller until the service replies, dies holding the
request (`-KOS_EPIPE`) or can no longer come (`-KOS_ECONNREFUSED`).

`KOS_SPI_XFER_MAX` (212 B) is this protocol's inline budget stated in the class header, and a longer
transfer is refused on both kinds of bus. That is what keeps an API written
against the class serialisable: an SPI transaction cannot be resumed after its chip select has
been released, so there is no short-count answer to give.

## K64F DSPI0 -- the register map behind the reference service

Everything below is instance-relative to `DSPI0_BASE = 0x4002_C000` (K64 Sub-Family RM Rev.4
Oct 2019, chapter 50), which is the whole window `k64dspi` is granted. Reset values are the RM's
and they are load-bearing twice over: they are what the bring-up shim must undo, and they are
what a read-back is compared against.

| Register | Offset | Reset | Fields the service uses |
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

**`MCR` resets to `MDIS = 1, HALT = 1`**: the module boots DISABLED and HALTED. A shim must clear
`MDIS`, flush both FIFOs (`CLR_TXF | CLR_RXF`) and only then release `HALT`. `PCSIS` bit 16 set
makes `PCS0` inactive-HIGH, which is what a CS-idle-high target wants. Both FIFOs are 4 entries
deep on SPI0, so `SR.TXCTR`/`SR.RXCTR` are how the service paces a multi-word transfer.

**`SR` flags are w1c and must be cleared BEFORE a line is re-armed.** An uncleared level
re-asserts on unmask and STORMS the line -- the same hazard the PIT `TIF` case teaches. `TXRXS` is
the exception: it is read-only status (RUNNING vs STOPPED), and setting `EOQF` auto-CLEARS it,
because end-of-queue stops the module. An `EOQ`-paced design therefore clears `EOQF` and lets the
next `PUSHR` restart the queue, which is exactly a request/response exchange. `EOQF` over `TCF` is
the reason: `TCF` fires per frame (N interrupts for an N-frame command) while `EOQ` marked on the
last frame fires ONCE per logical transfer, so the wake model does not change when a FIFO-burst
optimisation lands.

**Enable and reach**, all outside the granted window and therefore the shim's or the seam's:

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

The shipped service deviates from the design brief in two places, and the CODE is the contract:
the granted window is **`0x40`**, not `0x100` (it still covers `MCR..SR` and the `PUSHR`/`POPR`
pair the transfer path uses, and it is pow2 and 32-aligned so the same grant encodes on
PMSA/PMP too), and CS is **`CS_GPIO`** on a chip select the board file wires (`PTC4` on
`frdmk64f`), not hardware `PCS0`, since a DSPI HW-PCS `CONT`
window clocks a trailing dummy byte on release, so it suits only per-frame-CS-tolerant devices
(see *Chip-select policy* above). The transfer path is polled on `SR.RXCTR` rather than blocking
on IRQ 26; the IRQ row above is the silicon fact, not a claim that this service arms it.

## The PL022 engine

One engine (`system/driver/pl022spi/`) runs the Arm PL022 of the RP2040, the RP2350 and QEMU's MPS2
machines. The registers are in the RP2040 datasheet, 4.4.4.

**It serves the controllers a board file wires.** The service answers `-KOS_ENOENT` and stops on one that
no `/dev/spi` entry is over, as `k64dspi` does.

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

## Neutrality

Nothing in the wire names a FIFO depth, a CTAR, a PCS count, or a shift unit: those are all
engine-internal. The abstraction leaks are `cs_index` and `cs_policy`, and both are REFUSED
rather than interpreted loosely. `k64dspi` bounds `cs_index` by the chip selects the board file
wires to its bus (one, `PTC4`, on `frdmk64f`) and `xmcssc` drives one fixed `SELO0`, accepting
`cs_index == 0` only; each answers `-KOS_ENOTSUP` past its bound. `pl022spi` bounds it as `k64dspi`
does. `cs_policy` is the real leak: the
engines accept DISJOINT subsets of it (`KOS_BUS_CS_HW` on the XMC, `KOS_BUS_CS_GPIO` on the
K64F and the PL022, each refusing the other with `-KOS_ENOTSUP`), so a consumer moving between them changes
that one field.

## Cross-references

- The call/reply transport + its error codes: `ipc-call-reply.md`.
- The per-instance bring-up config (base/window/prio/cs as DATA, distinct from the
  per-device `kos_bus_cfg`): `architecture.md` (the init's compositions) and `kos_driver_instance` in `user/include/kickos/sys/table.h`.
- The GPIO-CS direct-MMIO reasoning: `../book/the-fast-path-is-the-capability-gpio-direct-mmio.md`.
