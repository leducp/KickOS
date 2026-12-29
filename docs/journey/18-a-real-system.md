<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# 18. A real system: an SPI bus service and its client

Chapters 01 to 09 each followed one mechanism on its own: the boot, a syscall, a call and its
reply, an interrupt reaching a driver, a spawn with its capabilities, a fault. This chapter puts
them together around one real driver and one real user of it. The driver is `k64dspi`, the SPI
bus service of the NXP FRDM-K64F board: an unprivileged task that owns the chip's DSPI0
controller and clocks bytes on the SPI bus for whoever asks. The user is a small application,
also called `k64dspi`, that reads a test register of a LAN9252 EtherCAT chip on the bus.

By the end you will have followed the system from the file that describes it to the bytes on the
wire and back: the composition that names the two tasks and their grants, the table the build
makes of it, the init starting the driver and then the client, the driver bringing the
controller up, the client connecting to the bus through the SPI class, one request framed, carried by
`kos_call`, run by the driver and answered. Then you will read a second image of the same client source,
one that drives the controller itself, and see what changes. Last, you will read what happens when
either side fails.

The ideas are in three Book chapters:
[Synchronous call/reply](../book/synchronous-call-and-reply.md) (the service model: a class, and a
thread that speaks the wire), [The fast path is the
capability](../book/the-fast-path-is-the-capability-gpio-direct-mmio.md) (why the chip select is a
direct register store), and [Peripheral isolation and the hardware
ceiling](../book/peripheral-isolation-and-the-hardware-ceiling.md) (what the K64F can and cannot
isolate). The wire contract is [Reference: The SPI / I2C bus-service
contract](../reference/bus-service.md), and the transport is [Reference: Synchronous call/reply
IPC](../reference/ipc-call-reply.md).

## The system, and how to read it without a board

The pieces, all in the tree:

- **The composition** (`user/apps/frdmk64f/k64dspi/systems/proxy.yaml`): two tasks, the driver
  and the client.
- **The driver service** (`system/driver/mk64f/k64dspi/k64dspi.cc`): the start shim and the
  driver thread. It owns no register code of its own.
- **The engine** (`system/driver/mk64f/k64dspi/spi_dspi.cc`): the DSPI register work, written
  once, for whichever task holds the controller.
- **The SPI class** (`user/include/kickos/driver/spi.h`): three ways to a bus, and the calls on one.
  `kos_spi_bus_open` (by name) and `kos_spi_bus_open_window` (by the place of a window) open a bus the task
  drives itself. `kos_spi_bus_connect` reaches one another task serves. Then `kos_spi_device_open`,
  `kos_spi_transfer` and `kos_spi_bus_close` work on either, as do `kos_spi_begin` and `kos_spi_end`, which
  hold the chip select across several transfers and which this client does not use.
- **The opens** (`system/driver/front/spi_open.cc`): they bring the engine up and record it in the bus.
- **The proxy** (`user/src/spi_connect.cc`): the connect, and the code that turns a call into a message to
  the service.
- **The calls** (`user/src/spi_calls.cc`): each goes to the engine or to the proxy, whichever the bus
  records.
- **The service loop** (`user/include/kickos/sys/spi_service.h`): `serve_loop` and `serve_one`, the
  part of the driver that speaks the wire.
- **The wire format** (`user/include/kickos/sys/bus.h`): the request and reply structs.
- **The client** (`user/apps/frdmk64f/k64dspi/main.cc`): `main`.

No emulator in this tree models the K64F, so nothing in this chapter was run under gdb. Two kinds
of Try-it follow. The static ones read the linked images with `arm-none-eabi-nm` and
`arm-none-eabi-objdump` from the KickOS toolchain, or run the composition tool on the host; they
were all checked on the build below, and the addresses come from them. The live ones need a
FRDM-K64F with a debugger attached, and are marked unverified.

`k64dspi` is built only on an enforcing build (its source stops with `#error` without one), so
the preset is `frdmk64f`, not `frdmk64f-flat`. One configure builds both images: `k64dspi`, the
service and its client, and `k64dspi_own`, the client driving the controller itself (Stop 10).

```sh
cmake --preset frdmk64f -B build/frdmk64f
cmake --build build/frdmk64f --target k64dspi k64dspi_own
```

The images are in `user/apps/frdmk64f/k64dspi/` under the build directory. The Try-its below name the
two by shell variables:

```sh
PROXY=build/frdmk64f/user/apps/frdmk64f/k64dspi/k64dspi
OWN=build/frdmk64f/user/apps/frdmk64f/k64dspi/k64dspi_own
```

For a live session, flash and attach with the J-Link GDB server, as the
[flashing guide](../flashing.md) does for its J-Link boards, with the K64F's device name:

```sh
JLinkGDBServer -device MK64FN1M0xxx12 -if SWD -speed 4000        # terminal 1
gdb-multiarch $PROXY -ex 'target remote :2331' -ex load -ex 'monitor reset'   # terminal 2
```

---

### Stop 1: the composition names two tasks and what each may hold
**Where:** `user/apps/frdmk64f/k64dspi/systems/proxy.yaml`; `platform/mk64f/frdmk64f.yaml`
(`devices`); `platform/mk64f/chip.yaml` (`protection`, `devices`); `tools/compose/kickos_compose/composition.py`,
`admit_composition`, `check_enforcement`, `grant_limits`

A **composition** is the file that says what a system is: which tasks run, at which priority,
and what each one is given. The init starts exactly what it says, from a table the build makes
of it (Stop 2). This one has two tasks:

```yaml
tasks:
  - name: k64dspi
    driver: k64dspi
    devices: [/raw/dspi0, /raw/gpio/2]
    accepts: [coarse_gate, device_not_isolated]
    serves: /dev/spi0
    priority: 12

  - name: client
    program: main
    priority: 9
    ceiling: 9
    uses: [{ path: /dev/spi0, chip_selects: [PTC4, none], rights: [transfer] }]
```

Read it line by line, because every grant in the rest of the chapter starts here.

- `driver: k64dspi` says this task is a **packaged driver**: the init does not spawn a thread at
  an entry point, it calls the driver's own start function, which the driver's build declaration
  names (Stop 2).
- `devices: [/raw/dspi0, /raw/gpio/2]` grants the driver the **register window** of DSPI0, and that of
  GPIO port C, where the bus's chip select is. The chip file gives
  that device its address and size: `dspi0: { window: [0x4002C000, 0x40], ... }`. A window is a
  range of device addresses a thread is allowed to reach, and a window's path is always under
  `/raw`.
- `serves: /dev/spi0` makes the driver the receiver of an **endpoint** called `/dev/spi0`, and
  `uses: [{ path: /dev/spi0, chip_selects: [PTC4, none], rights: [transfer] }]` gives the client the right
  to call it. The path is the composition's choice, and this one is the name the board file
  gives the bus (below). An endpoint is the kernel object a call and its reply meet on
  ([05](05-call-and-reply.md)). The client's copy of the endpoint carries a badge naming the chip
  select `PTC4`, as the board file names it, the absence of one, for the loop-back build of the same client,
  and the one right it may exercise. The service refuses it anything else. A second client could name `PTC4`
  too: the two would share the device, each with its own speed and mode.
- The client gets nothing else: no window, no interrupt line, no authority bit. Its whole power
  over the SPI bus is one capability it can call through.
- There is **no interrupt line** (`lines:`) anywhere. This engine polls the controller's FIFOs
  (Stop 8), so it needs none.

Which pins the bus uses is not in the composition at all. It is in the board file, because the
board's wiring decides it:

```yaml
devices:
  /dev/spi0:
    device: /raw/dspi0
    pins: [PTD1, PTD2, PTD3]
    chip_selects: [PTC4]
```

The entry's name states its class, `spi`, which the chip file lists on `dspi0`. The tool refuses
an entry whose device cannot run its class.

`PTD1`, `PTD2` and `PTD3` are the clock, data-out and data-in pins; `PTC4` is the chip select, a
plain GPIO pin the engine drives itself.

The line to notice is `accepts`. The composition tool **admits** a composition before it emits
anything: it checks each grant against what the chip's protection hardware can enforce. On the
K64F the answer for a device is "nothing per thread". The chip file says why:
`covers_devices: false`, because the memory protection unit (the SYSMPU) never sees the peripheral
bus, and the only gate on a device is the peripheral bridge (AIPS), which opens a whole 4 KiB slot
at once and for every unprivileged thread. A grant of `/raw/dspi0` on this chip is therefore a
statement, not an enforcement, and admission refuses it unless the composition says, in writing,
that it accepts both limits.

**Try it:** copy `proxy.yaml` to `/tmp/noaccepts.yaml`, delete the `accepts:` line, and run the
admission alone from `tools/compose`, with the Python the build made for the tool:

```
$ cd tools/compose
$ ../../build/frdmk64f/kickos_compose/venv/bin/python -m kickos_compose admit \
      /tmp/noaccepts.yaml --manifest ../../build/frdmk64f/export/manifest.yaml
/tmp/noaccepts.yaml:13: enforcement.coarse-gate: task `k64dspi` holds `/raw/dspi0`, which the
  0x1000-byte aips_slot of chip `mk64f` opens with what sits beside it, so it needs `coarse_gate`
  in its `accepts`
/tmp/noaccepts.yaml:13: enforcement.device-not-isolated: task `k64dspi` holds `/raw/dspi0`, a
  device window the unit of chip `mk64f` does not see, so it needs `device_not_isolated` in its
  `accepts`
kickos_compose: 2 refusal(s) in 1 composition(s) read
```

The tool exits with code 3, which the configure step turns into a fatal error. The same composition
on a chip whose protection unit covers devices (the XMC4800, at the end of this chapter) needs
neither word.

**Why, and the contract:** [Book: Peripheral isolation and the hardware
ceiling](../book/peripheral-isolation-and-the-hardware-ceiling.md),
[Reference: architecture, Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit)

### Stop 2: the build turns the composition and the driver into tables
**Where:** `user/apps/CMakeLists.txt`, `kickos_app_system`; `cmake/compose.cmake` (the
`kickos_compose emit` step); `tools/compose/kickos_compose/emit.py`, `build`, `render`;
`cmake/kickos.cmake`, `kickos_add_driver`, `kickos_select_class_backend`,
`kickos_link_class_backends`; `system/driver/mk64f/k64dspi/CMakeLists.txt`;
`system/driver/front/spi_open.cc`; `user/src/spi_connect.cc`

The application's `CMakeLists.txt` picks the composition (`kickos_app_system(k64dspi COMPOSITION
systems/proxy.yaml)`), and the configure step runs `kickos_compose emit` on it. `build` in
`emit.py` walks the admitted tasks and makes one **task entry** per task and one **grant entry**
per thing a task holds; `render` writes them as C, into
`build/frdmk64f/kickos_compose/k64dspi_system/table.c`. That table is linked into the image as
`kickos_table`, and the init walks it at boot ([01, Stop 16](01-power-on.md)).

Six grants come out of this composition. The driver gets a `KOS_GRANT_WINDOW` for DSPI0 (base
`0x4002C000`, size `0x40`), one for the GPIO port, a `KOS_GRANT_ENDPOINT_SERVE` and a
`KOS_GRANT_HOLD_SERVE`. The client gets a `KOS_GRANT_ENDPOINT_USE` with
`cap_slot = KOS_SPAWN_DELEGATED_CAP0 + 0`, the index in its handle table where its capability will land, and a
`KOS_GRANT_HOLD_USE` at `+ 1`. The driver's own **descriptor** says where each of its threads receives what, and
its grants follow it.

That descriptor is the second table. The driver's build line declares its shape:

```cmake
kickos_add_driver(k64dspi SOURCES k64dspi.cc spi_dspi.cc "${PROJECT_SOURCE_DIR}/system/driver/front/spi_open.cc"
                  CLASS kickos_class_mk64f REGDIR arch/arm/chip/mk64f
                  WINDOWS regs CHIP_SELECTS BLOCK none BARRIER none
                  POSTURE retain START k64dspi_spi_start BUS
                  RIGHTS transfer
                  THREAD service ENTRY bus_thread ARG instance WINDOW regs CAPS ep:wait hold:wait)
```

One thread, `bus_thread`, which receives the window grants, gets its driver instance as its
argument, and holds two capabilities, each with the right to wait on it: the endpoint, and a second one, the
**hold endpoint**, which every `BUS` driver has. A client that holds the bus for several transfers sends them
there, while the others wait on the first ([bus-service](../reference/bus-service.md), *A transaction of
several transfers*). `CHIP_SELECTS` says that
the task also holds the GPIO port of each chip select of its bus: the build refuses a composition that
leaves one out, and names it. `kickos_add_driver`
writes this as `KICKOS_DRIVER_DESCRIPTOR` into a generated header
(`kickos/driver/declared/k64dspi.h`), and `k64dspi.cc` expands it into a `constexpr` descriptor
that two `static_assert`s check at compile time: `drv::valid` (the generic shape rules), inside
`bring_up`, and `spi::desc_ok` (the endpoints sit where `serve_loop` will wait on them).

The build also decides **which code each program carries**. The driver's archive has the service, the
engine and the opens, and its `CMakeLists.txt` makes that archive the board's SPI class with
`kickos_select_class_backend`. A program that drives a bus itself names the class
(`kickos_link_class_backends(k64dspi_own spi)`, Stop 10) and gets that archive. The client here drives
nothing: the connect and the calls are in the user library, so its `CMakeLists.txt` names no class.

**Try it:** read the grants in the emitted table, then the symbols in the image.

```
$ grep -E '\.kind|\.cap_slot|\.base|\.size' build/frdmk64f/kickos_compose/k64dspi_system/table.c
            .kind = KOS_GRANT_WINDOW,
            .cap_slot = KOS_TABLE_NONE,
            .base = 0x4002C000u,
            .size = 0x40u,
            .kind = KOS_GRANT_WINDOW,
            .cap_slot = KOS_TABLE_NONE,
            .base = 0x400FF080u,
            .size = 0x40u,
            .kind = KOS_GRANT_ENDPOINT_SERVE,
            .cap_slot = KOS_SPAWN_DELEGATED_CAP0 + 0,
            ...
            .kind = KOS_GRANT_HOLD_SERVE,
            .cap_slot = KOS_SPAWN_DELEGATED_CAP0 + 1,
            ...
            .kind = KOS_GRANT_ENDPOINT_USE,
            .cap_slot = KOS_SPAWN_DELEGATED_CAP0 + 0,
            ...
            .kind = KOS_GRANT_HOLD_USE,
            .cap_slot = KOS_SPAWN_DELEGATED_CAP0 + 1,
$ arm-none-eabi-nm -C $PROXY | grep -E ' t (kos_spi_|kickos::spi::(engine::clock|proxy.*transfer))'
000176ae t kickos::spi::proxy::(anonymous namespace)::transfer(kos_spi_device*, kos_bus_seg const*, unsigned char, unsigned char*, unsigned long, kos_monotonic_t)
00015484 t kickos::spi::engine::clock(kos_spi_device*, unsigned char*, unsigned long, kos_monotonic_t, bool)
00013364 t kos_spi_begin
000133f4 t kos_spi_bus_close
0001779c t kos_spi_bus_connect
00015120 t kos_spi_bus_open_window
00013208 t kos_spi_device_open
00017378 t kos_spi_device_open
000133c0 t kos_spi_end
00013234 t kos_spi_transfer
000173a4 t kos_spi_transfer
```

Each task has its own copy of the code it runs. The addresses below `16000` are the driver's,
those above it the client's, each in a section of its own that the Try-its below name with `-j`. The
calls both tasks make are there twice, and `kos_spi_begin` once: only the service calls it. The engine is
there once, in the driver, and the proxy once, in
the client: each source says which way it goes to the bus, so the linker leaves the other way out.

**Why, and the contract:** [Reference: bus-service, the bring-up and the client
side](../reference/bus-service.md), [Reference: architecture, Driver packaging: class versus
service](../reference/architecture.md#driver-packaging-class-versus-service)

### Stop 3: the init makes the endpoint, then creates the driver task
**Where:** `system/init/compose/walk.cc`, `Walk::run`, `Walk::boot`, `Walk::scan`, `Walk::start`;
`system/init/compose/driver_path.cc`, `driver_path::start`;
`system/init/compose/driver_task.cc`, `kickos_driver_task`;
`kernel/syscall/syscall_thread.cc`, `task_create_call`; `system/driver/mk64f/k64dspi/k64dspi.cc`,
`k64dspi_spi_start`; `user/src/driver_service.cc`, `bring_up`

The init is the first unprivileged program; it holds every authority bit and hands them down
([08, Stop 4](08-spawn-and-caps.md)). `Walk::run` is three steps in a loop: `boot` once, then
`scan` (start what can start) and `wake` (sleep until a task changes state).

`Walk::boot` creates the endpoint before any task exists, one for every task with a
`KOS_GRANT_ENDPOINT_SERVE`, and a second one for a bus driver. Then it **narrows** its own capability on it to
`KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT`: the init can call, can pass the
capability on, and can hand out the rights it no longer holds, but it can never receive. So the
driver thread will be the endpoint's only receiver. That matters again in Stop 12.

`Walk::scan` goes through the tasks in file order. The driver uses nothing, so it starts first.
Because its table entry names a driver, `Walk::attempt` calls `driver_path::start`, which creates
the task with `kos_task_create`, passing the endpoint with
`KOS_CAP_WAIT | KOS_CAP_TRANSFER` (the init can hand out a right it does not hold because it kept
`KOS_CAP_HANDOUT`), the window its table entry states and the task's pins, and the walk then arms its
watch. The kernel seats the window
`{0x4002C000, 0x40}` on the task's entry thread, records the task as the holder of each pin and
starts the thread at priority 12. That thread runs `kickos_driver_task`, which takes the
`kos_driver_instance` its table entry points at (the window's place and `/raw` path, its lines), adds
the ring block, and calls the start function the instance names, `k64dspi_spi_start`:

```cpp
    int k64dspi_spi_start(struct kos_driver_start const* start)
    {
        return drv::bring_up<k_desc>(start);
    }
```

`bring_up` follows the descriptor, which the compiler has already checked. It has one thread,
so there is nothing to spawn: the entry thread narrows its two endpoint capabilities to `KOS_CAP_WAIT`
and runs the thread's body itself, with the window base as its argument. A descriptor with more
threads would see each spawned into the task first, along the path [08](08-spawn-and-caps.md) walks from Stop 8 on.

**Try it:** the start shim's calls, in the image.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn $PROXY --disassemble=k64dspi_spi_start | grep -E 'bl|b\.w'
   15070:	b.w	15b24 <kickos::driver::detail::bring_up(kickos::driver::Descriptor const&, kos_driver_start const*)>
```

Expect one branch, to
`kickos::driver::detail::bring_up(kickos::driver::Descriptor const&, kos_driver_start const*)`.
<!-- unverified: needs a FRDM-K64F build -->

On a board: `break k64dspi_spi_start`, `continue`, then `p *start->instance`. Expect `window = 0`
and `device = "/raw/dspi0"`.
<!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: bus-service, The bring-up](../reference/bus-service.md),
[01, Stop 16](01-power-on.md) (the init reading its table), [08, Stop 4](08-spawn-and-caps.md)
(the init handing authority down)

### Stop 4: the driver thread brings DSPI0 up
**Where:** `system/driver/mk64f/k64dspi/k64dspi.cc`, `bus_thread`;
`system/driver/mk64f/k64dspi/spi_dspi.cc`, `bus_open_window`,
`chip_selects_open`, `pins_mux`; `kernel/syscall/syscall.cc`, the `KOS_SYS_PERIPH_ENABLE` arm;
`kernel/syscall/syscall_mem.cc`, `caller_device_window`; `arch/arm/chip/mk64f/chip_mk64f.cc`,
`arch_periph_enable`

The driver thread is unprivileged, at priority 12, holding two windows and one capability, past
its start. Its first act is the bus bring-up, through the class:

```cpp
    void bus_thread(void* arg)
    {
        auto const instance = static_cast<struct kos_driver_instance const*>(arg);

        struct kos_spi_bus_config cfg;
        cfg.irq = KOS_CAP_NONE; // the DSPI pump polls its FIFOs
        // ...
        struct kos_spi_bus bus;
        int32_t const opened = kos_spi_bus_open_window(&bus, instance->window, instance->device, &cfg);
        if (opened < 0)
        {
            char line[64];
            ksnprintf(line, sizeof(line), "[k64dspi] ERROR: bus open rc %d\n", static_cast<int>(opened));
            kos::print(line);
            drv::trap();
        }
```

The thread holds the window, so this is its **own bus**: the open goes to the engine, and when the engine
accepts it, stores in the bus a pointer to a small constant table of the engine's functions. Every later
call on this bus goes through that table. The engine does four things, in this order:

1. **Chip selects released** (`chip_selects_open`). For each chip select the board wires to this bus,
   it opens the pin through the GPIO class (`kos_gpio_open_window`), as an output that starts at 1.
   The engine finds the window of the pin's port in its thread's own list, and the open answers
   `EACCES` without it. The level is written before the pin becomes an output, so the line never
   drives low for an instant, and one that an earlier run left released stays so. From then on a
   transfer sets and clears it with one store, with no system call. On the K64F the GPIO block sits
   behind no bridge slot, so the window protects nothing there; the class asks for it on every chip.
2. **Route the pins** (`pins_mux`). Pin muxing chooses what a pin is for (GPIO, SPI clock, UART,
   ...). It goes through the `kos_pinmux_set` syscall, which the kernel allows only on a pin the
   caller's task holds. The task holds these because the composition gives it `/raw/dspi0` and the
   board file wires them to it. The engine looks the bus up by its `/raw` path in the generated
   `board_devices.h`, and sets the three bus pins to their SPI function (alternative 2).
3. **Clock and open the controller** (`kos_periph_enable`). Until this returns, DSPI0 is
   unclocked and its bridge slot is supervisor-only: an unprivileged load from `0x4002C000`
   would bus-fault. The syscall's check is **possession**: `caller_device_window` asks
   whether the place the call names holds a device window in the calling thread's spawn list. No authority bit is
   involved. If it does, `arch_periph_enable` sets `reg::sim::SCGC6_SPI0` in the SIM's `SCGC6`
   clock-gate register, then clears the supervisor-protect bit of DSPI0's bridge slot
   (`reg::aips::pacr_of`, `reg::aips::pacr_sp_bit`, slot 44), clock first, so the
   slot is never open on an unclocked block.
4. **Enable the controller** (two `MCR` stores). It resets disabled and halted; the first store
   makes it a master and flushes both FIFOs, the second releases the halt.

On this chip the window grant has no effect on the bus itself (the SYSMPU never sees it), but it
is the only thing that lets this thread call `kos_periph_enable`. That is why the build
declaration keeps it; the comment above the `kickos_add_driver` line says so. And once the slot
is open, it is open for every unprivileged thread on the chip, which is exactly what
`coarse_gate` and `device_not_isolated` accepted in Stop 1.

**Try it:** the bring-up's calls, in the image.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn -j .kickos_image1_text $PROXY \
    --disassemble='kickos::spi::engine::bus_open_window(kos_spi_bus*, unsigned long, char const*, kos_spi_bus_config const*)' \
    | grep -E 'bl\b|str\b'
   15196:	bl	13036 <kos_window_get>
   1520a:	str	r3, [sp, #20]
   15228:	bl	1315c <kos_periph_enable>
   15234:	str	r3, [r7, #24]
   15238:	str	r6, [r7, #4]
   1523e:	str	r4, [r7, #20]
   15240:	str	r3, [r6, #0]
   15246:	str	r3, [r6, #0]
   15256:	str	r3, [sp, #24]
   15268:	str	r3, [sp, #12]
   1526a:	bl	13036 <kos_window_get>
   1528e:	str	r3, [sp, #0]
   15298:	bl	15936 <kos_gpio_open_window>
   152b2:	bl	13062 <kos_pinmux_set>
$ arm-none-eabi-objdump -d --no-show-raw-insn -j .kickos_image1_text $PROXY --disassemble=kos_periph_enable | grep -E 'movs|bl'
   1315e:	movs	r3, #0
   13168:	movs	r0, #39	@ 0x27
   1316a:	bl	134c0 <arch_syscall>
```

The three stores through `r7`, after `kos_periph_enable` returns, fill the `kos_spi_bus` struct, the base
in `r6` among them. It was cleared before the engine was called, so a refusal leaves it closed. The two stores
through `r6` are the two `MCR` writes. The compiler placed the chip selects and the pins at the
end, though they run before `kos_periph_enable`. `39` is `KOS_SYS_PERIPH_ENABLE`.

On a board: `break '(anonymous namespace)::bus_thread'`, `continue`, `p/x $r0`. Expect
`0x4002c000`: the window base, passed as a value. Then `break arch_periph_enable`, `continue`,
`p/x base` (expect `0x4002c000`), `finish`, and `x/wx 0x40000044` to read the slot's `PACR`
register after the clear (bit 14 should be 0). <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Book: Authority from possession or from
identity](../book/authority-from-possession-or-from-identity.md), [Reference: bus-service, K64F
DSPI0 register map](../reference/bus-service.md)

### Stop 5: the driver parks in its receive, and the init starts the client
**Where:** `user/include/kickos/sys/spi_service.h`, `serve_loop`; `kernel/task/task.cc`,
`task_note_receive`; `system/init/compose/walk.cc`, `Walk::wake`, `Walk::startable`,
`Walk::serving`, `Walk::create`

After printing `[k64dspi] SPI service up (polled FIFO, GPIO CS)`, the driver thread
enters `serve_loop` and never leaves it while the system runs:

```cpp
    // Send this reply when receiving the next request.
    kos_cap_t reply_cap = KOS_CAP_NONE;
    size_t reply_len = 0;
    while (true)
    {
        // ... the end of a client's transaction whose deadline passed
        kos_reply_recv_opts_init(&opts, KOS_SPI_CAP_EP, 0u, KOS_NEVER);
        if (hold.active())
        {
            // The other clients wait on the first endpoint, in the kernel's queue.
            kos_reply_recv_opts_init(&opts, KOS_SPI_CAP_HOLD, 0u, hold.until);
        }
        opts.info.reply_cap = KOS_CAP_NONE;
        // Never the previous client's: a receive that wrote no info grants nothing.
        opts.info.badge = KOS_BADGE_NONE;
        long const n = kos_reply_recv(reply_cap, msg,
                                      kos_call_lens_pack(reply_len, sizeof(msg)), &opts);
        // ...
        reply_len = serve_one(bus, hold, opts.info.badge, msg, static_cast<size_t>(n));
        reply_cap = opts.info.reply_cap;
    }
```

`kos_reply_recv` is the fused "reply to the last caller, then wait for the next one" syscall. On
the first pass there is no caller yet (`reply_cap` is `KOS_CAP_NONE`), so it only waits, on the
endpoint at `KOS_SPI_CAP_EP`, which is `KOS_SPAWN_DELEGATED_CAP0`: the slot the task's create
put it in. The thread parks ([05, Stop 3](05-call-and-reply.md)). This client opens no transaction, so
`hold` is never active here and the loop stays on that endpoint. `hold` is the one thing the service
remembers from a request to the next: it keeps nothing of its clients or of their devices.

Parking is also the driver's signal that it is ready. The declaration names the endpoint as the
task's ready one, so the first time a member of the task waits on it, `task_note_receive` marks the task
ready and raises the init's watch bit. The init, asleep in `Walk::wake`, reads the task's state,
sees `KOS_TASK_READY`, and records it.

On the next `Walk::scan`, `Walk::startable` lets the client start: every task it `uses` is now
`serving`. This is what the composition's `uses:` line buys. A client is never started against an
endpoint nobody receives on, so its first call cannot meet an empty endpoint. The client is a
plain task, so `Walk::start` creates it itself, and `Walk::create` turns its one grant into a
delegated capability: source the init's endpoint capability, rights mask `KOS_CAP_SIGNAL`, landing
at slot `KOS_SPAWN_DELEGATED_CAP0 + 0`. The client cannot receive on the endpoint, and since its
copy carries no `KOS_CAP_TRANSFER`, it cannot pass it on either.

**Try it:** in the image, `serve_loop` is inlined into `bus_thread`: the disassembly in Stop 12
shows `bus_thread` calling `kos_reply_recv` and `serve_one` directly. On a board,
`break kickos::task_note_receive`, `continue`: the first stop is the driver thread's first
receive (nothing else in this system receives on a watched endpoint). Then `break main`,
`continue`, and `p *kos_self()` to see the client's table entry (`priority = 9`, `cap_grant_count = 1`).
<!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: Synchronous call/reply IPC](../reference/ipc-call-reply.md)
(`KOS_SYS_REPLY_RECV`), [08, Stop 4](08-spawn-and-caps.md), [09, Stop 9](09-fault-and-kill.md)
(the watch)

### Stop 6: the client connects to the bus through the SPI class
**Where:** `user/apps/frdmk64f/k64dspi/main.cc`, `main`, `open_device`;
`user/src/spi_connect.cc`, `kos_spi_bus_connect`, `device_open`, `request`, `ask`; `user/src/grant_lookup.cc`,
`served_endpoint`; `user/src/spi_calls.cc`

The client connects to the bus by the path the composition used:

```cpp
        int32_t const brc = kos_spi_bus_connect(bus, "/dev/spi0");
```

The call says that another task serves the bus, so the reader knows what comes with it: each call is a
round trip to that task, which may have other clients. `served_endpoint` looks for a use of that path
among the grants of the client's own declaration, which `kos_self()` names, and returns its `cap_slot`. There
is no kernel call: the slot was decided at build time. A path of the composition that the client has no use
of is refused with `-KOS_EACCES`, and one nobody serves with `-KOS_ENOENT`. Nothing else is tried: a client
that held DSPI0's window would get the same answers, and would call `kos_spi_bus_open` instead.

The connect records the capability in the bus's `ep` and, as the open did in Stop 4, a pointer to a table of
functions: here the proxy's. `kos_spi_device_open` and `kos_spi_transfer` go through that pointer. One
program may hold a bus of each kind, and a function that is handed an open bus works on either.

So `open_device`'s two class calls end like this:

- **`kos_spi_bus_connect`** sends nothing. Bringing the controller up belongs to whoever holds its window,
  and that was done in Stop 4.
- **`kos_spi_device_open`** asks for a device: SPI mode 0, 8-bit words, 10 MHz, on the board's chip select 0,
  which is `PTC4`. The proxy sends it as a `KOS_BUS_OP_CONFIG` request, a `kos_bus_req` header of 20 bytes and
  nothing else (`request` writes `proto = KOS_BUS_SPI`, `op`, `device = 0`, the rate, the mode, the word size
  and the deadline). It calls with `kos_call(ep, buf, 20, 20, until)`, and `until` is `KOS_NEVER` for this one
  call. The service tries the setting on its own engine (Stop 8 shows how
  the service dispatches) and replies the bit clock the controller will really run at; the proxy
  stores that in `d->hz` and returns it. The class contract forbids echoing the request back: if
  the far side reports 0 Hz, the proxy returns `-KOS_EIO`.

The setting itself lives in the client's `kos_spi_device`, `prog[0]` holding the rate that was asked. Each
transfer carries it again, so the service has nothing to remember and no client can disturb another's.

**Try it:** what the client's entry calls.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn $PROXY --disassemble=main | grep -E '\bbl\b' | head -5
   16922:	bl	1779c <kos_spi_bus_connect>
   1693a:	bl	17378 <kos_spi_device_open>
   16956:	bl	17fa4 <ksnprintf>
   1695c:	bl	172f8 <kos_print>
   16978:	bl	172e2 <kickos_monotonic_now>
```

On a board: `break kos_spi_device_open`, `continue`, `finish`. Expect the return value in `$r0` to
be the achieved rate. With the core at 120 MHz the DSPI runs off a 60 MHz bus clock, and a 10 MHz
request divides exactly (`/3` then `/2`), so expect `10000000`, and the client's line
`[k64dspi] device open rc=0 achieved=10000000 Hz`. <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: bus-service, One setting per task and device, and the client
side](../reference/bus-service.md)

### Stop 7: the proxy frames a transfer
**Where:** `user/apps/frdmk64f/k64dspi/main.cc`, `read_byte_test`; `user/src/spi_connect.cc`,
`transfer`; `user/include/kickos/driver/spi.h`, `kos_spi_seg_check`, `KOS_SPI_XFER_MAX`

The client's test reads the LAN9252's `BYTE_TEST` register: a command byte `0x03`, a 16-bit
address `0x0064`, then four bytes clocked in, all under one chip-select assertion. It describes
that as one buffer of 7 bytes and two **segments** (3 bytes, then 4). SPI is full duplex: every
clock edge sends one bit and receives one, so the buffer holds the bytes to send on entry and the
bytes received on return. The register's value is in the last four bytes.

The proxy's transfer:

```cpp
    unsigned char msg[KOS_EP_MSG_MAX];
    struct kos_bus_req const req = request(KOS_BUS_OP_XFER, d, nseg, until);
    size_t const segs = static_cast<size_t>(nseg) * sizeof(struct kos_bus_seg);
    size_t const framing = sizeof(req) + segs;
    mem_copy(msg, &req, sizeof(req));
    mem_copy(msg + sizeof(req), seg, segs);
    mem_copy(msg + framing, buf, len);
    // ...
    int32_t const got = reply_payload(msg, kos_call(ep, msg, framing + len, sizeof(msg), until), &off);
```

The message is `kos_bus_req` (20 bytes), two `kos_bus_seg` (4 bytes each), then the 7 payload
bytes: 35 bytes in all. The reply capacity is the whole 256-byte buffer, `KOS_EP_MSG_MAX`. `until` is the
deadline the client gave `kos_spi_transfer`, one second at most. It is there twice: the kernel ends the call at
it, and the service, which reads it in the request, stops the controller at it.

Before any of that, `kos_spi_seg_check` runs **here, in the client**, from `user/src/spi_calls.cc`. It refuses a transfer
whose segment lengths do not add up to `len`, a segment with flags set (those are I2C's), and any
`len` above `KOS_SPI_XFER_MAX`. That ceiling is 204 bytes: 256 minus the worst-case framing of 52
bytes. It is checked on the client side because a transfer larger than a message has no message to
be refused in. The same check stands in front of the engine, so a client gets the same refusal on a served
bus and on its own.

**Try it:** the proxy's transfer, in the image.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn -j .kickos_image2_text $PROXY \
    --disassemble='kickos::spi::proxy::(anonymous namespace)::transfer(kos_spi_device*, kos_bus_seg const*, unsigned char, unsigned char*, unsigned long, kos_monotonic_t)' \
    | grep -E '\bbl\b'
   176ee:	bl	174d4 <mem_copy(void*, void const*, unsigned int)>
   176f8:	bl	174d4 <mem_copy(void*, void const*, unsigned int)>
   17704:	bl	174d4 <mem_copy(void*, void const*, unsigned int)>
   17728:	bl	171ac <kos_call>
   1773a:	bl	174d4 <mem_copy(void*, void const*, unsigned int)>
   17756:	bl	172e2 <kickos_monotonic_now>
   1778c:	bl	174d4 <mem_copy(void*, void const*, unsigned int)>
```

Three copies in (header, segments, payload), the call, then the copies of the reply header and the
received bytes back out. The clock is read only after a refusal inside a transaction. The proxy has no register
access at all.

On a board: `break kos_call`, `continue` twice (the first stop is the CONFIG of Stop 6), then
`p $r2` and `p $r3`. Expect `35` and `256`. <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: bus-service, Framing and the inline budget, The segment
model](../reference/bus-service.md)

### Stop 8: the call carries it, and the driver runs the transaction
**Where:** `user/src/syscall_stubs.cc`, `kos_call`, `kos_call_generic`; `kernel/syscall/syscall_ipc.cc`,
`endpoint_call`, `endpoint_reply_recv`; `user/include/kickos/sys/spi_service.h`, `serve_one`;
`system/driver/front/spi_open.cc`, `transfer`; `system/driver/mk64f/k64dspi/spi_dspi.cc`, `select`, `clock`,
`release`; `arch/arm/chip/mk64f/class/dspi_class.cc`, `dspi_rx_count`

`kos_call` has two roads. The Cortex-M build has a register fastpath for small calls: if both the
message and the reply capacity fit in `KOS_CALL_REG_BYTES` (20), the payload travels in registers
through `KOS_SYS_CALL_REG` ([05, Stop 11](05-call-and-reply.md)), as long as the call has no deadline. A
CONFIG of 20 bytes just fits. A transfer never does: it has a deadline, and its reply capacity is 256. So it
takes `kos_call_generic`, the `KOS_SYS_CALL` syscall, and the path [05](05-call-and-reply.md)
walks from Stop 4 to Stop 8: the kernel finds the driver parked in its receive, copies the 35
bytes straight into the driver's `msg`, mints a one-shot **reply capability** into the driver's
handle table, parks the client and switches to the driver.

The client runs at priority 9 and the driver at 12, so the driver already outranks its caller.
The priority the call lends ([05, Stop 6](05-call-and-reply.md)) changes nothing here; it matters
when a higher-priority client calls a lower-priority service.

The driver wakes in `kos_reply_recv` with `n = 35` and the reply capability in
`opts.info.reply_cap`, and calls `serve_one`. It checks the header (`proto`, `op`), and that the request's
badge grants the chip select it names (`select_granted`) and the right it needs (`kos_badge_grants`): a request
naming a chip select the composition did not give this client is answered `-KOS_EACCES` before any segment is
read. It then makes a device handle from the setting in the request, with the class's own
`kos_spi_device_open`. `serve_transfer` reads the segments, checks the lengths fit the message and the class
ceiling, moves the payload down to just after where the 4-byte reply header will go, and runs the transfer on
that handle:

```cpp
    unsigned char* work = buf + sizeof(struct kos_bus_rsp);
    mem_copy(work, buf + framing, total);
    return kos_spi_transfer(dev, seg, req.nseg, work, total, until);
```

The handle is on the driver's own bus, whose table holds the `transfer` of `spi_open.cc`: `select`, `clock`,
`release`, three steps the engine offers apart so that a transaction can run the middle one several times.
`select` halts the controller, writes the device's `CTAR0` word (each transfer re-applies its own setting,
because the controller has one live register for all devices), releases the halt, and asserts the chip select with
one store to the pin's GPIO `PCOR` (clear) register. `clock` pumps the bytes, and `release` is one store to
`PSOR`:

```cpp
    while (popped < len)
    {
        polls++;
        if (polls % CLOCK_POLLS == 0u and kos_monotonic_now().ns >= until.ns)
        {
            halt_flushed(win);
            return -KOS_ETIMEDOUT;
        }
        bool moved = false;
        if (kickos::mk64f::driver::dspi_rx_count(win) > 0u)
        {
            buf[popped] = static_cast<unsigned char>(*popr & 0xFFu);
            popped++;
            moved = true;
        }
        if (pushed < len and (pushed - popped) < RX_FIFO_DEPTH
            and ((*sr >> 12) & 0xFu) < TX_FIFO_DEPTH)
        {
            *pushr = static_cast<uint32_t>(buf[pushed]) & 0xFFu;
            pushed++;
            moved = true;
        }
        // ... a poll that moved nothing counts toward stall_polls; at the bound the engine
        // halts the controller and returns -KOS_EIO
    }
```

This is a **polled** transaction: the driver thread spins on the FIFO counters, it does not
sleep on an interrupt. The spin is bounded: a frame that never completes (the module halted, a
received byte lost) ends the transfer once a count of polls has moved no byte, with `-KOS_EIO`, and one that
is only too slow ends at the client's deadline. Reading the clock is a system call, so the loop does it once in
256 polls. The controller's FIFOs are 4 deep each way. Each turn of the loop first
drains one received byte if there is one (at `POPR_OFFSET`), then pushes the next byte to send
(at `PUSHR_OFFSET`) if fewer than four are in flight and the TX FIFO has room. The in-flight
bound is what keeps the RX FIFO from overflowing: a byte that completes always finds a free slot.
Seven bytes at 10 MHz are 56 bit times, 5.6 microseconds of clocking, and the driver, at priority
12, holds the CPU for all of it. Nothing below priority 12 runs during a transfer.

Notice what is *not* here. The chip select is two plain stores, not two syscalls. A syscall per
edge would cost more than the 7-byte transfer itself; the GPIO block is reachable without a grant
on this chip, and the bus pins were muxed once, at the open. This is the case the Book chapter on the
fast path argues: configure once through the checked path, toggle directly. On a chip that drives
the chip select from the controller's own pin (the XMC4800's `SELO0`), there is no GPIO store at
all.

[07](07-interrupt-to-a-driver.md) walks the other way to pace a driver: an interrupt line bound to
a notification, the driver sleeping in `notify_wait`, the kernel masking the line, the driver
acknowledging it. The K64F engine needs none of that, which is why the composition gives it no
line. The XMC4800 service at the end of this chapter takes that interrupt-paced road.

**Try it:** the driver's copy of the engine, in the image.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn -j .kickos_image1_text $PROXY \
    --disassemble='kickos::spi::engine::clock(kos_spi_device*, unsigned char*, unsigned long, kos_monotonic_t, bool)' \
    | grep -E 'str.*\[r9|0x38|0xc000|bl\b'
   15520:	bl	13130 <kickos_monotonic_now>
   1552e:	str.w	r3, [r9]
   1553e:	bl	1560c <kickos::mk64f::driver::dspi_rx_count(unsigned int)>
   15544:	ldr.w	r1, [r9, #56]	@ 0x38
   15560:	ands.w	r1, r1, #49152	@ 0xc000
   1556a:	str.w	r0, [r9, #52]	@ 0x34
   15584:	str.w	r3, [r9]
```

`r9` is the window base. `#56` (`0x38`) is `POPR_OFFSET` and `#52` (`0x34`) is `PUSHR_OFFSET`. The compiler
turned `((*sr >> 12) & 0xF) < 4` into a test of bits 14 and 15. The first and the last store halt the controller
and flush its FIFOs, at the client's deadline and at the bound on polls that moved nothing. No store here touches
the chip select: that is `select` before it and `release` after it.

On a board: `break kickos::spi::engine::clock`, run until the client's BYTE_TEST call, then
`set $b = $r1` and `x/7xb $b` (the outgoing buffer: expect `03 00 64 00 00 00 00`), `finish`,
and `x/7xb $b` again: the last four bytes should read `21 43 65 87`, the LAN9252's `0x87654321`
least-significant byte first. <!-- unverified: needs a FRDM-K64F with the EasyCAT shield -->

**Why, and the contract:** [Book: The fast path is the
capability](../book/the-fast-path-is-the-capability-gpio-direct-mmio.md),
[Reference: bus-service, Chip selects and One setting per task and device](../reference/bus-service.md),
[05](05-call-and-reply.md) (the rendezvous), [07](07-interrupt-to-a-driver.md) (the
interrupt-paced alternative)

### Stop 9: the reply, and its two status channels
**Where:** `user/include/kickos/sys/spi_service.h`, `serve_one` (its tail), `reply_error`,
`serve_loop`; `kernel/syscall/syscall_ipc.cc`, `endpoint_reply_recv`;
`user/src/spi_connect.cc`, `reply_payload`

`serve_one` writes a `kos_bus_rsp` over the start of the same buffer: `status = 0`, `len = 7`,
followed by the 7 received bytes already in place. It returns 11, the reply's length. The reply is
not sent from `serve_one`: `serve_loop` keeps the reply capability and the length, and sends them
as the first half of its next `kos_reply_recv`. One syscall answers this client and waits for the
next one. The kernel copies the 11 bytes into the client's `msg` (a call is in place: the reply
lands in the buffer the request left from), consumes the reply capability, wakes the client and
parks the driver ([05, Stop 8](05-call-and-reply.md)).

Every path through `serve_one` returns a length, the error paths included (`reply_error` builds a
header with a negative status and no payload). That is the service's half of the call contract:
a reply capability the loop forgot to answer would leave its client parked to its deadline, and the driver
unable to take another call.

The client now holds two answers, and they mean different things:

```cpp
    int32_t reply_payload(unsigned char const* buf, int32_t rc, size_t* off)
    {
        if (rc < 0)
        {
            return rc;
        }
        if (static_cast<size_t>(rc) < sizeof(struct kos_bus_rsp))
        {
            return -KOS_EIO; // reply too short to carry a status header
        }
        struct kos_bus_rsp rsp;
        mem_copy(&rsp, buf, sizeof(rsp));
        if (rsp.status < 0)
        {
            return rsp.status;
        }
```

- **`kos_call`'s return** is the kernel's answer: did the call reach a receiver and come back.
  Here it is 11, the reply's length. A negative value means the transport failed (Stop 12 shows
  `-KOS_EPIPE` and `-KOS_ECONNREFUSED`), and then there is no reply to read.
- **`kos_bus_rsp.status`** is the service's answer: did the transaction succeed. It means
  something only when the call itself succeeded.

A concrete case where they differ: open a device with `mode = 0x08`, a bit no mode has. The engine
refuses it. The call goes through fine,
`kos_call` returns 4, and `status` is `-KOS_EINVAL`. The proxy folds both into one negative return
for the class caller, so the client sees the same codes its own engine would return.

The proxy's `transfer` then checks the reply carries exactly `len` bytes (a full-duplex
transfer that clocked returns as many bytes as it sent), copies them into the caller's `buf`, and
returns 7.

**Try it:** `reply_payload` is inlined into its callers (`nm` does not list it), so stop on the
call instead. On a board: `break kos_call`, `continue` to the transfer (the second stop),
`set $m = $r1` to remember the buffer, `finish`, then `p $r0` (expect `11`) and `x/4xb $m`
(expect `00 00 07 00`: status 0, then length 7, little-endian).
<!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: bus-service, Layering and Service-side
discipline](../reference/bus-service.md), [Reference: ipc-call-reply](../reference/ipc-call-reply.md)
(`KOS_SYS_REPLY_RECV`), [Book: Synchronous call/reply](../book/synchronous-call-and-reply.md)

### Stop 10: the same client, driving the controller itself
**Where:** `user/apps/frdmk64f/k64dspi/systems/local.yaml`; `user/apps/frdmk64f/k64dspi/CMakeLists.txt`;
`user/apps/frdmk64f/k64dspi/main.cc`, `open_device`; `system/driver/front/spi_open.cc`,
`kos_spi_bus_open`; `system/driver/front/class_name.h`, `resolve`; `system/driver/mk64f/k64dspi/spi_dspi.cc`, `pins_mux`

`k64dspi_own` is a second image of the same `main.cc`, built with `K64DSPI_LOCAL=1`. Two things differ. Its
composition gives the controller to the client:

```yaml
tasks:
  - name: client
    program: main
    priority: 9
    ceiling: 9
    devices: [/raw/dspi0, /raw/gpio/2]
    accepts: [coarse_gate, device_not_isolated]
```

One task. No driver, no endpoint. The client holds the window itself, takes the same two
`accepts`, and holds the bus pins with it, because the engine's open now muxes them in this task.

And the source says so, in the one place where the two images part:

```cpp
#if K64DSPI_LOCAL
        // ...
        int32_t const brc = kos_spi_bus_open(bus, "/dev/spi0", &bcfg);
#else
        int32_t const brc = kos_spi_bus_connect(bus, "/dev/spi0");
#endif
```

`resolve` finds the board device called `/dev/spi0`, which is over `/raw/dspi0`, and asks `kos_grant_mmio`
for the client's window of it. A task that holds none is refused with `-KOS_EACCES`, even if the composition
gives it a use of the path. This client holds it, so `kos_spi_bus_open` runs Stop 4 in its own thread. From
there the calls are the same as before, and the table in the bus sends them to the engine:
`kos_spi_device_open` folds the profile into the client's own handle, and `kos_spi_transfer` is the polled
loop of Stop 8. No frame, no `kos_call`, no context switch, no copy of the payload through the kernel.

What moved, and what that says about the trade:

- **Cost.** The service road costs, per transfer, the framing copies, one call and one reply
  (two context switches) and the kernel's copy of the message both ways. The own-bus road costs the
  register work and nothing else. For a client in a tight cyclic loop, a fieldbus stack for
  instance, that difference is the point of driving the bus itself.
- **Authority.** With the service the client's whole power is one `SIGNAL` capability on one
  endpoint. On its own bus it holds the window (and so may call `kos_periph_enable`), and it
  holds the bus's four pins, which `kos_pinmux_set` will re-mux for it. That is a larger grant
  than "talk to the SPI bus".
- **Faults.** With the service the transaction runs on the driver's stack, between the
  driver's own two chip-select stores. On its own bus it runs in the client, with the
  client's buffer (Stop 11).
- **What stays the same on this chip.** The register isolation. On the K64F the opened DSPI0 slot
  is reachable by every unprivileged thread in both images; both compositions carry the same
  `accepts`. On a chip whose protection unit covers devices, the service would also keep
  the client out of the controller's registers; here it cannot.

The composition says who holds which capability, bus by bus, and the program asks for the one it is written
for. If the two do not agree, the open or the connect fails at once, with an error that says why. One task
may drive one bus and be served another. That is the
[architecture](../reference/architecture.md#driver-packaging-class-versus-service) rule "the
consumer chooses the coupling" seen from the code.

**Try it:** compare the two images and the two tables.

```
$ arm-none-eabi-nm -C $OWN | grep -E ' [Tt] .*(serve_one|bus_thread|kos_spi_transfer|spi::engine::clock)'
00012730 t kickos::spi::engine::clock(kos_spi_device*, unsigned char*, unsigned long, kos_monotonic_t, bool)
00012e70 t kos_spi_transfer
$ arm-none-eabi-size $PROXY $OWN
   text	   data	    bss	    dec	    hex	filename
 103136	   1096	  51808	 156040	  26188	build/frdmk64f/user/apps/frdmk64f/k64dspi/k64dspi
  85084	    752	  31616	 117452	  1cacc	build/frdmk64f/user/apps/frdmk64f/k64dspi/k64dspi_own
```

One copy of the call, the client's, and one engine. No `bus_thread` and no `serve_one`: no task serves anything. In the
emitted table (`build/frdmk64f/kickos_compose/k64dspi_own_system/table.c`), the one task has
`.pin_count = 4`, and its window grants have `.window = 0` and `.window = 1`, places in the client's own
spawn list, where the driver's grants had `KOS_TABLE_NONE`.

**Why, and the contract:** [Reference: bus-service, The client side is the
CLASS](../reference/bus-service.md), [Book: The fast path is the
capability](../book/the-fast-path-is-the-capability-gpio-direct-mmio.md)

### Stop 11: when the client fails
**Where:** `user/include/kickos/sys/spi_service.h`, `serve_loop`; `user/include/kickos/kos.h`,
`serve_transaction_failed`; `kernel/thread/park.cc`, `thread_abort_park`; `kernel/syscall/cap.cc`,
`cap_reply_thread`, `endpoint_rights_dropped`; `system/init/compose/walk.cc`, `Walk::wake`, `Walk::end`

Ask what a broken client can do to the driver when the bus is served. Read it from the driver's
side: everything the client can reach is its `SIGNAL` capability, so everything it can do is
call, or stop calling.

- **A bad buffer.** The proxy builds its message in its own stack buffer, so a bad `buf` faults
  the client in its own `mem_copy`, before any call. A bad buffer passed to `kos_call` directly is
  refused by the kernel at the call with `-KOS_EFAULT`, before the driver sees anything. If the
  reply cannot be copied back into the client's buffer when the driver answers, the reply half of
  the driver's next `kos_reply_recv` answers `-KOS_EFAULT`. That code names the client, not the
  server, and `serve_loop` treats it so: `serve_transaction_failed` returns true for
  `-KOS_EFAULT` alone, and the loop receives again. One client cannot end the service.
- **A malformed request.** Every check in `serve_one` answers with `reply_error`. The driver never
  trusts a length it was sent: it checks the framing fits the message and the total fits the
  class ceiling before it copies.
- **The client dies mid-call.** Its parked thread is unwound by `thread_abort_park`, which leaves
  the driver holding the reply capability (reaching into the driver's table to take it back would
  cross the boundary between the two tasks). The driver's next `kos_reply_recv` resolves the capability in `cap_reply_thread`, finds no caller
  parked on that call, answers the reply half `-KOS_ESRCH`, and, for that code, still runs the
  receive half. The service just takes the next request.
- **The client's capability closes.** It is a `SIGNAL` capability, so closing it does not touch
  the endpoint's receiver count. `endpoint_rights_dropped` acts only when a `WAIT`-bearing
  capability goes.

In this composition one more thing happens: `ends: client`. The client is the task whose end ends
the system. When it exits or faults, `Walk::wake` sees `KOS_TASK_ENDED` on it and calls
`Walk::end`, which shuts the system down with the client's exit status. The driver is stopped with
everything else, but not because of anything the client did to it.

When the client drives the bus itself, the same fault means something else. The transaction runs in the client. If
the client faults inside `kos_spi_transfer`, say on a bad `buf` in the pump loop, it dies between
the `PCOR` store and the `PSOR` store: nothing releases the chip select, and the device on the bus
stays selected. With the service that cannot happen, because the bytes the engine touches are
in the driver's own `msg`, copied there by the kernel, and the transaction finishes before the
reply is sent.

**Try it:** on a board, in a scratch copy of the client, call the endpoint directly with a buffer
the client was not granted, such as the kernel's `kickos::detail::g_instance` (`nm -C $PROXY`
gives `1fff04b0 B kickos::detail::g_instance` on this build):
`kos_call(ep, (void*)0x1fff04b0, 35, 256, KOS_NEVER)`. Expect `-14` (`-KOS_EFAULT`), and the driver to stay
parked: `break kickos::spi::engine::clock` never fires for that call. <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: ipc-call-reply, KOS_SYS_REPLY_RECV (the reply half's failures
are not symmetric)](../reference/ipc-call-reply.md), [09](09-fault-and-kill.md)

### Stop 12: when the driver dies
**Where:** `system/driver/mk64f/k64dspi/k64dspi.cc`, `bus_thread`; `user/src/driver_service.cc`,
`trap`; `kernel/syscall/cap.cc`, `obj_close_protocol` (the `CAP_REPLY` arm), `endpoint_rights_dropped`,
`refuse_senders`; `kernel/include/kickos/endpoint.h`, `endpoint_servable`;
`system/init/compose/walk.cc`, `Walk::wake`, `Walk::death`, `Walk::drop`, `Walk::propagate`

A driver thread that cannot go on does not return or `exit`: it calls `drv::trap`, which executes
an illegal instruction in a loop. Its task then dies by the fault path, the same path
[09](09-fault-and-kill.md) walks for any user fault, so the init is told through its watch. The
bring-up failure in Stop 4 (`kos_spi_bus_open_window` refused) takes that road, and so does the end of
`serve_loop`.

The kernel's teardown of the dying driver closes every capability it held ([09, Stop
7](09-fault-and-kill.md)). Two of them matter to the client.

1. **A reply capability, if the driver died holding a request.** The `CAP_REPLY` arm of
   `obj_close_protocol` finds the parked caller, sets its result to `-KOS_EPIPE` and wakes it.
   EPIPE means "the server died holding your request": the client knows the transaction may have
   half-run.
2. **The endpoint capability with `WAIT`.** It was the only receive-bearing capability (Stop 3:
   the init narrowed its own away). `endpoint_rights_dropped` takes the receiver count to zero.
   The endpoint can still be served, though: the init holds `KOS_CAP_HANDOUT`, the right to seat
   a new receiver. So a caller parked waiting for the driver stays parked, under its own
   deadline, as it would for a busy server, and a new call parks the same way.

Then the init wakes. `Walk::wake` sees `KOS_TASK_DEAD`, kills the task to reclaim it, and calls
`Walk::death`. This composition sets no `restart:` on the driver, so its `restart_max` is 0: the
task goes to the `GONE` phase, and `Walk::drop` closes the init's own capability on the endpoint.
That was the last `HANDOUT`, so no receiver can ever be seated on this endpoint again: it is dead
for good. `endpoint_rights_dropped` calls `refuse_senders`, which answers every parked caller
`-KOS_ECONNREFUSED`, and every later call gets the same answer at once, whatever its deadline. `Walk::propagate` would mark a task still waiting to start on this
service as `DOWN`; the client is already running, so it learns from its calls instead.

What the client sees, through the class, is the kernel's code unchanged: `reply_payload` returns
`rc` when it is negative. So `kos_spi_transfer` returns `-32` (`-KOS_EPIPE`) for the call in
flight, and `-111` (`-KOS_ECONNREFUSED`) afterwards. `read_byte_test` passes it up, the client
prints `[k64dspi] BYTE_TEST attempt N: (xfer ERR rc=-32)`, then
`[k64dspi] LAN9252 BYTE_TEST FAIL: a transfer failed`, and exits 1, which ends the system.

With `restart: { max: 2 }` on the driver task, `Walk::death` puts it back in the `WAITING`
phase instead, the init keeps the endpoint, and the next `Walk::scan` calls `k64dspi_spi_start`
again with the same endpoint. Between the death and the new driver's first receive, callers wait
on the endpoint under their own deadlines, and the new driver takes them in turn. The new driver
thread reopens the controller, which muxes the pins again; the old thread's window went back to the kernel when it died. What does not survive
is a transaction a client had open: the new driver knows nothing of it, and the client's next transfer in it
answers `-KOS_EPIPE` if another client holds the bus by then, or else `-KOS_ETIMEDOUT` at its deadline. Nothing
else is lost. Each request carries the setting of its device,
so the client's old device handle works on the new driver.

A driver that stops replying *without dying* (a wedged pump loop, say) costs its clients their deadlines and no
more: each transfer answers `-KOS_ETIMEDOUT`. Only `kos_spi_device_open` has no deadline, and would wait for
the driver's death.

**Try it:** on a board, start the system, `break kickos::spi::engine::clock`, `continue` to the first
BYTE_TEST, then make the driver fault in place with `set $pc = kickos::driver::trap` and
`continue`. Expect the client to print `xfer ERR rc=-32` and the FAIL verdict.
<!-- unverified: needs a FRDM-K64F -->

Statically, the driver's exits in the image: `bus_thread` calls `trap` after a failed bus open and
after `serve_loop` returns.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn $PROXY \
    --disassemble='(anonymous namespace)::bus_thread(void*)' | grep -E '\bbl\b'
   14f8c:	bl	15120 <kos_spi_bus_open_window>
   14f9a:	bl	13a5c <ksnprintf>
   14fa0:	bl	13188 <kos_print>
   14fa4:	bl	15b1e <kickos::driver::trap()>
   14fac:	bl	13188 <kos_print>
   14fb6:	bl	12922 <memset>
   14fcc:	bl	13130 <kickos_monotonic_now>
   14fdc:	bl	133c0 <kos_spi_end>
   1501c:	bl	130fc <kos_reply_recv>
   15030:	bl	133f4 <kos_spi_bus_close>
   15058:	bl	14d66 <kickos::spi::serve_one(kos_spi_bus*, kickos::spi::Hold&, unsigned long, unsigned char*, unsigned int)>
```

(There is one `trap` call: after `kos_spi_bus_close` the code branches back to it. Between `kos_reply_recv`
and `kos_spi_bus_close` sit `cmn.w r0, #14` and a `beq`: that is `serve_transaction_failed`, the
`-KOS_EFAULT` test of Stop 11, which loops back to receive instead. The `adds r0, #110` after it is the test for
`-KOS_ETIMEDOUT`, the end of a transaction's time.)

**Why, and the contract:** [Reference: ipc-call-reply, the death matrix](../reference/ipc-call-reply.md),
[09, Stops 7 to 9](09-fault-and-kill.md), [Book: Synchronous call/reply](../book/synchronous-call-and-reply.md)

## The same contract on another engine

The XMC4800 Relax Kit has a bus service of the same shape: `xmcssc`
(`system/driver/xmc4800/xmcssc/xmcssc.cc`, engine `spi_usic.cc`), with an application of two
images of one source, `xmcssc` and `xmcssc_own` (`user/apps/xmc4800-relax/xmcssc/`, `systems/proxy.yaml`
and `systems/local.yaml`). Its `bus_thread` opens the bus through the same class, calls the same
`spi::serve_loop`, and is checked by the same `spi::desc_ok`; a client sends
it the same bytes. What differs is all below the class. The engine drives a USIC channel in SSC
mode, not a DSPI. It is **interrupt-paced**: its descriptor claims a line (`LINES irq:edge`) and
gives the thread a notification and the line capability beside the endpoint, so the engine sleeps
in a notification wait between FIFO events, the road [07](07-interrupt-to-a-driver.md) walks. Its
chip select is the controller's own `SELO0`, which the board file names as `selo0` where the K64F's names a
pin. The client says chip select 0 on both. And its protection unit covers devices, so its
composition needs only `accepts: [coarse_gate]` (USIC0's two channels share one gate, and the
kernel's console is channel 0): the window there is enforced per thread. Same wire, same loop,
same client; a different engine and a different isolation ceiling.

## Where to next

- [05 - Call and reply](05-call-and-reply.md): the rendezvous under every bus call.
- [07 - An interrupt to a driver](07-interrupt-to-a-driver.md): the interrupt-paced road the
  XMC4800 engine takes.
- [08 - Spawn and caps](08-spawn-and-caps.md): the spawn and the delegated capabilities of Stops 3
  and 5.
- [09 - Fault and kill](09-fault-and-kill.md): the teardown behind Stop 12.
- [Reference: bus-service](../reference/bus-service.md): the full wire contract, the DSPI0
  register map, and the neutrality notes (where the two engines differ).
- [Book: Peripheral isolation and the hardware
  ceiling](../book/peripheral-isolation-and-the-hardware-ceiling.md): why the K64F needs
  `accepts` at all.

## Exercises

1. **Give the driver restarts.** Copy `proxy.yaml`, add `restart: { max: 2 }` under the driver's
   `priority: 12`, and run `kickos_compose admit` on it as in Stop 1. Predict whether admission
   accepts it (it does), then predict what `restart_max` the emitted table carries and what a
   client calling during the gap sees (Stop 12).
2. **Two holders.** In a copy of `proxy.yaml`, give the client `devices: [/raw/dspi0]` too (with
   the same `accepts`). Predict the admission's answer before running it. It refuses, with a
   line ending in ``ownership.device: task `client` holds `/raw/dspi0`, which task `k64dspi`
   holds on line 13``: a device window has one holder, whichever road its owner takes.
3. **Count the copies.** For the 7-byte BYTE_TEST, count every copy of the payload bytes in the
   service: in the proxy, in the kernel, in `serve_one`, back. Then count them in
   `k64dspi_own`. Check your count against the `mem_copy` calls in `objdump` of the proxy's `transfer`
   and of the engine's.
