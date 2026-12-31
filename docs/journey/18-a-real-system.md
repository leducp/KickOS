<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# 18. A real system: an SPI bus service and its client

Chapters 01 to 09 each followed one mechanism on its own: the boot, a syscall, a call and its
reply, an interrupt reaching a driver, a spawn with its capabilities, a fault. This chapter puts
them together around one real driver and one real user of it. The driver is `spi`, the SPI bus service
KickOS ships, on the NXP FRDM-K64F board: an unprivileged program that owns the chip's DSPI0
controller and clocks bytes on the SPI bus for whoever asks. The user is a small application,
`k64dspi`, that reads a test register of a LAN9252 EtherCAT chip on the bus.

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
- **The driver** (`system/service/spi/spi.cc`): a program with a `main`, which opens the bus and speaks the
  wire. It owns no register code of its own, and is the same on every board with an SPI engine.
- **The engine** (`system/driver/mk64f/spi_dspi.cc`): the DSPI register work, written
  once, for whichever task holds the controller.
- **The SPI class** (`user/include/kickos/driver/spi.h`): three ways to a bus, and the calls on one.
  `kos_spi_bus_open` (by name) and `kos_spi_bus_open_window` (by the place of a window) open a bus the task
  drives itself, as the driver does. `kos_spi_bus_connect` reaches one another task serves. Then
  `kos_spi_device_open`, `kos_spi_transfer` and `kos_spi_bus_close` work on either. So do `kos_spi_cs_find`, which
  finds a chip select by its name, and `kos_spi_begin` and `kos_spi_end`, which hold the chip select across several
  transfers. This client uses none of those three.
- **The opens** (`system/driver/front/spi_front.cc`): they bring the engine up and record it in the bus.
- **The proxy** (`user/src/spi_connect.cc`): the connect, and the code that turns a call into a message to
  the service.
- **The calls** (`user/src/spi_calls.cc`): each goes to the engine or to the proxy, whichever the bus
  records.
- **The wire format** (`user/include/kickos/sys/bus.h`): the request and reply structs.
- **The client** (`user/apps/frdmk64f/k64dspi/main.cc`): `main`.

No emulator in this tree models the K64F, so nothing in this chapter was run under gdb. Two kinds
of Try-it follow. The static ones read the linked images with `arm-none-eabi-nm` and
`arm-none-eabi-objdump` from the KickOS toolchain, or run the composition tool on the host; they
were all checked on the build below, and the addresses come from them. The live ones need a
FRDM-K64F with a debugger attached, and are marked unverified.

`k64dspi` is built only on an enforcing build (its source stops with `#error` without one), so
the preset is `frdmk64f`, not `frdmk64f-flat`. One configure builds both images: `k64dspi`, the
driver and its client, and `k64dspi_own`, the client driving the controller itself (Stop 10).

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
    program: spi
    args: [/dev/spi0, /dev/spi0]
    devices: [/raw/dspi0, /raw/gpio/2]
    accepts: [coarse_gate, device_not_isolated]
    serves: /dev/spi0
    priority: 12
    budgets: { threads: 1 }

  - name: client
    program: main
    priority: 9
    uses: [{ path: /dev/spi0, chip_selects: [PTC4, none], rights: [transfer] }]
```

Read it line by line, because every grant in the rest of the chapter starts here.

- `program: spi` names a program KickOS ships. There is no other kind of task here: the driver has a `main`, as
  the client has. `args` is what that `main` reads: the bus it opens, by its name in the board file, and the path
  it serves. The two may be the same, as here, or not.
- `devices: [/raw/dspi0, /raw/gpio/2]` grants the driver the **register window** of DSPI0, and that of
  GPIO port C, where the bus's chip select is. The chip file gives
  that device its address and size: `dspi0: { window: [0x4002C000, 0x40], ... }`. A window is a
  range of device addresses a task is allowed to reach, and a window's path is always under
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
- There is **no interrupt line** anywhere. This engine polls the controller's FIFOs (Stop 8), so it needs none.
  On a chip whose engine sleeps, the driver's entry has `watches: [/dev/spi0]`.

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
/tmp/noaccepts.yaml:14: enforcement.coarse-gate: task `k64dspi` holds `/raw/dspi0`, which the
  0x1000-byte aips_slot of chip `mk64f` opens with what sits beside it, so it needs `coarse_gate`
  in its `accepts`
/tmp/noaccepts.yaml:14: enforcement.device-not-isolated: task `k64dspi` holds `/raw/dspi0`, a
  device window the unit of chip `mk64f` does not see, so it needs `device_not_isolated` in its
  `accepts`
/tmp/noaccepts.yaml:14: enforcement.device-not-isolated: task `k64dspi` holds `/raw/gpio/2`, a
  device window the unit of chip `mk64f` does not see, so it needs `device_not_isolated` in its
  `accepts`
kickos_compose: 3 refusal(s) in 1 composition(s) read
```

The tool exits with code 3, which the configure step turns into a fatal error. The same composition
on a chip whose protection unit covers devices (the XMC4800, at the end of this chapter) needs
neither word.

**Why, and the contract:** [Book: Peripheral isolation and the hardware
ceiling](../book/peripheral-isolation-and-the-hardware-ceiling.md),
[Reference: architecture, Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit)

### Stop 2: the build turns the composition into a table, and picks the code
**Where:** `user/apps/CMakeLists.txt`, `kickos_app_system`; `cmake/compose.cmake` (the
`kickos_compose emit` step); `tools/compose/kickos_compose/emit.py`, `build`, `render`;
`kickos_shipped_program`; `cmake/kickos.cmake`, `kickos_add_class_engines`, `kickos_select_class_backend`,
`kickos_link_class_backends`; `system/driver/mk64f/CMakeLists.txt`; `system/service/spi/CMakeLists.txt`;
`system/driver/front/spi_front.cc`; `user/src/spi_connect.cc`

The application's `CMakeLists.txt` picks the composition (`kickos_app_system(k64dspi COMPOSITION
systems/proxy.yaml)`), and the configure step runs `kickos_compose emit` on it. `build` in
`emit.py` walks the admitted tasks and makes one **task entry** per task and one **grant entry**
per thing a task holds; `render` writes them as C, into
`build/frdmk64f/kickos_compose/k64dspi_system/table.c`. That table is linked into the image as
`kickos_table`, and the init walks it at boot ([01, Stop 16](01-power-on.md)).

Six grants come out of this composition. The driver gets a `KOS_GRANT_WINDOW` for DSPI0 (base
`0x4002C000`, size `0x40`), one for the GPIO port, a `KOS_GRANT_ENDPOINT_SERVE` with
`cap_slot = KOS_SPAWN_DELEGATED_CAP0 + 0`, the index in its handle table where its capability will land, and a
`KOS_GRANT_HOLD_SERVE` at `+ 1`. The client gets a `KOS_GRANT_ENDPOINT_USE` and a `KOS_GRANT_HOLD_USE`, at the same
two places of its own table.

The second endpoint of each is the **hold endpoint**. The composition never names it. The client's use lists
`chip_selects`, and that is what makes `/dev/spi0` a bus to the tool. A client that holds the bus for several
transfers sends them there, while the others wait on the first ([bus-service](../reference/bus-service.md), *A
transaction of several transfers*). The tool draws one more thing from it: the task that serves a bus must hold
the GPIO port of each chip select the board wires to it. Leave `/raw/gpio/2` out, and the build refuses the
composition and names it.

The build also decides **which code each program carries**. The chip's `CMakeLists.txt` has one line for the bus:

```cmake
kickos_add_class_engines(spi SOURCES spi_dspi.cc CLASS kickos_class_mk64f REGDIR arch/arm/chip/mk64f)
```

It builds an archive of the engine and the opens, and makes it the board's SPI class with
`kickos_select_class_backend`. A program that drives a bus itself names the class
(`kickos_link_class_backends(k64dspi_own spi)`, Stop 10) and gets that archive. The `spi` program is compiled once,
as an object with no engine in it. When a composition says `program: spi` and the project has no such target,
`kickos_shipped_program` makes one: that object, linked with the class of the same name. The client here drives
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
$ arm-none-eabi-nm -C $PROXY | grep -E ' t (kos_spi_|main|kickos::spi::(engine::clock|proxy.*transfer))' | sort
00012a98 t main
00012fcc t kos_spi_bus_open_window
0001304c t kos_spi_bus_open
000133c0 t kickos::spi::engine::clock(kos_spi_device*, unsigned char const*, unsigned char*, unsigned long, kos_monotonic_t, bool)
000139d4 t kos_spi_cs_find
00013a06 t kos_spi_device_open
00013a38 t kos_spi_transfer
00013b14 t kos_spi_begin
00013b90 t kos_spi_end
000150d8 t main
000154e4 t kos_spi_device_open
00015514 t kos_spi_transfer
00015872 t kickos::spi::proxy::(anonymous namespace)::transfer(kos_spi_device*, unsigned char const*, unsigned char*, unsigned long, kos_monotonic_t)
0001595c t kos_spi_bus_connect
```

Each task has its own copy of the code it runs, its `main` first. The driver's comes first in memory and the
client's after it, each in a section of its own that the Try-its below name with `-j`. The
calls both tasks make are there twice, and `kos_spi_begin` once: only the driver calls it. The engine is
there once, in the driver, and the proxy once, in
the client: each source says which way it goes to the bus, so the linker leaves the other way out.

**Why, and the contract:** [Reference: bus-service, the `spi` program and the client
side](../reference/bus-service.md), [Reference: architecture, Driver packaging: class versus
service](../reference/architecture.md#driver-packaging-class-versus-service)

### Stop 3: the init makes the endpoint, then creates the driver task
**Where:** `system/init/compose/walk.cc`, `Walk::run`, `Walk::boot`, `Walk::scan`, `Walk::create`;
`kernel/syscall/syscall_thread.cc`, `task_create_call`; `system/service/spi/spi.cc`, `main`

The init is the first unprivileged program; it holds every authority bit and hands them down
([08, Stop 4](08-spawn-and-caps.md)). `Walk::run` is three steps in a loop: `boot` once, then
`scan` (start what can start) and `wake` (sleep until a task changes state).

`Walk::boot` creates the endpoint before any task exists, one for every task with a `KOS_GRANT_ENDPOINT_SERVE`,
and a second one where the task also has a `KOS_GRANT_HOLD_SERVE`. Then it **narrows** its own capability on it
to `KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT`: the init can call, can pass the capability on, and can
hand out the rights it no longer holds, but it can never receive. So the driver will be the endpoint's only
receiver. That matters again in Stop 12.

`Walk::scan` goes through the tasks in file order. The driver uses nothing, so it starts first.
`Walk::create` turns its grants into one `kos_task_create`: a capability on each of the two endpoints with
`KOS_CAP_WAIT` alone (the init can hand out a right it does not hold because it kept
`KOS_CAP_HANDOUT`), the two windows, the task's pins and its `args`. The kernel seats the window
`{0x4002C000, 0x40}` in the task's region set, records the task as the holder of each pin and
starts the entry thread at priority 12. The walk then arms its watch.

That thread runs the program's `main`, along the path [08](08-spawn-and-caps.md) walks from Stop 8 on. It is an
ordinary one:

```cpp
int main(int argc, char** argv)
{
    if (argc != 3)
    {
        end(-KOS_EINVAL);
    }
    Service service;
    service.start(argv[1]);
    service.run(argv[2]);
}
```

`argv[0]` is the task's name, as in any program. `end` is `exit` with the errno as the status, so a driver that
cannot start says why in the init's report.

**Try it:** on a board, `break main` stops in the driver first. `p argc` and `p argv[1]`: expect `3` and
`"/dev/spi0"`. <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: bus-service, The `spi` program](../reference/bus-service.md),
[01, Stop 16](01-power-on.md) (the init reading its table), [08, Stop 4](08-spawn-and-caps.md)
(the init handing authority down)

### Stop 4: the driver brings DSPI0 up
**Where:** `system/service/spi/spi.cc`, `start`; `system/driver/front/spi_front.cc`, `kos_spi_bus_open`;
`system/driver/front/class_name.h`, `resolve`; `system/driver/mk64f/spi_dspi.cc`, `bus_open_window`,
`chip_selects_open`, `pins_mux`; `kernel/syscall/syscall.cc`, the `KOS_SYS_PERIPH_ENABLE` arm;
`kernel/syscall/syscall_mem.cc`, `caller_device_window`; `arch/arm/chip/mk64f/chip_mk64f.cc`,
`arch_periph_enable`

The driver is unprivileged, at priority 12, and its task holds two windows and two capabilities. Its first act is the bus
bring-up, through the class:

```cpp
        void start(char const* name)
        {
            int32_t const opened = kos_spi_bus_open(&bus_, name, nullptr);
            if (opened != 0)
            {
                end(opened);
            }
        }
```

`kos_spi_bus_open` looks the name up in the board's devices, and asks for this task's window of the device it is
over (`resolve`). A task that holds none is refused `-KOS_EACCES`. Then it looks for the event of the bus, what its
interrupt raises in this task (`event_arm`). This task watches nothing, so there is none, and this engine polls: it
asks for none. An engine that waits for its interrupt would refuse here, `-KOS_EACCES`.

The task holds the window, so this is its **own bus**: the open goes to the engine, and when the engine
accepts it, stores in the bus a pointer to a small constant table of the engine's functions. Every later
call on this bus goes through that table. The engine does four things, in this order:

1. **Chip selects released** (`chip_selects_open`). For each chip select the board wires to this bus,
   it opens the pin through the GPIO class (`kos_gpio_open_window`), as an output that starts at 1.
   The engine finds the window of the pin's port in its task's list, and the open answers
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
   whether the place the call names holds a device window in the list the calling task was created with. No authority bit is
   involved. If it does, `arch_periph_enable` sets `reg::sim::SCGC6_SPI0` in the SIM's `SCGC6`
   clock-gate register, then clears the supervisor-protect bit of DSPI0's bridge slot
   (`reg::aips::pacr_of`, `reg::aips::pacr_sp_bit`, slot 44), clock first, so the
   slot is never open on an unclocked block.
4. **Enable the controller** (`stop`, two `MCR` stores). It resets disabled and halted. The first store enables
   it as a master, still halted, and the second, once `SR.TXRXS` says that it is stopped, flushes both FIFOs. A driver
   that died may have left a frame on the wire, which the wait lets finish. The controller stays stopped until a
   transfer.

On this chip the window grant has no effect on the bus itself (the SYSMPU never sees it), but it is the only
thing that lets this task call `kos_periph_enable`. So the composition grants it all the same. And once the
slot is open, it is open for every unprivileged thread on the chip, which is exactly what `coarse_gate` and
`device_not_isolated` accepted in Stop 1.

**Try it:** the bring-up's calls, in the image.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn -j .kickos_image1_text $PROXY \
    --disassemble='kickos::spi::engine::bus_open_window(kos_spi_bus*, unsigned long, char const*, kos_spi_bus_config const*)' \
    | grep -E 'bl\b|str\b'
   131b8:	bl	1393c <kos_window_get>
   1320c:	str	r3, [sp, #12]
   13220:	str	r3, [sp, #16]
   13230:	bl	1393c <kos_window_get>
   13252:	str	r3, [sp, #0]
   1325c:	bl	138da <kos_gpio_open_window>
   1327e:	bl	139fc <kos_periph_enable>
   1328a:	bl	13174 <(anonymous namespace)::stop(unsigned int)>
   13290:	str.w	r7, [r8, #4]
   13298:	str.w	r5, [r8, #20]
   132aa:	bl	13952 <kos_pinmux_set>
$ arm-none-eabi-objdump -d --no-show-raw-insn -j .kickos_image1_text $PROXY --disassemble=kos_periph_enable | grep -E 'movs|bl'
   139fe:	movs	r3, #0
   13a08:	movs	r0, #39	@ 0x27
   13a0a:	bl	13fb8 <arch_syscall>
```

The two stores through `r8`, after `stop` returns, are among those that fill the `kos_spi_bus`
struct, the base in `r7` one of them. It was cleared before the engine was called, so a refusal leaves it
closed. The two `MCR` writes are in `stop`. The compiler placed the pins at the end, though
they are muxed before `kos_periph_enable`. `39` is `KOS_SYS_PERIPH_ENABLE`.

On a board: `break arch_periph_enable`, `continue`,
`p/x base` (expect `0x4002c000`), `finish`, and `x/wx 0x40000044` to read the slot's `PACR`
register after the clear (bit 14 should be 0). <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Book: Authority from possession or from
identity](../book/authority-from-possession-or-from-identity.md), [Reference: bus-service, K64F
DSPI0 register map](../reference/bus-service.md)

### Stop 5: the driver parks in its receive, and the init starts the client
**Where:** `system/service/spi/spi.cc`, `run`; `kernel/task/task.cc`,
`task_note_receive`; `system/init/compose/walk.cc`, `Walk::wake`, `Walk::startable`,
`Walk::serving`, `Walk::create`

The bus is open. The driver enters `run` and never leaves it while the system runs:

```cpp
            kos_reply_t client = KOS_REPLY_NONE;
            size_t answer = 0u;
            while (true)
            {
                // ... the end of a client's transaction whose deadline passed
                struct kos_reply_recv_opts opts;
                kos_reply_recv_opts_init(&opts, every, 0u, KOS_NEVER);
                if (held())
                {
                    // The other clients wait on the first endpoint, in the kernel's queue.
                    kos_reply_recv_opts_init(&opts, hold, 0u, until_);
                }
                int32_t const n = kos_reply_recv(client, msg, kos_call_lens_pack(answer, sizeof(msg)), &opts);
                // ...
                        answer = serve(opts.info.badge, msg, static_cast<size_t>(n));
                        client = opts.info.reply_to;
            }
```

`kos_reply_recv` is the fused "reply to the last caller, then wait for the next one" syscall. On
the first pass there is no caller yet (`client` is `KOS_REPLY_NONE`), so it only waits, on the
endpoint `every`, which `kos_find_served("/dev/spi0", &every)` found in the slot the task's create
put it in. The thread parks ([05, Stop 3](05-call-and-reply.md)). This client opens no transaction, so
`held()` is never true here and the loop stays on that endpoint. The open transaction is the one thing the driver
remembers from a request to the next: it keeps nothing of its clients or of their devices.

Parking is also the driver's signal that it is ready, as it is for any program that serves a path. The
declaration names the endpoint as the task's ready one, so the first time a member of the task waits on it,
`task_note_receive` marks the task ready and raises the init's watch bit. The init, asleep in `Walk::wake`,
reads the task's state, sees `KOS_TASK_READY`, and records it.

On the next `Walk::scan`, `Walk::startable` lets the client start: every task it `uses` is now `serving`. This
is what the composition's `uses:` line buys. A client is never started against an endpoint nobody receives on,
so its first call cannot meet an empty endpoint. `Walk::create` turns each of its two grants into a delegated
capability: source a copy of the init's endpoint capability that carries the client's badge, rights mask
`KOS_CAP_SIGNAL`, landing at slots `KOS_SPAWN_DELEGATED_CAP0 + 0` and `+ 1`. The client cannot receive on either
endpoint, and since its copies carry no `KOS_CAP_TRANSFER`, it cannot pass them on.

**Try it:** in the image, `start`, `run` and `serve` are inlined into the driver's `main`: the disassembly in Stop 12
shows it calling `kos_spi_bus_open`, then `kos_reply_recv`. On a board,
`break kickos::task_note_receive`, `continue`: the first stop is the driver's first
receive (nothing else in this system receives on a watched endpoint). Then `break main`,
`continue`, and `p *kos_self()` to see the client's table entry (`priority = 9`, `cap_grant_count = 2`).
<!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: Synchronous call/reply IPC](../reference/ipc-call-reply.md)
(`KOS_SYS_REPLY_RECV`), [08, Stop 4](08-spawn-and-caps.md), [09, Stop 9](09-fault-and-kill.md)
(the watch)

### Stop 6: the client connects to the bus through the SPI class
**Where:** `user/apps/frdmk64f/k64dspi/main.cc`, `main`, `open_device`;
`user/src/spi_connect.cc`, `kos_spi_bus_connect`, `device_open`, `request`, `ask`; `user/src/grant_lookup.cc`,
`kos_find_endpoint`; `user/src/spi_calls.cc`

The client connects to the bus by the path the composition used:

```cpp
        int32_t const brc = kos_spi_bus_connect(bus, "/dev/spi0");
```

The call says that another task serves the bus, so the reader knows what comes with it: each call is a
round trip to that task, which may have other clients. `kos_find_endpoint` looks for a use of that path
among the grants of the client's own declaration, which `kos_self()` names, and gives its `cap_slot`. There
is no kernel call: the slot was decided at build time. A path of the composition that the client has no use
of is refused with `-KOS_EACCES`, and one nobody serves with `-KOS_ENOENT`. Nothing else is tried: a client
that held DSPI0's window would get the same answers, and would call `kos_spi_bus_open` instead.

The connect records the capability in the bus's `ep` and, as the open did in Stop 4, a pointer to a table of
functions: here the proxy's. `kos_spi_device_open` and `kos_spi_transfer` go through that pointer. One
program may hold a bus of each kind, and a function that is handed an open bus works on either, within the limits of
a served one (Stop 7).

So `open_device`'s two class calls end like this:

- **`kos_spi_bus_connect`** sends nothing. Bringing the controller up belongs to whoever holds its window,
  and that was done in Stop 4.
- **`kos_spi_device_open`** asks for a device: SPI mode 0, 8-bit words, 10 MHz, on the board's chip select 0,
  which is `PTC4`. (`kos_spi_cs_find(&bus, "PTC4", &cs)` would give that 0 for the name.) The proxy sends it as a
  `KOS_BUS_OP_CONFIG` request, a `kos_bus_req` header of 12 bytes and nothing else (`request` writes `proto = KOS_BUS_SPI`, `op`, `device = 0`, the rate, the mode and the word
  size). It calls with `kos_call(ep, buf, 12, 20, KOS_NEVER)`. The driver tries the setting on its own engine
  (Stop 8 shows how
  it dispatches) and replies the bit clock the controller will really run at; the proxy
  stores that in `d->hz` and returns it. The class contract forbids echoing the request back: if
  the far side reports 0 Hz, the proxy returns `-KOS_EIO`.

The setting itself lives in the client's `kos_spi_device`, `prog[0]` holding the rate that was asked. Each
transfer carries it again, so the driver has nothing to remember and no client can disturb another's.

**Try it:** what the client's entry calls.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn -j .kickos_image2_text $PROXY --disassemble=main | grep -E '\bbl\b' | head -8
   150e2:	bl	1595c <kos_spi_bus_connect>
   150f2:	bl	16194 <ksnprintf>
   150f8:	bl	15474 <kos_print>
   15114:	bl	154e4 <kos_spi_device_open>
   1512a:	bl	16194 <ksnprintf>
   15130:	bl	15474 <kos_print>
   1514c:	bl	15438 <kickos_monotonic_now>
   15176:	bl	15514 <kos_spi_transfer>
```

On a board: `break kos_spi_device_open`, `continue`, `finish`. Expect the return value in `$r0` to
be 0: the achieved rate is in the handle, `dev.hz`. With the core at 120 MHz the DSPI runs off a 60 MHz bus clock, and a 10 MHz
request divides exactly (`/3` then `/2`), so expect `10000000`, and the client's line
`[k64dspi] device open rc=0 achieved=10000000 Hz`. <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: bus-service, One setting per task and device, and the client
side](../reference/bus-service.md)

### Stop 7: the proxy frames a transfer
**Where:** `user/apps/frdmk64f/k64dspi/main.cc`, `read_byte_test`; `user/src/spi_connect.cc`,
`transfer`; `user/src/spi_calls.cc`, `kos_spi_transfer`; `user/include/kickos/driver/spi.h`,
`KOS_SPI_SERVED_LEN_MAX`, `KOS_SPI_SERVED_DEADLINE_MAX_MS`

The client's test reads the LAN9252's `BYTE_TEST` register: a command byte `0x03`, a 16-bit
address `0x0064`, then four bytes clocked in, all under one chip-select assertion. SPI is full duplex: every
clock edge sends one bit and receives one, so that is one transfer of 7 bytes. `kos_spi_transfer(dev, tx, rx, len,
until)` takes a buffer to send from and one to receive in, and the two may be the same, as here: it holds the bytes
to send on entry and the bytes received on return. The register's value is in the last four bytes.

The proxy's transfer:

```cpp
    unsigned char msg[KOS_EP_MSG_MAX];
    struct kos_bus_req const req = request(KOS_BUS_OP_XFER, d);
    mem_copy(msg, &req, sizeof(req));
    size_t const framing = put_deadline(msg, sizeof(req), until);
    if (tx != nullptr)
    {
        mem_copy(msg + framing, tx, len);
    }
    // ... else zeros
    int32_t const got = reply_payload(msg, kos_call(ep, msg, framing + len, sizeof(msg), until), &off);
```

The message is `kos_bus_req` (12 bytes), the deadline (8 bytes), then the 7 payload bytes: 27 bytes in all. The reply
capacity is the whole 256-byte buffer, `KOS_EP_MSG_MAX`. `until` is there twice. In the call it ends the client's wait,
for its turn and for the answer. In the message it tells the driver when to give up on the bytes, so that a client that
has gone does not keep the bus from the others.

Before any of that, `kos_spi_transfer` in `user/src/spi_calls.cc` checks the arguments **here, in the client**. On a
served bus it refuses a `len` above `KOS_SPI_SERVED_LEN_MAX` with `-KOS_EMSGSIZE`. That is 236 bytes: 256 minus the 20
of framing. It is checked on the client side because a transfer larger than a message has no message to be refused in.
It also refuses a deadline more than a second out, `KOS_NEVER` included, with `-KOS_EINVAL`: the other clients
wait for this one. On a bus of its own the client has neither limit, for nobody waits behind it.

**Try it:** the proxy's transfer, in the image.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn -j .kickos_image2_text $PROXY \
    --disassemble='kickos::spi::proxy::(anonymous namespace)::transfer(kos_spi_device*, unsigned char const*, unsigned char*, unsigned long, kos_monotonic_t)' \
    | grep -E '\bbl\b'
   158a8:	bl	155f0 <mem_copy(void*, void const*, unsigned int)>
   158b6:	bl	155f0 <mem_copy(void*, void const*, unsigned int)>
   158da:	bl	155f0 <mem_copy(void*, void const*, unsigned int)>
   15900:	bl	1539c <kos_call>
   1590a:	bl	15606 <kickos::spi::proxy::(anonymous namespace)::reply_payload(unsigned char const*, long, unsigned int*) [clone .constprop.0]>
   15920:	bl	15438 <kickos_monotonic_now>
   1594a:	bl	155f0 <mem_copy(void*, void const*, unsigned int)>
```

Three copies in (header, deadline, payload), the call, the reading of the reply's header, then the copy of the
received bytes back out. The clock is read only after a refusal inside a transaction. The proxy has no register
access at all.

On a board: `break kos_call`, `continue` twice (the first stop is the CONFIG of Stop 6), then
`p $r2` and `p $r3`. Expect `27` and `256`. <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: bus-service, Framing and the inline budget, The
payload](../reference/bus-service.md)

### Stop 8: the call carries it, and the driver runs the transaction
**Where:** `user/src/syscall_stubs.cc`, `kos_call`, `kos_call_generic`; `kernel/syscall/syscall_ipc.cc`,
`endpoint_call`, `endpoint_reply_recv`; `system/service/spi/spi.cc`, `serve`, `admit`, `transfer`;
`system/driver/front/spi_front.cc`, `transfer`; `system/driver/mk64f/spi_dspi.cc`, `select`, `clock`,
`release`; `arch/arm/chip/mk64f/class/dspi_class.cc`, `dspi_rx_count`

`kos_call` has two roads. The Cortex-M build has a register fastpath for small calls: if both the
message and the reply capacity fit in `KOS_CALL_REG_BYTES` (20), the payload travels in registers
through `KOS_SYS_CALL_REG` ([05, Stop 11](05-call-and-reply.md)), as long as the call has no deadline. A
CONFIG of 12 bytes fits. A transfer never does: its reply capacity is 256. So it
takes `kos_call_generic`, the `KOS_SYS_CALL` syscall, and the path [05](05-call-and-reply.md)
walks from Stop 4 to Stop 8: the kernel finds the driver parked in its receive, copies the 27
bytes straight into the driver's `msg`, tells the driver the call's **reply address**,
parks the client and switches to the driver.

The client runs at priority 9 and the driver at 12, so the driver already outranks its caller.
The priority the call lends ([05, Stop 6](05-call-and-reply.md)) changes nothing here; it matters
when a higher-priority client calls a lower-priority service.

The driver wakes in `kos_reply_recv` with `n = 27` and the reply address in
`opts.info.reply_to`, and calls `serve`. `admit` checks the header (`proto`, `op`), and that the request's
badge grants the chip select it names (`select_granted`) and the right it needs (`kos_badge_grants`): a request
naming a chip select the composition did not give this client is answered `-KOS_EACCES` before anything else of it is
read. `serve_any` then makes a device handle from the setting in the request, with the class's own
`kos_spi_device_open`. `transfer` reads the deadline and checks it once more, a client being free to write its message
itself: the driver's bus is its own, where the class would take any. The length of the payload is what is left of the
message. It moves the payload down to just after where the 4-byte reply header will go, and runs the transfer on that
handle:

```cpp
    unsigned char* const data = msg + sizeof(struct kos_bus_rsp);
    memmove(data, msg + framing, len);
    rc = kos_spi_transfer(dev, data, data, len, until);
```

The handle is on the driver's own bus, whose table holds the `transfer` of `spi_front.cc`: `select`, `clock`,
`release`, three steps the engine offers apart so that a transaction can run the middle one several times.
`select` makes sure the controller is stopped, writes the device's `CTAR0` word (each transfer re-applies its own
setting, because the controller has one live register for all devices), releases the halt, and asserts the chip select
with one store to the pin's GPIO `PCOR` (clear) register. `clock` pumps the bytes. `release` halts the controller, waits
for `SR.TXRXS` to say that the frame on the wire has ended, flushes the FIFOs, and raises the chip select with one store
to `PSOR`:

```cpp
    while (popped < len)
    {
        // ... the deadline, once in 256 turns
        bool moved = false;
        if (kickos::mk64f::driver::dspi_rx_count(win) > 0u)
        {
            byte_in(rx, popped, r32(win + POPR_OFFSET));
            popped++;
            moved = true;
        }
        if (pushed < len and (pushed - popped) < RX_FIFO_DEPTH
            and ((r32(win + SR_OFFSET) >> 12) & 0xFu) < TX_FIFO_DEPTH)
        {
            r32(win + PUSHR_OFFSET) = byte_out(tx, pushed);
            pushed++;
            moved = true;
        }
        // ... a poll that moved nothing counts toward the bound, at which the engine
        // returns -KOS_EIO
    }
```

This is a **polled** transaction: the driver spins on the FIFO counters, it does not
sleep on an interrupt. The spin is bounded: a frame that never completes (the module halted, a
received byte lost) ends the transfer once a count of polls has moved no byte, with `-KOS_EIO`. One that is
only slow goes on to its end, or to its deadline, with `-KOS_ETIMEDOUT`. The controller's FIFOs are 4 deep each way.
Each turn of the loop first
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
line. The XMC4800 engine at the end of this chapter takes that interrupt-paced road.

**Try it:** the driver's copy of the engine, in the image.

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn -j .kickos_image1_text $PROXY \
    --disassemble='kickos::spi::engine::clock(kos_spi_device*, unsigned char const*, unsigned char*, unsigned long, kos_monotonic_t, bool)' \
    | grep -E 'str\s.*\[r6|r6, #56|0xc000|bl\b'
   1349a:	bl	130f8 <(anonymous namespace)::frame_bus_clocks(unsigned long)>
   134ce:	bl	135b0 <kickos::mk64f::driver::dspi_rx_count(unsigned int)>
   134e0:	bl	139d0 <kickos_monotonic_now>
   134f6:	ldr	r1, [r6, #56]	@ 0x38
   13512:	ands.w	r1, r1, #49152	@ 0xc000
   1351c:	str	r0, [r6, #52]	@ 0x34
```

`r6` is the window base. `#56` (`0x38`) is `POPR_OFFSET` and `#52` (`0x34`) is `PUSHR_OFFSET`. The compiler
turned `((SR >> 12) & 0xF) < 4` into a test of bits 14 and 15. The clock is read for the deadline. No store here
halts the controller or touches the chip select: that is `select` before it and `release` after it, which follows a
refusal too.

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
**Where:** `system/service/spi/spi.cc`, `serve` (its tail) and `run`; `kernel/syscall/syscall_ipc.cc`,
`endpoint_reply_recv`; `user/src/spi_connect.cc`, `reply_payload`

`serve` writes a `kos_bus_rsp` over the start of the same buffer: `status = 0`, `len = 7`,
followed by the 7 received bytes already in place. It returns 11, the reply's length. The reply is
not sent from `serve`: `run` keeps the reply address and the length, and sends them
as the first half of its next `kos_reply_recv`. One syscall answers this client and waits for the
next one. The kernel copies the 11 bytes into the client's `msg` (a call is in place: the reply
lands in the buffer the request left from), wakes the client and
parks the driver ([05, Stop 8](05-call-and-reply.md)).

Every path through `serve` returns a length, the refusals included, whose header has a negative status and no
payload. That is the driver's half of the call contract:
a call the loop forgot to answer would leave its client parked for good.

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
transfer that clocked returns as many bytes as it sent), copies them into the caller's `rx`, and
returns 0: a transfer is whole or it is refused.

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
`user/apps/frdmk64f/k64dspi/main.cc`, `open_device`; `system/driver/front/spi_front.cc`,
`kos_spi_bus_open`

`k64dspi_own` is a second image of the same `main.cc`, built with `K64DSPI_LOCAL=1`. Two things differ. Its
composition gives the controller to the client:

```yaml
tasks:
  - name: client
    program: main
    priority: 9
    devices: [/raw/dspi0, /raw/gpio/2]
    accepts: [coarse_gate, device_not_isolated]
```

One task. No server, no endpoint. This is what the driver's entry was, less `serves`. The client holds the
window itself, takes the same two `accepts`, and holds the bus pins with it, because the engine's open now muxes
them in this task.

And the source says so, in the one place where the two images part:

```cpp
#if K64DSPI_LOCAL
        int32_t const brc = kos_spi_bus_open(bus, "/dev/spi0", nullptr);
        // ...
#else
        int32_t const brc = kos_spi_bus_connect(bus, "/dev/spi0");
#endif
```

It is the open the driver made in Stop 4, and it does the same work here, in the client's own thread. A task that
holds no window of the bus is refused with `-KOS_EACCES`, even if the composition gives it a use of the path. From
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
$ arm-none-eabi-nm -C $OWN | grep -E ' [Tt] .*(Service|kos_spi_transfer|spi::engine::clock)'
000138d0 t kos_spi_transfer
00013184 t kickos::spi::engine::clock(kos_spi_device*, unsigned char const*, unsigned char*, unsigned long, kos_monotonic_t, bool)
$ arm-none-eabi-size $PROXY $OWN
   text	   data	    bss	    dec	    hex	filename
  95396	   1096	  50048	 146540	  23c6c	build/frdmk64f/user/apps/frdmk64f/k64dspi/k64dspi
  88272	    752	  29760	 118784	  1d000	build/frdmk64f/user/apps/frdmk64f/k64dspi/k64dspi_own
```

One copy of the call, the client's, and one engine. No `Service`: no task serves anything. In the
emitted table (`build/frdmk64f/kickos_compose/k64dspi_own_system/table.c`), the one task has
`.pin_count = 4` and the two window grants the driver had.

**Why, and the contract:** [Reference: bus-service, The client side is the
CLASS](../reference/bus-service.md), [Book: The fast path is the
capability](../book/the-fast-path-is-the-capability-gpio-direct-mmio.md)

### Stop 11: when the client fails
**Where:** `system/service/spi/spi.cc`, `run`; `user/include/kickos/kos.h`,
`serve_transaction_failed`; `kernel/thread/park.cc`, `thread_abort_park`; `kernel/syscall/syscall_ipc.cc`,
`reply_caller`; `kernel/syscall/cap.cc`, `endpoint_rights_dropped`; `system/init/compose/walk.cc`, `Walk::wake`, `Walk::end`

Ask what a broken client can do to the driver when the bus is served. Read it from the driver's
side: everything the client can reach is its `SIGNAL` capability, so everything it can do is
call, or stop calling.

- **A bad buffer.** The proxy builds its message in its own stack buffer, so a bad `tx` faults
  the client in its own `mem_copy`, before any call. A bad buffer passed to `kos_call` directly is
  refused by the kernel at the call with `-KOS_EFAULT`, before the driver sees anything. If the
  reply cannot be copied back into the client's buffer when the driver answers, the reply half of
  the driver's next `kos_reply_recv` answers `-KOS_EFAULT`. That code names the client, not the
  server, and `run` treats it so: `serve_transaction_failed` returns true for
  `-KOS_EFAULT` alone, and the loop receives again. One client cannot end the service.
- **A malformed request.** Every check in `serve` answers with a negative status. The driver never
  is sent a length: it takes that of the message, which the kernel gives it, once the framing fits. It is sent a
  deadline, and refuses one more than a second out.
- **The client dies mid-call.** Its parked thread is unwound by `thread_abort_park`, which leaves
  the driver with the address of a call that is over. The driver's next `kos_reply_recv` finds no caller
  waiting in that call (`reply_caller`), answers the reply half `-KOS_ESRCH`, and, for that code, still runs the
  receive half. The service just takes the next request.
- **The client's capability closes.** It is a `SIGNAL` capability, so closing it does not touch
  the endpoint's receiver count. `endpoint_rights_dropped` acts only when a `WAIT`-bearing
  capability goes.

In this composition one more thing happens: `ends: client`. The client is the task whose end ends
the system. When it exits or faults, `Walk::wake` sees `KOS_TASK_ENDED` on it and calls
`Walk::end`, which shuts the system down with the client's exit status. The driver is stopped with
everything else, but not because of anything the client did to it.

When the client drives the bus itself, the same fault means something else. The transaction runs in the client. If
the client faults inside `kos_spi_transfer`, say on a bad `rx` in the pump loop, it dies between
the `PCOR` store and the `PSOR` store: nothing releases the chip select, and the device on the bus
stays selected. With the service that cannot happen, because the bytes the engine touches are
in the driver's own `msg`, copied there by the kernel, and the transaction finishes before the
reply is sent.

**Try it:** on a board, in a scratch copy of the client, call the endpoint directly with a buffer
the client was not granted, such as the kernel's `kickos::detail::g_instance` (`nm -C $PROXY`
gives `1fff04c0 B kickos::detail::g_instance` on this build):
`kos_call(ep, (void*)0x1fff04c0, 27, 256, KOS_NEVER)`. Expect `-14` (`-KOS_EFAULT`), and the driver to stay
parked: `break kickos::spi::engine::clock` never fires for that call. <!-- unverified: needs a FRDM-K64F -->

**Why, and the contract:** [Reference: ipc-call-reply, KOS_SYS_REPLY_RECV (the reply half's failures
are not symmetric)](../reference/ipc-call-reply.md), [09](09-fault-and-kill.md)

### Stop 12: when the driver dies
**Where:** `system/service/spi/spi.cc`, `end`; `kernel/syscall/cap.cc`, `cap_teardown`, `reply_orphan_one`,
`endpoint_rights_dropped`, `refuse_senders`; `kernel/include/kickos/endpoint.h`, `endpoint_servable`;
`system/init/compose/walk.cc`, `Walk::wake`, `Walk::death`, `Walk::drop`, `Walk::propagate`

A driver that cannot go on ends as any program does: `end` calls `exit` with the errno as its status. A refused
open in Stop 4 takes that road, and so does a receive refused for a reason of the driver's own. A driver with a bug
may also fault, along the path [09](09-fault-and-kill.md) walks. Either way its task ends, and the init is told
through its watch.

The kernel's teardown of the dying driver closes every capability it held and answers every caller it
had not ([09, Stop 7](09-fault-and-kill.md)). Two things matter to the client.

1. **Its own call, if the driver died holding a request.** `reply_orphan_one` finds the parked caller on
   the driver's `reply_waiters`, sets its result to `-KOS_EPIPE` and wakes it.
   EPIPE means "the server died holding your request": the client knows the transaction may have
   half-run.
2. **The endpoint capability with `WAIT`.** It was the only receive-bearing capability (Stop 3:
   the init narrowed its own away). `endpoint_rights_dropped` takes the receiver count to zero.
   The endpoint can still be served, though: the init holds `KOS_CAP_HANDOUT`, the right to seat
   a new receiver. So a caller parked waiting for the driver stays parked, as it
   would for a busy server, and a new call parks the same way.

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

With `restart: { max: 2 }` on the driver task, `Walk::death` puts it back in the `WAITING` phase instead, the
init keeps the endpoint, and the next `Walk::scan` creates the task again with the same endpoint. Between the
death and the new driver's first receive, callers wait on the endpoint, and the new driver takes them in turn.
Its `main` reopens the controller, which muxes the pins again; the old window went back to the kernel when the
first one died. What does not survive is a transaction a client had open: the new driver knows nothing of it,
and the client's next transfer in it answers `-KOS_EPIPE` if another client holds the bus by then, or else
`-KOS_ETIMEDOUT` at its deadline. Nothing else is lost. Each request carries the setting of its device, so the
client's old device handle works on the new driver.

A driver that stops replying *without dying* is a bug in the driver. A transfer and a transaction still end by
themselves, at the client's deadline, with `-KOS_ETIMEDOUT`. A device open has none and waits for the driver's death. A
controller that stops does not do this: the engine's own bound ends the transfer.

**Try it:** on a board, start the system, `break kickos::spi::engine::clock`, `continue` to the first
BYTE_TEST, then make the driver fault in place with `set $pc = 0` and
`continue`. Expect the client to print `xfer ERR rc=-32` and the FAIL verdict.
<!-- unverified: needs a FRDM-K64F -->

Statically, the driver's `main` in the image:

```
$ arm-none-eabi-objdump -d -C --no-show-raw-insn -j .kickos_image1_text $PROXY --disassemble=main | grep -E '\bbl\b'
   12aa6:	bl	13fb2 <__wrap_exit>
   12ab0:	bl	12da2 <memset>
   12aba:	bl	1304c <kos_spi_bus_open>
   12ad0:	bl	13f10 <kos_find_served>
   12ae6:	bl	13f24 <kos_find_hold>
   12af8:	bl	1397c <kickos_monotonic_now>
   12b08:	bl	13b90 <kos_spi_end>
   12b56:	bl	13952 <kos_reply_recv>
   12bfe:	bl	12a4c <(anonymous namespace)::Service::transfer(kos_spi_device*, unsigned char*, unsigned int) [clone .isra.0]>
   12c10:	bl	13b90 <kos_spi_end>
   12c40:	bl	139d4 <kos_spi_cs_find>
   12c8e:	bl	12da2 <memset>
   12c98:	bl	13a06 <kos_spi_device_open>
   12cd6:	bl	12a10 <(anonymous namespace)::Service::deadline_of(unsigned char const*, unsigned int, kos_monotonic_t*)>
   12cf0:	bl	13b14 <kos_spi_begin>
   12d12:	bl	13b90 <kos_spi_end>
```

The first call is `end`, the one place it leaves from: a failed open and a refused receive branch back
to it. After `kos_reply_recv` come the tests for `-KOS_ETIMEDOUT`, the end of a transaction's time, and for
`-KOS_EFAULT`, which is `serve_transaction_failed` (Stop 11): both loop back to receive instead.

**Why, and the contract:** [Reference: ipc-call-reply, the death matrix](../reference/ipc-call-reply.md),
[09, Stops 7 to 9](09-fault-and-kill.md), [Book: Synchronous call/reply](../book/synchronous-call-and-reply.md)

## The same contract on another engine

The XMC4800 Relax Kit runs the same `spi` program over another engine, `system/driver/xmc4800/spi_usic.cc`, with an
application of two images of one source, `xmcssc` and `xmcssc_own` (`user/apps/xmc4800-relax/xmcssc/`,
`systems/proxy.yaml` and `systems/local.yaml`). A client sends it the same bytes. What differs is all below the
class. The engine drives a USIC channel in SSC
mode, not a DSPI. It is **interrupt-paced**: the driver's entry says `watches: [/dev/spi0]`, so the task gets an
interrupt line and a notification it raises, and the engine sleeps
in a notification wait for each word, the road [07](07-interrupt-to-a-driver.md) walks. The six lines of the
module serve both its channels, so `lines: { irq: /raw/usic0/sr1 }` says which one this task takes. Its
chip select is the controller's own `SELO0`, which the board file names as `selo0` where the K64F's names a
pin. The client says chip select 0 on both. And its protection unit covers devices, so its
composition needs only `accepts: [coarse_gate]` (USIC0's two channels share one gate, and the
kernel's console is channel 0): the window there is enforced per task. Same wire, same program,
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
   holds on line 14``: a device window has one holder, whichever road its owner takes.
3. **Count the copies.** For the 7-byte BYTE_TEST, count every copy of the payload bytes in the
   service: in the proxy, in the kernel, in the driver's `transfer`, back. Then count them in
   `k64dspi_own`. Check your count against the `mem_copy` calls in `objdump` of the proxy's `transfer`
   and of the engine's.
