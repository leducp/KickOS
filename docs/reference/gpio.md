<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The GPIO class

`<kickos/driver/gpio.h>` is one contract for the GPIO of every chip that has a port a task can be
granted. It is C, a plain struct and free functions, and the header is the exact contract of each call.
This page says what each chip gives, and what the holder of a port's window can reach.

## What a program writes

The board file names the pins:

```yaml
devices:
  /dev/gpio0: { device: /raw/gpio/1, pins: [PTB21] }
```

The composition grants the port to the task, which then holds the pins of every `/dev/gpio` entry over it:

```yaml
    devices: [/raw/gpio/1]
    accepts: [coarse_gate, device_not_isolated]
```

And the program opens them as an output, and drives it:

```c
struct kos_gpio led;
struct kos_gpio_mode mode = {0};
mode.direction = KOS_GPIO_OUTPUT;
mode.level = 1;
int32_t rc = kos_gpio_open(&led, "/dev/gpio0", &mode); /* NULL for an input with the board file's pad */
if (rc == 0)
{
    kos_gpio_toggle(&led, led.mask); /* no system call from here on */
}
```

- A handle is a group of pins one register access reaches, which are pins of one port. A program holds as
  many handles as it wants, over one port or several.
- `kos_gpio_open_pins` takes pins by number, `KICKOS_PIN_PTB21`: those a composition gives the task under
  `pins:`, or a chip select a driver reads from its own board device. `kos_gpio_open_window` is the same for
  a thread that was handed the window when it was created.
- The mode of an open states the direction, the level an output starts at, the pull and the open drain. A
  field left 0 keeps what the board file states for that pin. A pad that lacks a setting answers
  `-KOS_ENOTSUP`, and nothing is changed. `kos_gpio_caps` says what the pins have, and `kos_gpio_config`
  changes the mode later. The drive, the slew and the speed of a pad are the board file's alone.
- A pin belongs in one handle at a time. A second open of a pin sets it up again, and nothing refuses it.
- `kos_gpio_set`, `kos_gpio_clear`, `kos_gpio_toggle`, `kos_gpio_write` and `kos_gpio_read` are inline
  accesses to the port through the task's window. **They check nothing**: not that the handle is open, not
  that a pin is an output. A bit outside the handle is dropped in silence.
- `kos_gpio_close` makes the pins inputs and gives each pad back its released state. A task that ends without
  closing leaves its pins as they are, as for every device. A call on a closed handle answers `-KOS_EBADF`,
  and closing it again answers 0.
- `kos_gpio_watch` has a pin wake its task on an edge or a level: "Waiting on a pin", below.

An image links the class with `kickos_link_class_backends(<app> gpio)`.

## From reset to the open

A line that selects a device or holds it in reset must not move while the system starts.

| moment | what the pin does |
| --- | --- |
| from reset to the open | what the chip leaves it: an input. Pulled down on the RP2040 and RP2350, pulled up on the SAM3X8E, weakly held on the i.MX RT1062, pulled down or up by pad on the CV1800B, floating on the others, a few debug and strapping pins aside. The board file has no say yet: a line that must idle at a level from power-on needs a resistor on the board |
| the open, as an output | straight from there to its level. The other level never shows, but on the PL061 |
| the open, as an input | the pull and the open drain of its board row, from the open on: `pull: up` on the row holds the line from there, but over an output left at 0, below |
| a new open of an output that already drives its level, as after a restart | it keeps driving, without a gap |
| after a close | an input, with the pad the chip starts from |

An open-drain line is never driven high on the way, whatever its last holder left. The pins of a handle are set up
one after another, lowest bit first, each whole before the next. Where a wrong moment remains, it is while that
one pin is set up:

- **PL061:** its data register takes a level only from a pin that is an output. A pin opened at 1 shows 0 between two
  accesses.
- **K64F, i.MX RT1062, i.MX 8M Plus, CV1800B, ESP32, ESP32-C6, RX72M:** the direction is a register of the port, and the
  function is the kernel's. A pin that an earlier holder left as an output at the other level, under another
  function or not, drives its old 0, or lets go of its old 1, until the open writes the new level. An input opened
  over an output left at 0 drives that 0 until it is made an input, whatever its pull. This lasts for the end of one
  system call and a few accesses, and longer if another thread runs in between.
- **XMC4800:** one register field holds the direction and the open drain, so an output whose level changes passes
  through an input with no pull, whatever the board row says, with interrupts masked, for the time of two
  register writes.

## What each chip has

"One write" means that the call cannot undo what drives another pin of the port at the same moment. Where set
and clear are a read and a write of the whole port, whoever drives pins of one port must take turns.

| chip | set, clear | toggle | read | pull | open drain | drive | slew, speed | manual |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| K64F | one write | one write | pad | up, down | yes | 2 | slew 2 | K64P144M120SF5RM Rev. 5, 55.2.2 to 55.2.6, 11.5.1 |
| STM32F411 | one write a pin | read, write | pad, one read a pin | up, down | yes | - | speed 4 | RM0383 Rev 4, 2.3.3, 8.4.1 to 8.4.6 |
| XMC4800 | one write | one write | pad | up, down, on an input | on an output | the `PDx` codes, by pad class | in the drive | Reference Manual V1.3, 26.8.1, 26.8.2, 26.8.5, 26.8.6 |
| RP2040 | one write | one write | pad | up, down, keeper | the pad has none | 4 | slew 2 | RP-008371-DS-1, 2.3.1.7, 2.19.6.3 |
| RP2350 | one write | one write | pad | up, down, keeper | the pad has none | 4 | slew 2 | RP-008373-DS-2, 3.1.11, 9.11.3 |
| SAM3X8E | one write | read, writes | pad | up | yes | - | - | Atmel-11057, 31.5.1 to 31.5.6, 31.7 |
| i.MX RT1062 | one write | one write | pad | up (3 strengths), down, keeper | yes | 8 | slew 2, speed 4 | IMXRT1060RM Rev. 3, 12.6.1, 11.6.170 |
| i.MX 8M Plus | read, write of the port | read, write | pad | up, down | yes | 4 | slew 2 | IMX8MPRM Rev. 3, 8.3.5.1, 8.2.4.284 |
| CV1800B | read, write of the port | read, write | pad, and an output what it drives | up, down, keeper on the 1.8 V pads | the pad has none | 8, 4 on the 1.8 V pads | slew 2 | CV1800B/CV1801B Preliminary Datasheet, 12.5.5; CV180xb-Pinout-v1.xlsx, sheets 1 and 3 |
| ESP32-C6 | one write | read, writes | pad | up, down | yes | 4 | - | TRM v1.2, Registers 7.1 to 7.8, 7.13, 7.20 |
| ESP32 | one write | read, writes | pad | up, down; none on GPIO34 to 39 | yes | 4 | - | TRM v5.8, Registers 6.1 to 6.15, 6.30, 6.34 |
| RX72M | read, write of the port | read, write | pad | up | yes | up to 3, by pin | - | R01UH0804EJ0120 Rev.1.20, 22.3.1 to 22.3.9 |
| PL061 (`virt` arm64) | one write | read, write | pad | - | - | - | - | Arm PrimeCell GPIO (PL061) TRM, DDI 0190 |

- P14 and P15 of the XMC4800 and GPIO34 to 39 of the ESP32 have no output: `-KOS_ENOTSUP`.
- `kos_gpio_write` moves all its pins in one write on the XMC4800, the i.MX 8M Plus, the CV1800B, the RX72M and
  the PL061. Elsewhere it sets some and then clears the others, and on the STM32F411 it moves them one by one.
- The PL061 takes a level only from a pin that is an output already, so there an output shows the level it had
  until the next access.
- The i.MX 8M Plus names the pads of UART1 to UART4 alone, so those are the pins it opens.
- The Ethernet and audio pads of the CV1800B have no pull, no drive and no slew to set. Its fifth port, `gpio4`, is the
  RTC domain's, which a watchdog reset leaves alone unless `rtcsys_por_rst_ctrl` says otherwise (3.9): a pin
  of it that was driven stays so until the next open.
- Nothing here turns on the clock of the GPIO of the two i.MX, for an open or for a pin's line. It is on from reset:
  `CCM_CCGR11` to `CCM_CCGR15` of the 8M Plus (IMX8MPRM Rev. 3, 5.1.7.6), and `CCM_CCGR0` to `CCM_CCGR3` of the RT1062
  (IMXRT1060RM Rev. 3, 14.7.21 to 14.7.24), whose boot ROM leaves those four gates alone (Table 9-6). A loader that turns
  it off leaves the first access without an answer.
- Nor that of the CV1800B, on from reset too: `clk_en_0` bits 29 to 31 (3.2.9, p.97), and `rtcsys_clk_en` bits 16 and 18 for
  `gpio4` (p.221).
- The nRF51 has no backend: its manual is not among those this project reads from. The other `virt` machines,
  `mps2`, `an505` and `q35` have no GPIO here.

## Waiting on a pin

A pin that can interrupt has a line, `/pin/<pin>`, that a composition binds as it binds a device's:

```yaml
    pins: [PTC3]
    lines: { sync: /pin/PTC3 }
```

```c
kos_cap_t note;
kos_cap_t line = kos_grant_irq("sync").cap;
kos_notify_create(&note);
kos_notify_bind(note);
int32_t rc = kos_gpio_watch(&in, KICKOS_PIN_PTC3, KOS_PIN_TRIGGER_FALL, line, note);
while (rc == 0)
{
    uint32_t bits;
    kos_notify_wait(1u, KOS_NEVER, &bits); /* hands the line back, then waits */
    serve();
}
```

- The line is one like any other: a capability, watched with `KOS_WATCH_IRQ`, waited on with `kos_notify_wait`, handed
  back with `kos_irq_ack`, which is what `kos_gpio_watch_ack` calls. A pin has one line and a line one watcher.
- `kos_pin_trigger_set` says what the pin raises it on, and changes it later. It is a kernel call: on most
  chips the register is the kernel's. The task must hold the pin, and the pin's line must be bound, by it or by
  another task.
- **An edge is never lost** from the moment the trigger is set. The first edge wakes the task, and those that come before
  the ack are one event at the ack. A new trigger drops what the old one had not delivered, but a bit it raised already
  stays in the notification until a wait takes it. No chip but the RPs tells a rise from a fall when both are asked for, so the class
  does not either: read the pin. The CV1800B has no trigger on both.
- **A level that stands** comes back at each ack. Quiet what drives the pin before the ack.
- The composition refuses the line of a pin its task does not hold (`ownership.pin`), and two pins that share an
  interrupt channel (`ownership.line`). The kernel refuses both again, `-KOS_EACCES` and `-KOS_EBUSY`.
- A port that has interrupt lines of its own gives them to one user: a task that takes them all, by watching the
  port or by naming them, or the pins of the port. The composition refuses both together (`ownership.line`).
- When the pin's holder ends, or lends the pin to another task, its trigger is gone and the pin raises nothing, whoever
  has the line. A create that is refused lends nothing.
- `kos_irq_raise` answers `-KOS_ENOTSUP` for the line of a pin.
- Where two kernels share a chip, either node may have pins that interrupt, but not both: the pins of a port share one
  interrupt and its registers, which two kernels would each read and write. The build refuses the second node
  (`partition.line`). The RPs have a set for each core, so there each node may wait on its own pins. On the ESP32-C6 it is the
  HP node alone: the interrupt of the GPIO matrix does not reach the LP CPU (TRM v1.2, 3.3.1, Table 10.3-1), so its build refuses
  the line (`name.line-unknown`).
- A pin's interrupt takes about 60 instructions more than a device's own line, on a Cortex-M4.

| chip | pins that interrupt | shared channels | triggers | an output hears itself | manual |
| --- | --- | --- | --- | --- | --- |
| K64F | all | none | rise, fall, both, high, low | yes | K64P144M120SF5RM Rev. 5, 11.5.1, 11.5.4, 11.6.3 |
| STM32F411 | all | the pins of one number, PA3 and PB3 | rise, fall, both | yes | RM0383 Rev 4, 7.2.3 to 7.2.6, 10.2, 10.3 |
| XMC4800 | 33 | eight channels: `platform/xmc4800/chip.yaml` | rise, fall, both | yes | Reference Manual V1.3, 4.5, 4.10.2, Tables 4-8 and 4-9 |
| RP2040 | all | none | rise, fall, both, high, low | yes | RP-008371-DS-1, 2.19.3, 2.19.6.1 |
| RP2350 | all | none | rise, fall, both, high, low | yes | RP-008373-DS-2, 9.5, 9.11.1 |
| SAM3X8E | all | none | rise, fall, both, high, low | yes | Atmel-11057, 31.5.10, 31.7 |
| i.MX RT1062 | all of GPIO1 to GPIO4 | none | rise, fall, both, high, low | yes | IMXRT1060RM Rev. 3, 12.3, 12.6.1 |
| i.MX 8M Plus | all it names | none | rise, fall, both, high, low | yes | IMX8MPRM Rev. 3, 8.3.5.1 |
| CV1800B | all | none | rise, fall, high, low | no | CV1800B/CV1801B Preliminary Datasheet, 12.5.5 |
| ESP32-C6 | all | none | rise, fall, both, high, low | yes | TRM v1.2, Registers 7.9 to 7.13 |
| ESP32 | all | none | rise, fall, both, high, low | yes | TRM v5.8, Registers 6.16 to 6.30 |
| RX72M | 53 | sixteen channels, IRQ0 to IRQ15: `platform/rx72m/chip.yaml` | rise, fall, both, low | yes | R01UH0804EJ0120 Rev.1.20, 15.2.9, 15.7.4, 23.2.2 |
| PL061 (`virt` arm64) | all | none | rise, fall, both, high, low | not in the emulator | Arm PrimeCell GPIO (PL061) TRM, DDI 0190 |

"An output hears itself" is what each manual's input path says. Silicon has shown it on the RX72M alone.

The first level of a pin's interrupt is the kernel's. It finds which pins fired, and for each closes the pin's
interrupt, clears its flag and raises its line: the work is bounded by the pins of one port, or of the whole
chip on the RPs and the ESPs. `kos_gpio_config` and `kos_pinmux_set` leave a trigger as it is; `kos_gpio_close` drops it.

What keeps an edge that comes before the ack, by chip. On the STM32F411 and the ESP32, count up to two
interrupts for each wake, and one more after a discard:

| chip | how | where the manual says so |
| --- | --- | --- |
| K64F | the flag, set to raise a DMA request in place of the interrupt | 11.5.1 (`IRQC` 1 to 3, `ISF`), 11.6.3 |
| STM32F411 | the kernel: a masked line latches nothing. The first edge interrupts once more, and the ack replays it | 10.2.2 (Figure 29), 10.3.5 |
| XMC4800, RX72M | the interrupt controller, of a line that is masked | 2.8.4.1 and 2.8.4.2; 15.2.2 |
| RP2040, RP2350 | the flag, ahead of the enable | 2.19.3; 9.5 |
| SAM3X8E | the flag, ahead of the mask | 31.5.10 |
| i.MX RT1062, i.MX 8M Plus | the flag, ahead of the mask | 12.6.1.8.4; 8.3.5.1.8.4 |
| CV1800B | the raw status, ahead of the mask: an edge latches there while it is masked | not said; measured on the part, on `gpio0` and `gpio4` |
| ESP32-C6 | the flag, ahead of the enable | read from Registers 7.9 and 7.12, no sentence says it; `gpiowatch` shows it on esp32c6-wroom |
| ESP32 | the flag, with the enable left on: that it latches without is not said. The first edge interrupts once more | Register 6.16 |
| PL061 | the flag, ahead of the mask | not read: the emulator does so |

- **K64F: no DMA channel may listen to a port.** The port has one DMA request, and the end of a transfer clears the
  flags of every pin of the port that waits for its ack (K64P144M120SF5RM Rev. 5, 11.6.3), so their edges would be lost.
  Nothing here chooses a source for a DMA channel yet.
- **RX72M:** a trigger set on a pin that is a peripheral's, or dropped from it, takes the pin off the peripheral for a few register
  writes, with interrupts masked (R01UH0804EJ0120 Rev.1.20, 23.4.2 (1)).
- **RP2350 A2, erratum E9:** an input whose voltage is between the two levels leaks more than the pad's pull-down takes, and stays
  at about 2.2 V (RP-008373-DS-2, appendix E, RP2350-E9). So a watched pin that only `pull: down` brings low may never fall:
  give it a resistor of 8.2 kOhm or less, or let the line rest high on `pull: up`.

On the i.MX, the CV1800B, the PL061 and the ESP32 the window of a port also reaches its interrupt registers, so its holder can disturb
the pins another task waits on. It is part of what `coarse_gate` accepts. An interrupt it opens for a pin nobody
waits on is closed, and counted as spurious.

## What a window reaches

Holding a pin is per pin, and the kernel checks it at each open and configuration. The levels go through a
window, and no window is as narrow as a pin. So the holder of one can also drive pins that are not
its own:

| chip | raw device | bytes | what its holder drives | and what else it can change |
| --- | --- | --- | --- | --- |
| STM32F411 | `/raw/gpio_data/<port>`, `/raw/gpioh_data` | 256, of the bit-band alias | the 16 pins of the port | nothing |
| RP2040 | `/raw/sio_gpio` | 64 | every pin of the chip | their output enables |
| RP2350 | `/raw/sio_gpio` | 64 | every pin of the chip, in both banks | their output enables |
| SAM3X8E | `/raw/pio_data/<port>` | 32 | the 32 pins of the port | the glitch filter of their inputs. No unit protects this board |
| ESP32-C6 | `/raw/gpio` | 64 | every pin of the chip | their direction |
| XMC4800 | `/raw/port/<port>` | 256 | the 16 pins of the port | nothing: the registers of their function and pads are in the window, and take a privileged write alone (Reference Manual V1.3, Table 26-4) |
| RX72M | `/raw/port` | 96 | every pin of the chip | their direction |
| i.MX RT1062 | `/raw/gpio<n>` | 16 K | the 32 pins of the port | their direction and interrupts |
| i.MX 8M Plus | `/raw/gpio<n>` | 64 K | the 32 pins of the port | their direction and interrupts |
| CV1800B | `/raw/gpio<n>` | 4 K | the 32 pins of the port | their direction and interrupts |
| PL061 | `/raw/gpio` | 4 K | its 8 pins | their direction and interrupts |
| K64F | `/raw/gpio/<port>` | 64 | the 32 pins of the port | their direction. No unit covers the GPIO: every thread reaches every port, window or not |
| ESP32 | `/raw/gpio` | 4 K | every pin of the chip | everything of the GPIO matrix. The chip protects nothing |

The kernel keeps the rest of a port that is cut so, and refuses a window over it. On the SAM3X8E that rest holds
`PIO_PER` and `PIO_PDR`, which take a pin from its peripheral and give it back, and the direction. Three of
these windows took more than an address and a size:

- **STM32F411.** `GPIOx_BSRR` and `GPIOx_ODR` share the smallest region the MPU has with `GPIOx_MODER`, so no
  window over the port itself can be granted. The Cortex-M4 shows each bit of a peripheral register as a word
  of its own, in the bit-band alias (RM0383 Rev 4, 2.3.3). The alias of `GPIOx_IDR` and `GPIOx_ODR` together is
  256 bytes, and the kernel owns every other register of the port. The kernel refuses every window on a
  bit-band alias, but for one that is exactly a row of the chip file's `apertures`: half a row, or two, is
  refused.
- **RP2040.** Its MPU names no region under 256 bytes, and can leave out any eighth of one (RP-008371-DS-1,
  2.4.8, `MPU_RASR.SRD`). The window is the first two eighths of SIO: the FIFOs, the divider and the spinlocks
  are in the others. The QSPI pins have their levels in the window too. They stay the flash's, because their
  function is in a block the kernel keeps.
- **RP2350.** Its MPU names 64 bytes as they are. `GPIO_OE_CLR` is past the window, beside the FIFOs, and the
  kernel writes it when the pin is configured.

A window over pins its holder does not have, where the board or another task uses them, is refused at build
unless the task `accepts: [coarse_gate]`. The message lists those pins:

```text
system.yaml:14: enforcement.port-bank: task `blink` holds `/raw/port/5`, whose registers drive pins it does
not hold: `P5.9`, the board's led `led1`; `P5.1`, task `spi`'s, so it needs `coarse_gate` in its `accepts`
```

## Two tasks on one port

A window has one holder, so two tasks cannot both drive pins of one port: the composition refuses the second
(`ownership.device`). Put the pins in one task, or wire them on two ports. A service that drives pins for
other tasks is not written.

Two threads of one task are in the same case where a unit protects regions, because a window belongs to the one
thread it was granted to: the thread that opened a handle is the one that uses it. On the i.MX 8M Plus, the CV1800B and
the PL061 the whole task reaches the window.
