<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# Static composition -- the three files, the table and the init

> **Status: BUILT.** This specifies static composition against the golden example in
> [`examples/composition/`](../examples/composition/). `TODO.md` holds what is open.

## The whole design in one paragraph

A user writes one **composition** per kernel image: the tasks, and for each what it runs, what
it is given and what happens when it dies. A host tool reads it together with the **chip** and
**board** descriptions and the configuration the kernel build exports, refuses it with a message
naming the rule it breaks, or emits one constant **table**. The **init** scans that table in file
order, starts tasks whose declared dependencies are ready, and revisits those still waiting when
readiness changes. It stays resident when the composition says so. A task finds what it was given
by name. No parser runs on the target.

## Who owns what

| file | states | written by | lives |
| --- | --- | --- | --- |
| chip | what the part IS: devices, windows, lines, pins, memory, protection, what the kernel owns | KickOS, once per part | `platform/<chip>/chip.yaml` |
| board | what the board DECIDES: its chip, the console, pin wiring, parts soldered on | KickOS, once per board | `platform/<chip>/<board>.yaml` |
| Kconfig | what the kernel IS: pools, budgets, capability supply, cores, partition | the kernel's integrator | the kernel build, exported |
| composition | what RUNS: tasks, grants, endpoints, shared memory, restart | the user | the user's project |

Hardware facts live under `platform/`, one folder per chip holding its
chip file and boards: independent of architecture, which the i.MX
8M Plus's two clusters need, and readable by the kernel build, the host tool and any tooling
alike. `boards/<board>/` keeps what configures a build of that board -- its defconfigs, its
`board.cmake` and its default composition -- and `arch/` and `kernel/` keep the code.

No fact is stated in two of them. The chip file is the source of the kernel's chip headers,
which are generated from it; the composition never restates a kernel figure and may only narrow
what the kernel grants. The partition's assignment of devices to nodes is derived from the
node compositions, not written anywhere.

## Names

A resource is named by a path, and the namespace says who defines it:

| prefix | defined by | example |
| --- | --- | --- |
| `/raw/<device>` and `/raw/<device>/<channel>` | chip file | `/raw/usic0/ch1`, `/raw/rtc` |
| `/raw/<device>/<line>` | chip file | `/raw/usic0/sr1` |
| `/raw/console` | the tool, for the device the kernel console drives on this board | |
| `/dev/<class><number>` | board file, `devices` | `/dev/spi0`, `/dev/i2c0`, `/dev/uart1` |
| any other path | composition, `serves` | `/svc/sensor`, `/dev/spi0`, `/yolo/my_spi` |
| `/shm/<region>` | composition, `shared` | `/shm/history` |
| `/amp/<port>` | the partition's port list (`KICKOS_AMP_PORTS`), a crossing between nodes | `/amp/3` |
| `/init/events` | the init, for a task that `watches` | |
| `/init/status` | the init, for a task that `watches`: the status of the tasks it watches, and of those serving the paths it watches, in `watches` order, read-only | |

A raw register window is always under `/raw`, and a task's `devices` list names raw windows
only. `/dev/<name>` is the class access: a board file's entry where the task runs the engine on
its own grant, and the same path under `serves` where a driver task holds the device for others.
The I2C, SPI and UART classes are each opened by that name: `kos_i2c_bus_open`, `kos_spi_bus_open`
and `kos_uart_open` take the board entry's path, for a device the task drives itself.
`kos_spi_bus_connect` and `kos_uart_connect` take the path another task serves one under, which may be any
path. The program says which it means, and one image may use both. Only the task's entry thread opens or
connects by name. For a device the task drives
itself, another thread passes the place of a window it was spawned with to the `_open_window` form;
a served device has no such form. An endpoint's
path is the composition's free choice, each segment of the form `[A-Za-z0-9_][A-Za-z0-9_.-]*`:
nothing ties it to a board entry, a class or a raw device. Admission refuses the wiring errors, a
use of a path no task serves and one path served twice, and keeps three prefixes for their
meaning: `/init` is the init's, `/raw` is the chip's, so no endpoint is served or used under it,
and a path under `/amp` is a crossing.

Instance k of a device repeated by `count` is `/raw/<device>/<k>`, and its line is
`/raw/<device>/<k>/<line>`, the device's line plus k: `/raw/virtio/3/irq` is source 51.

A task looks a resource up by the name its entry gives it, and a resource its entry does not
rename is called by its path. User code therefore writes paths. A packaged driver, whose source
cannot know a board's paths, has its entry rename what it needs to the role names its exported
metadata declares, as `lines: { irq: /raw/usic0/sr1 }`.

## The YAML subset, for all three files

- One document per file, and a top-level `version` that the tool knows for that file's format,
  each format keeping its own list, or refusal.
- A mapping key the schema does not define is refused, at every level.
- Scalars are typed by the schema, never guessed: booleans are `true` and `false` only, and
  `yes`, `no`, `on` and `off` are refused; an address or a size is an integer, written in hex
  or decimal; a path is a string beginning with `/`.
- No anchors, aliases or merge keys: each file reads top to bottom as it is written.

## The chip file

| field | type | required | meaning |
| --- | --- | --- | --- |
| `version` | integer | yes | schema version |
| `chip` | string | yes | the chip backend's name |
| `manual` | string | yes | the document the values come from, with its version, which opens every header generated from the file |
| `arch` | string | unless `cores` gives one per cluster | the kernel architecture |
| `protection` | mapping | unless per cluster | see below |
| `cores` | mapping | no | a core count range, `smp`, whether the cores of one cluster see one memory coherently, absent being read as `false`, and, on an armv8a view of several cores and on no other, `release`, what starts a core other than the first where no firmware answers PSCI: `chip` for a mechanism of the chip's own, or `psci` for none, PSCI alone starting one; on a part whose cores are protected differently, one entry per cluster, each with its `protection`, and on a multi-architecture part also its `arch`, count range, `smp` and `line_offset`, the number its controller adds to a source number |
| `partition_gate` | mapping | no | a bus-enforced assignment of devices to nodes: its `kind` (`apm`, `accessctrl`, `rdc`), and either the `device` it is programmed through, a per-peripheral gate each device names its register in by `gate_register` with the registers no node is assigned `never_assigned` (each a name and its offset), or its `gates`, each a device of the chip with the `regions` it holds (its catch-all among them), the device `ranges` it fronts, the `memory` it fronts for every other node, and the ranges every other node's `kernel` holds through it, each a `window` and its `access` |
| `data_cache` | boolean | no | whether a data cache sits over the part's RAM; absent is read as `true` |
| `esptool_image` | list | no | where the ROM boots only esptool's image format, the `elf2image` options of that image, each a word |
| `family` | mapping or `none` | yes | translation units several chips share, compiled into this chip's archive against its own headers: `dir`, the family directory put on its include path, and `sources`, each a path below `arch/` |
| `exits_on_fault` | boolean | yes | whether `arch_shutdown` ends the run with a status the harness reads, so a fault exits rather than blinking the LED |
| `cpu` | string | no | the core the boot banner names, where no compiler flag names one |
| `stack_limit` | boolean | no | whether the core checks each stack pointer against a limit register (ARMv8-M Mainline's `PSPLIM` and `MSPLIM`), refused on a chip whose `arch` is not `armv7m`; absent is read as `false` |
| `devices` | mapping | yes | one entry per device, keyed by its name |
| `apertures` | list | on a part with a core whose unit protects memory without translating | the bus windows a device window lies in, each a `window` (`[base, size]`) and its `ref`; none overlaps a `memory` entry, and every window of a device the kernel does not hold lies inside one |
| `memory` | mapping | on a part with a core that does not translate | ordinary memory windows -- on-chip RAM, flash, apertures -- each a `size` and either a `base` or, where clusters' maps differ, `at`, one base per cluster, or neither for the arena of a part the host runs, which the host places and the link has no region for, and `cluster` on an entry one cluster alone reaches; for the part, or each of its clusters, that does not translate, exactly one entry it reaches is marked `arena: true`, the RAM its user arena is carved from |
| `pins` | mapping | no | the functions of each pin that has one beside its GPIO |
| `pad` | mapping | where a board device names pins | what the word `kos_pinmux_set` takes sets of a pad beside its function, and the words a board device's pins are given: see *The pad word* below |
| `pinmux` | mapping | no | where the word `kos_pinmux_set` takes carries a pin's function: the selector's `shift` and `mask`, `when`, the `mask` and `value` under which the selector routes the pin at all, `gpio`, the selectors that route it to no device, `matrix` where the word carries a second selector, the output signal of a matrix that reaches every pin, with the same fields, `signals`, each `<device>.<signal>` and its number, and `lacks`, the pins it does not reach, `inputs`, stated as `matrix` is, where it carries a third, the input signal the pin's level reaches, and a `ref`. Required where a pin has a function beside its GPIO. The kernel judges each selector: a function of a device the caller's task does not hold is refused, and so is one neither `pins` nor `signals` states |
| `gpio` | mapping | no | what the GPIO class needs of the chip, which has no backend without it: for `input` and `output`, the `word` that makes a pin one, the pad's settings aside, and `without`, the settings that direction leaves out; for `output`, `low` and `high`, the bits that start it at a level, on a chip whose word carries the direction; `input_only`, the pins with no output; and a `ref` |
| `interrupts` | mapping | yes | `count`, the controller's line count; `soft_only_from`, the first line no hardware raises; `free_from`, the first of the lines left to an application, eleven of them, or eight where `soft_only_from` gives the rest, none a stated device's; `vectors`, the RX's INTB table size; each a number or `{ value: <number>, ref: <ref> }`. On a multi-architecture part the lines are source numbers, and the generator adds the built cluster's `line_offset` to each; every device's line is below `count` |
| `timebase` | mapping | no | `hz`, the rate of the counter the kernel's clock and a user-mode read both count, a value or `{ value: <value>, ref: <ref> }`; generated as `KICKOS_CHIP_TIMEBASE_HZ` |
| `reserved` | `none` | no | stated by a part whose protecting unit holds no window for the kernel, which the tool otherwise refuses: a protecting part marks the devices the kernel holds `owner: kernel` |
| `c` | mapping | no | `namespace`, the C++ namespace of the generated headers where it is not `kickos::<chip>`, `line_enum`, the line enum's declaration where it is not `irq_num`, as `node : int`, and `led: addressable` where the chip's code drives the kernel's LED as one sent its state as data rather than a `level` one |

`protection` has a `unit` (`pmsav7`, `pmsav8`, `pmsav6`, `pmp`, `rxmpu`, `sysmpu`, `mprotect`,
`mmu`, `none`), `covers_devices` and `memory_type` unless the unit is `none`, `page` on `mmu` and only
there, `granule` on a region unit (every unit but `mprotect`, `mmu` and `none`) and only there,
the smallest region its descriptor names, a power of two, and where they apply `device_gate` (a
gate coarser than a window: kind, size, whether it is per thread), `bus_gate` (a second unit in
series: kind, per thread, whether a denial traps), `privilege`, `io_ports`, and `driven: false` on
a region unit no kernel build drives, which no build then enforces and Kconfig selects no
`HAS_MPU` for. A `device_gate` may list the `ranges`, each `[base, size]`, that its gate fronts,
and without them it gates every device window; a device window a range holds only in part is
refused. The window encoding rule belongs to the unit: a power of two on its own alignment on
`pmsav6`, `pmsav7` and `pmp`, a multiple of the granule on the others. The generator emits it with
the granule into `chip_limits.h` and `chip.cmake`, and the kernel build's export carries it with
the region budget.
`memory_type` states whether the unit's descriptor or page-table entry carries a memory type, a
fact of the hardware. With `data_cache` and whether the build enforces its unit it decides
`uncached`: refused where a data cache sits over the memory and the entry carries no type,
programmed where it carries one, and already met where no data cache reaches grantable memory or
the build enforces nothing. The rv64 kernel refuses `KOS_MEM_NOCACHE` over RAM on QEMU `virt`,
whose entries carry none.

A device entry has a `window` (`[base, size]`), or `ports` for port I/O, or `channels` each with
its own window; `count` and `stride` for a device repeated at a fixed step, instance k being
`/raw/<device>/<k>` at the base plus k times the stride and raising each line plus k; `lines`, a mapping from a line's name to the source number the kernel takes,
listed in the device's order so a line's index within its device is its position, and always a
number (a line private to each core, as the GIC's below 32, is still one), with its `trigger` below; `bus_master`
when it writes memory by physical address; `usb_device: true` on the USB device controller, whose clocks the chip's
init starts only in an image where a task may hold it; `owner: kernel` when the kernel holds it for life, in
which case its `window` or `ports` is required, so its reserved range is checked from this file,
and a device reached through system registers alone, as the generic timer is, says so with
`sysreg: true` instead; `privileged_registers` for registers
inside a device window only privilege can write; `module_gate: true` when a register inside each
channel's window reaches the whole module; `classes`, on a device a board may wire, a mapping
from each class the device can run (`i2c`, `spi`, `uart`) to the roles of its pins, in the
order the class reads them, each the device's signal of that name or `{ role: signal }`, and an
empty list for a device that states no role, a class with roles needing the chip's `pad`;
`select_lines`, on a device of class `spi`, the chip-select lines the controller drives itself, line `k` at
place `k`, which a board may name among its `chip_selects`. An I2C
device's roles are `scl` and `sda`; an SPI one's `sck`, `mosi` and `miso`; a UART's are `tx` and `rx`, then `rts` and `cts` where the device
has them, and none on a machine whose UART has no pins; and
`cluster` on a multi-architecture part. Every limitation that makes a grant
unenforceable has a name here, which a refusal quotes and a composition's `accepts` lists.

Any device, channel, line, block or memory entry may carry `ref`, where in the manual its value
is, which reaches the generated header as a comment beside its symbol, and `symbol`, its C name
where today's differs from the derived one: a device's base `<DEVICE>_BASE`, a channel's
`<DEVICE>_<CHANNEL>_BASE`, a block's `<DEVICE>_<BLOCK>_BASE`, a repeated device's first instance
`<DEVICE>0_BASE` with `<DEVICE>_STRIDE`, a memory entry's `<ENTRY>_BASE`, and a line
`<DEVICE>_<LINE>`; two entries one C name names are refused. A `ref` or `manual` is printable
ASCII with no `*/` and no backslash, since a C comment carries it, and a window or memory entry
ends within the addresses its view's architecture reaches. A block carrying either is
a mapping, `{ offset: <offset> }` beside them. A device's `blocks` names
sub-blocks of its one `window`, each an offset inside it. A memory entry's `link` states the
linker region it is and its access, `{ region: FLASH, access: rx }`, one entry per region in each
view.

A line is a mapping, `{ number: 33, trigger: level }`. Its `trigger` says how the device raises it: `level`
where the device holds the line until its driver has served it, as a UART's status flags do, and `edge` where
it sends one pulse per event, as the XMC4800's USICs do. Every line of a device the kernel does not hold
states one, and a line of a device it holds may be the number alone. The init claims the line that way for
the task that takes it, a program or a packaged driver. The kernel drops what a `level` line latched before
it waits again, since its driver has served the device by then; it keeps what an `edge` line latched, or a
pulse would be lost. A pin's line has no trigger here: the program that holds the pin chooses it
(`kos_pin_trigger_set`).

A pin entry maps each selector to the function it selects, as `<device>.<signal>`, and plain GPIO
is the function whose selector is `gpio`, naming the device that holds the pin's port registers as
`<device>.<k>.<bit>` for instance k of a repeated device and `<device>.<bit>` otherwise. That
device states `pins`, the pins of one port, and `pin_names`, which names them all: every pin of the
chip's largest package that `kos_pinmux_set` can mux, whatever a board's module or package brings out.
So a composition may hold any of them, and `pins` lists only those with another function.
`pin_names` is a mapping of `format`, as `"PT{port}{bit}"`; `ports`, each port's label; `bits`, a
mask per port of the pins it has, all of them where absent; and `first`, the number of a port that
stands alone. Where a port's names follow no format it is the list of them, in bit order. It
states `group` where one register reaches fewer pins than `pins` says. Where the kernel keeps that device, another
one that states `drives: <device>`, with as many instances, is the window a task holds to drive the pins. A pin's
number, which `kos_pinmux_set` takes and
`chip_limits.h` carries as `KICKOS_PIN_<name>`, is its port's number times `pins` plus its bit, the
bit alone on a chip of one port. Every pin
a board file names is a pin of its chip, and a console pin, an LED pin, a reserved pin or a chip
select has a `gpio` function.
A console pin's selector names the value its mux field takes, which reaches `board_pins.h`: the
number it ends in (`af7`, `f2`, `psel11`, `remap0`), or, for a one-letter selector, its place from
`a` = 0. A selector of more letters and no number, as `in`, names no value. A function may be a mapping,
`{ function: <device>.<signal>, input_select: <value>, ref: <text> }`, where the device has an
input-select register whose value picks this pin, as the i.MX RT's DAISY does; a `gpio`
function is not.

### The pad word

A row of a board's `devices` gives each of its pins one word, which the engine hands to
`kos_pinmux_set` as it is. The chip file's `pad` says how the word is put together:

| field | meaning |
| --- | --- |
| `mask` | every bit such a word may set |
| `select_shift` | where the pin's selector goes, 0 where absent |
| `arm` | the bits every word carries, a chip select's too: where the chip has one, the bit that says the word sets the pad |
| `function` | the bits of a word that gives the pin to its device, so none of a chip select's |
| `class` | the bits of each class with roles: one number, or one per role, as the input buffer an RX pin needs |
| `selectors` | the bits a selector takes beside its own value, as the one that makes the pin an output |
| `input_select` | where the word carries a pin's `input_select`: its `shift`, its `mask` and the `enable` bit beside it |
| `release` | the word that returns the pin to an undriven input |
| `settings` | what a board author may state of a pad, below, and the bits of each value |
| `default` | the value of each setting a row leaves out; one left out here too adds no bit |
| `limits` | the pins, or the selectors, that take fewer values: `pins` or `selectors`, then each setting they limit with the list of the values left, none for a pad without it. Beside `selectors`, `as` says what the pin is there, as `an output`, which the refusal quotes |

| setting | values |
| --- | --- |
| `pull` | `none`, `up`, `down`, `keeper`, and a strength where the pad has several, as `up_22k` |
| `open_drain` | `true` or `false` |
| `drive` | the chip's own level, a number |
| `slew` | the chip's own level of the edge |
| `speed` | the chip's own level of the output's bandwidth |

A level is the chip's index and no unit: the manuals share none, giving milliamps on one part,
ohms on another and classes on a third. The chip file says beside each level what it is.

| chip | pull | open drain | drive | slew or speed | a row that states nothing |
| --- | --- | --- | --- | --- | --- |
| `mk64f` | up, down | yes | 0 low, 1 high | slew: 0 fast, 1 slow | no pull, low, fast |
| `stm32f411` | up, down | yes | - | speed: 0 low, 1 medium, 2 fast, 3 high | no pull, low |
| `xmc4800` | up, down, on an input | yes, on an output | the codes of RM Table 26-6, by the pad's class | in the drive | no pull, code 2 |
| `rp2040`, `rp2350` | up, down, keeper | - | 0 to 3: 2, 4, 8, 12 mA | slew: 0 slow, 1 fast | pull-down, 4 mA, slow |
| `imxrt1062` | up (100k, 47k, 22k), down, keeper | yes | 0 off, 1 to 7: R0 divided by it | slew: 0 slow, 1 fast; speed: 0 to 3 | keeper, R0/6, slow, 150 MHz |
| `imx8mp` | up, down | yes | 0 to 3: X1, X2, X4, X6 | slew: 0 slow, 1 fast | no pull, X1, slow |
| `rx72m` | up | yes | 0 normal, 1 high, 2 high-speed high, as the pin has them | - | no pull, the pin's lowest |
| `esp32`, `esp32c6` | up, down | yes | 0 to 3 | - | no pull, 2 |
| `sam3x8e` | up | yes | - | - | the pull-up |

A row that states nothing gives the pad what most pads of the chip reset to. `imx8mp`'s manual gives no reset
value. The pads that reset to something else lose it: the debug and boot pins `porting.md` lists under
*Pin-function config*, and the touch pads of `esp32` (GPIO0, 2, 4, 12 to 15 and 27), which reset with their
pull-down on.
The manual sections are the `ref` of each chip file's `pad`. An input filter, a Schmitt trigger and an
inverted signal have no setting: the word carries the first two where the chip has them, so a task
that makes its own word reaches them.

## The board file

| field | type | required | meaning |
| --- | --- | --- | --- |
| `version` | integer | yes | schema version |
| `board` | string | yes | the board's name |
| `chip` | string | yes | the chip file it builds on |
| `console` | mapping | yes | the kernel console's device and, where wired, its pins, each role the device's signal its pin carries (`tx`, or the USIC's `dout0`), or `semihosting: true` where the console is semihosting and so no device |
| `leds` | mapping | no | each LED's pin, `kind` and owner, at most one being `owner: kernel`, the LED the kernel drives, whose `kind` is the chip file's `c` `led`; `kind: level`, the default, states the `active` level that lights it, and `kind: addressable`, an LED sent its state as data, states none |
| `parts` | mapping | no | a soldered part: the bus it hangs on, its chip select, its pins |
| `devices` | mapping | no | a class device as this board wires it, keyed by the path a class opens it as, `/dev/<class><number>`: its `device`, the `/raw` path it runs on, its `pins`, an Ethernet device's `phy`, its MDIO `address` and its `mode`, one of `mii`, `rmii` and `rgmii`, and an SPI device's `chip_selects`, each a pin or a line of the device's `select_lines`; a chip select's number is its place there. The class is the name less its number; an unknown class and a class the raw device's `classes` does not list are refused. A class with roles takes `pins` as a mapping, each role and its pin, `{ tx: PC10, rx: PC11 }`: an I2C device needs both its pins, an SPI one names those the board wires of `sck`, `mosi` and `miso`, and a UART names those the board wires of `tx`, `rx`, `rts` and `cts`, `tx` alone where it only sends, or no `pins` at all. Two roles that are one signal of the device, as `rts` and `cts` of an RX72M SCI, are refused together. A device that states none, as the K64F's DSPI, takes a list. A GPIO device, `/dev/gpio0`, is a group of pins one register access reaches, on the device whose window drives them; its settings are taken in the direction that has them. Several entries may name one raw device, one per use the board is wired for, and share pins. A program that opens a UART by its name gets the pins of that entry. A driver the composition starts, and an I2C or SPI open, take the first entry over the device in file order, and no key of a composition picks another. The task holding the device holds the pins of every entry over it |
| `reserved_pins` | mapping | no | pins the board has spent, with the reason: a task holds one only by naming it |
| `system_pins` | mapping | no | pins the running system needs, with the reason, as the flash an image executes from: no task holds one |
| `emulator` | mapping | no | where QEMU runs the board: the `qemu` binary, its `machine`, the `gicv3_machine` a GICv3 build runs instead, the `options` the command line carries, each a word, and `ram_global`, a QOM global set to the RAM link region's length |
| `boot` | mapping | no | on a board with an armv8a core, the firmware under the kernel: `psci_el1`, the conduit PSCI answers on for a kernel entered at EL1, `none`, `hvc` or `smc`. `none` is a board with no PSCI at any level; a kernel entered at EL2 otherwise calls through `smc` whatever the field states, and one entered at EL3 has none. A composition's own `boot` replaces it, and `smc` stands where neither states one |
| `memory` | mapping | no | memory soldered on the board, external flash, PSRAM or DRAM: each a `size`, a `base` in its chip's map, `cluster` where one cluster alone reaches it, and the `link` region the image is placed in, as a chip file's memory entry states them; it may overlap no window of its chip, link a region its chip already links, or take a C name its chip's headers already carry, and it joins the chip's in the headers generated for the board |

A pin of a `devices` entry, or one of its chip selects, is its name, or a mapping of `pin` and what the
board needs of its pad, each field one of the settings above:

```yaml
devices:
  /dev/uart1:
    device: /raw/uart1
    pins: { tx: { pin: GPIO18, drive: 3 }, rx: { pin: GPIO19, pull: up } }
```

The tool refuses a value the pad does not have (`board.pad-setting`) and names those it has. It judges
nothing else of a setting: an output with a pull is the board author's choice. A console pin, an LED and a
part state no pad.

A board spends each pin once: a pin named twice across the console, the LEDs and the parts is
refused, as one also among `reserved_pins` or `system_pins` is, but for a bus line two parts on
one bus both list. A `devices` entry spends none: the task holding its raw device holds its pins,
so two entries may name one pin.

## The composition

| field | type | required | meaning |
| --- | --- | --- | --- |
| `version` | integer | yes | schema version |
| `board` | string | no | the board, which names the chip; absent, the board of the kernel build the composition is admitted against, so one file fits every board whose files define what it names, and a name the build's board lacks is refused as it is under a named board; a board's default composition names it |
| `cluster` | string | on a multi-architecture part, unless `board` is absent | the cluster this image runs on; admission against a manifest refuses one whose `arch` is not the kernel build's (`manifest.target`), a partition build checking only its own node's |
| `boot` | mapping | no | on an armv8a image, the `psci_el1` of the firmware this system boots behind, in place of the board file's. Where the chip file says PSCI alone starts its cores (`release: psci`), a kernel driving several of them, or node 0 of a partition with a second such node, is refused at `none`, and the nodes of a partition state one conduit (`manifest.psci`) |
| `stdout` | path, or `kernel` | yes | where every task's standard output goes |
| `ends` | `never`, or a task's name | yes | what ends the system |
| `accepts` | list of names | no | platform-wide limitations the composition runs with knowingly, and the grant-level ones its `dynamic_devices` need |
| `heap` | integer | unless `board` is absent | the image's libc heap, in bytes, which the link carries and no kernel figure sets; `heap: 0` carves none |
| `init` | mapping | no | the init's own: `priority`, which the init lowers itself to at boot, one above the kernel build's lowest when absent |
| `budgets` | mapping | no | a figure per budget kind of the kernel build (`KICKOS_BUDGET_*`), the budget of each task that states none of that kind in place of the build's default, raised to what the task holds; `cap_slots` is refused here, a task's capability slots being `caps`. `ram_bytes` on a board that does not translate is RAM set aside for the task, used or not, and 0 where nothing states it: a task that calls `kos_ram_alloc` states the bytes it reserves |
| `caps` | mapping | no | the capability tables of each task that states none: `width`, the slots each thread's table takes where its spawn asks none, and `slots`, the task's `cap_slots` budget, the sum of the widths of its live threads |
| `reserve` | mapping | no | a figure per budget kind, added to the pool that kind sizes beside every task's budget and the init's |
| `shared` | list | no | shared regions: `name` (a `/shm` path), a nonzero `size` and `cache`, and `partition: true` for a partition region, which lives in the partition's user share and every node naming it maps |
| `tasks` | list | yes | in declaration order; ready tasks start in that order |
| `dma` | mapping | no | the DMA memory of each device that has some, by device path: its bytes, set aside at boot for the device whoever holds it, used or not. The device is a `bus_master` that a task's `devices` or `dynamic_devices` names. `reference/dma.md` says what the holder gets |
| `dynamic_devices` | list of device paths | no | device windows no task holds at boot, any of which a task holding `memory` may grant a task it spawns at run time |

A composition naming no board takes what it leaves out of `cluster`, `heap` and `accepts`, and an
`program` task's `stack`, from the default composition of the build's board, the stack
being that of the default's own `program` task, and the `accepts` only the default's platform-wide names. What it states is admitted as it is under a named board, an
empty `accepts` included, so the one file states only what its app adds to every board's default.
A `program` task's `ceiling` is never taken from the default: every such task states its own.

`dynamic_devices` names device windows no task holds at boot, as a task's `devices` names them, a
register window or a port range. Each entry must be a device path of the board's chip that the
kernel does not hold for life, and not the console a `stdout` leaves to another. It may overlap no
window a task holds or another entry of the list, and share no gate unit with a task's device or
the kernel's. A window must be one the protection unit encodes, and no bus master's where the
chip's bus gate refuses without a fault. Each entry is also checked for the grant-level limitations
a task's device is checked for: a bus master, a gate wider than the window, a
port bank driving a pin the board spends elsewhere, a channel of a module whose other channel
another holder takes, each entry counting as a holder of its own, and a device the unit does not
see. Since no task holds the entry, each limitation found needs its name in the composition's own
`accepts`. A bus master among the entries also makes a `cached` region need `cached_incoherent`,
as a task's does. The init grants none of them: a task holding
`memory` passes one, or part of one, in a spawn's window list, and the kernel admits it there as
any other window, exclusive while a thread holds it. On a node of a partition whose chip has a
partition gate, and on every ESP32-C6 build, each window is a row of its node, as a held device's
is, so on the ESP32-C6 the APM opens it to that node's user mode, and on the HP node a run-time
window over a device no task holds and the list does not name is refused `-KOS_EPERM`. On any other
build the gate judges no grant: the list is checked and changes nothing the kernel does, its
run-time windows being admitted by the protection unit alone.

A task has a `name`; exactly one of `program` (a
CMake target, an executable whose `main` is the task's entry; `main` names the executable
linking the system, or the target `kickos_compose(... DEFAULT <target>)` names; a name that is no target of
the project may be a program KickOS ships, as `uart`, the UART driver) and `driver` (a
driver the package ships); on a `program` task `args`, the strings its `main` takes after its name
(*What a program is told*, below); `stack` and `priority`; on a `program` task `ceiling`, the highest
priority the task's threads may take, at least its `priority` and within the kernel build's range,
a packaged driver's being derived instead; optionally `core`; `devices`, a list of
device paths, each a register window or a port range, so one task can hold a DMA engine beside
its peripheral; `lines`, a mapping from the names the task looks up to line paths, which a task that watches its
device needs only to choose among that device's lines (*What a task watches*, below); `serves`, an
endpoint path of the composition's choice or a crossing `/amp/<port>` the partition names this node's; `uses`, endpoint paths
or crossings, a use of a bus written `{ path: <path>, chip_selects: [<name>...] }` with the
chip selects it reaches, each named as the board file names it, or `none` for a device nothing selects, which makes
the path a bus (`reference/bus-service.md`, *What a client may name*): its server, whatever program it is, holds the
GPIO port of each chip select of the board's SPI device in its `devices`; and a use that holds rights over the service written
`{ path: <path>, rights: [<right>...] }` (*What a client may do*, below), both minted into its badge; `maps`, shared region paths each `ro`
or `rw`;
`watches`, task names and paths (*What a task watches*, below); `pins`, chip-file pins it holds beside those of the board devices over its
raw devices, one task to a pin, the diagnostic LED's among them; `authority`, the kernel authorities it holds; `accepts`, the grant-level
limitations it runs with; `budgets`, its own figure per budget kind, refused below what the
composition shows it holding; `caps`, its own `width` and `slots`, the slots refused below its
threads at that width; `restart: { max: N }`; and `start`, `init` (the default: the init starts
it) or `on_request`: a creator holding `AUTH_TASKS` starts it with `kos_task_create`, and it holds
only what that creator passes, its argv included, so it takes no `args`, `uses`, `maps`, `devices`,
`lines`, `watches` or `restart` and is never `ends`. A `program` may `serves`: the create takes the
endpoint from the creator's capabilities, and a `KOS_WATCH_TASK` watch reports the task's first
receive on it. `stdout` may name that path. The kernel prints until the creator hands the console over on
the endpoint (`kos_console_publish`), just ahead of the create, and it takes the console back when the task
ends. Such a creator holds `console`, and the task may be declared before or after the tasks that print. The one
`driver` a task started on request may run takes the console and holds no window and no line. It may take it with
`stdout: kernel` too. No other task takes the console beside it. A creator also passes it pins, lending it those the creator itself holds
(`kos_task_params.pins`): this is how a driver started at run time gets its pins, from a task whose
`pins:` or devices name them. The lender cannot use a pin while it is lent. The loan ends when either
task does: at the borrower's end the pin is its lender's again, and at the lender's end it leaves the
borrower, however far it was lent on, for where the lender had it, so a restart of the lender has its
pins again. `kos_pinmux_set` then answers the borrower `-KOS_EACCES`, and the pad keeps its state. A
task with neither `restart` nor
`start: on_request` starts once: `kos_task_create` answers `-KOS_EPERM` for a second start, on
every board. Where `.data` loads where it runs (RV32, the ESP32), only a task that may start again
keeps a copy of its image's `.data`. A task name, a line name, a role name and a
driver name are lowercase identifiers, `[a-z][a-z0-9_]*`; `core` is below 32, the table's
`core_mask` being 32 bits, and every other integer is bounded by the width of the table field that
carries it.

`authority` lists names for the bits of the kernel's authority word: `memory`,
`pstate`, `irq`, `system`, `console`, `tasks`, the task-creation authority M10.1 adds,
`bus_master`, which a spawn's window over a bus master takes beside `memory`, and `bootloader`,
which a shutdown into the chip's bootloader takes beside `system`, and `realtime`, which
`kos_realtime_set` takes. It
is empty unless declared, since authority is never a default; the init passes it as the spawn's
authority word, which can only narrow what the init itself holds, so admission refuses a task
declaring more than the init has. The boot init holds every authority, so against it a name has
only to be one the tool knows; a nested init holds what its creator gave it, and what it may grant
is checked against that. A nested init is the task that declares `tasks`, and the
  board's default composition declares `memory`, `system` and `tasks` for `main`.
  A packaged driver's threads take the authority its descriptor states. Its
  `stack`, extra threads and objects come from its
exported metadata rather than from the composition.

A packaged driver is declared where it is built, on `kickos_add_driver`: the role names of its
windows and of its lines, its threads in spawn order with their priority
offset, entry, argument, window and the capabilities each one's spawn delegates, the badged copy of
the driver's notification among them, and so the thread that receives on its endpoint and whether
it uses a notification, its ring block, a power of two, the block's memory type, `BLOCK_CACHE
cached` or `uncached`, and its initialiser, its endpoint posture, its readiness barrier and latch,
whether it takes the console, and `START`, the C function the init calls to bring it up, at which a
driver task's `entry` points. The build emits it twice, as the driver's
generated `Descriptor` and as its entry in the manifest's catalogue, since a value the build reads
is never read back out of C. A driver task's `devices` bind in
order to its window roles, as many as it declares, and its `lines` name exactly its line roles.

A `program` task may list packaged drivers under `drivers`, each a mapping of `driver`, `serves`
and `priority` and, as a driver task states them, `devices`, `lines`, `accepts` and `name`. Such
a driver runs as threads of that task, on its core, which a build of more than one kernel core
makes the task declare. Every thread of the driver runs within the task's `ceiling`, at any
priority: the task's entry runs once the driver has taken a probe on its endpoint. The task holds the authority the bring-up
needs: `memory` for the driver's windows and `irq` for its lines, beside what the driver's
descriptor states. The ring block of one listed driver is the task's shared block, so a task lists
at most one driver with a ring block, and none on a build that translates. The driver `stdout`
names runs as a task of its own, the kernel closing the standard output of every thread of the
task serving the console. Its endpoint is used by that task alone. A
listed driver has no `restart`, is never `ends`, and is watched by its own task alone, through the path
it serves: it lives and dies with its task,
and the end of any of its threads that waits on one of its roles, by any cause, fails the task with
`KOS_EXIT_FAULT`.

**What a client may do.** The rights of a use are names of one list, `<kickos/sys/rights.h>`: `write`,
`read`, `control`, `config` and `transfer`. Each is one bit of the badge the client's requests carry, the same
bit on every path, so a name means the same whatever serves the path, a packaged driver or a program. The
server checks them: it reads the badge of a request and refuses with `-KOS_EACCES` what the badge lacks. The
tool knows the names and not what a server checks, so it refuses a name the list does not have and nothing
else. A right the server never looks at is accepted and does nothing. A use that names no right holds none.

```yaml
uses: [{ path: /svc/gps, rights: [read] }]
```

**What a program is told.** `args` is a list of strings, handed to `main` as a command line is:

```yaml
- name: gps
  program: uart
  args: [/dev/uart1, /svc/gps]
```

The program's `main` gets `argc` 3 and `argv` `{ "gps", "/dev/uart1", "/svc/gps" }`. `argv[0]` is
always the task's name, alone without `args`, and `argv[argc]` is null. A restarted task gets the same
strings again. The tool reads nothing in them: it does not check that a path exists, and a path here
gives no right to it, which `devices`, `serves` and `uses` do. A number, a boolean or a date is quoted,
as `"115200"`, or refused, since YAML would not read it as a string. The task's stack holds a copy of
the strings, and a board's link refuses a stack too small for them.

**What a task watches.** Each entry of `watches` is one bit of the task's notification `/init/events`,
the first entry bit 0, and `kos_notify_wait` waits for any of them at once. There is no other wait
call, whatever the entry is:

- a task's name: the bit is raised when that task dies;
- a path another task serves and this one `uses`, as `/dev/uart1`: the bit is raised when the server says
  that something happened, and when the serving task dies. What the server tells is its own contract: the
  UART drivers tell a client with `read` of bytes received, and one with `write` of room after a short
  write (`reference/console.md`). A packaged driver
  tells its watchers where its declaration says `EVENTS`, and the tool refuses to watch the path of one
  that does not. A program that serves a path tells its watchers with `kos_notify` on
  `kos_grant_watcher(0, &badge)`, `kos_grant_watcher(1, &badge)`, up to `KOS_CAP_NONE`. `badge` is the one
  that watcher's requests carry, so the program tells each only what its rights let it know;
- a device the task drives itself, one its `devices` name, by its `/dev` or its `/raw` path: the task is given
  every interrupt line the chip file states for that device, and each of them raises the bit.

```yaml
- name: gps
  program: gps
  devices: [/raw/sci5]
  watches: [/raw/sci5]
```

On the RX72M this task gets the three lines of SCI5 on bit 0 and names none. A line given this way is looked up
under its path, `kos_grant_irq("/raw/sci5/rxi")`, though a task that waits on the bit does not need it. A program
that polls its device does not watch it, and gets no line.

`lines` is for a task that must choose. Where it names lines of the watched device, the task gets those and no
others. The XMC4800 needs it: the two channels of a USIC share six lines, and a watched channel gives all six.
Two tasks that hold a channel each name the ones they take:

```yaml
- name: gps
  program: gps
  devices: [/raw/usic1/ch0]
  lines: { irq: /raw/usic1/sr0 }
  watches: [/raw/usic1/ch0]
```

Each line given is a capability of the task and counts in its `irq_bindings` budget, which grows to hold them
where the task states none. One start passes at most `KICKOS_MAX_SPAWN_GRANTS` capabilities: the notification,
what the task serves and uses, each task that watches it, and its lines. A build allows 9 unless its board says
otherwise, so six lines leave little room, and a task that uses one of them names it.

The tool refuses a watched device whose chip file states no line, since nothing would raise the bit. It refuses one
with a line another task takes, or a line the kernel takes: `lines` then names the others. It refuses two watched
paths over the same lines, as the two channels of a USIC in one task are, a line raising one bit: the task watches
one of them, and the bit speaks for both.

A bit says where to look and not what happened: two events before one wait are one raise.
`kos_task_status(i, &status)` reads the deaths of the i-th entry's task, so a change of `deaths` tells
that a server was restarted.

`stdout` names the endpoint of the task that takes the console, a program or a packaged driver that can, or
`kernel`. For a task started on request, its creator hands the console over (`start: on_request`, above). For any
other the init does so just before it creates that task, so the kernel has left the UART
by the time the task opens it (`reference/console.md`, *Capability handover*). A program that takes the
console has no standard output of its own, so what it prints is lost. If it ends before it serves, as it may
for a wrong name in its `args`, the kernel takes the console back and the init prints the status the program
ended with. If it neither serves nor ends, nothing is printed and no later task starts. The
board's console device is granted to that task alone, and to none while `stdout` is `kernel`. A program may
take the console and hold no such device, and then its output goes where the program sends it. A UART
driver `stdout` does not name serves another UART (`reference/console.md`, *A UART that is not the
console*).

`accepts` names limitations the host tool **derives** from facts the chip file states -- the chip
file states what the part is, never a verdict -- and each name says where it may be written.

| name | scope | what is accepted | derived from |
| --- | --- | --- | --- |
| `no_protection` | composition | nothing is isolated | `protection.unit: none`, or a build with the unit off (the nRF51, the STM32F103, the F302R8, the LX6) |
| `no_privilege_split` | composition | a task cannot be held unprivileged | `privilege: false` (the nRF51's M0, the LX6, the ESP32-C6's LP core) |
| `device_not_isolated` | task | a device grant the unit cannot see | `covers_devices: false` (the K64F) |
| `coarse_gate` | task | a gate wider than the window, so the neighbours come along | a `device_gate` wider than the window, a whole-port register bank, or the channels of a `module_gate` module held by different tasks, the kernel's console counting as one |
| `bus_master` | task | a device that writes memory by physical address | `bus_master: true` (DMA engines, virtio, Ethernet and USB controllers) |
| `cached_incoherent` | composition | a `cached` region shared without coherence | `data_cache`, `cores` `smp`, or a `bus_master` reaching the region |

A platform-wide limitation is accepted once, at the top of the composition; one that belongs to
a grant is accepted on the task holding it, so the risk sits beside the grant that takes it, and
for a window of `dynamic_devices`, which no task holds, at the top of the composition. A
name nothing in the composition needs changes nothing and is admitted, so one file fits every
build of its board: `no_protection`, which a build with its region unit off needs, may stay
listed against a build that enforces it. On
a part whose clusters are protected differently and share one `arch`, as the ESP32-C6's are, a
composition names no cluster, and the limitations derived are the union of every cluster's.
Under `no_protection` no grant is enforced, so no grant-level limitation is demanded. A device that a pin's `gpio` function names holds that pin, so
granting it to a task needs `coarse_gate` on that task where it drives a pin the task does not hold and the
board spends (console, LEDs, parts, buses or reserved pins) or another task holds. The refusal lists each such
pin with who has it.
Port I/O is not on the list: it has a real grant.

A shared region's `cache` is `cached` or `uncached`, and it is required, since whether a
region may sit in a data cache is a decision about who touches it and never a default. It
becomes the region's memory type in the table: `uncached` is `KOS_MEM_NOCACHE`, the one memory
type the kernel knows, and `cached` is ordinary memory. Admission checks it against what
the region is shared with. Among tasks of one image a `cached` region is sound: they run on
one core, or on a shared kernel's cores, which the multicore contract admits only where memory
is coherent. Where a bus master reaches a region, or where a region is shared across the nodes
of a partition whose chip file does not declare those nodes coherent -- the i.MX 8M Plus's A53
cluster and M7 are not -- `cached` is refused unless the platform limitation is accepted and
the users do their own cache maintenance. And `uncached` is refused where the protection unit
cannot express a memory type and the memory is data-cached; where the part has no data cache
over it, as the ESP32-C6's SRAM has none, both values are equivalent and both admitted.

`ends: never` keeps the init resident until reset. `ends: <task>` ends the system when that
task's entry returns or calls `exit`, or the task faults, which is how a plain app's `main`
returning shuts the system down.

**A plain app uses a default composition file.** Each
board carries `boards/<board>/composition.yaml`, from which the kernel package builds and exports
a system target, `KickOS::system_default`.

**The user's CMake stays plain:** `add_executable` and
`target_link_libraries(app KickOS::kernel <system>)`. An integrator turns a composition into a
system target with `kickos_compose(<system> <composition.yaml>)` -- the table, the init, the
packaged drivers it names and the link settings -- and hands it over with the kernel; which system
target is linked is the choice of composition. The entry names a composition declares are the
contract between the two, a missing one being a link error naming it. Linking no system target
is a link error too, the kernel referencing a symbol whose name is the message, and linking two
is a duplicate symbol, so no system boots by accident. The checks that need the linked image
become linker-script `ASSERT`s the system target brings, a post-build step being unable to ride a
usage requirement. The file names `program: main`, the executable's own `main`, which runs at priority 2
under `ceiling: 31`, so `main` may spawn threads
above itself, and declares `ends:` on that task. It is minimal, the kernel console and `main`,
so one file fits every preset of its board, and it is the file a user copies to start
composing. A CI gate admits every board's default against that board's manifest.

## What the tool refuses

Each refusal names the rule it breaks, the rules of each class listed after it:

- **Form**: an unknown field, an ambiguous scalar, a missing required field, a version the tool
  does not know. `form.*`.
- **Order**: a `uses` or `watches` naming something not declared above it, so references point
  backward and no dependency graph is solved; an `ends` naming no task; a use of a driver listed
  under another task's `drivers`. `order.undeclared`, `order.forward`, `order.hosted`. A `uses` or
  `watches` naming a task started on request, which the init never starts; a watched path whose driver
  signals no watcher; a watched path the task does not use; a watched device the task drives itself that
  has no line, or whose lines another watched one has. `form.inapplicable`.
- **Restart**: `restart` on the task `ends` names, whose one exit ends the system, and on a
  packaged driver of a kernel build without fault isolation, the manifest's `protection` stating
  which, where a failing driver thread's trap ends the system. `restart.ends`,
  `restart.no-isolation`.
- **Ownership**: a window, a line or a gate around them held twice; a kernel-owned device named
  in a grant; the board's console device granted to a task `stdout` does not name. Within a chip file, no
  window or port range overlaps another.
  `ownership.device`, `ownership.line`, `ownership.gate`, `ownership.kernel`, `ownership.console`,
  `ownership.pin`, `chip.overlap`.
- **Encoding**: a table holding more than the 65,535 entries of a kind a 16-bit index reaches,
  or a value that reads as none where none may stand; a window the unit cannot encode and more
  windows for a task than `KICKOS_MAX_THREAD_WINDOWS`, its region budget, a watcher's
  `/init/status` among them, both of which the spawn checks whether or not the build enforces its
  unit; a task watching more than the 32 tasks the bits of its notification stand for; on a
  translating board a device window that is not whole pages, which the kernel never maps, a device
  alone in its page being described at page size in the chip file; a shared region rounds up to the
  granule instead; a bus master's window on a chip whose bus gate refuses without a fault and opens
  nothing to the bus masters (the ESP32-C6). `encoding.table`, `encoding.window`, `encoding.budget`,
  `encoding.watches`, `encoding.page`, `encoding.bus-master`.
- **Enforcement**: a grant the platform cannot enforce -- a bus-side unit, a gate coarser than
  the window, a bus master, no unit or no privilege split -- unless its named limitation is in
  `accepts`; a port range held twice or overlapping a kernel-owned one, as a window is.
  `enforcement.*`.
- **Supply**: counts against the kernel's pools, per-task budgets and capability supply, each
  refusal naming the Kconfig knob that would have to grow; a task's capability-bearing grants,
  all delegated at its spawn, against `KICKOS_MAX_SPAWN_GRANTS`; a task's name and `args` against
  `KICKOS_MAX_ARGC` strings and `KICKOS_ARGV_MAX` bytes, each final NUL counted; on a region board the init's
  self-grants against what root's region set holds past its static regions and its stack, and
  its reservations against the RAM owner table size where the build enforces its unit; on a
  translating board each address space's range records, the init's and each task's, against
  `KICKOS_ASPACE_RANGES`; on a region board, the init's blocks, shared regions, ring blocks and
  stacks against the RAM the arena is carved from, the link checking the arena itself.
  `supply.pool`, `supply.budget`, `supply.cap-table`, `supply.spawn-grants`, `supply.stack`, `supply.args`,
  `supply.init-windows`, `supply.reservations`, `supply.ranges`, `supply.arena`, `supply.ram-bytes`, `supply.dma`,
  `supply.size`;
  a second driver with a ring block under one task's `drivers`, or one on a build that
  translates, `supply.hosted-block`; on a chip that holds one task, a second task beside the
  init, a task's `watches` or a `shared` region, `supply.one-task`.
- **Scheduling**: a task, or a packaged driver's thread at its priority plus its offset, outside
  the kernel build's priority range; a `ceiling` below its task's `priority` or outside that
  range, and one on a packaged driver, whose ceiling is its priority plus its threads' highest
  offset; a declared `core` the kernel build lacks; a task taking a
  line not on exactly one core; `stdout` naming the endpoint of a driver that cannot take the console, or of a
  driver listed under a task's `drivers`; a console driver that declares no `config` right and that `stdout` does not name; a task that writes standard output declared
  before the task `stdout` names, which the init starts; the init's priority, stated or defaulted, outside the kernel
  build's range. A thread at or above the init's priority that never blocks starves the init,
  which is the user's choice: the init then handles no death and does not end the system. A
  stdout writer above the driver thread receiving on the console's endpoint is the user's choice
  too: the rendezvous has no priority inheritance, so each of its writes waits until nothing
  above that receiver is ready, and it costs that writer alone the latency.
  A driver listed under a task's `drivers` with a thread at or below that task's priority or
  above its ceiling, or listed by a task stating no `core` on more than one kernel core.
  `scheduling.priority`, `scheduling.ceiling`, `scheduling.core`, `scheduling.line-core`, `scheduling.console-driver`,
  `scheduling.stdout-order`, `scheduling.init-priority-range`, `scheduling.hosted`.
- **Memory type**: a shared region's `cache` against who shares it, as the composition section
  states. `memory.uncached`, `memory.cached-incoherent`.
- **Partition**: the node compositions admitted together by the partition build
  (`kickos_compose(<system> PARTITION <node0.yaml>...)`, `kickos_compose partition`): `partition.device`, `partition.line`, `partition.pin`, `partition.port`,
  `partition.unserved`, `partition.region`, `partition.cached-incoherent`,
  `partition.gate-budget`, `partition.lone` and `partition.bootloader`. Before it, a device two nodes of a partition grant, and a `cached` region shared across
  nodes the chip file does not declare coherent, unless accepted. One composition's admission
  cannot see either: the partition build admits the node compositions together. A node composition
  admitted alone passes unless it names a crossing or a partition region, and the tool prints what
  it did not check against the other nodes.

The descriptions' own rules are `chip.*` and `board.*`, a name that resolves to nothing or to two
things is `name.*`, a packaged driver's roles and authority are `driver.*`, a port range among
them included, since a driver's descriptor takes every window role as a device window
(`driver.port-window`), and a driver task on a chip that holds one task (`driver.one-task`), and
a use of a bus naming a chip select the board does not wire
to it (`driver.chip-select`), a right `<kickos/sys/rights.h>` does not list is `name.right-unknown`, and a manifest's own are
`manifest.*`, a driver declaring a right `<kickos/sys/rights.h>` does not list among them
(`manifest.right`) and a console driver declaring no `write`, the right every stdout seat carries
(`manifest.console`, which also holds a console driver to the `handover` posture).

## The emitted table

One constant table per image, in memory every task can read. It carries no authority: every
capability it mentions is already in the kernel, and reading another task's entry reveals
addresses, not access.

Every index is 16 bits and every count names the Kconfig knob that bounds it. Sixteen bits is a
ceiling of the format, 65,535 entries of a kind, chosen to cover every configuration the kernel
supports; a larger one would need a new table version, which the header's version field is there
to carry. A string is an offset into the pool. None is 0xFFFF in every field that can hold it, so
such a field carries at most 0xFFFE: a kind's last index is 0xFFFE, and a line numbered 0xFFFF is
refused. A task's `driver` is its driver's index in the manifest's catalogue, which lists drivers
by name, and a `core_mask` of 0 leaves the task unpinned.

```text
header    magic u32, version u16, flags u16 (ends: never / on a task),
          ends_task u16, task_count u16, grant_count u16, ref_count u16, region_count u16,
          pin_count u16, strings_size u32, init_priority u8 (the init's `priority`),
          rsv0 u8[7] (zero); the arrays follow in this order:
          task[], grant[], ref[], region[], pin[] (each a pin's number, u16), then the strings,
          then each task's args

task      name u32, block u32 (a packaged driver's ring block in bytes, or 0),
          entry (a pointer: user code, or a packaged driver's instance),
          driver u16 (catalogue index, or none), ceiling u8 (the grant's priority ceiling: the
          task's `ceiling`, or a packaged driver's priority plus its highest thread offset),
          stack u32, priority u8, restart_max u8,
          flags u16 (console: the task that takes the console, a packaged driver or a program; block_uncached: its ring
          block is self-granted KOS_MEM_NOCACHE; on_request; hosted: a driver listed under
          task `host`'s `drivers`, placed after every task, with no declaration; program: its
          entry is a program's `main(argc, argv)`),
          core_mask u32, authority u32 (the word the spawn seats),
          first_grant u16, grant_count u16, cap_grant_count u16,
          first_use u16, use_count u16      -> ref[]: the tasks whose endpoints it uses
          first_watch u16, watch_count u16  -> ref[]: the tasks it watches, a path's being its server
          host u16 (a hosted driver's task, or none),
          program u32 (a program task's program, a string the init finds it by, or
          0xFFFFFFFF for the executable's own),
          first_pin u16, pin_count u16      -> pin[]: the pins the init gives it
          args u32 (its args, in bytes from the header, or 0 for its name alone)

grant     kind u8 (endpoint_serve, endpoint_use, notification, window, ports, region, line,
          status, port, endpoint_hosted: the endpoint of hosted driver `target`, passed to its
          host; watcher: a signal on the `/init/events` of task `target`, which watches the endpoint
          this task serves; hold_serve, hold_use: the second endpoint of a bus (`reference/bus-service.md`), as the
          two endpoint kinds), flags u8 (ro, uncached; a line: level), cap_slot u16 (the slot a capability-bearing grant
          lands at, or none), name u32 (what the task looks it up by), path u32,
          target u16 (the served endpoint's task, or the region), window u16 (a window-kind
          grant's place in the spawn's window list, or none),
          base u64 (a window's PHYSICAL base, or a port range's first port),
          size u32 (bytes, or ports), line_index u16, line u16 (the source number the kernel
          takes), badge u32 (an endpoint use's badge, for a bus its chip selects and the client's number
          on it, then its rights, which the init
          mints the delegated copy with; for a watcher, and for a line of a device its holder
          watches, the bit it raises plus one; 0 for none), rsv0 u32 (zero)

ref       task u16
region    name u32, size u32, flags u8 (uncached)
strings   the names, NUL-terminated
args      its argv as kos_task_create gives it to the kernel, in words of the machine: the count
          and size, each string's offset and a zero, then the strings
```

The composition's `heap` is not in the table: the link carries it.

`cap_grant_count` is what admission holds within `KICKOS_MAX_SPAWN_GRANTS`; `use` and `watch`
are what readiness and death reports follow. A generation per task, which the readiness rule
needs, is run-time state the init keeps, not part of the constant table.

The layout is `<kickos/sys/table.h>`, installed with the user API, since the `kos_self_t const*
self` a task receives points at its `task` record: the init and the lookup library read the table
through that header, and user code only passes `self` back. Reserved zero fields pad each record
to a multiple of four bytes, eight where it holds a 64-bit field, and the entry takes eight bytes
wherever a pointer takes four, so each record has one size and one set of field offsets on every
architecture, which the header asserts, and the arrays follow one another with no gap. The layout
version is `KICKOS_TABLE_VERSION`, which the build writes into the generated
`<kickos/sys/table_version.h>` and into the manifest's `abi`; the tool refuses a manifest whose
layout it does not emit. `kickos_compose emit` writes the table as one C source of designated
initializers, the same for the same inputs, and the system target's `kickos_table` points at its
header. It declares each entry `extern`, so a missing one is a link error naming it, each
declaration under a `#line` giving the entry's line in the composition, so a declaration the
compiler reports is reported against the composition, and an entry
that the source defines, or that its headers' `kos_`, `KOS_` and `KICKOS_` names could take, is
refused.

A task's grants are contiguous and in declaration order: the order its entry writes its fields
in, and each field's items in theirs. `serves` is an endpoint served, each of `uses` an endpoint
used whose target is the serving task and whose badge carries the chip selects it names and the
rights it holds, one of a bus followed by its hold endpoint under the same badge, `watches` one notification named `/init/events` and the
read-only status window `/init/status`, the watcher's own status block, a crossing served or used a
`port` grant whose flags are the right the init delegates from the port the kernel seated in root,
`KOS_CAP_WAIT` to its server and `KOS_CAP_SIGNAL` to a user, its base the port and its target the
node the partition list names its server, ordering nothing, each of
`devices` a window or a port range, named by its path or, for a packaged driver, by its window
role, each of `maps` a region, `ro` as written, and each of `lines` a line by the name it is
bound to, a packaged driver's in the order of its line roles. They are of two sorts. A grant that
carries a capability, an endpoint served or used, a crossing, a notification or a line, is delegated at spawn,
and those grants alone are numbered: the i-th of them lands at slot `KOS_SPAWN_DELEGATED_CAP0 + i`, the slot the table records. A window, a port
range, a shared region or the status window is a mapping the spawn makes in table order, occupies
no capability slot, and records its place in the spawn's window list instead. A packaged driver's
grants record neither a slot nor a window's place, its `Descriptor` placing what each of its
threads receives. The status window's size is the count of tasks the watcher watches times the
manifest's status record size, rounded as a shared region is, and its base is 0: the init's
reservation places it. A partition region carries `KOS_TABLE_REGION_PARTITION` and its `offset` in
the user share, which the partition build places in node 0's declaration order at the alignment
every node mapping it needs; the init maps it at the share's base plus that offset and never
reserves it.

**The table carries every device fact the init needs, so no kernel device catalogue is
required.** A window grant states its physical base and size, a port grant its first port and
count, and the kind says which: the init hands exactly those to the spawn, and the kernel checks
  them against its reserved blocks and one-holder rule. What the table never
carries is the address a translating board maps a window at, which the kernel chooses and
`kos_window_get` reads back: see the next section. A physical base is a chip fact, public in the
chip file, and granting nothing.

## The export manifest

What the installed kernel package carries so that a composition is checked without the kernel's
source tree: one YAML file, same subset, generated when the kernel build is configured, from its
resolved configuration, its protection unit, its descriptions and its driver declarations, and
installed beside the package's CMake files, where `kickos_compose` finds it.

| section | contents | from |
| --- | --- | --- |
| `abi` | `table`, the version of the emitted table's layout; `cap_reserved`, the capability indices the kernel reserves in every table; `symbol_prefix`, what the link spells before a C name, `""` or rx-elf's `_` | declared in `cmake/manifest.cmake`, `KICKOS_CAP_FIRST_DYNAMIC` in `cmake/cap_geometry.cmake`, and the prefix in the toolchain file of an ABI that adds one |
| `target` | board, chip, arch; cores, kernel cores; on an AMP node, its node, the partition's nodes, its ports and the bytes of its user share | the resolved Kconfig, and the node and port list as `tools/kconfig/genconfig.py` derives them |
| `protection` | whether the build enforces its unit; the window rule, `pow2` (a power of two, naturally aligned), `granule` (a multiple of the smallest window, 16 bytes on a region build whose seam states no unit) or `none` (a translating build, whose page is its chip file's), and the smallest window, as the seams state them whether or not the build enforces, the kernel rounding every arena block and checking every device window by them either way; `KICKOS_MAX_THREAD_WINDOWS` as `thread_windows`; whether a fault ends its task rather than the system, as `fault_isolation` | `KICKOS_MEMORY_ENFORCED`, `KICKOS_FAULT_ISOLATION`, `KICKOS_HAVE_ASPACE`, the chip file's region rule, and the resolved Kconfig |
| `pools` | every `KICKOS_MAX_*` but `KICKOS_MAX_THREAD_WINDOWS`, `KICKOS_ARGV_MAX`, every `KICKOS_BUDGET_*` default, `KICKOS_MAX_SPAWN_GRANTS`, the RAM owner table size, `KICKOS_ASPACE_RANGES` | the resolved Kconfig |
| `threads` | the priority range; `KICKOS_MIN_STACK_SIZE` as `min_stack`; `KICKOS_USER_STACK_SIZE`, the stack a runtime spawn defaults to, as `user_stack`; the idle and root stacks; `KICKOS_STACK_ALIGN` as `stack_align`; `stack_stride`, the block every stack is where the thread pointer is SP masked, or `none` | declared in `cmake/sched_geometry.cmake` and `cmake/stack_geometry.cmake`, the stride as the top-level `CMakeLists.txt` derives it, and the resolved Kconfig |
| `descriptions` | the board's chip and board files, by their path beside the manifest, on a board that has them; admission and emission against the manifest read the board and chip there and nowhere else | `platform/<chip>/<board>.yaml` and its chip file, copied beside the manifest |
| `default` | `composition`, the board's default composition, by its path beside the manifest, on a board that has one, which needs its descriptions | `boards/<board>/composition.yaml`, copied beside the manifest |
| `init` | `status_record_size`, one watched task's record in a watcher's status block, which sizes the watcher's `/init/status`; `private_record_size`, one record in its private block, which holds one per task and one per shared region; `free_regions`, the regions root's set holds past its static regions and its stack, which the init self-grants into on a region board | `cmake/init_geometry.cmake` beside `cmake/driver_geometry.cmake`; `KICKOS_MPU_MAX_REGIONS` in `cmake/mpu_geometry.cmake` less the static regions root's linker script bounds and its stack |
| `drivers` | the packaged driver catalogue: window and line roles, threads with their priority offset, stack and capabilities, the endpoints and notifications each creates, ring block and its memory type (`block_cache`, `cached` or `uncached`), endpoint posture, readiness barrier, whether it takes the console, and its start | `kickos_add_driver`, and what the shared bring-up creates as `cmake/driver_geometry.cmake` declares it |

The catalogue lists the drivers this build declares, and a composition naming a `driver` the
catalogue does not list is refused.

A sim build's smallest window is the page size of the host that generated its manifest, the sim's
`arch_mpu_min_region` being that host's `mprotect` granule, so a sim manifest describes the host
it was built on.

Two things are known only once the user's image is linked -- its thread-local block and its data
carve -- so admission runs twice: the composition against the manifest when the system target is
built, and the image's layout against the arena at the link, as linker-script `ASSERT`s the
system target brings. Both refuse with a message naming the rule.

## The host tool

One Python package under `tools/`, run under `uv` with its dependencies declared beside it,
and installed with the kernel package, with its declaration and lock, in a `compose` folder beside
the package's CMake files. It reads YAML through ruamel.yaml, which reads YAML 1.2,
so `yes` is a string the schema refuses as a boolean, refuses a duplicate key and keeps each
node's line; the subset's own refusals are checked on those nodes. A refusal reads
`<file>:<line>: <rule>: <message>`, and every rule has an arm that reddens when the rule is
removed. A run that refuses exits 3, so a caller tells a refusal from a tool that did not run. The kernel build runs it on the board's default composition against its own manifest,
so a build whose default no longer fits fails; `kickos_compose` runs it on the integrator's.
Without a manifest it checks a composition against the descriptions alone and says that only their
rules ran. Its `chip` subcommand writes the kernel's chip headers, tables and link values from a
chip file at configure.

## The Kconfig split

Classified against the rule that Kconfig configures the kernel and the composition configures
userspace:

- **Moves to the composition or is deleted, being userspace.** the service-list selection knob and
  the pin-map selection knob are deleted: services are tasks and pins are the board file's.
  `KICKOS_USER_HEAP_SIZE`, the libc heap the image carves, becomes the composition's required
  `heap`; no knob is left. The init-provider CMake cache entry is deleted: there is one init.
- **Stays, being the kernel.** Cores and the multicore model; the whole AMP partition, ports
  included; the memory model and paging mode; every pool, budget, spawn-grant bound and
  capability supply; the kernel's own stacks, idle's and `KICKOS_MIN_STACK_SIZE`; the kernel
  console and telemetry transports; the debug, self-test, bench and diagnostic knobs; the
  multi-instance sim knobs.
- **Stays, with a different reason than a first reading suggests.** `KICKOS_USER_STACK_SIZE` is
  the stack the kernel gives a runtime spawn that brings none, which a nested init relies on;
  a composition declares its own tasks' stacks and never restates it. `KICKOS_ROOT_STACK_SIZE`
  is the init's, and the init is KickOS's code.
- **Stays as a selection, its facts moving to the chip file.** The board, chip and arch
  selectors choose what the kernel is built for; what the chip is comes from its file. The GIC
  version is a fact on silicon and a machine option on QEMU `virt`, so it stays a knob there.
- **Derived, unchanged.** The knobs without a prompt, computed from the others.

The same rule classifies each board's own `Kconfig`.

## Where a window sits

On a translating board the kernel chooses each window's address in the task's own space.
`kos_window_get` returns that address to the holder; on a region board it returns the
physical base, and on the sim the address the host gave the device's registers. Tasks cannot
assume that a window has its physical address or the same address in another task. Randomized placement is a later policy, separate from kernel
placement.

Shared memory can be mapped at different addresses in different tasks. Data exchanged
through it therefore uses offsets, not stored pointers. Delegation does not promise to
preserve a reservation's address.

## The lookups

`kos_self()` answers the table entry of the declaration the caller runs in, so one program can
serve several task instances and find each instance's grants. Every lookup reads it. Capabilities
and windows are per thread, so the lookups answer for the task's entry thread, the one the
kernel started. A thread the task creates may read `kos_self()`, but holds only what its own
spawn delegates, which the entry passes it.

- `kos_grant_endpoint` and `kos_grant_notify` return `kos_cap_t`.
- `kos_grant_mmio` and `kos_grant_mem` return `kos_window_t`; accessors provide the
  window's address and size. `kos_grant_ports` returns a port-range window whose address
  is its first port. Privileged ports remain outside the task's direct I/O grant and use
  `kos_port_reg_write`, subject to possession, register allowlist and value mask.
- `kos_grant_irq` returns `kos_line_t`, including its capability and index within the
  device. It takes the name a line has in `lines`, or the path of one a watched device gave. `kos_task_status(i, &status)` reports the i-th watched task's name, or that of the task serving
  the i-th watched path, its
  liveness, deaths, restarts left and dependency-down state. On a chip that holds one task no
  task watches, so it answers `-KOS_EINVAL` for every `i`.

An absent grant returns an invalid handle whose accessors return null, zero or
`KOS_CAP_NONE`. The table and `kos_self()` are readable conveniences, not authority: kernel
capabilities and mappings determine what a task can use. A caller substituting another
task's entry gains no access.

## Readiness

A serving task becomes ready on its first wait to receive on the endpoint it serves,
after any packaged-driver readiness barrier and console handover. A task that serves
nothing becomes ready when spawned. The kernel reports the first receive to the
creator's notification, alongside death reports.

The init starts a task only when every endpoint it `uses` is ready. It scans tasks in
file order, skips blocked tasks and rescans them on readiness changes; file order
breaks ties without letting one blocked service stop independent tasks. If a server
exhausts its restart count before becoming ready, dependants remain unstarted with a
dependency-down status, which their watchers can read.

A ready report is a hint about one server instance. The server may die before the init
handles it, and notification bits can merge ready and death. The init therefore reads each
reported task's state rather than its bit, and checks that a pending client's server is still the
live instance that became ready, the generation being the task handle's, new at each start. A
restarted server becomes ready again at its own first receive; a call made in the gap waits for it,
as long as its deadline allows.

## The init's walk

1. At boot, reserve the init's private block, each watcher's status block, the shared regions,
   the ring blocks and, where SP is not masked, the user tasks' stacks, which the kernel hands out
   zeroed, so each region is zeroed once; create every served endpoint and keep it with HANDOUT and without WAIT;
   create each watcher's notification.
2. Scan tasks in file order. Leave a task pending while an endpoint it `uses` is unready.
   For a ready user task, create its kernel task, arm its watch, claim its lines, mint a copy of
   the endpoint each badged use names carrying its badge, and spawn it with its windows in table
   order and its capability-bearing grants in declaration order, a badged use delegated from its
   copy, which the init closes once the spawn holds it.
3. For a packaged driver, follow its exported `Descriptor` with the endpoint created at boot. For the
   task `stdout` names, a driver or a program, publish its endpoint as the console before claiming its
   lines and creating it, then narrow the init's capability to drop the receiving right the publish
   seated, and start nothing else until the task receives or is dead. A start refused past the publish
   gives the console back. A restart of
   it repeats the handover. Admission requires the task `stdout` names before tasks that write
   to it.
4. If resident, wait for notifications. Read each reported task's state, a failed start being a
   death; start newly unblocked tasks in file order only when the server instance is still live
   and ready. Release the dead task, tell watchers, and restart it with the same grants while its
   count remains. Once retries are spent, drop HANDOUT so callers get `-KOS_ECONNREFUSED`, and
   mark its pending dependants as dependency-down.
5. End the system when the declared ending condition occurs.

**What one task costs**, which admission counts against the manifest's pools and budgets and the
init spends exactly:

- a kernel task; the boot's are one idle task per kernel core and the init's;
- on a region board, its `ram_bytes`, set aside in the arena whether it reserves them or not;
- a memory domain on a region board where it brings a ring block or starts on request, its creator
  being free to give it one, the kernel keeping two, a mapped region being a window; on a translating board every task, the init's included, spends
  one;
- its threads: a user task's one, at its `stack`, or each thread a packaged driver's catalogue
  declares, on the kernel's default stack of `KICKOS_USER_STACK_SIZE`, each one whole stride where
  the thread pointer is SP masked; the init's own thread is root's slot, the one thread
  of the init's budget;
- the endpoint it serves, or a driver's catalogue endpoints, held for its users and by the init;
  a task started on request is passed its endpoint by its creator, whose budget pays for it,
  and the init holds nothing for it;
- a notification when it watches, or a driver's catalogue notifications;
- an IRQ binding per line, which the init claims and passes on at the spawn; a task taking a
  line, a packaged driver included, is pinned to its declared `core`, where its lines are
  claimed and waited on;
- at the spawn, a user task's capability-bearing grants, and each driver thread's catalogue
  capabilities, within `KICKOS_MAX_SPAWN_GRANTS`;
- its windows within `KICKOS_MAX_THREAD_WINDOWS`: its devices, the regions it maps and, for a
  watcher, `/init/status`;
- on a translating board, range records of its own space within `KICKOS_ASPACE_RANGES`: two for
  its image, one per thread's stack, one per window, and one for its data mapping, a user task's
  stack block, on which its one thread runs, or a driver's ring block.

The init keeps for life its own notification, each AMP port, every served endpoint, the console's
included, with HANDOUT, and each watcher's notification. While it starts or restarts a
task it holds besides that task's lines and one badged copy of its own notification, and for a
driver with a notification that notification and the most badged copies one step of its bring-up
holds: one while it binds a line, or the most one thread's spawn mints, which the catalogue
declares per thread. Its budgets and its capability table, as wide as it holds, are
counted at what it keeps plus the most one start holds, whatever order the starts come in.

The init reserves, once for life, its private block, the task count plus the shared region
count times the private record size the manifest's `init` section declares, each watcher's
status block, the count of tasks it watches times the status record size it declares, each
shared region, each ring block and, where the thread pointer is not SP masked, each user task's
stack. On a region board it self-grants its private block, each status block and each ring block
into root's region set, whose `KICKOS_MPU_MAX_REGIONS`
root's code, its static data where the build carves that window, and its stack already hold, a
self-grant spending a region whether or not the build enforces, root being unprivileged on every
build; and where the build enforces its unit each reservation spends one of
the RAM owner table size. On a translating
board its own space holds its image's two range records, its root stack's and one per
reservation, a self-grant taking the range its reservation holds, within `KICKOS_ASPACE_RANGES`.

A user task's `stack` is at least `KICKOS_MIN_STACK_SIZE` and a multiple of `KICKOS_STACK_ALIGN`;
the thread-local block on top of that floor is a fact of the linked image, so the link-time
`ASSERT`s the tool emits check it. Where the thread pointer is SP masked every stack is one
stride-sized, stride-aligned block, so there a `stack` is a requested minimum: one above the
stride is refused, and the init gives each thread a whole stride and never hands the
composition's figure over as a caller stack. On a region board the idle and root stacks, then the
init's reservations in the order above, then the kernel's default stacks of
`KICKOS_USER_STACK_SIZE` in start order, each on the stride's alignment where SP is masked, are
carved from the chip file's arena entry, each rounded and aligned as the allocator places it, below the
range each task's `ram_bytes` sets aside from its top; the
heap is the link's, below the arena, and the link's `ASSERT` stays the final word on the arena.

## Beyond boot: the nested init

A task with the required authority can create tasks and map memory at run time; the
boot init is one user of those kernel calls. It may delegate task-creation authority to
a nested init. A nested init receives readiness and death reports for the tasks it
creates and can use the same restart rules. No kernel or provisioning path singles out
the boot init.

The table's 16-bit indices describe the configured system, while kernel pool limits
remain configurable. A per-spawn grant bound limits one operation, not the lifetime
number of tasks.
