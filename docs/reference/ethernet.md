<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The Ethernet class

`<kickos/driver/eth.h>` moves whole Ethernet frames, copied or lent, and says how the link is. It knows nothing of IP:
an IP stack or an EtherCAT master is an ordinary program above it. The header is the exact contract of each call. This
page says how the parts fit, what each chip has, and what the owner of a port is trusted with.

## What a program writes

The board file names the port and its PHY:

```yaml
devices:
  /dev/eth0: { device: /raw/enet1, phy: { address: 1, mode: rgmii } }
```

`address` is the PHY's on the MDIO bus, 0 to 31. `mode` is how the board wires it: `mii`, `rmii` or `rgmii`. `pins` lists
the pads, as for any device. Two more fields are for the boards that need them. `part: dp83825` names a PHY that the standard
registers are not enough for, here a DP83825I that the chip gives 50 MHz. `reset: GPIO_B0_14` is the pin that resets the PHY,
low. The kernel drives that pin, and no task may take it. The composer refuses it on a chip whose kernel drives none.

The composition gives the port to one task, with its memory:

```yaml
dma: { /raw/enet1: 28672 }

tasks:
  - name: master
    program: master
    devices: [/raw/enet1]
    accepts: [bus_master]
    watches: [/dev/eth0] # one bit for every interrupt of the port
```

And the program opens it, waits for the link, and moves frames:

```c
struct kos_eth port;
struct kos_eth_link_state link = {0};
struct kos_eth_config cfg = {0};
cfg.rx_count = 8;
cfg.tx_count = 8;
int32_t rc = kos_eth_open(&port, "/dev/eth0", &cfg);
while (rc == 0 && link.up == 0)
{
    kos_sleep_for(kos_ms(100));
    rc = kos_eth_link(&port, &link);
}
while (rc >= 0)
{
    rc = kos_eth_receive(&port, frame, sizeof(frame)); /* the length of the frame */
    if (rc == -KOS_EAGAIN)
    {
        rc = kos_event_wait(port.event, KOS_NEVER, NULL);
        continue;
    }
    /* ... */
}
```

An image links the class with `kickos_link_class_backends(<app> eth)`. There is no driver task and no service: the
engine runs in the thread that calls it.

- `kos_eth_name(i)` lists the ports whose device the task holds, for a program that takes the name from its user.
- A frame has no FCS, either way: the controller adds it and checks it. A received one keeps its padding.
- `kos_eth_send` and `kos_eth_receive` copy. They never wait: a full ring and an empty one answer `-KOS_EAGAIN`.
- `cfg.mac` all zero takes the address the controller holds, which a boot loader or the last driver left there. A
  K64F holds none after a reset. An RT1062 holds the one in its fuses, which the boot gives the controller: on a Teensy 4.1,
  the address PJRC gave the board. An XMC4800 holds none at any open, because a close and a death reset its controller. A CV1800B
  keeps it through both. With none held the open answers `-KOS_EINVAL`: the program gives one.
- A buffer of the program that is not on a word boundary is copied by bytes, which on the K64F and the XMC4800 takes three
  times as long. On the CV1800B every copy is by bytes, as its C library is built for size: the longest frame takes 294 us to
  receive, more than the 123 us it is on the wire. Lent frames, and a program's own loop by words, do not pay that.
- The port hears its own address, every broadcast and every group. `promiscuous` hears the rest. There is no filter on
  the EtherType: no controller here has one.

## Lent frames

The four calls under `send` and `receive` are open too:

```c
void const* frame;
void* room;
int32_t len = kos_eth_rx_take(&port, &frame); /* the oldest received frame, in the ring's memory */
int32_t size = kos_eth_tx_take(&port, &room); /* an empty room */
/* ... */
kos_eth_tx_give(&port, room, len); /* sent, and no longer the program's */
kos_eth_rx_give(&port, frame);
```

A buffer is either the program's or the port's, and each call moves one. This is the rule of Linux's AF_XDP. Both ways use
the same rings, so a program may mix them.

- **Buffers come back in any order**, and frames leave in the order they are given. One frame kept for a long time makes
  the ring one slot shorter, and stops nothing else.
- **Lent is not always faster.** The memory is uncached where the chip has a data cache. A program that reads a whole
  frame several times pays for each read, and one copy may cost less.
- A give is checked as `free()` checks its pointer: a pointer that is no buffer of the ring is refused, a second give of
  the same one is not seen.

## Waiting

The class has no wait of its own. The open takes the event the lines of the port raise, which the task's `watches` give them, and keeps
it in `port.event`: one bit of the task's notification for a received frame and, after a refused send, room in the
transmit ring. A second port is a second bit of the same wait. The bit does not say what happened, so a
program looks at both directions it uses, and one thread waits for a port. A program that attached the line itself
gives its own event, `cfg.event`. A port the task does not watch is refused, `-KOS_EACCES`.

**No wake is lost.** The interrupt line is a level, up for as long as an event stands in the controller. A call that
answers `-KOS_EAGAIN` clears the event first and looks at the ring again after it. So:

| the frame comes | what tells the program |
| --- | --- |
| before the clear | the second look finds it, and the call returns it |
| after the clear, before the wait | the event stands and the line is up. `kos_notify_wait` hands the line back on entry, so it raises the bit at once |
| during the wait | the same line |

An event of the other direction that the call finds there is taken off the line, and the call raises the bit itself.

- **What hands the line back is the wait.** A program that works for long before it waits may do it earlier with
  `kos_irq_ack`.
- **What lowers the line is a call that answers `-KOS_EAGAIN`.** A program that waits again with frames not taken is woken
  at once, for ever. One that only sends is woken by received frames too, until the ring is full of them.
- A sent frame interrupts only while a send was refused for want of room.

## The link

**The port learns of its link from `kos_eth_link`**, and from nothing else: no thread asks the PHY behind the program's
back. The open has the PHY negotiate and returns. That takes seconds, and until a `kos_eth_link` finds the link up the port
moves nothing and a send answers `-KOS_ENETDOWN`. The program then asks as often as it wants to notice a change. The
call sleeps through up to eight MDIO accesses of about 26 us.

Where the speed or the duplex changed, the controller has to stop and start: frames received and not taken may be lost, as
may those not yet sent. The ENET loses them, the DesignWare MAC of the XMC4800 and
the CV1800B keeps both. What is lent stays lent.

**A link that is already up stays up.** The open leaves the PHY alone where its link is up on the same offer, and the first
`kos_eth_link` finds it. So a program that crashed and was restarted has its port back at once: on the frdmk64f it echoes
again within 22 ms, and on the xmc4800-relax too, where a negotiation makes it 1.8 s. On the
milkv-duo a looped frame is back 14 ms after the crash, and 15 ms with rings of 200 frames; on the teensy41, 5 ms. The frames under way at the crash are lost.

The PHY is driven by its standard registers alone, those of IEEE 802.3 clause 22, and always negotiates. There are two exceptions.
The power of the PHY inside the CV1800B takes a page select and a register of its own. The DP83825I of the Teensy 4.1 has to
be told that its clock is 50 MHz, and its loopback takes a second bit.

**On the RT1062 the chip gives the PHY its clock.** The boot starts the Ethernet PLL, where the composition gives `/raw/enet` its
`dma:`, holds the PHY in reset and gives it the clock. That takes half a millisecond at most. The first open lets the PHY go, and
waits the 2 ms it needs before its first MDIO access. A later open finds the pin high and does not touch it, so
a link that is up stays up. A program that holds `/raw/gpio2` can reset the PHY, as the pin is on that port.

**On the XMC4800 the controller needs the PHY's clock to come out of its reset.** A PHY gives none while it is powered down,
or in its own reset after a power on. The open then starts the PHY first, which needs no clock, and waits for it, up to one
second.

**On the CV1800B too, and there the PHY is inside the chip.** After its reset it is shut down, and its standard registers do not
start it. So the kernel takes it out of its reset as it turns the port on, and the open powers the part of it that makes the
clock, over MDIO. No boot loader has to start it: the port also opens with the PHY held in its reset and the clock of the
controller off (measured). A PHY that already runs is not reset. The open answers `-KOS_ENXIO` where the PHY does not answer,
and `-KOS_EIO` where it does and gives no clock. The datasheet has no
register of this PHY. What KickOS writes comes from the vendor's published driver, and was checked on the board.

## Interrupt coalescing

Off by default: each frame interrupts. `struct kos_eth_coalesce` gives each direction two limits, a number of frames and
a time after the first, and the interrupt comes at whichever is reached first. `kos_eth_coalesce_set` changes them on a
running port.

**The limits mean "no later than".** A value the hardware cannot hit goes to the earlier side, and what was really set is
written back. A time under one step of the timer turns that direction off. A limit the controller does not have at all is
refused, `-KOS_ENOTSUP`, and nothing changes.

**The K64F's ENET has no register for it.** A frame interrupts there where its descriptor says so, and that is written
before the frame comes. So:

- *A time is refused.* A count of received frames then has nothing beside it: the last frames of a burst wait for the next
  ones.
- *Received frames are counted*, from 2 to the depth of the ring. One slot in every `rx_frames` interrupts, and so does the
  last one with a buffer, or a ring that fills ahead of the count would never interrupt. A count that divides the depth of
  the ring gives the fewest interrupts. While a program takes frames and gives them back, the ring is one slot shorter.
  A frame given back after a call found nothing interrupts by itself: a program that keeps frames until the ring is empty,
  then gives them all back, gains nothing from the count.
- *Sent frames are not*, and `tx_frames` reads back 0. A sent frame is in its slot at once, and any may turn out to be the
  last one, ahead of a program that holds the other rooms and waits for this one. A sent frame interrupts only
  while a send was refused, so the cost is at most one wake for each frame of a ring kept full.
- *A smaller count restarts the controller*, whose armed slots still count by the old one.

The ENET of the i.MX 8M Plus and of the RT1062 has a register for each direction, with a count and a time in it.

**The DesignWare MAC of the XMC4800 and the CV1800B counts in its descriptors too, and has a timer for received frames.** So:

- *A count of received frames alone* works as on the K64F.
- *A time* interrupts that long after the first frame that did not, whatever comes behind it. It is one of 255 steps, of
  3.56 us on the XMC4800 and of 0.85 us on the CV1800B, so 907 us and 218 us at most. With a time beside
  the count, the last frames of a burst never wait longer than it.
- *Sent frames are counted*, from 2 to the depth of the ring. What ends a count that is not reached is the ring that runs
  empty: the controller tells of that too. While sent frames are counted it reads a frame from memory only once the one
  before has left, so a wire kept full carries less: of the longest frames 10 percent on the XMC4800 and 3 percent on the
  CV1800B, of the shortest 15 and 4 percent (measured).
- *A time for sent frames is refused.* The controller has no timer for them.
- *A change stops each direction behind the frames under way, and starts it again.* Nothing received, queued or lent is lost.
  A frame that comes in while the receiver is stopped waits in the controller's memory: 2048 bytes on the XMC4800, and more on the
  CV1800B, whose `HW_FEATURE` says no figure. That takes some tens of microseconds, but a caller that other threads keep
  off the core just then keeps it stopped for longer: once that memory is full, the frames that come are lost.

## What each chip has

| | i.MX 8M Plus, ENET1 | i.MX RT1062, ENET | K64F | XMC4800 | CV1800B |
| --- | --- | --- | --- | --- | --- |
| engine | `system/driver/enet` | the same | the same | `system/driver/dw_mac`, a Synopsys DesignWare MAC | the same |
| speeds | 10, 100, and 1000 Mbit/s over RGMII | 10 and 100 Mbit/s | 10 and 100 Mbit/s | 10 and 100 Mbit/s | 100 Mbit/s, looped back |
| longest frame | 1518 bytes, one VLAN tag included | the same | the same | the same | the same |
| memory | 1568 bytes for each frame of depth, and 64 | the same | 1568 bytes for each frame of depth | 1552 bytes for each frame of depth | the same |
| shortest rings | 1 | 1 | 1 | received: 2, and 1 becomes 2; sent: 1 | the same |
| coalescing, frames | 1 to 255, no more than the ring is deep | the same | received: 2 to the depth of the ring; sent: none | 2 to the depth of the ring | the same |
| coalescing, time | steps of 64 clocks, 0.24 us at 266 MHz; 15.7 ms at most | the same steps, 0.48 us at 132 MHz; 31.8 ms at most | none | received: steps of 3.56 us, 907 us at most; sent: none | received: steps of 0.85 us, 218 us at most; sent: none |
| one limit alone | the hardware needs both: the other is set to its largest, and reads back so | the same | a count is always alone | either | either |
| loopback in the MAC | with an MII or RGMII PHY | none over RMII, which has no MII clock | the same | over RMII too | over RMII too |
| confinement of its DMA | none is programmed | none | its own block, by the kernel | the chip's data memory, by the bus | none |
| lines | `mac` | `mac` | `tx`, `rx` and `err`, all three | `sr0` | `sbd` |
| run on | QEMU | the teensy41, with no cable | the frdmk64f | the xmc4800-relax | the milkv-duo, with no cable |
| manual | IMX8MPRM Rev. 3, 11.6 | IMXRT1060RM Rev. 3, 41 | K64P144M120SF5RM Rev. 5, 45 | XMC4700/XMC4800 Reference Manual V1.3, 15 | CV1800B/CV1801B preliminary datasheet, 5.1, and the XMC4800's |

The XMC4800's controller needs a system clock of 100 MHz or more, which is the highest of the three a program may choose:
at another the open answers `-KOS_ENOTSUP`, and a change on an open port is the program's own doing.

A new chip with an ENET joins with `arch/<family>/chip/<chip>/regs/enet.h`, one with a DesignWare MAC with a
`regs/dw_mac.h`. Each needs a `classes: { eth: [] }` on the device in its chip file, and a `kos_periph_enable` and a
`kos_periph_clock_hz` that know the block. A PHY that needs registers of its own is a `part` of the board file and a header
beside `eth_phy_dp83825.h`, which every engine takes through `eth_port.h`. A chip with another controller writes an engine to
`system/driver/front/eth_engine.h`. The PHY's code, the open, the rings (`eth_port.h`) and the two calls that copy are
shared.

## What the owner is trusted with

**The controller writes memory by itself, at addresses the program gives it.** No MMU and no MPU sees them (`dma.md`).
Where nothing on the chip confines it, the owner of the port can reach all of memory, and the composition says so with
`accepts: [bus_master]`.

**On the K64F the kernel confines it.** The chip's protection unit, the SYSMPU, checks the ENET's accesses too, and gives it
nothing at reset. The boot gives it the block of `dma:`, read and write, before any task runs and until the next reset. A
wrong address in memory is refused. The peripherals and the GPIO ports are not the SYSMPU's to guard, and the chip gives them
to the core and the DMA engine alone (K64 4.2, note 1; measured). So a wrong address reaches nothing: the access is refused, the controller stops, and the next call answers `-KOS_EIO` until the
port is opened again. The composition still says `accepts: [bus_master]`, as for every device the chip file marks so.

**On the XMC4800 the bus gives it the data memory alone, and all of it.** The chip's bus connects the Ethernet controller to
the two data memories and to nothing else (Table 3-1 of its manual). A wrong address there reaches every task's memory and
the kernel's. Elsewhere a frame sent stops the controller, and the next call answers `-KOS_EIO` until the port is opened
again. A frame received is lost without a word, and leaves the interrupt line up until the port is closed or its task dies:
only the reset the kernel then gives the controller lowers it (both measured).

A port has one owner. A service that shares one between programs would be one more program over this class; there is none
yet.

The memory belongs to the device and outlives the driver, so a driver that dies with frames under way harms nobody:
the controller goes on until it meets a slot with no empty buffer, inside its own block. The next open stops it before
it asks for that block. On the XMC4800 the kernel puts the controller in reset as its task dies. On
the CV1800B it does not: a reset with a transfer under way hangs that chip (datasheet, 3.1.2.5). For the same reason a close
and an open stop the DMA before they reset the controller.

## The limits today

- **The RT1062's port has run looped back alone**, on the teensy41, whose connector is not fitted. `TODO.md` lists what a cable
  has to show.
- **Of the i.MX 8M Plus nothing has run on silicon.** `imx8mp-evk` is an emulated board. What QEMU 11.1.4 was seen to leave out of its
  ENET: the coalescing, the address filter, both loopbacks, the padding of a short frame, and every line but the one of
  source 118. `TODO.md` lists what is owed.
- A change of the link raises no bit. It would take the PHY's interrupt pin, which the teensy41 alone wires to its chip.
- No hardware timestamp, no multicast filter, no pause frames, no frame past 1518 bytes.

## What shows it

`tests/unit/drvbringup/eth_port_cases.h` holds every engine to the class, over a model of its block: the rings through their
wraps, damaged frames, every refusal of the open, and an event planted at each point of a call that finds nothing.
`eth_enet.cc` and `eth_dw_mac.cc` add what is one engine's own.

`ethecho` echoes frames on `imx8mp-evk` under QEMU, by the lent calls and by the two that copy. The far end of QEMU's
network checks the content, the order and every length from 60 to 1518 bytes, then bursts, and a receive ring held full. QEMU sends at once, so a full transmit ring is
shown by the unit tests alone. The
emulator of the CI machines has no such board, so there only the unit tests run.

On the frdmk64f and the xmc4800-relax the same program answers a PC over a cable, whose far end is the same script with `cable` behind its
arguments. A cable holds nothing back, so that end has never more frames under way than the ring takes. Then it overruns
the ring on purpose: part of a run of short frames is lost, what comes back is whole and in order, and the port goes on.

`ethrestart` runs that program as a task the init restarts. The far end crashes it ten times with frames under way, on the
three boards, and each life must echo again, whole and in order. Over a cable it must do so without a new negotiation.

`k64eth` needs no cable: the PHY returns what it is sent. It moves every length, fills the transmit ring, counts frames, gives
a frame and a buffer at each point of the end of the one before, and aims the ENET's DMA out of its block. `xmceth` does the
same on the xmc4800-relax, and measures each time it asks for. `duoeth` does it on the milkv-duo, which has no
connector, through the MAC and through the PHY, but aims its DMA nowhere else: what an address outside memory does to that chip's bus is not documented. All
three print timings. `duoethrestart` crashes its driver there with 25 ms of frames to send,
so that each of ten restarts opens the port while the controller still sends.

`teensyeth` is both in one image, as each flash of a Teensy may take a hand on its button. Its driver goes through the arms of the
loopback, both limits of the coalescing included, and prints the registers of the PHY and what it finds on a cable. Then it
dies ten times with 9 ms of frames to send, and each next life has a frame back 5 ms after the death. Its first open gives no
address, and finds the board's.
