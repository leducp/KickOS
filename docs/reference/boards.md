<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickOS board support

Status of every board target: what works, what only builds, how to flash it, and
where its console + LED live. Every flash recipe lives in [flashing.md](../flashing.md).
Asking whether KickOS fits a part you have? Start at *Minimum configuration* directly below.

## Minimum configuration

**The floor is 32 KiB of SRAM and 128 KiB of flash.** A part below either is not a target.

| tier | flash | SRAM | what it buys |
|---|---|---|---|
| **minimum** | 128 KiB | 32 KiB | boots, schedules, IPC, MPU isolation where the chip has one, **4 threads**, `thread_local`, fleet-default cap tables, self-test split into several images |

**Do not read a tier as an SRAM number.** The constraint is the arena left after `.bss`, and that
moves with the thread slot count x `KICKOS_KERNEL_STACK_SIZE` and the cap table, neither of which
is visible in the part's datasheet. `frdmk64f` has **256 KiB** of SRAM and still could not afford
twelve threads of 8,192 bytes, so the board provisions **8 x 8,192**. Read each tier as
(threads, stack size, features) and then as the RAM that costs.

### `microbit` is exactly this tier

`microbit` (nRF51822 provisioned at 32 KiB, 256 KiB flash) takes the fleet defaults everywhere
but the thread count:

- 4 thread slots at a 2,048-byte stack, root 2,048, idle 512 -> **10,752 bytes of
  arena**
- `KICKOS_KERNEL_STACKS=1`: the thread slot count blocks, so 5 x 896 = 4,480 bytes of kernel
  `.bss` below the arena. Raising the thread count shrinks the arena while growing the demand
  on it, which is why this board is at 4 and not 8.
- an 8-slot root table, and a 16-slot one for each task that states no `caps`: 128 and 256 bytes
  of `.bss`.

At 128 KiB of flash the self-test runs split into several images, as on `microbit`, whose six
images measure 90-114 KiB of flash each (measured 2026-11-27, `docs/reference/porting.md`'s
*Minimum hardware requirement*).

## This file is the status of record -- code must not restate it

**Validation status lives here and nowhere else.** Whether a board has run on silicon, what it
has been proven to do, and what is still only built are tracked in the matrix below -- not in
code comments, not in `mpu.cmake`, not in a preset `displayName`. A status claim written into
code goes stale silently the moment work lands: nothing compiles it, no test reads it, and the
person who fixes the thing never thinks to grep for prose about it. That is not hypothetical
here -- stale `SILICON-PENDING` / `BUILD-ONLY` markers left in `mpu.cmake` and `CMakePresets`
survived the work that invalidated them and misled two separate audits into reporting
`teensy41` as an unvalidated build-only port months after its enforcement selftest passed on
hardware.

So: code that genuinely needs to mention status carries a **pointer** and no claim --
`validation status: see docs/reference/boards.md` -- and a fixed pass count (`14/14`) is never
written into a build file. What *does* belong in code is a **durable technical fact**: the
Teensy exposes no SWD header, the MKL02 holds the K64F bootloader, the nRF51 has no SysTick,
a baud constant is formula-derived rather than measured. Those are properties of the part, not
of our progress, and they do not drift.

`../../TODO.md` is the live task list. Where it and this file disagree, the code wins, then this file.

## Status matrix

| Board (preset) | SoC / core | Diagnostic LED | Console | Flash tool | HW-validated |
|---|---|---|---|---|---|
| `sim` | host process | -- | host stdout | `ctest --preset sim` | [x] CI |
| `qemu` | mps2-an386 / M4 | -- | semihosting | `ctest --preset qemu` | [x] CI, plain and under PMSAv7 enforcement (see *CI coverage* below) |
| `qemu-m33` | mps2-an505 / M33 | -- | semihosting | `ctest --preset qemu-m33` | [x] CI, plain and under **PMSAv8** enforcement incl. full-C++ `cxxtest` + the `mpu_fault` MemManage trap |
| `qemu-m7` | mps2-an500 / M7 | -- | semihosting | `ctest --preset qemu-m7` | [x] CI, plain and under PMSAv7 enforcement (16 MPU regions) |
| `qemu-m3` | mps2-an385 / M3 | -- | semihosting | `ctest --preset qemu-m3` | [x] CI, plain and under PMSAv7 enforcement (soft-float; no FP switch path) |
| `microbit` | nRF51822 / M0, 32 KiB | -- | semihosting | `ctest --preset microbit` | [x] CI (armv6m run gate; derived expected-skip sets -- see *CI coverage* below) |
| `qemu-riscv` | QEMU virt / RV32IMAC | -- | semihosting | `ctest --preset qemu-riscv` | [x] CI (first RISC-V) |
| `qemu-arm64` | QEMU virt / Cortex-A53 (AArch64) | -- | PL011 UART at `0x09000000` | `ctest --preset qemu-arm64` | [x] CI (first 64-bit ISA, and **emulator only** -- there is no A-profile silicon on this bench; see *Per-board caveats* below) |
| `imx8mp-evk` | QEMU imx8mp-evk / NXP i.MX 8M Plus, quad Cortex-A53 | -- | i.MX UART1 at `0x30860000` | `ctest --preset imx8mp-evk` | (!) **emulated only, and BUILD-ONLY in CI** (the `host` gates; the run gate is a bench step, no runner's emulator modelling the die): witnessed 2026-09-02 under `qemu-system-aarch64` 11.1.0 at 48 of 48. The SECOND armv8a part and the first whose interrupt controller is the die's rather than a machine option. **ONE CORE OF THE FOUR**: the machine models no way to release a secondary -- see *Per-board caveats* below |
| `qemu-riscv64` | QEMU virt / RV64IMAC (QEMU's generic `rv64` core, no `-cpu`) | -- | NS16550A UART at `0x10000000` | `ctest --preset qemu-riscv64` | (!) **emulated only, and gated in CI**: witnessed 2026-12-20 under `qemu-system-riscv64` 11.1.4 with `-M virt -bios none` at 99 of 99. Sv39 paging, the **base** posture. There is no rv64 silicon on this bench, so there is no hardware run. See *Per-board caveats* below |
| `qemu-riscv64-sv48` | the SAME board and image, `KICKOS_CONFIG_VARIANT=sv48` | -- | as above | `ctest --preset qemu-riscv64-sv48` | (!) **emulated only, and gated in CI**: witnessed 2026-12-20 at 76 of 76, same QEMU, the base posture's set less its host gates. **Sv48 paging: one more table level and one more boot table page**, out of one source tree with no edit between the two postures. See *Per-board caveats* below |
| `milkv-duo` | Sophgo CV1800B / XuanTie C906, RV64IMAC, 64 MB | the blue LED (`PAD_AUD_AOUTR`, active-high) | UART0 on the pads labelled 12 (TX) and 13 (RX), 115200 | `tools/load.sh`, from RAM through U-Boot | [x] 2026-12-28: the full selftest, 177 of 177 (1 skipped, 7 partial), `hello`, `cxxtest`, `rootfault` denied by the MMU, `uartirqwit`, `gpiowatch`, `i2cloop`, and the blue LED at a panic; 2026-12-30: `duoeth` and `duoethrestart`; 2026-12-31: `uartecho` and `uartserve`. **The first RV64 silicon** (see *Per-board caveats* below) |
| `qemu-x86_64` | QEMU q35 (ICH9) / x86_64 | -- | COM1, a 16550 at I/O port `0x3f8`, 115200 | `ctest --preset qemu-x86_64` | (!) **emulated only, and gated in CI**: witnessed 2026-08-28 under `qemu-system-x86_64` 11.0.3 on TCG with OVMF (EDK II) firmware, the image booted as a PE32+ UEFI application off an EFI system partition built per run. There is no x86 silicon on this bench, so there is no hardware run; the chip translates, and the kernel half carries no U/S bit, so ring 3 cannot reach kernel memory; SMEP and SMAP, which the floor requires, keep the kernel out of user pages (`qemu_x86_64_uaccess`). See *Per-board caveats* below |
| `esp32c6-wroom` | ESP32-C6-WROOM-1 / RV32IMAC | GP8 (WS2812B, LED2) | UART0, GP16/GP17, 115200 -> CH343P VCOM (`/dev/ttyACM0`) | esptool | [x] full selftest, split into several images (see *The selftest ships as SEVERAL images on three boards*), `mpu_fault` and `rootfault` denials under PMP NAPOT enforcement, diag LED, bench. `c6blink`'s granted pin bank is the canonical per-task PMP proof. **The core runs at 40 MHz**, the reset selection (XTAL / 1) the ROM leaves: KickOS sets no clock tree, `MTIME` counts `CPU_CLK`, and `Reset_Handler` reads that rate off PCR before the constructors, so a boot that keeps the PLL converts at its rate instead, and a rate that is not 160 MHz >> n stops the boot with a printed refusal that only a reset leaves; `wallclock` holds a kernel sleep against the capture host's arrival stamps |
| `esp32-wroom` | ESP32 / Xtensa LX6 @240 MHz | GP2 (D2, active-high) | UART0, GP1/GP3, 115200 -> CH340 (`/dev/ttyUSB1`) | esptool | [x] full selftest on one core and on both, fault dump and bench. **Runs flat: every task can reach every other task's memory and the kernel's** -- see *Per-board caveats* below |
| `rx72m` | RX72M / RXv3 @240 MHz | -- (LED6, P80, is `rxdrv`'s) | SCI6 ASC, PB1/PB0, 115200 -> FT232 (`/dev/ttyUSB0`); ring | `rfp-cli` (Renesas Flash Programmer) | [x] full selftest, and the `mpu_fault` and `rootfault` denials, under RX MPU enforcement; stress, fault dump, DPFPU switch and bench; and `rxdrv`'s granted port window. **No CI run gate**, no emulator modelling the part (see *CI coverage* below) |
| `xmc4800-relax` | XMC4800 / M4F | P5.9 (LED1) | USIC0 ASC, P1.5/P1.4, 115200 -> VCOM; + RTT | onboard J-Link | [x] full selftest, and the `mpu_fault` and `rootfault` denials, under PMSAv7 enforcement; stress and fault dump at 144 MHz; the canonical per-task PMSA proof, held by `pvprobe` (the granted USIC window, and the kill for an ungranted read) and `xmcssc` (the SSC transfer); console handover to a userspace driver, panic-path reclaim and clock retune; Ethernet at 100 Mbit/s over a cable (`ethecho`), and what the port does and reaches without one (`xmceth`) |
| `f411disco` | STM32F411 / M4F | PD12 (LD4 grn) | USART2, PA2/PA3, 115200 (ext adapter) | onboard ST-Link (`st-flash`) | [x] full selftest, and the `mpu_fault` and `rootfault` denials, under PMSAv7 enforcement; all apps, fault dump, bench and LED; `f411spi` drives SPI1 through its granted window and is killed for a read outside it |
| `blackpill` | STM32F411 / M4F | PC13 (active-low) | USART2, PA2/PA3, 115200 (ext adapter) | USB-DFU / SWD | [x] full selftest + bench (2nd F411; 25 MHz HSE); MPU backend is the shared `stm32f411` one, silicon-witnessed on `f411disco` 2026-07-29 (not re-run on this board) |
| `picopi` | RP2040 / M0+ | GP25 | UART0, GP0/GP1, 115200 | `picotool` (BOOTSEL) | [x] LED + UART0 + full selftest with `sched_exit` (2026-07-09, 125 MHz PLL); PMSAv6 cross-domain denial silicon-proven 2026-07-19 (M0+ has no MemManage -- it escalates to HardFault) -- the fleet's only armv6m enforcement proof; `cxxtest` |
| `frdmk64f` | MK64FN1M0 / M4F | PTB22 (RGB red, active-low) | UART0, PTB16/PTB17, 115200 -> OpenSDA VCOM | J-Link (OpenSDA) | [x] full selftest at 120 MHz, over the kernel's buffered console and through the userspace UART driver; `mpu_fault` and `rootfault` denials under SYSMPU enforcement; `k64dspi` reads a LAN9252's test register over SPI; Ethernet at 100 Mbit/s over a cable (`ethecho`) and the ENET's DMA held to its block (`k64eth`) |
| `teensy41` | i.MX RT1062 / M7 @396 MHz | pin 13 (GPIO2.IO03) | LPUART6 ("Serial1", pins 0/1), 115200 | `teensy_loader_cli` (HalfKay, `.hex`) | [x] full selftest + soak under PMSAv7 enforcement, after the M7 anti-speculation fix (ERR011573; *what the M7 may speculate into*, below) |
| `pizero2350` | RP2350 / M33 @150 MHz (armv7m backend) | -- (none on the Pi-Zero header) | UART1, GP4/GP5, 115200 | `picotool` (BOOTSEL) | [x] full selftest, `mpu_fault` and `rootfault` denials under PMSAv8 enforcement, bench and soak; the bootloader outcome (BOOTSEL handover), from thread mode and from a fault handler -- see *Terminal dead-ends and BOOTSEL handover* below |
| `due` | AT91SAM3X8E / M3 @84 MHz | PB27 ("L") | UART, PA9/PA8, 115200 -> Programming port | `bossac` | (!) the port passed its selftest on silicon on 2026-07-09 (84 MHz PLL); the bench's unit has since had a peripheral-I/O fault, so nothing later is tested on hardware |

**"Full selftest" rather than N/N.** The TAP suite emits its own plan line (`1..N`) and a closing
`# all tests passed`, and the gates key off *those*, never a number written down here
(`tests/integration/check_qemu_selftest.sh`). N is not a constant: it moves with the board's
facts, `KICKOS_HAVE_MPU` for one, which compiles in the enforcement bound-checks that cannot run
without it. The one authority for a given
posture is the registration list in `../../user/apps/common/selftest/main.cc`: the configure
counts each image's arms off it under the definitions the selftest compiles with
(`../../tests/static/selftest_demands.py --count`), and that count is the value the gates are
handed.
Where this page still names a count, it is the plan size on the date of that run, not a target to
reproduce. Run the board's selftest and read the plan it prints.

Console pins are TX/RX in that order. STM32/XMC flash base is `0x08000000`; K64F is
`0x00000000`; the Due's `bossac` handles the offset itself.

On both ESP32 boards the console is UART0 through the on-board USB-serial bridge
(`esp32c6-wroom` = CH343P on `/dev/ttyACM0`; `esp32-wroom` = CH340 on `/dev/ttyUSB1`).
The ESP32-C6's native USB-Serial-JTAG is flash-only here -- it re-enumerates on reset
and gates on CDC host-drain, so app/boot output is dropped; UART0 does not.

### Per-board caveats (know before you trust it)

- **`qemu`, `qemu-m3`, `qemu-m7`** -- QEMU 11.1 differs from Arm's AN385 document (DAI0385D) on two points
  of its five PL022 SPI controllers. The ones at `0x40026000` and `0x40027000` raise line 24, where Table 5-1
  says 23. And none of them raises the receive timeout interrupt. `/dev/spi0` is the one at `0x40027000`, on
  which `-device m25p16` puts a serial flash (`bus-service.md`, *The PL022 engine*). `/dev/spi1` is the one
  at `0x40025000`, with nothing on it.
- **`frdmk64f`** -- **HW-revalidated 2026-07-15** (OpenSDA J-Link): full selftest streamed
  in-order over the buffered console ring; bench re-confirmed on silicon at **77 cyc / 641 ns**
  per switch (=> 120 MHz PLL) and 160 cyc / 1333 ns IRQ-entry; fault-dump path verified
  (UsageFault UNDEFINSTR escalated to HardFault, on PSP). Connect-under-reset was needed only
  once, to displace unknown prior firmware -- a KickOS-flashed board reflashes with a **plain
  connect** (KickOS leaves the SWD pins PTA0/PTA3 alone). The image's Flash Configuration Field
  clears `FOPT[NMI_DIS]` (`0x40D` = `0xFB`, `arch/arm/chip/mk64f/startup.S`), so the NMI is
  blocked from reset: pressing **SW3** (PTA4, whose reset function is `NMI_b`) raises nothing,
  and PTA4 is a task's to mux like any other pin. Holding SW3 across a reset still selects
  EzPort, since `FOPT[EZPORT_DIS]` stays 1. Its distinguishing feature -- the
  **SYSMPU** -- is the M2 enforcement backend, and it signed off there. The diagnostic LED is
  the onboard RGB **red, PTB22, active-low** (`arch_diag_led_init`/`_set` in
  `arch/arm/chip/mk64f/chip_mk64f.cc`, the pin from the board file); no task is given the
  console pins PTB16/PTB17 while the kernel drives the console, and PTB22 is a task's to hold.
  A mux is the raw PCR word, whose lock bit is refused `-KOS_EINVAL` on every pin: a lock would
  outlive its holder, and on PTB22 the panic blink's takeback (see *The diagnostic LED works like
  the console* below).
  The kernel's hot functions run from the bottom of SRAM_L, on the core's code bus
  (`KICKOS_KERNEL_CODE_HOT_RAM`, the default): about 14 KB, and a wake of a thread takes 23 us instead of 33.
  A SYSMPU denial reaches the core as an imprecise bus fault, so `PC` and `LR` do not name the store.
  The `SYSMPU ISOLATION FAULT` line of the dump does: `addr` is the address and `master=0` the core.
  `master=3` is the ENET, whose refused access stays latched until the next fault of the core prints it.
  **Its Ethernet PHY makes the core's clock.** The KSZ8081 gives the 50 MHz of the RMII to EXTAL0, which the PLL runs from: a
  program that has the PHY drop it, by its power-down or its slow oscillator, takes the clock from under the whole system.
  The PHY's registers are open to the holder of `/raw/enet`, and `kos_eth_open` uses neither.
- **`teensy41`** -- the fleet's only **Cortex-M7**, and the M7 is the one core here that
  speculates. Under enforcement a dropped (non-pow2) whole-arena grant leaves a privileged
  thread on the PRIVDEFENA background, which types the whole 1 GiB FlexSPI/SEMC aperture as
  Normal -- so the core prefetched past the populated 8 MiB into an AHB slave that never
  responds and stalled forever with **no fault** (NXP ERR011573). Fixed by a chip fixed-MPU
  table that wraps the unbacked apertures as Device + XN + no-access, programmed *before* the
  I-cache is enabled. Runs `SystemCoreClock` at the ROM-default **396 MHz** -- the 600 MHz
  CCM/PLL tree is a follow-up, not a regression.
  **The hardware floor:** the default memory map types the whole `0x6000_0000`-`0x9FFF_FFFF`
  FlexSPI/SEMC range Normal, and only an MPU row can type its unbacked part Device, so the
  enforcing build programs its fixed rows before the caches are on, and a build that enforces
  nothing leaves the caches off. HardFault and NMI keep the fixed rows, since every PMSAv7 board
  sets `HFNMIENA`. The checked record is *`teensy41` -- what the M7 may speculate into* below.
  **Its Ethernet runs looped back in its PHY**, and has not run over a cable (`TODO.md`). The PHY is a DP83825I, U6 on the top of the board, and the six holes beside it
  take the connector of PJRC's kit. The loopback tests need neither the kit nor a cable. The schematic
  (pjrc.com/teensy/schematic.html) gives it no crystal and no strap resistor. The chip makes its 50 MHz, on GPIO_B1_10,
  and drives its reset, on GPIO_B0_14. Its interrupt and power-down pin goes to GPIO_B0_15, which nothing uses. The board is
  sold without the PHY too: `kos_eth_open` then answers `-KOS_ENXIO`.
- **`f411disco` shares SPI1's PA5/PA6/PA7 with the onboard L3GD20 / I3G4250D gyro**, and the
  gyro's SDO sits on PA6, which is MISO. Its chip-select is **PE3**. Anything driving SPI1 here
  must preset PE3 HIGH (GPIOE output, through the pinmux seam) before any SCK activity, so the
  gyro stays deselected and its SDO tri-stated off MISO. Confirmed against the UM1842 pin table;
  `f411spi`'s task does exactly this. A gyro fighting for MISO with PE3 high means the preset
  did not take, not a wiring fault.
- **On `xmc4800-relax` one USIC channel window cannot isolate its channel from the other.**
  `KSCFG` is a channel register at channel base + `0x0C`, inside each channel's window and
  writable from user mode, but `KSCFG.MODEN` gates the whole module (XMC4700/4800 RM, USIC V2.16,
  section 18.9, p.18-165), and `FMR.SIOx` and `INPR`, also writable from the window, raise any of
  the module's service-request lines. So the holder of one channel can stop or interrupt the other,
  and no kernel check can prevent it without taking registers the driver needs for its own
  bring-up. This is the hardware floor: two drivers on one USIC module trust each other, the chip
  file marks each module `module_gate`, and a composition that splits one between tasks declares
  `accepts: [coarse_gate]` on both. `arch_console_reclaim_window` returns channel 0 only, so a
  channel 1 holder does not delay a console reclaim, and a reclaim that reprograms channel 0
  cannot restore a module a channel 1 holder has gated.
- **`esp32c6-wroom`: a DMA master reaches HP SRAM only through the APM.** Every master but the
  two CPUs reaches HP SRAM through the HP_APM M1 path in REE2, its reset mode, and the APM denies
  every REE mode at reset (C6 TRM 16.1, Table 16.1-1, p.559; 16.3.2, p.563). KickOS opens no region
  to REE2, so a DMA transfer could only be refused in silence: the kernel refuses every window over
  GDMA, SDIO, MEM_MONITOR and TRACE, the chip file's bus masters, with `-KOS_EPERM`, and the
  composition tool refuses their declaration (`architecture.md`, the APM section). DMA on this
  chip waits for the driver era (`TODO.md`).
- **`esp32c6-wroom`: every task shares the HP core's dedicated outputs.** The core has 8 outputs that
  code drives through two of its registers, `cpu_gpio_oen` (`0x803`) and `cpu_gpio_out` (`0x805`)
  (C6 TRM v1.2, 1.14, pp.85-87). Nothing protects them: user mode reads and writes both, there is one
  set for the whole core, and the kernel does not save or clear them at a switch. A pin outputs one
  of them when its `kos_pinmux_set` word selects output signal 28 to 35 (Table 7.11-1). From then on
  any task can move that pin, whichever task holds it, and any two tasks can pass data through the
  registers, with or without such a pin. The core's performance counter is shared the same way
  through `0x800` to `0x802`, which the TRM does not list and which user mode reads and writes on the
  part. An ordinary GPIO output is not affected: it goes through the GPIO block, which only the
  holder of its window reaches.
- **`imx8mp-evk` IS THE FLEET'S FIRST MODEL OF A REAL PART RATHER THAN OF A BOARD, and every
  number below is emulator-grade.** There is no i.MX8MP on this bench; the witness is
  `qemu-system-aarch64 -M imx8mp-evk` (11.1.0) and nothing else. The board is `arch/arm64` /
  arch `armv8a` / chip `imx8mp`, translating exactly as `qemu-arm64` is, and a full run read
  48 of 48 on 2026-09-02. Its selftest
  is 143 arms with ONE partial and ZERO skips, the partial being `periph_reg_write_unheld`: the
  discovery mints no free DEV window on a translating chip, and the suite names it a device
  on QEMU `virt` alone. What separates it from `qemu-arm64` is three structural facts
  rather than a different address map.
  - **IT HANDS OVER AT EL3 WITH NO FIRMWARE UNDER IT, so the chip's `startup.S` stands in for
    the BL31 an EVK would have run.** The machine sets no PSCI conduit and leaves EL3
    implemented, and `-kernel` makes this image the first thing on the part. The kernel is an
    EL1 kernel and cannot be otherwise, EL3 having no `TTBR1` while the whole port rests on the
    kernel owning the high half. So the handover programs what a lower level cannot reach for
    itself and then `eret`s: `CPTR_EL3` and `MDCR_EL3` cleared, `ICC_SRE_EL3`, `CNTFRQ_EL0`,
    `SCR_EL3` with `NS` set, and then the EL2 half a core entered at EL2 programs for itself
    (`kickos_arm64_el2_open`, `arch/arm64/common/el2.cc`), which needs `NS` first: at EL3 a
    write of `ICC_SRE_EL2` is UNDEFINED while EL2 is not enabled. **`SP_EL1` is UNKNOWN across
    that `eret`** and is re-seated past it rather than assumed to survive from `_start`. An EL2 or
    EL1 handover is accepted too, which is what a board booted through ATF and U-Boot arrives at.
  - **ITS CONSOLE IS AN i.MX UART AND NOT A PL011.** The board file names it, UART1 at
    `0x30860000` (RM rev 3 section 2.5), which is the one the machine backs with its first
    chardev; the other three are decoded and connected to nothing, so a console pointed at one of
    them is silent rather than faulting. Which UART carries the EVK's debug header is a schematic
    fact the RM does not carry. The kernel muxes the console's pads and their RX input select
    from the board file, puts the UART's clock root on 24M_REF_CLK undivided, opens its CCM gate,
    sets 8N1 at 115200 off that root, and enables the transmitter and receiver. A granted UART
    gets the same root, gate and baud from `kos_periph_enable`, and its pads from
    `kos_pinmux_set`. The machine models none of this: its CCM reads the root back off, so the
    kernel leaves the baud registers alone there, and it emits on the `UTXD` write whatever the
    control registers hold. So no run here witnesses the clock, the baud, the pads or the enable
    bits; they are written for silicon.
  - **ITS GIC IS THE DIE'S, WHICH IS THE WHOLE REASON THIS PART EARNS A PORT.** A GIC-500, so
    the GICv3 posture is mandatory rather than a variant and there is no `gic-version` option to
    pass; `chip_imx8mp.cc` refuses any other version at compile time, and the Kconfig choice
    defaults to GICv3 on this chip. Wire values: distributor `0x38800000`, redistributors
    `0x38880000` with a `0x20000` stride, FOUR frame pairs, and 192 INTIDs. **The count is the
    DIE's and not the image's**: four A53s means four redistributors, decoded and grantable
    whatever `KICKOS_NUM_CORES` this image drives, so it is what the reservation and the frame
    walk are both sized on. **The RM states only the 1 MB block**
    `0x38800000` to `0x388FFFFF` and documents no distributor or redistributor offset anywhere,
    so the sub-layout is the GIC-500's own integration cross-checked against what the machine
    decodes; the stride counts two 64 KB frames per core (IHI 0069H.b section 12.10). The INTID
    count agrees from both directions: `GICD_TYPER.ITLinesNumber` reads 5, and RM section 7.1.2
    gives 160 shared peripheral interrupts above the 32 banked IDs. `GICD_CTLR` reads back
    `0x50`, so ARE is on and the controller reports a SINGLE security state. The timebase is the
    architected generic timer at 8 MHz, a 24 MHz base divided by three, which is the value
    `CNTFID0` itself carries (RM section 4.11.4.1.1, reset `0x007A1200`); a second divides
    exactly by it, so the ns-per-tick conversion is lossless at 125.
- **`imx8mp-evk` BRINGS UP ONE CORE OF FOUR, AND WHAT IS MISSING IS THE RELEASE RATHER THAN
  ANYTHING THE PREDICATE ASKS.** The A53 cluster meets all six properties of a shared kernel and
  `CHIP_IMX8MP` in `arch/Kconfig` selects all three of the part's. What has no vehicle is
  STARTING a secondary, and that is not one of the six: writing an entry point and releasing a
  reset is how a chip starts a core, not a property of one image spanning cores. Three
  measurements say the machine cannot do it, and they agree. `psci-conduit` reads 0 on every
  CPU object, so there is no PSCI at any conduit and an `SMC` from EL3 is just an exception to
  our own vector. Cores 1 to 3 carry `start-powered-off` true, and nothing in the model can
  clear it. And the SRC at `0x30390000` and IOMUXC_GPR at `0x30340000` are both
  `unimplemented-device`: the model logs every write and discards it, and reads back zero, which
  was confirmed by writing a pattern and reading it back. So a count above one is refused at
  compile time rather than left to present as a boot that stops, a four-core image otherwise
  sizing every per-core array for cores that never arrive. **On silicon the release is
  documented and is the SRC's**: core N's reset vector base is
  `{SRC_GPR(2N+1)[15:0], SRC_GPR(2N+2)[21:2]}` from offset `0x74` upward, its enable is
  `SRC_A53RCR1` bit N at offset `0x08` (reset `0x00000001`, so core 0 alone is enabled and its
  bit is fixed at 1), and its reset is released through `SRC_A53RCR0` at offset `0x04` (reset
  `0x000A0000`) whose per-core POR and core-reset bits are self-clearing. RM rev 3 sections
  6.5.5.2, 6.5.5.3 and 6.5.5.26 to 6.5.5.33. **The RM states no ordering requirement** for that
  sequence; programming the vector before deasserting the reset is an inference from the field
  semantics, not a documented procedure. A released core would also arrive at EL3 with its own
  vector base, so the release owes the same handover the primary gets.
- **THE i.MX8MP IS BOTH AN SMP PART AND AN AMP PART AT ONCE, AND NOTHING IN THE TREE REACHES
  THAT CASE.** The Cortex-M7 companion beside the A53 cluster has its own NVIC and its own
  instruction set, so it is asymmetric BY CONSTRUCTION rather than by policy: one part is
  symmetric within its cluster and asymmetric across the die, which is why symmetry is declared
  per part and not per arch. It is startable from the A53 side by two register writes, which is
  the concrete form of the ruling that a bootloader owning a companion is a convention rather
  than a constraint: `IOMUXC_GPR_GPR6` at `0x30340018` carries `GPR_M7_INITVTOR` in bits 31:7,
  so 128-byte aligned (RM section 8.2.3.7), and `SRC_M7RCR` at `0x3039000C` (reset `0x000000A8`,
  RM section 6.5.5.4) carries `ENABLE_M7` at bit 3, already set out of reset, and `SW_M7C_RST`
  at bit 1, self-clearing. The companion runs from tightly-coupled memory, which the A53 sees at
  `0x007E0000` for 128 KB of ITCM and `0x00800000` for 128 KB of DTCM, so something must place
  code there before the release. **QEMU's `imx8mp-evk` models the A53 cluster alone and ships no
  Cortex-M7**, and it decodes those two TCM windows as unimplemented devices, so the
  heterogeneous case has no emulated vehicle at all. Recorded here rather than left for a later
  milestone to discover: it is not a gap in the AMP work, it is the absence of any machine on
  this bench that is both at once.
- **`qemu-arm64` is EMULATOR ONLY, and nothing on this bench can change that.** There is no
  A-profile silicon here, so every armv8a claim in this file is emulator-grade: the port is
  witnessed by `qemu-system-aarch64 -M virt -cpu cortex-a53 -nic none` and by nothing else. Both
  QEMU flags are load-bearing (`cmake/kickos.cmake`, `kickos_qemu_machine`): `-M virt` alone comes
  up as a Cortex-A15 and refuses an A64 image outright, and without `-nic none` the machine's
  default `virtio-net-pci` makes QEMU abort on the missing `efi-virtio.rom` option ROM, which is a
  separate distro package. The board is `arch/arm64` / arch `armv8a` / chip `virt_arm64`, its
  console is the machine's PL011 rather than semihosting (semihosting carries only the exit call),
  and the memory model is TRANSLATED and not flat: `arch/arm64/chip/virt_arm64/startup.S` installs
  a 1:1 boot map before any C runs, and that map is the BOOT map only. The kernel is linked in the
  HIGH half (`virt_arm64.ld` bases its kernel regions on `KICKOS_ARM64_VA_BASE` plus the DRAM base),
  each task's domain carries a page-table root of its own, and `arch_aspace_activate` installs it
  before the task's first instruction, so threads execute at EL0 under a per-space map rather than
  under the boot identity. There is no region MPU, and enforcement is the page tables:
  `KICKOS_MEMORY_ENFORCED` is derived ON here from `KICKOS_HAVE_ASPACE`, so an unprivileged thread
  cannot reach the kernel's half at all. It is a TRANSLATING board, as `qemu-riscv64` is: both ship
  the `arch_aspace_*` map editor and carry a linker-carved frame pool the kernel's `FrameAllocator`
  describes, which `platform/virt_arm64/chip.yaml` declares here with `unit: mmu`. Both also BUILD
  their first table: translation arrives OFF and each writes the table before enabling it, where
  `qemu-x86_64` runs with translation already live and ADOPTS the regime UEFI firmware left it.
  What separates this one: its granule and level count are FIXED at build time
  where `qemu-riscv64` selects Sv39 or Sv48 by config variant, it has TWO root registers
  (`TTBR0_EL1` and `TTBR1_EL1`) where Sv39/Sv48 have `satp` alone and x86_64 has `cr3` alone, its
  app window is IDENTITY-linked where the RISC-V one links at `0x40000000`
  and loads at `0x80200000`. Its image gates are
  THIRTEEN:
  `qemu_arm64_hello`, `qemu_arm64_selftest`, `qemu_arm64_fault_dump`, `qemu_arm64_deadstack`,
  `qemu_arm64_faultsurvive`,
  `qemu_arm64_tlsprobe`, `qemu_arm64_errnoprobe`, `qemu_arm64_fp_switch` and, since 2026-08-29,
  `qemu_arm64_panicgate1` through `qemu_arm64_panicgate5`; plus the `host`-labelled gates every
  build tree registers, one of which is the fleet-wide `ascii` gate and one `console_reach`,
  registered on the translating presets only. A full run read 42 of 42 on this tree on 2026-08-29.
- **`qemu-arm64` RUNS THE A53'S SOFTWARE FORM OF PAN, AND `qemu-arm64-a710` THE HARDWARE ONE, ON THE
  SAME IMAGE.** The A53 is ARMv8.0 and has no `PSTATE.PAN`, so on it EL1 runs on an empty TTBR0
  root and an `eret` to EL0 installs the space; the banner's `uaccess` line reads `ttbr0`. The
  `qemu-arm64-a710` preset boots the same build on four `-cpu cortex-a710` cores
  (`KICKOS_QEMU_CPU`, which replaces the board's `-cpu`), where each core sets PAN and the line reads
  `pan`. A kernel dereference of an app-half pointer faults under either, and `qemu_arm64_uaccess`
  holds it on every arm64 preset that boots under QEMU. **What no run here witnesses**: that the reserved root's ASID
  keeps a stale user entry from answering at EL1 (QEMU's TLB is not ASID-tagged), and the software
  form's price on A53 silicon, about 14 instructions a trap under `-icount` and unmeasured as cycles.
  On QEMU every ASID change also flushes the emulator's own TLB, so a trap-heavy wall-clock bench
  row on an A53 preset reads two to three times its old value. `imx8mp-evk` takes the software form
  too, unwitnessed on silicon.
- **`qemu-arm64`'s selftest declares no PARTIAL and zero skips on one kernel core.** The
  discovery of `periph_reg_write_unheld` finds no window here, a device window being whole
  granules on a translating chip, so the build names that arm the RTC's window
  (`platform/virt_arm64/chip.yaml`, `rtc`), and its held half runs. Its reserved set is the GIC's frames, the ones
  `platform/virt_arm64/chip.yaml` marks `owner: kernel`: the timebase and the translation controls
  are system registers, so no grant can name either. `EXPECT_SKIPS` is empty on this board, so any provisioning skip at all
  is a failure rather than a posture. A vacuity skip (`# SKIP VACUOUS`) is permitted here as it
  is everywhere, sits in no list, and is reported by name in the gate's own output.
- **`milkv-duo` runs on the CV1800B's main C906 alone, and `milkv-duo-amp2` on both, a kernel on each.** The two
  data caches are not coherent, so no kernel runs on both cores. The second core has an interrupt controller of its
  own, where most devices have another line number and some have none (`platform/cv1800b/chip.yaml`). Of the pair:
  - U-Boot loads both images as one, and node 0's kernel starts the second core. Loaded alone, node 0 finds no mark
    at the start of node 1's slice, says so and leaves the core off, and every call to node 1 answers `-KOS_EPIPE`.
  - The window the nodes share is uncached on both. A load of it takes 0.2 us and a store 0.07.
  - They ring each other by the chip's mailbox: a channel for each, and one by which the second core says that its
    boot was refused before its kernel ran. Node 0 then prints that node 1 stopped, as for a panic there.
  - A driver runs on node 1 as on node 0, also once node 0 has stopped: both kernels reach the devices, the
    clocks, the resets and the pads. SPI2, SPI3, USB and Ethernet have no line on the second core, so a driver there can
    only poll them. The clock and reset registers hold bits of the devices of both nodes, and a lock between the two
    kernels keeps each from losing the other's.
  - `own_devices_only: true` in node 1's composition closes to it every device but its own. `kos_pinmux_set` then answers
    `-KOS_EPERM` there, and the build refuses it pins, and the I2C, SPI, USB and Ethernet controllers, which the kernel there
    could not stop once their holder is dead. A GPIO port given to it is its registers alone, and so is the port of the
    LED its `panic_led` names. The pad must be a GPIO already, as U-Boot leaves the blue LED's.
  - A node that stopped runs again only after a reset of the chip, which resets both.
- **What this silicon needs that QEMU's `virt` does not:**
  - The loader must enter in machine mode, so its U-Boot is not the stock one (`docs/flashing.md`).
  - A page entry's memory type is the vendor's extension (`mxstatus.MAEE`), which gives this board uncached memory.
    A leaf with those bits zero is uncached; a table entry needs none.
  - The kernel cleans its data cache with the vendor's instructions, by physical address: by a virtual one that is
    mapped uncached, they leave the line as it is. The bit that enables them cannot be switched from
    supervisor mode, so a thread can run the vendor's arithmetic and load/store instructions too, not the cache ones.
  - The core has no Sstc. The timer is the CLINT's supervisor comparator, and a store to it needs a fence
    before the core stops seeing the interrupt it withdrew.
  - Its 16550 drops a write to `LCR` while it is busy, which one unread character makes it, and raises an
    interrupt `IER` does not gate. The driver and the kernel set the divisor with the receiver off its pin and
    read each such write back (`arch/riscv/chip/cv1800b/regs/ns16550.h`).
  - The header is labelled by GP number, and the chip file names pads: `platform/cv1800b/milkv-duo.yaml` has the
    map. GP10, GP11 and GP22 are 1.8 V pads behind a level shifter, and GP26 and GP27 sit behind a divider by two.
  - `/dev/i2c0` is GP0 (SCL) and GP1 (SDA), pulled up by the pads alone, which is weak: the board's
    maker asks for resistors to 3.3 V on an I2C bus. `i2cloop`, through the `i2c` program, and `i2cloop_own`
    run it against the chip's I2C1 as a device, over two wires: GP0 to GP9 and GP1 to GP8, no other pair.
  - `/dev/uart1` is on GP0 (TX) and GP1 (RX) too, for a task to drive beside the console. A composition that gives
    `/raw/uart1` to one task and `/raw/i2c0` to another is refused. `uartecho` runs it through its own loopback, with no wire,
    and `uartserve` through the `uart` program, which drives GP0: take `i2cloop`'s wires off first.
  - **0x56 and 0x57 are taken on I2C0**, by two devices inside the CV1800B: a scan of GP0 and GP1 finds them with nothing
    wired, and I2C1 does not. A part at either address needs another bus. `i2c0` is marked `bus_master`, since what 0x57
    reaches is not documented.
  - `/dev/spi0` is the chip's SPI2: GP6 (SCK), GP7 (MOSI) and GP8 (MISO), with GP9 as its chip select. `ssiloop`
    runs it through the controller's own loop, with no wire and no device. It may run with the wires of `i2cloop` or
    of `spiloop` on: it first makes GP0 and GP1 inputs, and then GP7, since each pad keeps the function it has at power-up until a program sets it.
  - GPIO4's port has no register that sets one pin alone. A task that drives the chip select on GP9 has GP2 to GP8 and
    GP22 in its reach too, and no other task can hold that port.
  - The USB-C port is a serial console too, under a composition with `usbcon`: at high speed, or at full speed behind a
    host or a hub that has no more. The kernel's console stays UART0. The driver takes the core from the loader's host mode
    and does not read VBUS, so an unplug is a suspend to it. It moves 2.2 MiB/s each way at once at high speed, 560 KiB/s at
    full speed. `usb0` is marked `bus_master`, though the program never starts the core's DMA: its registers can.
  - The Ethernet MAC and its PHY are inside the chip, and the board has no connector for them: `/dev/eth0` moves frames through
    its own loopback alone. The boot loader does not have to start the PHY (`ethernet.md`).
  - A pin that is an output raises no interrupt, so `gpiowatch` moves its two pins, GP14 and GP15, by their pulls:
    nothing may be wired to them.
- **`qemu-riscv64` AND `qemu-riscv64-sv48` ARE EMULATED ONLY, and nothing on this bench can change
  that.** There is no rv64 silicon here, so every rv64 claim in this file is emulator-grade: both
  postures are witnessed by `qemu-system-riscv64` 11.0.3 with `-M virt -bios none` under TCG and by
  nothing else (2026-08-29, 52 of 52 passing on each; selftest 134 arms,
  plan line `1..134`, with 0 skipped and 1 declared partial).
  **The whole `differs-on-hardware` class is therefore SPEC-ARGUED and not measured**: `ASIDLEN` is
  WARL and may be 0 on a real part where this emulator answers 16, `MXSTATUS.MAEE` on a T-Head C906
  makes the page attributes come from extended entry bits that ratified Sv39 does not define, and a
  hart whose firmware provides SBI will already have taken `medeleg` decisions this port's boot path
  assumes it owns. None of those can be run here. They are also not idle worries: the C906 in the
  Allwinner D1 is a buyable unicore Sv39 part, which is what makes this the litmus the seam wanted.
  Four properties separate these two postures from the rest of the fleet, and each costs coverage
  somewhere:
  - **They are the only boards where the paging MODE is a config variant.** One source tree, no edit
    between them, `KICKOS_CONFIG_VARIANT=sv48` selecting one more table level. That is the whole
    reason both are listed: a level-count bug is invisible in one posture and fatal in the other, so
    a green run on `base` alone proves less here than a green run does anywhere else.
  - **The app's half is NOT identity-linked, and no address on this machine would make it so.** It
    links at `0x40000000` and loads at `0x80200000`, one uniform delta published as
    `__kickos_app_load_delta`, because the prebuilt libc and libgcc multilibs are `medlow` and every
    byte of this machine's DRAM is at or above `0x80000000`. `qemu-arm64` identity-links its app
    window, so anything that quietly assumes VMA equals LMA passes there and fails here.
  - **The kernel window describes a full gigabyte of which the machine answers 128 MiB.** No
    unprivileged thread can reach any of it (`U` is clear on every leaf), but the kernel can write
    RAM outside its own 64 MiB share through the window, and 448 of the 512 leaves are over addresses
    no RAM answers at all. archived `M6_implementation_record.md` R2.3 carries the arithmetic and what would bound it.
  - **`sstatus.SUM` is clear, so a kernel dereference of an app-half pointer FAULTS.** Every hart
    clears it at bring-up whatever firmware left and reads it back, a hart that kept it refusing
    to boot (P31). Every kernel touch of process memory goes through the `kaccess` seam instead,
    and the banner's `uaccess` line, named from the read-back, reads `sum clear`.
    `qemu_riscv64_uaccess` holds it.

- **`qemu-x86_64` is EMULATED ONLY, and nothing on this bench can change that either.** There is
  no x86 target board here, so every x86_64 claim in this file is emulator-grade: the port is witnessed
  by `qemu-system-x86_64 -M q35` under **TCG** with OVMF (EDK II) firmware and by nothing else.
  The one run under KVM, this host's processor (AMD Ryzen AI 9 HX PRO 370) through
  `-accel kvm -cpu host`, timed the switch, and no gate reads it. The whole switch took about 642 core
  cycles, 566 of them for the vector state and the FS base (XRSTOR 358, XSAVE 143, the FS base write 93,
  each alone). The accepted limit is 700 cycles at p50, in core cycles and not TSC ticks: the TSC runs at
  a fixed rate while the core's clock moves. Five properties
  separate it from the rest of the fleet, and each one costs coverage somewhere:
  - **The image is not an ELF.** The KickOS toolchain's `x86_64-elf` ld links the ELF objects into
    a PE32+ UEFI application with its `i386pep` emulation
    (`../../cmake/toolchain-x86_64-uefi.cmake`), firmware loads
    it from an EFI system partition, and `tests/lib/gate.sh` carries a `KICKOS_BOOT=uefi-pe` posture
    because `-kernel` cannot start such an image at all. An app is a plain `add_executable` whose
    link rule is `tools/x86_64-link.sh`, and `$<TARGET_FILE:>` names its `.efi`.
  - **Its C library finds each thread through the FS base, and no other way.** It links newlib and,
    for a full-C++ app, libstdc++, as every cross board does, through two KickOS patches to its
    toolchain, one to GCC and one to binutils, without which a PE32+ image cannot hold the
    libraries' references (`../../conan/toolchain/patches/`, each stating its reason). Two other ways
    around the global offset table were refused. GCC's configure decides copy relocations before its
    probe, so no option supplies them, and a GCC patched for them still loads a function's address and
    a weak symbol from the table. Hidden visibility forced into the libraries' build does not hold
    either: `<new>`, `<typeinfo>` and `<cxxabi.h>` reopen default visibility. Each thread's
    `struct _reent` pointer is the word 16 bytes below its FS base, so `thread_local` is refused
    here until it is decided, and `tlsprobe` does not build.
  - **It needs an x86-64-v3 processor.** Everything is compiled for that level
    (`../../arch/x86/chip/q35/cpu.cmake`), threads get x87, SSE and AVX while the kernel half is
    compiled without them, and `efi_main` first runs a check compiled for the base level
    (`../../arch/x86/x86_64/floor_x86_64.cc`) that hands a processor below it back to firmware
    with a line on firmware's console. The floor also requires RDTSCP, SMEP and SMAP, which the
    level does not name, so it is a Broadwell-class processor (maintainer, 2026-11-25). Every
    emulation runs `qemu64` plus the level's features, XSAVEOPT, without which QEMU 11.1's TCG
    spins on the write that enables XSAVE, SMEP and SMAP, which `qemu64` does not offer, and
    RDTSCP, `KICKOS_X86_64_QEMU_CPU` in `../../cmake/kickos.cmake`. `x86_64_x1_floor` boots plain
    `qemu64`, and `x86_64_x1_floor_rdtscp`, `x86_64_x1_floor_smep` and `x86_64_x1_floor_smap` that
    model less the one feature each names; every one requires the refusal.
  - **Its exit status crosses a seven-bit device.** `isa-debug-exit` reports `(status << 1) | 1`
    into an 8-bit process exit code, so only 0 through 127 round-trip and 139 arrives as 11.
    `arch_shutdown` therefore prints the full byte on the console as `KICKOS-EXIT status <n>`, and
    `gate.sh`'s `boot_status` recovers it under a contract that trusts neither channel alone. The
    whole printed-line mechanism is gated on `KICKOS_BOOT=uefi-pe`, so it applies to no other board:
    every other emulator reports the image's status directly, and below that gate the raw status is
    taken untouched. The printed value is used ONLY where the exit device corroborated it, the
    recovered value having to equal the printed status modulo 128. A printed line with NO device
    report is REFUSED rather than believed, which also catches a run configured without the device.
    And the timeout code 124 is never overridden, so an image killed for making no progress reads as
    killed whatever it printed before the kill. Without the line no arm asserting a status of 128 or
    more could run here.
  - **COM1 is a port aperture, and the kernel keeps writing it.** The console's 16550 at `0x3f8` is
    a device the task its composition names `stdout` holds (`com1` in `../../platform/q35/chip.yaml`),
    and the kernel still writes it directly, without a handover, through `com1_putc`: the boot
    banner before any task holds it, and `arch_shutdown`'s exit line and a panic's report whatever
    holds it then. q35 keeps the no-op `arch_console_reclaim`, so nothing restores the device
    first: a holder that reprogrammed the divisor, the line control or the FIFO garbles those
    lines, and the exit line's status recovery above then refuses the run.
    The board file may name any of the four COM ports as the console. No device interrupt reaches
    a claim on this chip: the kernel drives no I/O APIC, so a task granted a COM port drives it
    polled.
  - **The chip translates, and the kernel half is supervisor-only.** `q35` selects
    `HAS_ASPACE`, so each task runs in an address space of its own
    (`../../arch/x86/x86_64/aspace_x86_64.cc`). The boot adopts the firmware's identity map as the
    kernel half, which every space shares and which carries no U/S bit, so a ring-3 thread can
    neither read nor write kernel memory; the boot refuses an adopted map that lets ring 3 reach
    any leaf of that half. A task reaches its own frames one user slot above their physical
    address, and its program at the fixed user base `0x7f0000000000`
    (`../../arch/x86/x86_64/include/kickos/arch/program_base.h`), where every space maps the
    frames firmware loaded it in. Where the adopted root maps that top-level slot, as five-level
    paging always does, each space holds its own copy of firmware's table under it, and the boot
    refuses a table that maps the program's span itself. `qemu_x86_64_selftest_la57` runs the
    self-test under five levels, which the kernel enters itself since this firmware leaves them
    off. It reaches a device register or a port only where a grant
    maps it or opens it in the task's I/O permission bitmap, and it cannot execute a privileged
    instruction, raise its own privilege level or write the MSR the syscall entry takes its
    pointer from.
    The self-test arm `kernel_state_unreachable` witnesses the kernel half: a ring-3 read of this
    core's GDT or of the IDT ends the task that made it.
  - **SMEP and SMAP keep the kernel out of user pages.** The floor requires both, every core sets
    both in CR4 and never lifts them, and the kernel reaches a task's memory only through
    `arch_aspace_acquire`'s kernel-half view. RFLAGS.AC would lift SMAP and ring 3 can set it, so
    SYSCALL clears it through IA32_FMASK and the interrupt entry resets RFLAGS before any C, with
    a `popfq`: a constant cost per entry of the order of tens of cycles, not measured on silicon.
    The banner's `uaccess` line names the guard from CR4 (`smep smap`), and every other core must
    match the boot core. `qemu_x86_64_uaccess` witnesses it (2026-10-13, QEMU 11.1.2, one and four
    cores): a ring 0 read, write and call of a user page, a read after a park, in the fault-exit
    stub and in a timer interrupt taken by a thread that set AC each end in one page fault dump
    with the error code the guard gives and the fatal status 132, and a read under the firmware's
    root faults not present, that root mapping nothing in the user half. The error code is what
    shows a fault is the guard's: ring 0 faults on a present user page only under SMAP for a data
    access and only under SMEP for a fetch. Not witnessed: a real NMI or machine check taken at
    ring 3, which no gate can raise; their route to the panic is the unit `fault_frame`.
- **`esp32-wroom` isolates nothing.** The chip has no memory protection KickOS drives and the LX6
  has no privilege ring: kernel and threads run at one level (`PS.UM` is 1 for both,
  `arch/xtensa/lx6/arch_xtensa.cc`). Any task can read and write every other task's memory and the
  kernel's, reach any device, and rewrite the vector base. A grant, a capability and a kill on a
  stray access hold here only against a task that goes through the system calls. See
  *`esp32-wroom`: the kernel's code in SRAM0* below for why the chip's PID controller is not used.
- **`pizero2350`** -- Cortex-M33, but it reuses the **armv7m** arch backend verbatim (armv8-M is
  a superset for the switch/NVIC/SVC/PendSV path); only the MPU differs, and PMSAv8 has its own
  backend (`base+limit` RBAR/RLAR + MAIR, compile-gated so the v7-M/v6-M fleet is byte-identical).
  Console is **UART1 on GP4/GP5** -- UART0's pins are not brought out on the Pi-Zero header.
  BOOTSEL-recoverable, so a bad clock or boot-block config cannot brick it.
- **`xmc4800-relax` and `frdmk64f` print TAP through their userspace UART driver too.** `selftest`
  runs on the kernel console, and `selftest_uart` runs the same suite
  with the console handed to the driver. Each run names its route:
  `# tap route: stdout endpoint -> console driver (the composition's stdout)` or
  `# tap route: kernel debug console (stdout not published)`.
- **An app's own diagnostics were dropped when `kos_print` was the raw kernel console write** --
  the same `console_emit` drop, invisible in the TAP stream because the harness has its own
  writer. This is why `apps/mpu_fault`'s `[domain]` lines were absent from every service-list
  silicon capture of that era. `kos_print` now writes through the stdout policy
  (`user/include/kickos/sys/emit.h`), as libc `_write` and the TAP harness do, so its lines reach a
  published driver. **The bench rule that remains**: only a raw `kos_kconsole_write` line is gone
  from the VCOM while a console driver has the device. For such a line, build `-DKICKOS_CONSOLE=both` and capture RTT, or halt the target
  and read the peripheral's registers.
  All three `xmc4800-relax` variants (`base`, `bench`, `flat`) state `CONFIG_CONSOLE_BOTH=y` in their
  defconfig, plus `sim-telem` and `qemu-telem` which are not boards; every other board preset
  carries neither, so on those it has to be passed on the configure line, and a VCOM-only capture
  is the default a bench run falls into.
- **`kpanic_enter`'s UART reclaim clips bytes the userspace driver had in flight.** Reproducible on
  `xmc4800-relax`: the report always reaches the wire (that is the point of the reclaim), but roughly
  the last 8 bytes queued by the polled TX writer are garbled, eating the tail of the line before the
  dump. Announce-before-poke lines should therefore not be the *only* record of an address.
- **RTT backend** -- generic and wired on the XMC (`KICKOS_CONSOLE=both`); the
  UART VCOM path is the one confirmed on hardware.
- **The diagnostic LED works like the console** (ruled 2026-11-25): its pin is an ordinary GPIO
  that a task may mux, and drive where the chip file lets a task hold the pin's port (not on
  `stm32f411`, `sam3x8e`, `rp2040` or `rp2350`, whose ports are the kernel's). The kernel's only
  use is the terminal blink in
  `kfault_terminate`. There `arch_diag_led_init` takes the pin back from whatever state a task
  left it in, re-asserting its clock gate, mux and direction and writing no other pin's bits, and
  `arch_diag_led_set` drives it. No user call reaches the LED. Where the board file gives the
  LED `kind: addressable` (`esp32c6-wroom`'s WS2812B), the chip drives it through RMT channel 0,
  and the RMT too is a device a task may be granted: the kernel resets the block and takes that
  channel only at the terminal panic, and for a LED on a plain pin, or none, it never touches the
  RMT (ruled 2026-11-25). The composition names the LED (`panic_led`). Without it, the kernel takes
  the board's `diagnostic: true` one, except on a node of a partition other than node 0, which
  takes none. A board whose file marks none (`qemu`, `microbit`, `pizero2350`, `rx72m`) blinks
  nothing by default. The LP core of the ESP32-C6 has no code to drive a LED. What the takeback
  does not cover:
  - The kernel takes back the pin, not its port. Before the blink it halts its other cores, and
    waits at most 5 s for them before it blinks anyway. Another AMP node is not halted, so a task
    there that holds the LED's port can drive the pin during the blink.

## Per-board hardware facts a porter cannot derive

Boot-image field values, recomputed register bases and the register-level gotchas that brick or
silence a board if they are wrong. Each is checked against the chip source; the manual citations
are the clean-room derivation the source carries.

**A board's console pins and its LEDs are its board file's**, `platform/<chip>/<board>.yaml`:
the `console` device and pins, and the LEDs, one of them marked `diagnostic: true`. The chip code
reads the console from the `board_pins.h` configure writes, and the panic LED from the image, where
the compose tool puts it. It muxes the console pins, and takes the LED's pin only at the terminal
panic, so moving the console or a LED is an edit to the board file alone. The
compose tool gives the console pins to no task while the kernel drives the console. The
status matrix's LED and console columns repeat them for the reader. The F411 pair's crystal is
the one wiring fact still hand-written, in `boards/<board>/include/kickos/board_wiring.h`. A pin
under the board file's `reserved_pins` goes only to a task that names it, and one under
`system_pins` to none: the ESP32 module's flash pins (GPIO6 to GPIO11), the ESP32-C6 module's
(GPIO24 to GPIO30) and the Teensy 4.1's (GPIO_SD_B1_05 to 11).

**A device window lies inside one of the chip file's `apertures:` spans**,
`platform/<chip>/chip.yaml`. Each span is a run of user peripherals, cited from the manual in its
`ref:`. A clock, reset, power, pad or bus-control block outside every span is never grantable
(see [architecture.md](architecture.md)). Inside a span, a row marked `owner: kernel` stays the
kernel's. RP2040's watchdog block is one: its TICK generator clocks TIMER, the kernel's
timebase, so a window over it would be a window over the kernel's clock. RP2350's is another: its
ACCESSCTRL register lets only privileged code reach it, so a task's first access would fault. Every
other declared watchdog is a device a task may be granted, the i.MX 8M Plus WDOG1 included: the A53
kernel still resets through its software reset, by its own mapping of the device space, which no grant
changes (maintainer, 2026-11-25). A task granted a watchdog can reset the part whenever it
chooses: a task granted WDOG1 can reset the whole i.MX 8M Plus. Each i.MX 8M Plus WDOG also has a
power-down counter that asserts `WDOG_B` 16 s after any reset. The kernel disables it on WDOG1 and
WDOG3 at boot and never touches WDOG2, the TrustZone watchdog. A granted WDOG's counter is
disabled when its holder calls `kos_periph_enable` on it, and the holder programs `WCR` as before.
Secure firmware may refuse that enable of WDOG2. The store is the kernel's own, so the refusal would more
likely end the system than the holder; no run shows it.

### `pizero2350` (RP2350) -- the boot block and the recomputed bases

**The IMAGE_DEF block is what makes the image bootable at all**, and the RP2350 hazard is a
reincarnation of the RP2040 boot2 class rather than a repeat of it: there IS no boot2 (datasheet
5.9.5). The bootrom does its own best-effort QSPI XIP setup, then scans the **first 4 KiB** of the
image (5.1.5.2) for a block loop containing a valid IMAGE_DEF; if it does not find one, the image
is rejected. With no `ENTRY_POINT` and no `VECTOR_TABLE` item the bootrom takes the Arm vector
table to be **at the image base** and enters via the initial SP at `[base+0]` and reset PC at
`[base+4]`, setting Secure SP and VTOR first (5.9.3.3, 5.9.5.1, 5.2.2).

The 20-byte block emitted verbatim in `arch/arm/chip/rp2350/startup.S` (datasheet 5.9.5.1,
"Minimum Arm IMAGE_DEF"):

| Word | Value | Meaning |
|---|---|---|
| 0 | `0xffffded3` | `PICOBIN_BLOCK_MARKER_START` |
| 1 | `0x10210142` | IMAGE_DEF item: type `0x42`, size 1 word, `image_type_flags = 0x1021` |
| 2 | `0x000001ff` | LAST item, covered size = 1 word |
| 3 | `0x00000000` | LINK = 0, a self-loop (single-block loop) |
| 4 | `0xab123579` | `PICOBIN_BLOCK_MARKER_END` |

`image_type_flags = 0x1021` decodes as EXE(1) | Security **S**(2) | CPU **ARM**(0) | CHIP
**RP2350**(1) (5.9.3.1). Security=S matches the state the M33 boots in. The kernel never drops
to Non-secure. "Unsigned" is orthogonal to that field: on a chip that is not secured
(`CRIT1.SECURE_BOOT_ENABLE` clear) no SIGNATURE or HASH_DEF item is required and this block is
accepted as-is. The NS and Security-UNSPECIFIED variants are `0x1011` and `0x1001`; a Hazard3
RISC-V image would be the same block with the CPU field = RISC-V(1), i.e. `0x1121`.

Placement is PINNED rather than merely asserted: `rp2350.ld` puts `.vectors` at `ORIGIN(FLASH)` with
`KICKOS_KERNEL_KEEP(.isr_vector)` first, so the vector table IS the image base, and
`KICKOS_KERNEL_KEEP(.image_def)` lands the block immediately after it, well inside the 4 KiB
window. Two `ASSERT`s enforce both
(`ADDR(.vectors) == ORIGIN(FLASH)` and `g_image_def < ORIGIN(FLASH) + 0x1000`), and
`Reset_Handler` writes `SCB->VTOR` from `g_isr_vector`, never from a constant, since a peer node links at
another base, so a warm reboot or a debugger entry
that skipped the bootrom still lands right. Nothing references the block, so it survives only
because it rides into the link inside `startup.o` (already force-pulled by the arm-family
`-Wl,-u,g_isr_vector`) and the `KEEP` inside `KICKOS_KERNEL_KEEP` protects it from
`--gc-sections`. No checksum tool and no `-u` addition -- unlike RP2040.

**The kernel's hot functions run from SRAM** (`KICKOS_KERNEL_CODE_HOT_RAM`, the default). The external flash is
read through a 16 KiB cache, and a line that is not there takes about 0.6 us to load. With the kernel in flash,
waking a thread took between 14 and 31 us depending on where the linker had put the code, and about 375 us
after other code had filled the cache. From SRAM it takes 14 us, and about 47 in that last case, which is mostly
the program's own code loading. The cost is about 14 KB at the bottom of SRAM, and a few ms at boot, the
copy running before the clocks are raised. Programs and the rest of the kernel run from flash. The whole kernel
in SRAM (`KICKOS_KERNEL_CODE_RAM`) takes about 60 KB and is no faster on these paths; it only helps the calls no
hot path makes, such as the creation of a thread. Each node of the `amp2` builds has its own copy.

The MPU has 8 regions and a task may use them all, so none marks this code read-only: the kernel itself can
write it, and no task can reach it. The same holds on `xmc4800-relax`.

**Bring-up closes Non-secure state, and refuses the boot if a write does not hold.** An
unprivileged `bxns` or `blxns` needs no privilege, and the bootrom leaves the SAU on with
0x4780..0x7fff of its ROM Non-secure and the ROM below it IDAU-exempt (datasheet 10.2), so a
thread could otherwise branch into Non-secure code that runs privileged. On every Armv8-M Mainline core with the Security Extension, `an505` included,
`kickos_armv7m_init` (`arch/arm/armv7m/arch_armv7m.cc`) sets `CONTROL_NS.nPRIV` and sets
`AIRCR.SYSRESETREQS` with `BFHFNMINS` clear. Where memory is enforced,
`kickos_arm_pmsav8_init` (`arch/arm/common/arch_arm_pmsav8.cc`) turns every Non-secure MPU region
off and turns `MPU_CTRL_NS` on, so Non-secure state reaches no memory. A Non-secure MPU with no
region also refuses the boot. On the RP2350 node 0 also clears NSP and NSU in every ACCESSCTRL
bus port register (`arch/arm/chip/rp2350/chip_rp2350.cc`), whose reset images admit Non-secure
masters (10.6.2). Bring-up reads back `CONTROL_NS`, `AIRCR`, `MPU_CTRL_NS` and each ACCESSCTRL
port register, and panics the boot on a mismatch.

**Every APB peripheral base moved relative to the RP2040** (datasheet 2.2.4), so no RP2040
address can be reused. Stated in `platform/rp2350/chip.yaml`, which the generated `chip_mmap.h` reads:

| Block | Base | Block | Base |
|---|---|---|---|
| CLOCKS | `0x4001_0000` | PADS_BANK0 | `0x4003_8000` |
| RESETS | `0x4002_0000` | XOSC | `0x4004_8000` |
| IO_BANK0 | `0x4002_8000` | PLL_SYS | `0x4005_0000` |
| UART1 (console) | `0x4007_8000` | TIMER0 | `0x400B_0000` |
| TICKS | `0x4010_8000` | | |

Every APB register is also mirrored at `base + 0x1000` (XOR), `+ 0x2000` (SET) and `+ 0x3000`
(CLR) for single-bit changes without a read-modify-write (datasheet 2.1.3), which is why a
reserved-block entry for one of these covers `0x4000` and not `0x1000`.

**Clock recipe** (clock bring-up, every poll bounded so a dead crystal degrades instead of
hanging): XOSC `CTRL.FREQ_RANGE = 0xaa0` (the 1-15 MHz range, for the 12 MHz crystal), then the
`CTRL.ENABLE` magic `0xfab` in a SEPARATE store so `ENABLE` never latches before `FREQ_RANGE` is
set, poll `STATUS.STABLE`; `clk_ref <- XOSC`, poll the one-hot `CLK_REF_SELECTED`;
start the **TICKS TIMER0** generator with the `CYCLES` that lands a 1 MHz tick on the live
`clk_ref` (this is the new common tick block, NOT RP2040's watchdog tick, and TIMER0 does not
count until it runs -- kept on `clk_ref` so the monotonic clock is PLL-independent); PLL_SYS to
150 MHz as `12 MHz / REFDIV=1 x FBDIV=125 = 1500 MHz VCO / POSTDIV1=5 / POSTDIV2=2`, poll
`CS.LOCK`; `clk_sys <- PLL` with `SystemCoreClock = 150e6` in the same step; `clk_peri <- clk_sys`
and recompute the UART divisors. Fallbacks: no XOSC, and no PLL lock, both leave `clk_sys` on the
ROSC where the bootrom parked it, the second with `clk_peri` on the crystal. An entry without a
chip reset finds `clk_sys` on PLL_SYS and moves it to `clk_ref` before that PLL's reset, so there
a missing lock leaves it on `clk_ref`. The board always reaches a console.

**`clk_ref` is NOT the crystal frequency, and this cost a 4x-wrong wall clock.** `CLK_REF_DIV`
divides the selected source before the `clk_ref` net that feeds TICKS (datasheet 8.1). The
register resets to `INT = 1`, but the bootrom writes it and leaves 4 there, so a `CYCLES` picked
for 12 MHz gives a 250 kHz tick while `arch_clock_now` reads the counter as microseconds. The
backend reads the divisor at boot and derives `CYCLES` from it. The RP2040 has no such bootrom
write, which is why its port can leave the divider out of the arithmetic.

**The PADS.ISO gotcha, and it differs from RP2040.** RP2350 pads reset **ISOLATED** --
`PADS.ISO` is **bit 8** and resets SET -- so a pad stays electrically disconnected until it is
cleared. The console UART bring-up clears ISO on both console pins (plus OD on TX, sets IE on
RX), and `arch_pinmux_set` clears it unconditionally on every pin it touches. The RP2040 needed
none of this, so a port carried over from it looks correct and drives nothing.

**Interrupts.** 52 NVIC inputs (datasheet 3.2, Table 95): IRQ0..51, of which 46..51 are spare and
never fire. `KICKOS_MAX_IRQ 52` sizes the `startup.S` vector `.rept` and the kernel IRQ table from
one fact. The console line is **`UART1_IRQ = 34`** (only `TXIM` armed; the drain ISR is its sole
source), because the console is UART1 on GP4/GP5 -- UART0's pins are not brought out on the
Pi-Zero header.

**SRAM8 and SRAM9 are left out of every RAM region, and they are not spare memory.** These two 4 KiB banks
(`0x2008_0000`, `0x2008_1000`) are not striped, and each has its own bus port, so a core that keeps its
stack or hot data in one is never stalled by the other core (datasheet 2.2.3, 4.2). Nothing uses them yet.

**The SIO FIFO depth is stated twice and differently:** four entries in 3.1.5, eight words in the `FIFO_ST`
description of 3.1.11. The core launch does not depend on it. Measure it before relying on either.

**No UF2 is written.** The datasheet gives the family ids (5.5.3) and not the block layout. `picotool` loads
the ELF.

**XIP cache-as-SRAM pinning is refused under the own-image AMP posture** (`CONFIG_KICKOS_AMP_OWN_IMAGE=1`).
The XIP cache is one logically single 16 KiB structure (datasheet 4.4, p.340); its two 8 KiB banks
split odd and even lines for bandwidth and are not a per-core partition, so there is no half to
grant a node. `flash_flush_cache` (5.4.8.8, p.386) unpins every pinned line whole-cache and is
global, so one node's flush silently destroys the other node's cache-as-SRAM with no error and no
local symptom. The maintenance window is the only way to issue a PIN (4.4.1.1, p.342), so no
source an RP2350 image compiles may name that window. Lifted only by per-core cache partitioning
or a documented pin-ownership mechanism; this part has neither.

### `teensy41` (i.MX RT1062) -- the three ROM-consumed structures and the console

**The boot ROM enters via `IVT.entry`, not the reset vector**, and hardware does NOT load MSP from
the vector table, so `_boot_entry` (`startup.S`) sets `MSP = _estack` before any C runs and
`Reset_Handler` then sets `VTOR`. The three structures sit at fixed flash offsets in the FlexSPI
serial-NOR image based at `0x6000_0000`: **FCB @ +0x0000**, **IVT @ +0x1000** (RM Table 9-36:
the FlexSPI-NOR IVT offset), **Boot Data @ +0x1020**. All three must be **static const image
data**: a field needing a runtime initializer becomes a write to XIP flash and lands as 0 in the
image, which bit this bring-up once (`entry = &_boot_entry | 1` demoted the IVT to a dynamic
initializer, so `entry` was 0; the Thumb LSB is already in the function-symbol relocation, so use
a bare address constant). Layout is self-verified by `offsetof`/`sizeof` `static_assert`s on the
structs, and confirmed in the linked image (`.boot_fcb` @ `0x6000_0000`, `.boot_ivt` @
`0x6000_1000`, `.isr_vector` @ `0x6000_2000`).

Field values (`arch/arm/chip/imxrt1062/chip_imxrt1062.cc`; RM chapter 9):

| Structure | Field | Value |
|---|---|---|
| FCB (RM 9.6.3, Table 9-15/9-18), 512 B | tag | `'FCFB'` = `0x42464346` |
| | version | `0x56010000` (`'V'` 1.0.0) |
| | `readSampleClkSrc` | **1** = loopback from the DQS pad |
| | `deviceType` @ `0x044` | **1** = serial NOR |
| | `sflashPadType` @ `0x045` | **4** = quad |
| | `serialClkFreq` @ `0x046` | 7 = 133 MHz |
| | read LUT seq 0 (1-4-4 `0xEB` + 24-bit address, 6 dummy cycles) | `lookupTable[0] = 0x0A1804EB`, `[1] = 0x26043206` |
| IVT (RM 9.7.1, Table 9-37), 32 B | header | `0x412000D1` (tag `0xD1`, len `0x0020`, version `0x41`) |
| | `entry` / `dcd` / `boot_data` / `self` / `csf` | `&_boot_entry` / 0 / `&Boot Data` / `0x6000_1000` / 0 |
| Boot Data (RM 9.7.1.2, Table 9-38) | `start` / `length` / `plugin` | `0x6000_0000` / `__boot_image_length` / 0 |

The LUT instruction encoding is `(opcode << 10) | (pads << 8) | operand` (RM 9.6.3.1). The read
is Fast Read Quad I/O (`0xEB`) at 133 MHz: the command on one pad, then the address, the mode
bits, the dummy cycles and the data on four. **It needs the W25Q64JV's non-volatile QE bit set,
and nothing in KickOS writes it.**
**DCD is NULL** deliberately: the ROM register
defaults suffice with no SDRAM/SEMC, and RM Table 9-37 makes it optional.

**Console = LPUART6 = Teensy "Serial1" (pins 0/1)**, as the board file names it, and every step
of the wiring is a distinct register block:

| Step | Register | Address | Value |
|---|---|---|---|
| clock gate | `CCM_CCGR3`, `CG3` = bits `[7:6]` | `0x400F_C074` | already enabled at reset; set explicitly anyway |
| pin mux TX (pin 1) | `IOMUXC_SW_MUX_CTL_PAD_GPIO_AD_B0_02` | `0x401F_80C4` | ALT2 = `LPUART6_TX` |
| pin mux RX (pin 0) | `IOMUXC_SW_MUX_CTL_PAD_GPIO_AD_B0_03` | `0x401F_80C8` | ALT2 = `LPUART6_RX` |
| RX daisy | `IOMUXC_LPUART6_RX_SELECT_INPUT` (RM 11.6.336) | `0x401F_8550` | `1` = `GPIO_AD_B0_03`; `0`, its reset value, is `GPIO_EMC_26` |
| controller | LPUART6 (RM Table 3-3) | `0x4019_8000` | GLOBAL/BAUD/STAT/CTRL/DATA at `+0x08`/`0x10`/`0x14`/`0x18`/`0x1C` |

LPUART6 is IRQ **25** (RM Table 4-2, combined TX/RX), buffered TX over the shared `console_tx`
ring with a synchronous fallback for the panic path -- the same seam as `mk64f`. KickOS leaves
the boot ROM's clock tree in place, and its UART clock root is 20 MHz (`pll3_80m` divided by 4,
RM Table 9-7 and 14.7.9). With `OSR = 15`, `SBR` rounds 20 MHz / (115200 x 16) to the nearest
whole number, 11, so the line runs at 113,636 baud, 1.36% slow, inside a receiver's tolerance.
No task is given `GPIO1.IO02`/`IO03` while the kernel drives the console, so a pinmux request cannot steal the console pads.

**The bridge slot of an LPUART is `(base - 0x4018_0000) / 16 KiB`.** The reference manual does not tabulate
it. On silicon it holds for LPUART4, 5, 7 and 8, across the OPACR0/OPACR1 boundary: the holder of one reads
its block, its read of any of the other three faults, and disabling the block brings the fault back.

Writable state lives in **OCRAM2** (`0x2020_0000`, 512 KiB), a dedicated bank present at reset
(RM 3.2). The kernel's code runs from **ITCM**: `_boot_entry` sets the 512 KiB **FlexRAM** split
itself (`IOMUXC_GPR_GPR14`/`GPR16`/`GPR17`: 128 KiB ITCM, 128 KiB DTCM, 256 KiB OCRAM), whatever the
fuses or the loader left, and `kickos_ranges_init` then copies the code there (`KICKOS_KERNEL_CODE_RAM`). Run in place,
every line fill came from the serial flash at about 1.5 to 2 us, and which hot lines missed changed
with the boot: the same image ran a syscall in 0.56 us on one boot and 3.9 us on the next. Task code
still runs in place from flash, where each task's code window lies. The first 16 KiB of ITCM hold
nothing, so a null call faults.

### `teensy41` -- what the M7 may speculate into

Checked against the Cortex-M7 TRM (DDI 0489F), the ARMv7-M ARM (DDI 0403E.e) and IMXRT1060RM
rev 3. NXP's ERR011573 sheet is not on file. What was observed is a stall with no fault: with the external
bands left Normal, a thread running near the end of the populated flash stopped on its first instruction.

- **The rule.** The M7 may fetch ahead from any Normal executable address, read ahead from any
  Normal readable one and fill a cache line from any Cacheable one. It never fetches ahead from
  execute-never memory, never reads ahead from an address the MPU marks no-access, and never reads
  ahead or fills a line from Device or Strongly-ordered memory (TRM 5.2, p.5-3). An access to a
  slave that never answers can wait forever, and an access made ahead of time raises no fault
  (TRM 5.2.1, p.5-3 to 5-4). To keep the core out of a band, Arm recommends Device, execute-never
  and no-access there (TRM 5.2.1, p.5-4).
- **The bands.** The default map types `0x6000_0000`-`0x7FFF_FFFF` Normal write-back and
  `0x8000_0000`-`0x9FFF_FFFF` Normal write-through, both executable, and the Code region
  `0x0000_0000`-`0x1FFF_FFFF` Normal write-through executable (ARM ARM Table B3-1, pp.B3-592 to B3-593). On
  the RT1062 the first two are FlexSPI and SEMC (RM Table 3-1, p.35), and the Code region holds an
  alias of each: FlexSPI at `0x0800_0000` (128 MiB) and SEMC at `0x1000_0000` (256 MiB) (RM
  Table 3-1, p.36). The Teensy populates 8 MiB of FlexSPI flash and no SEMC memory.
- **The fixed rows.** `kickos_arm_mpu_fixed` (`arch/arm/chip/imxrt1062/mpu_rows.h` holds its table) lays a
  4 GiB Device, execute-never, no-access row in slot 0, so no address is left to the default map,
  privileged accesses included. Above it, four rows give privileged code back what the image
  uses: OCRAM2 Normal write-back write-allocate read-write execute-never, as the default map typed
  it; AIPS-1 to AIPS-5 Device read-write execute-never; the populated flash Normal read-only
  executable; and the 128 KiB of ITCM read-only executable, its first eighth (subregion 0) left
  denied. DTCM, FlexRAM OCRAM and the boot ROM hold nothing of the image and stay denied.
  `arch_init` programs the rows through `kickos_armv7m_init` before it enables either
  cache. They own the low slots `[0, 5)`; the PMSAv7 load writes only the slots above them
  and never clears `MPU_CTRL` (invariant `pmsa-reprogram-keeps-the-fixed-rows`). Five fixed rows
  and the eight per-thread slots fit the RT1062's 16 descriptors (RM 2.2, p.31).
- **HardFault and NMI.** A handler at a priority below 0 uses the default map unless
  `HFNMIENA` is set (ARM ARM B3.5.1, p.B3-632), and on the default map the core reads ahead as
  usual (B3.5.2, p.B3-632). With the caches on, that is a Normal FlexSPI and SEMC with nothing to
  keep the M7 out. `HFNMIENA` is set, so both handlers keep the fixed rows (see *Every PMSAv7 board*
  below). The RT1062 NMI vector is `b .` (`arch/arm/chip/imxrt1062/startup.S`), and nothing in the
  tree sets FAULTMASK.
- **PMSAv8.** Its load runs with the MPU off and `kickos_arm_pmsav8_init` refuses fixed rows,
  so a part that needs a wrap cannot take it. No M7 does: `an505` and `rp2350` are its only chips,
  both Cortex-M33. The RP2350's M33 fetches about two words ahead of execution (RP2350 datasheet
  3.7.4.9.12, p.144); no manual on file describes data reads made ahead on the M33.

### Every PMSAv7 board -- HardFault and NMI keep the MPU

Both enables of the PMSAv7 backend (`arch/arm/common/arch_arm_mpu_pmsav7.cc`) write
`ENABLE | HFNMIENA | PRIVDEFENA`. That is every board on it: `f411disco`, `blackpill`,
`xmc4800-relax`, `teensy41` and the three `mps2` QEMU boards, and `picopi`, whose Cortex-M0+ MPU
takes the same writes and has the same bit (RP2040 datasheet 2.4.8, Table 114, p.89).

- With `HFNMIENA` set, HardFault, NMI and any handler with FAULTMASK set use the MPU (ARM ARM
  B3.5.1, p.B3-632; B3.5.6, p.B3-637). They see the PRIVDEFENA background, the chip's fixed rows
  and the current thread's rows: the map an SVC runs on. PPB and vector-table reads always use the
  default map (B3.5.1), so the fault report's SCB reads do not change.
- `HFNMIENA` is only ever written with `ENABLE`. `HFNMIENA` without `ENABLE` is UNPREDICTABLE
  (B3.5.6, p.B3-637).
- The cost: a MemManage fault inside HardFault or NMI locks the core up (B1.5.15, p.B1-555, and
  its MemManage cases, pp.B1-557 to B1-558). With `HFNMIENA` clear the same access went through on the default
  map. Lockup ends only on a reset, or an NMI if it began in HardFault.
- PMSAv8 (`an505`, `rp2350`) leaves `HFNMIENA` clear.

### Every region board: the image is public

Each declared task runs an image of its own, and a task's threads write only its own window. Their
code region is the whole flash on ARM and RX and the TOR code window on RV32, and it holds every image's
code, rodata and `.data` template. So every task can read every other task's initialised data and
constants as they were at link time. A secret belongs in memory the task fills at run time, or in a
kernel object. On the ESP32 every image's text is in flash and the rest, its `.data` template
included, in `DRAM`, and as a flat board it closes no task's memory to another.

### `esp32-wroom`: the kernel's code in SRAM0, every image's text in flash

The ROM copies the image's SRAM segments in and jumps to `_start`; `Reset_Handler` then maps every
task image's text from flash through the cache. The link regions are in `platform/esp32/chip.yaml`
(TRM v5.8, Table 3.3-2):

- `IRAM`, the upper 128 KiB of SRAM0 from `0x4008_0000`: the kernel's vectors and text. The low
  64 KiB of SRAM0 is the two caches' pools.
- `FLASHTEXT`, VAddr1 from `0x400D_0000` (Table 4.3-9): every image's text, placed at flash
  `0x70000` in the same file as the boot image, which is written at flash `0x1000`.
- `DRAM`, SRAM2 from `0x3FFB_0000` to `0x3FFE_0000`: what the ROM loads, every image's rodata
  included, then the kernel's `.data` and `.bss` and the arena. The instruction bus reads whole
  words only, so rodata stays on the data bus.
- `DRAM1`, SRAM1's data alias from `0x3FFE_8000`: every image's window, and the boot stacks at
  its top.

The ROM keeps its data and both CPUs' boot stacks at data `0x3FFE_0000` to `0x3FFE_7E30`
(`__stack_app` in Espressif's ROM ELF). The ROM runs on them while it loads the image, and the
APP_CPU runs on its part when core 1 is released, so `DRAM1` starts above them.

The ESP32 runs KickOS flat. It has no task isolation: every task can reach every other task's
memory and the kernel's. Its PID controller could isolate tasks, but it costs:

- a third protection model in the kernel, beside the region and the page-table models;
- at most 6 user tasks;
- 16 pages shared by every task window, which is 128 KiB at 8 KiB pages;
- memory shared between tasks only in whole pages;
- a violation reported with no fault address;
- per-task memory slices for stacks and blocks.

One user PID for every task would cost less, but it would only fence user code from the kernel
against faults, not wall it off: the LX6 has no privilege ring, so every thread runs at the
kernel's level (`arch/xtensa/lx6/arch_xtensa.cc`), and a task could rewrite its vector base or
jump into a PID-0 gate.

KickOS carries neither for a legacy part. The ESP32-C6 is the Espressif board where
KickOS isolates tasks, with RISC-V PMP.

`esptool elf2image` refuses an image of more than 16 segments. It builds the image from the ELF's
load segments (`--use-segments`), and makes one segment of every run of loaded bytes.
`tools/esp-image.py` hides the flash text's segments from it and appends the span's bytes at its
flash load. So every image gives one run in `DRAM`: its header, rodata, constructor window and the
template its `.data` loads at, each part ending on 8 bytes, all of them next to the kernel's rodata
and `.data`. The windows are in `DRAM1`, and the ROM loads nothing there. Each image's start stub
copies its `.data` in from the template at every start (`Reset_Handler` does it for images 0 and
1). A boot image is then a `DRAM` and an `IRAM` segment however many task images it holds. The
templates cost `DRAM`: every image's `.data` twice, about 250 bytes an image in the tree's apps. The
`images_esp_segments` gate counts every image's load segments as esptool merges them, checks
the count against the `.app.bin` where esptool wrote one, and refuses an image above 16, one
whose boot image loads a window, and one whose flash text is not the ELF's own.

### `esp32c6-wroom`: one boot segment, the task images in flash

The C6 takes the same image format, built the same way (`platform/esp32c6/chip.yaml`). The kernel's
text, its data and every window are in HP SRAM, on every configuration. Every task image's code
span, its rodata and the template its `.data` starts from included, links in `FLASHTEXT` from
`0x4200_0000` (TRM v1.2 5.3.3.1): `tools/esp-image.py` places it at flash `0x90000` in the same
file as the boot image, written at flash `0`, and `Reset_Handler` maps it through the cache before
it copies any image's `.data` in. Fetch and load share that address, so one TOR window covers an
unprivileged thread's code and its read-only data. The ROM loads the kernel alone, one segment
however many task images the build holds. A template costs the image's `.data` once more, in
flash.

The `amp2` partition does the same for its HP node, node 0: its task images run from flash, and
its kernel text stays in SRAM. Its LP node keeps every image in its slice of HP SRAM, since the
LP CPU cannot reach external memory (TRM v1.2 5.3.1). The slices are `0x33000` for node 0 and
`0x45000` for node 1 (`CONFIG_KICKOS_AMP_NODE_SLICES` in `boards/esp32c6-wroom/configs/amp2/defconfig`).
The partition's boot image is two segments, one per node's slice, with node 0's flash text after
it at flash `0x90000`: node 0's link names that span `__kickos_amp_load_apart_start` to `_end`,
and `tools/amp/merge-partition.sh` loads it apart from node 0's slice. Node 0's kernel drives
UART0 as its console (`CONFIG_KICKOS_AMP_CONSOLES`). Node 1's kernel has no console: its tasks
name `stdout: /amp/N` and write through an `amprelay` task on node 0.

The cache is 32 KiB, four-way set-associative, in 32-byte blocks, and serves the instruction and
the data bus one at a time (TRM v1.2 5.3.3.2).

### `xmc4800-relax` -- the kernel in program RAM, two USIC-SSC facts and the two addresses every probe uses

**The kernel's code runs from PSRAM**, the 96 KiB of program RAM at `0x1FFE_8000`
(`KICKOS_KERNEL_CODE_RAM`, the default). Nothing else uses that RAM, so the arena loses nothing. The core
fetches from it on another bus than the one its data takes. A wake of a thread is about 10 % shorter than
from flash, and the boot about 7 ms longer. Programs run from flash.

**A single-word SSC frame completes into `AIF`, not `RIF`.** The first word of a frame carries
`RBUFSR.SOF = 1`, which sets the ALTERNATIVE receive flag `AIF` (`PSR` bit 15); later words set
`RIF` (bit 14) (RM 18.4.2.7). A single-word transfer is therefore ALL first-word, so a driver
waiting only on `RIF` never wakes. Every USIC-SSC consumer in the tree arms and W1Cs BOTH --
`PSR` `RIF`/`AIF`, cleared through `PSCR` `CRIF`/`CAIF` -- which is correct for any frame length.

**Loopback is INTERNAL and needs no pin and no jumper.** The DX0 input stage selects on-chip
input **"G"** (`DX0CR.DSEL` = G, with `INSW` set), which is the channel's own transmitter, so a
byte shifts out DOUT0 and is received on DIN0 entirely inside the chip (RM 18.2.3.5, Loop Back
Mode). No port pin is muxed, no external MISO-MOSI wire exists, and the port `IOCR` mux therefore
stays outside the driver's window as an escalation surface -- which is what lets the SSC engine run a
real SPI transfer from a task holding nothing but the 512-byte channel window.

**A write to `TBUF0` bypasses the transmit FIFO.** The FIFO is filled through the `INx` aperture
(channel base + `0x180`, RM p.18-223), and it loads `TBUF` on its own whenever `TCSR.TDV` is 0
(RM 18.2.8.4).

**The Ethernet PHY gives the MAC its clock, and nothing else.** The KSZ8081 has a crystal of its own and makes the 50 MHz of
the RMII (kit manual, Figure 10), which P15.8 takes in. The core and the console run from another crystal, so a program that
powers the PHY down stops the MAC alone, and the next `kos_eth_open` wakes both. The port is the RJ45 beside the two of
EtherCAT, which have their own PHYs.

Two addresses the probes on this board all use:

- **`USIC0_SR1` = NVIC line 85** (RM Table 4-3), the channel-1 service-request node the SSC
  driver blocks on. `USIC0_SR0` = **84** is the kernel CONSOLE channel's node, which is why an
  `INPR` re-point onto SR0 is the interference case those probes exist to bound.
- **`SCU_CGATCLR0` = `0x5000_4648`** (SCU peripheral clock-gate clear, at CCU `0x600` +
  `CGATCLR0` `0x048`), the clock-tree escalation surface kept privileged and out of every
  window. It is the canonical ungranted poke: on PMSAv7 an unprivileged access to it MemManages
  before any bus access, and `CFSR=0x82` with `MMFAR=0x5000_4648` is the signature every
  enforcement capture on this board carries.

### `rx72m` -- interrupt entries and the IRQ pins' detection

**Every INTB vector from 32 up that a line can claim has an entry of its own**
(`arch/rx/chip/rx72m/startup.S`), which loads its vector number and dispatches
`kickos_isr_irq(n)`: the handler cannot read the accepted vector. The group parents (GROUPBE0,
GROUPBL0 to GROUPBL2, GROUPAL0 and GROUPAL1, in the ICU the chip file marks `owner: kernel`) are
the kernel's: the level groups' demux posts each source as its own line, and GROUPBE0 is never
armed. The IR flag of a level vector is never written (UM 15.2.1).

**No driver can choose edge detection on IRQ0 to IRQ15** (vectors 64 to 79). Their detection stays
at the reset setting, low level: `IRQCRi` is in the kernel-owned ICU, and no claim writes it.
A claim's `KOS_IRQ_EDGE` or `KOS_IRQ_LEVEL` flag sets only how the kernel rearms the line, so a
claim without `KOS_IRQ_LEVEL` is rearmed as an edge on a pin the ICU detects as a level.

**Subnormal doubles read as zero**, by choice (maintainer, 2026-10-01). Every thread starts with
`DPSW.DDN` set (`arch/rx/rxv3/arch_rxv3.cc`), so the DFPU handles a denormal operand as 0. Without it
the DFPU raises the unimplemented-processing exception, which KickOS would have to emulate.

## CI coverage & cross toolchains

`../../.github/workflows/ci.yml` says exactly what CI runs. A pull request runs the jobs its files can
affect, and a push to `master` runs them all. CI never runs a board: "built" below means the images
link and the host checks read them, and a run on hardware is always a bench step.

| ISA | Run | Built only |
|---|---|---|
| host | `sim` with the unit tests, again under UBSan, and the telemetry checks of `sim-telem` | -- |
| armv7m | `qemu`, `qemu-m3`, `qemu-m7` (PMSAv7) and `qemu-m33` (PMSAv8), each enforcing and flat; `qemu-tick`; the telemetry images of `qemu-telem` | `frdmk64f`, `f411disco`, `blackpill`, `xmc4800-relax`, `teensy41` and `pizero2350`, enforcing; `due`; both nodes of `pizero2350-amp2` and their merged image |
| armv6m | `microbit`, which has no MPU | `picopi`, enforcing |
| armv8a | `qemu-arm64`; four cores under a GICv2, with one core isolated, under a GICv3, and on Cortex-A710; AMP as one image over four cores, and as partitions of two and three images | `qemu-arm64` at two and twelve cores; `imx8mp-evk` |
| rv32imac | `qemu-riscv`, enforcing (PMP) and flat | `esp32c6-wroom`, enforcing and flat; both nodes of its `amp2` |
| rv64imac | `qemu-riscv64` under Sv39, under Sv48, and on four harts; AMP as a partition of two images | two harts; `milkv-duo`; both nodes of `milkv-duo-amp2` and their merged images |
| x86_64 | `qemu-x86_64` on one core, on two, and with root on core 1 | twelve cores |
| Xtensa LX6 | -- | `esp32-wroom`, on one core and on two |
| RXv3 | -- | `rx72m`, enforcing |

A page-table board enforces isolation in every one of its runs.

What no CI run can show:

- **The protection units QEMU does not model:** the K64F's SYSMPU, the M0+'s PMSAv6, the RX MPU, the
  ESP32-C6's APM, and the Teensy 4.1's guard against the M7's speculation. The built-only enforcing
  boards still check their linker layout and their reserved blocks.
- **The ESP32 and the RX72M at all.** Upstream QEMU has no machine for either.
- **`imx8mp-evk` running.** The emulator on the CI machines has no model of the chip, so
  `ctest --preset imx8mp-evk` is a local step.
- **The user/kernel ring on `microbit`.** The nRF51822 is a Cortex-M0, and ARMv6-M's
  Unprivileged/Privileged Extension is optional: the M0 does not implement it (Cortex-M0 TRM DDI0432C).
  So `switch.S`'s `msr control` is discarded and **a thread the kernel marks unprivileged runs
  privileged here.** `picopi` is a Cortex-M0+ and implements it, under the same arch backend.

`microbit` is not a BBC micro:bit v1. The board takes the nRF51822's 32 KiB variant, and QEMU is told
the size with `-global nrf51-soc.sram-size=32768`, its machine defaulting to 16 KiB and ignoring `-m`.
Each `microbit_selftest*` gate names the tests its image cannot host in `EXPECT_SKIPS`, a set
`tests/integration/gates/selftest.cmake` derives from what each arm asks for. So a test that merely
stopped running fails the gate.

### The host simulator

`sim` runs an image as a process of an x86-64 Linux PC. Its programs are built as a board's are: by
the KickOS toolchain, family `x86_64-elf`, with its newlib, its libstdc++ and its threads, so
`thread_local`, `errno`, `malloc`, C++ exceptions and `std::thread` behave as on a board. The kernel
and the simulated devices are built by the PC's own compiler, which also does the final link.

**What it needs.** The `x86_64-elf` family of the KickOS toolchain, below, the PC's own GCC
(`g++` 10 or newer; clang refuses the kernel's sources), and what every configure needs. The build is
proved on GCC 13, 15 and 16. `cc` and `c++` are taken unless
`KICKOS_HOST_C_COMPILER` and `KICKOS_HOST_CXX_COMPILER` name others, and `KICKOS_HOST_FLAGS` adds
flags to every compile and link they do.

**Your own project.** Configure it with the toolchain file the package ships,
`<prefix>/lib/cmake/KickOS/toolchain-sim.cmake`, as for any board. The same file serves a project that
takes KickOS with `add_subdirectory`: it is `cmake/toolchain-sim.cmake` in the source tree. A
project that builds a program for the PC as well does that in a build directory of its own.

**What a program may call.** Its own code, KickOS and the toolchain's libraries. A call to anything
of the PC's, `epoll_create` say, is an undefined reference at the link. A `thread_local` is aligned
to 16 bytes at most and its code is not compiled with `-fPIC`; the link says so otherwise.

**Stacks and heap.** A thread runs on the stack its composition or its creator gives it, and the
kernel runs on a block of its own. A task's heap is its `heap:`, or the composition's, 1 MiB in the default one.
An image's heaps and data together stay under 1 GiB, where the simulated devices' addresses start.

**Several boards.** `KICKOS_SIM_INSTANCES=<n>` in the environment starts `n` boards of the image,
each in a process of its own. Each line of output then starts with its board's number, `[3] `. The
run ends when every board has ended, with the status of the first board that failed, in the order of
their numbers; 128 plus the signal stands for a board a signal ended. A board that cannot be started
ends them all and fails the run. Ctrl-C or SIGTERM ends every board. With telemetry, board `3` writes
`$KICKOS_TRACE_FILE.3`. One board alone is what the image does without the variable.

**Undefined behaviour.** `-DKICKOS_UBSAN=ON`, given when KickOS itself is configured, builds with
UBSan: the kernel, KickOS's libraries and every program that links them, a project's own against the
installed package included. An error in the kernel stops the run with the file and the line. One in a
program, or in the code of `lib/` that both use, is an illegal instruction: the fault report names the
address, and `x86_64-elf-addr2line -e <image> <PC>` its line.

**A debugger.** gdb reads the image as any program: a backtrace goes from a signal handler or a
system call into the program, and `print` of a `thread_local` reads the thread that runs. Give it
`handle SIGALRM SIGUSR1 nostop noprint pass`: they are the simulator's timer and interrupts.

### Cross toolchains

Every cross toolchain file takes its compiler and binutils from the KickOS toolchain, below, and
from nowhere else. `kickos_toolchain_package` (`cmake/toolchain-common.cmake`) finds each
program in the family's own bin directory with `NO_DEFAULT_PATH`, so no compiler on `PATH` can
stand in for it, and refuses a configure where `KICKOS_TOOLCHAIN` is unset, names no toolchain
folder, or lacks the board's family, saying how to provision it. It also refuses a build
directory whose cached compiler is another one, which CMake cannot change in place. The variable
is seeded from the environment and re-exported to it, because CMake's `try_compile` re-reads the
toolchain file with a fresh cache, inheriting the environment but never a `-D` cache entry.

### The KickOS toolchain

Every board builds with KickOS's own toolchain (`../../conan/toolchain/`): GCC 16.2.0,
binutils 2.47 and newlib 4.5.0 built together from pinned sources, with libstdc++ compiled against
that newlib, one compiler per family: `arm-none-eabi` (full and nano), `aarch64-none-elf`,
`riscv64-none-elf` (rv32 and rv64), `x86_64-elf`, whose binutils also writes PE32+,
`xtensa-esp32-elf` from Espressif's GCC and binutils with the ESP32 core fixed, and `rx-elf`,
the pinned set plus Renesas's changes ported onto it, carried as patches in this repository.
newlib stays at 4.5.0 because 4.6.0's `struct _reent` is 192 bytes larger, once per thread. Renesas's
`-mrxpeephole` pass and its loop-exit relaxation were left out of the port.
Provision it once per machine, then configure in a shell that has sourced it:

```sh
tools/kickos-toolchain.sh <dir> [family,family,...]
. <dir>/kickos-toolchain.sh
```

With no family named, the script provisions every one. It restores a family from the release
`toolchain-<version>-<revision>` of the recipe where that holds a package for this host, and
otherwise builds it on first use, on a 24-thread machine about an hour for Cortex-M, whose every multilib is built twice for
nano, and a quarter of that for the others; after that the Conan cache serves it.
`KICKOS_TOOLCHAIN_SOURCES` may name a folder holding the pinned archives or the release's
sources archive, and `KICKOS_TOOLCHAIN_NO_RELEASE` set skips the release; `KICKOS_TOOLCHAIN_NO_BUILD` set fails
where neither the cache nor the release holds a family. CI's toolchain jobs take a family from
their cache, else from the release, else build it and upload its archive as an artifact under
its release name. `tools/kickos-toolchain-release.sh` assembles
that release's files: one archive of every pinned source and the patches copied from this
repository, this host's package per family, and their sha256 list. CI's `toolchain-release`
workflow builds every family on Linux x86_64 and macOS arm64 and uploads each package as an
artifact named as its file, and the sources archive with the sha256 list as one more; on the push
of the tag the recipe names, it publishes them as that release. The script leaves
`KICKOS_TOOLCHAIN` naming `<dir>`, whose `kickos-toolchain.cmake` points each family's toolchain
file at the package's compiler, whose newlib is its own.

### newlib for cross boards

Every image links the KickOS toolchain's own newlib. AArch64, RV64, Xtensa, x86-64 and the sim use
`__getreent()`; Cortex-M, RV32 and RX use `_impure_ptr`. At configure, `cross_newlib.cmake`
checks that the libc the board's flags select has the board's reentrancy, by its `__getreent`
references and a header probe, and for nano that the nano header and archives answer.

The `arm-none-eabi`, `riscv64-none-elf`, `xtensa-esp32-elf` and `rx-elf` families carry a
small-memory `nano` profile beside the full one in every multilib; `aarch64-none-elf` and
`x86_64-elf` carry the full profile only. `--specs=nano.specs` on an image's compile and link
selects nano: the nano `newlib.h`, and `libc_nano.a` and `libstdc++_nano.a` at the link. Each
image picks its profile with `kickos_image_libc(<executable> full|nano)`, so one build directory
links images of both profiles. Nano reduces the per-thread `_reent` footprint and uses smaller formatted I/O and malloc
implementations. Its formatted I/O omits C99 and long-long formats, and without `-u
_printf_float` at the link a floating-point conversion in `printf` prints nothing for that
argument; `scanf` takes `-u _scanf_float` the same way. The package's nano C++ archives unwind
as its full ones do, so full C++ exists on either profile: `cxxtest` passed every
check on `qemu-m3` built nano (M10.2).

Nano's per-thread `_reent` holds pointers where the full profile holds storage. A thread's
first `strtok`, `localtime`, `asctime`, `rand`, `strsignal` or floating-point conversion
allocates that thread's scratch from the app heap, and an allocation the heap cannot supply
fails a newlib assertion instead of returning an error. A thread returns its scratch to the
heap when it ends through `kos_thread_exit`: calling it, calling C `exit()`, or returning from an
unprivileged thread's entry function. A thread that ends without running its own code again
keeps its scratch allocated until reset: a cancelled thread that dies at a syscall entry, a
killed or faulted thread, and a privileged thread returning from its entry. Task death
reclaims nothing from the heap. The ESP32 newlib allocates the same scratch and takes the same
exit path, but every thread's entry return goes through the kernel there, so only an explicit
exit returns it.

An image that names no profile takes its configuration's default. On `microbit` the default is
nano on every preset: its board descriptor names it as `KICKOS_BOARD_NEWLIB`, which the
toolchain file reads. The `esp32c6-wroom` `amp2` configuration sets `KICKOS_LIBC_NANO_DEFAULT`.
Every other board defaults to full. `microbit`'s 32 KiB emulated SRAM is larger than a physical
micro:bit v1's 16 KiB. For a full-profile comparison, an image names `full` through
`kickos_image_libc`. An installed package carries the KickOS user library of every profile its
toolchain holds, and keeps its build's default: a nano default is written into the package's
board descriptor as `KICKOS_BOARD_NEWLIB`.

`microbit`'s composition states a 1,024-byte `heap:`. Under nano a thread's scratch lives there;
the full profile keeps it inline in `_reent`. One thread's `strtok`, `localtime`,
`asctime` and `rand` scratch measures 200 bytes there, so the heap holds it for root and
all four pool threads at once, and `microbit_errnoprobe` fails if an ended thread keeps
it. A floating-point conversion adds up to 1,428 bytes a thread (`strtod("1.25e300")`),
which this heap cannot supply even once: an app that converts floating point states
a larger `heap:` in its composition, and `errnoprobe` skips that conversion below
2 KiB. The first buffered `stdout` write asks for 1,032 bytes, so it never fits and
stdout stays unbuffered, as with no heap. The carve costs a `hello`-sized image no thread
arena, the 2 KiB stack alignment absorbing it; `errnoprobe` gives up one 2 KiB arena block.
The selftest's composition states no heap.

## Flashing

Every recipe -- ST-Link, external SWD, USB-DFU, picotool/BOOTSEL, esptool, bossac, HalfKay,
`rfp-cli`, and the J-Link / RTT deep-dive -- lives in [flashing.md](../flashing.md). Nothing
operational belongs in this file.

### The selftest ships as SEVERAL images on three boards

`microbit` and the ENFORCING and own-image AMP `esp32c6-wroom` variants, and the SMP
`esp32-wroom` ones, two images of which the second holds the arms that need four peers at once.
The condition is in `user/apps/common/selftest/CMakeLists.txt`: the CHIP for `nrf51`, and the chip
plus `KICKOS_HAVE_MPU` or `KICKOS_AMP_OWN_IMAGE` for `esp32c6`, whose flat variant carves no code
window and stays one image. Every other board still produces one `selftest`, unchanged. The
images are self-contained and partition the arms between them.

**THE IMAGE COUNT IS PER BOARD.** `main.cc` cuts the registration list into EIGHT regions; each
image carries a contiguous RUN of them and elides the rest, so the number of images is what varies
by board and the cut points do not. Each board's cut is `_selftest_firsts` in
`user/apps/common/selftest/CMakeLists.txt`, the first region of each image. `microbit` takes SIX
(regions 1, 2-4, 5, 6, 7, 8). `esp32c6` takes FIVE on the enforcing bench variant (1-2, 3-4, 5,
6-7, 8) and FOUR on the enforcing or own-image AMP variants (1-3, 4-5, 6, 7-8). The SMP
`esp32-wroom` takes TWO (1-7, 8).
An enforcing `xmc4800-relax` build takes ONE: its thread arena runs from the app window through
DSRAM2 to the kernel stack, about 184 KiB, which the whole suite never spends.
Every other `esp32-wroom` build takes ONE (see *`esp32-wroom`: the kernel's code in SRAM0, every
image's text in flash*).

The selftest is `main` of a composition (`user/apps/common/selftest/system.yaml`, stdout on the
kernel console). A board with a console driver also builds one composition per driver,
`user/apps/common/selftest/console.yaml.in` filled from its row of `consoles.cmake`, with
the driver at priority 30 and `main` under a ceiling of 30: the program `uart` on every board whose chip has a
UART engine, and the program `usbcon` on `picopi`, `pizero2350`, `teensy41` and `milkv-duo`. Each
driver composition's images are named `selftest_<driver>`, `selftest_<driver>_p2` and so on,
beside the kernel-console `selftest`, `selftest_p2` and so on. AMP node builds compose the
selftest per node from `user/apps/common/selftest/systems/<board>/<variant>/node<k>.yaml` and
build no driver images.

`esp32c6` split for a resource that is neither FLASH nor
arena: its unprivileged code and rodata are ONE TOR window (PMP entries 8 and 9, written once at
boot) over every image's code span in flash, and the kernel's text in SRAM lies outside it, out
of user reach. Each task's image carries its own copy of the C library. The base variant runs 14
threads to leave the arena room. And **`microbit` split for the
opposite resource, and no longer needs to**: its FLASH
is 256 KiB and never binding, but
`__kickos_ram_start` follows `.bss` on `nrf51`, so eliding a region's test bodies took their statics
out of `.bss` and handed the difference to the arena. At 16 KiB that was what made the arena probes
fit; at the 32 KiB provisioning it is a RESIDUAL, and `user/apps/common/selftest/CMakeLists.txt`
says so at the microbit gate. Collapsing it means taking that board's part count to one and
re-deriving the per-region counts as a whole-suite one.

- The images are `selftest`, `selftest_p2` and so on up to the board's last part (`selftest_p7` on
  `microbit`). Each is compiled with the region run it carries
  (`KICKOS_SELFTEST_FIRST_REGION`, `KICKOS_SELFTEST_LAST_REGION`), which is what elides the other
  regions' bodies. They all land in `<build>/user/apps/common/selftest/` with the usual `.elf` /
  `.bin` / `.hex`.
- Each image declares only the instances of `stpeer`, the selftest's peer program, that its own
  arms hold at once: none, or up to four. Its composition is the board's with those peer
  declarations added, written to `<build>/user/apps/common/selftest/peers<k>/`, so a part pays in
  RAM and flash only for its own peers' images. The part holding `task_watch_reports` also
  declares one instance of `stserve`, the same sources under a name of their own, which serves the
  endpoint that arm passes it; a create of `stpeer` never takes it.
- **Flash and run them one after the other. Order does not matter.** Each initialises the board,
  runs its own arms and self-terminates; they share no state and there is no handover between them.
- **TAP numbering RESTARTS at 1 in each part.** `tap.cc` plans `1..N` from its own runtime registry,
  so each part announces its OWN N and the numbers are unrelated. **A pass is EVERY part
  green** -- one part's stream is a share of a run, not a short one, and reading it as a pass is the
  obvious way to be fooled here.
- Configure prints what to expect, off the same expressions:
  `-- selftest: split into <P> images over <R> regions: selftest plans <N1> (region(s) 1-1), ... (<sum> together)`
- **`microbit` is the only split board with ctest gates, and it has seven:** `microbit_selftest`
  through `microbit_selftest_p7`, each with its OWN
  `EXPECT_SKIPS` / `EXPECT_PARTIALS`. A board's sets are DERIVED in
  `tests/integration/gates/selftest.cmake` from the facts that decide them: the workers an arm
  states in its `TAP_ASK` against the workers its composition seats, the tasks it asks
  for against the task pool size less main's own and the image's driver tasks, the line it asks for
  against main's IRQ binding budget (main holds no line between arms; a binding still
  retiring from the arm before is waited out by the claim, not predicted), the objects it asks for
  against main's endpoint and notification budgets, the capability slots either ask holds or its skip reason
  states against the table main has left (`tests/static/selftest_demands.py` reads the arms).
  The blocks the arms use are reserved at image start, out of main's `ram_bytes`, which the selftest's
  `CMakeLists.txt` states for each chip, and an image whose figure cannot back
  them leaves the arms out at build and lists them (`user/apps/common/selftest/arena_fit.py`),
  and the gate drops them from its count and sets. No set names an arm under a board
  predicate, and the `board_predicates` gate refuses one. Each image is judged against the
  members its own regions register, read off the same region bounds in `main.cc` that cut the
  suite. So an arm moving across a boundary takes its permission with it, and a permission left
  on the wrong image fails both images' exact sets in `check_tap_stream.sh`.
- **A SILICON capture of any of these images is judged by the same verdict**, `check_tap_stream.sh`,
  which `tools/bench/bench-capture.sh` runs over the stream. It was not, until M8.13: that chain
  counted the `ok` lines instead, and a console that dropped lines shrank the count with the loss
  while the app's own trailer still said the run failed. The arm count and the permission sets come
  per image out of `<build>/kickos-selftest-manifest.txt`, which
  `tests/integration/gates/selftest.cmake` writes from the same variables it hands its own entries.
- Which arm sits in which region is decided by POSITION in the registration list at the bottom of
  `user/apps/common/selftest/main.cc`, not by an annotation; the boundaries are the `#undef TAP_ADD`
  lines. **Not by which FILE the arm's body is in.** The bodies are spread over `main.cc`,
  `selftest_aspace.cc`, `selftest_amp.cc` and `selftest_smp.cc`; the registration list is in
  `main.cc` alone and is what the partition reads. Adding or moving an arm means updating the
  whole-suite floor AND the matching per-region clause in
  `user/apps/common/selftest/CMakeLists.txt` -- getting it wrong is a configure error on
  every board in the fleet, not a quietly smaller suite.

## Terminal dead-ends and BOOTSEL handover -- `pizero2350`

**The bootloader outcome is silicon-witnessed here** (2026-07-28, `6857df3`, then a reboot syscall
of its own, the first execution of the RP2350 backend on any chip). `rebootdemo` announced, waited
out its 3 s arming timeout, and never printed the `reboot declined: rc=` line -- the call did not
return, which is the contract for the BOOTSEL-type `reboot(0x0102, 10, 0, 0)`:

```
[rebootdemo] KickOS reboot-to-bootloader demo
[rebootdemo] handing the chip to its bootloader in 3s
```

The board re-enumerated as
`2e8a:000f Raspberry Pi RP2350 Boot` on a fresh USB device number and `picotool info` answered again
(`target chip: RP2350`, `image type: ARM Secure`), so the bootrom magic check at `0x10`, the
lookup-helper halfword at `0x16` and the `'R','B'` lookup under `RT_FLAG_FUNC_ARM_SEC` all resolved
on real silicon.

**The same handover from both of the kernel's terminal dead-ends**, an ordered halt and a fault,
was witnessed here (2026-07-28, `3204121`) under a build knob of that time which put it in every
image's end. That knob is gone. Every image this tree builds for a chip with a bootloader entry hands
the board back at its end, on a panic and on a fatal fault (`user/apps/ending`); an app built outside
the tree keeps its own ending. **The evidence is the USB
device number**: the bootrom re-enumerates on every handback, so a number that rises at each step
proves a fresh enumeration rather than a stale node. Seven images ran off the ONE human press that
produced device 022:

In the table, `flipped` is an image whose root ran unprivileged, as every root does now, and `control`
one whose root was privileged.

| step | image | dead-end taken | board after |
| --- | --- | --- | --- |
| press | -- | -- | BOOTSEL dev 022 |
| 1 | `rootfault` (flipped) | fault | dev 023 |
| 2 | `selftest` (flipped) | ordered | dev 024 |
| 3 | `mpu_fault` (flipped) | fault | dev 025 |
| 4 | `selftest` (control) | ordered | dev 026 |
| 5 | `selftest` (flipped, re-capture) | ordered | dev 027 |
| 6 | `selftest` (control, re-capture) | ordered | dev 028 |
| 7 | `mpu_fault` (flipped, re-capture) | fault | dev 029 |

`kickos_terminate` is witnessed four times and `kfault_terminate` three, each fault image having
printed its complete `=== MPU FAULT ===` dump through `MMFAR` before handing over -- the drain does
run ahead of the reboot. Steps 5-7 are re-captures of 2, 4 and 3 (the first pass's logs were lost to
a capture-tooling fault, not a board fault), and cost no press.

**The handler-mode call is witnessed.** `kfault_terminate` runs in MemManage **handler** mode with
the faulting context still live, and the `rebootdemo` witness above covers only thread mode on an
ordered exit. Steps 1, 3 and 7 are exactly that bootrom call returning the board to BOOTSEL.
