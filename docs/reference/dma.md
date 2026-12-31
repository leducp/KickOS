<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# DMA memory

Some devices read and write memory by themselves: a DMA engine, an Ethernet or a USB controller. The chip file marks
them `bus_master`. No MMU and no MPU sees what they write, but the K64F's (below). If a driver dies with a transfer under way, the device
goes on writing. The kernel stops only a few, those whose one gate is their own reset (`arch_periph_disable`, `porting.md`),
and a driver does not count on it.

So the memory such a device uses belongs to the **device**, not to the driver. It is set aside at boot, for the life of
the system. When the driver dies nobody is given it, and the next task that holds the device finds it at the same place.

## Using it

The composition says how much a device has, at its top level:

```yaml
dma: { /raw/enet1: 32768 }
```

The device is one a task holds in its `devices`, or one of `dynamic_devices`. The driver stops the device, then asks:

```c
struct kos_dma_block block;
int rc = kos_dma_get(0, sizeof(struct rings), &block); /* 0: the place of the device's window */
struct rings* mine = block.at;                          /* what the driver reads and writes */
regs[RING_BASE] = (uint32_t)block.device;               /* what the device is told */
```

- **The driver stops the device first.** The call clears the block, and a device still running writes over the zeroes.
- **One block per device.** The driver divides it as it likes: descriptors, then buffers.
- **`size` is what the driver needs.** The answer holds the size of the whole block, which may be larger. A driver that
  asks for more than there is gets `-KOS_EINVAL`, and the figure in the composition has to grow.
- **Holding the device's window is the only right it takes.** `KOS_AUTH_BUS_MASTER` is asked of the task that gives the
  window.
- **The first call of a task clears the block, for every thread of it.** A later one, from any of them, answers the same
  block and clears nothing. One made while another thread's call still clears it answers `-KOS_EAGAIN`.

- **The task keeps the device from then on.** `kos_window_release` answers `-KOS_EBUSY` for the window of a device whose
  memory the task has: the block is the next holder's too, and the kernel may be writing in it for a thread that waits.

`<kickos/sys.h>` gives the refusals of `kos_dma_get` and their order.

## Where the memory comes from

| | a board with an MMU | a board without one |
| --- | --- | --- |
| taken from | the end of the frame pool, side by side, before anything else | the top of the arena, with the tasks' `ram_bytes` |
| size | whole pages | one region: a power of two, or whole granules (`arch_ram_region_size`) |
| alignment | 4096 | 4096, or the size rounded up to a power of two if that is smaller; never less than a region's |
| how a task reaches it | the kernel maps it, 32 pages at a time with interrupts open between | one region added to the calling task's set |
| memory type | uncached; where the chip has no data cache, as it is | uncached, or the same where the chip has no data cache |
| who else can hold it | no task while another still maps it: `-KOS_EBUSY` | nobody: the region goes with its task |

No budget pays for the block. On a board with an MMU the page tables of its mapping count in the task's PAGES budget.

The composition tool refuses a `dma` line that:

- names a device that is no `bus_master`, or that nothing in the composition may hold (`memory.dma-device`);
- asks for uncached memory where the chip has a data cache and no way to map past it (`memory.uncached`);
- is 0, or, on a board without an MMU, does not fit the arena (`supply.dma`, `supply.arena`).

On a board with an MMU the link refuses a total that the frame pool cannot hold beside the init's blocks and the
declared stacks. Where the pool is known only at boot, as on x86_64, the boot checks it, and stops.

The kernel finds a block by the exact base and size of the window. A task given a part of a device's window finds none.

## The limits today

- **A device can use only its own block.** There is no call to give it memory it does not own, such as a client's buffer.
- **Only the K64F's ENET is confined to its block.** On that chip the boot programs the SYSMPU for it, once, and a transfer
  aimed elsewhere is refused (`ethernet.md`). On every other chip, the address a driver writes to its device is the
  driver's own doing, and a wrong one reaches all of memory. On the XMC4800 the bus takes the Ethernet controller to the
  data memory alone, which holds every task's data and the kernel's. A chip with a unit for it joins with
  `arch_dma_confine` (`porting.md`).
- **The ESP32-C6 has none**: its bus gate refuses a bus master in silence, so no task may hold one (`architecture.md`).

## What shows it

`dmawit` runs on `qemu-arm64`, `qemu-riscv64` and `milkv-duo`. It kills a driver with a transfer under way. On QEMU the device
is a virtio disk, which writes its answer to memory five seconds later; on the Duo it is the chip's DMA controller, which
repeats a copy without end. Another task has taken every free frame by then, and finds none of them touched. Then the
driver's next life, and another task given the window, each get the same block, cleared.

`k64eth`, on the frdmk64f, aims the ENET out of its block, for a frame received and for one sent. Both are refused, and the
memory there is unchanged. `xmceth`, on the xmc4800-relax, does the same with a controller nothing holds, and shows what it
reaches.

No emulator models a data cache. On the Duo the driver changes what it has the device copy, and reads the change back:
through a cached mapping it does not arrive.
