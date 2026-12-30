<!--
SPDX-License-Identifier: CECILL-C
Copyright (c) 2026 Philippe Leduc
-->

# KickOS

KickOS is a capability-based microkernel RTOS written in C and C++. The kernel manages
threads, memory domains, IPC, capabilities and interrupts. Device and bus drivers run as
userspace servers and communicate through IPC. Console handover is supported on boards
with a userspace console driver; the kernel retains startup and panic output.

The kernel and hardware backends are written without vendor HALs, SDKs, CMSIS packs or
third-party kernel code. Register definitions come from hardware manuals; where a manual
is silent (the ESP32 BBPLL, and the ESP32 and ESP32-C6 flash caches), the facts are taken from
the vendor's open-source headers and credited in the file that uses them.

## Features

- **Unprivileged applications.** The root application starts without kernel privilege.
  Capabilities and delegated authority control access to kernel services. Hardware privilege
  and memory isolation depend on the target; software checks cannot replace a missing MPU.
- **Memory isolation.** MPU and PMP targets use protected memory regions. ARM64 and RV64
  use per-process page tables, with ASIDs where supported. Linux sim uses `mprotect` over
  its user-memory arena. Targets without enforcement still check capability permissions.
- **Typed capabilities.** Tasks hold their own handle tables. Delegation can reduce rights;
  reference counts control object lifetime.
- **Event-driven scheduling.** Blocking, yielding, IPC and interrupts trigger scheduling.
  The clock is tickless by default; a periodic tick is also available.
- **Per-task budgets.** Each task has its own budget of threads, memory and kernel objects,
  fixed when the system is built from its composition; Kconfig holds only the defaults for a
  task whose composition states none. Each kernel pool is sized to the sum of those budgets.
- **Host testing.** Linux sim runs the kernel and userspace in one process. It uses the same
  scheduler, syscall dispatcher and capability code, with emulated privilege transitions.
- **Portable backends.** Architecture and chip code implement the interface described in
  the [porting guide](docs/reference/porting.md).
- **CMake integration.** Applications can use `find_package(KickOS)`, link `KickOS::kernel` and
  `KickOS::system_default` and provide an ordinary `main`, whose return value ends the system
  with that status. See the [example](examples/oot-app/), the same for the
  sim and a board.

## Supported targets

The tree defines 22 targets: 12 MCU boards, eight QEMU targets, the i.MX8MP EVK target and
Linux sim. Build support, emulator tests and hardware validation are separate. Check the
[board reference](docs/reference/boards.md) for validation status, memory requirements,
console pins and wiring.

| Preset | Part or machine | Memory isolation |
|---|---|---|
| **Cortex-M3/M4/M7/M33 (`armv7m` backend)** | | |
| `frdmk64f` | MK64FN1M0 / Cortex-M4F | SYSMPU |
| `xmc4800-relax` | XMC4800 / Cortex-M4F | PMSAv7 |
| `f411disco` | STM32F411 / Cortex-M4F | PMSAv7 |
| `blackpill` | STM32F411 / Cortex-M4F | PMSAv7 |
| `teensy41` | i.MX RT1062 / Cortex-M7 | PMSAv7 |
| `pizero2350` | RP2350 / Cortex-M33 | PMSAv8 |
| `due` | AT91SAM3X8E / Cortex-M3 | None |
| `qemu`, `qemu-m7`, `qemu-m3` | QEMU MPS2 an386 / an500 / an385 | PMSAv7 |
| `qemu-m33` | QEMU MPS2 an505 / Cortex-M33 | PMSAv8 |
| **Cortex-M0/M0+ (`armv6m` backend)** | | |
| `picopi` | RP2040 / Cortex-M0+ | PMSAv6 |
| `microbit` | nRF51822 / Cortex-M0 | None |
| **ARMv8-A** | | |
| `qemu-arm64` | QEMU `virt` / Cortex-A53 | MMU, VMSAv8 page tables |
| `imx8mp-evk` | NXP i.MX 8M Plus / Cortex-A53 | MMU, VMSAv8 page tables |
| **RV32IMAC** | | |
| `esp32c6-wroom` | ESP32-C6 | PMP (NAPOT) |
| `qemu-riscv` | QEMU `virt` | PMP (NAPOT) |
| **RV64IMAC** | | |
| `qemu-riscv64` | QEMU `virt` | MMU, Sv39 or Sv48 page tables |
| `milkv-duo` | Sophgo CV1800B / C906 | MMU, Sv39 page tables |
| **RXv3** | | |
| `rx72m` | Renesas RX72M | RX-MPU |
| **Xtensa LX6** | | |
| `esp32-wroom` | ESP32 | None |
| **x86-64** | | |
| `qemu-x86_64` | QEMU `q35` / UEFI | MMU, x86-64 page tables |
| **Host** | | |
| `sim` | Linux process | `mprotect` over the user arena |

CI builds the `imx8mp-evk` target and does not run it: its QEMU tests are local, and it has no
hardware validation. The
`microbit` QEMU tests use 32 KiB of RAM; they do not represent a physical micro:bit v1.

For a new MCU target, the board reference gives a minimum of 32 KiB of RAM and 128 KiB of
flash. Actual requirements depend on thread count, stacks, capability tables and enabled
features. Small targets split the self-test across multiple images.

## Building

Requirements:

- CMake 3.25 or newer for the supplied version-6 presets, plus Ninja.
- KickOS's own [toolchain](#toolchains) for the target. The sim takes its `x86_64-elf` family, and
  this PC's own GCC (`g++` 10 or newer) beside it, on an x86-64 Linux PC.
- Python 3 with `kconfiglib` for configuration.
- [uv](https://docs.astral.sh/uv/), which runs the composition tool (`tools/compose`) under a
  Python of 3.12 or newer with the `ruamel.yaml` its `uv.lock` pins: a board with a default
  composition, and every `kickos_compose` against an installed package, configures through it.
- GoogleTest with a CMake package for the host unit tests.
- QEMU for emulator tests; x86-64 also needs OVMF firmware and `mtools`.

Keep the Kconfig interpreter separate from flashing tools:

```sh
python3 -m venv "$HOME/.venvs/kickos-kconfig"
"$HOME/.venvs/kickos-kconfig/bin/pip" install kconfiglib==14.1.0
export KICKOS_KCONFIG_PY="$HOME/.venvs/kickos-kconfig/bin/python"
```

Every target builds with KickOS's own [toolchain](#toolchains). Provision it once, whole or by
family, then source it in each shell that configures:

```sh
tools/kickos-toolchain.sh kickos-toolchain              # every family
tools/kickos-toolchain.sh kickos-toolchain x86_64-elf   # what the sim needs
. kickos-toolchain/kickos-toolchain.sh
```

Build sim and run its tests:

```sh
cmake --preset sim -DKICKOS_BUILD_UNIT_TESTS=ON
cmake --build --preset sim
ctest --preset sim --output-on-failure
```

Set `CMAKE_PREFIX_PATH` if GoogleTest is installed outside the compiler's search paths.
The [CI setup](.github/actions/gtest/action.yml) shows how to install it with Conan.
Without GoogleTest, sim can build with `KICKOS_BUILD_UNIT_TESTS=OFF`, but the host unit
suite is omitted.

`KICKOS_SIM_INSTANCES=4 build/sim/user/apps/common/hello/hello` runs four boards of an image at
once ([The host simulator](docs/reference/boards.md#the-host-simulator)).

Build and test an emulator target:

```sh
cmake --preset qemu
cmake --build --preset qemu
ctest --preset qemu --output-on-failure
```

For a physical board, select its preset, build, then use the
[flashing guide](docs/flashing.md):

```sh
cmake --preset picopi
cmake --build --preset picopi
```

### A first program, a first driver

- **A program:** the Book walks through one from two source files to a running image,
  [on a board](docs/book/the-toolchain-from-source-to-a-running-image.md#building-and-flashing-the-f411-example)
  or [under QEMU](docs/book/the-toolchain-from-source-to-a-running-image.md#without-a-board-the-same-example-under-qemu).
  [`examples/oot-app`](examples/oot-app/) is the same thing ready to build.
- **A driver:** start with [how an interrupt reaches a driver](docs/journey/07-interrupt-to-a-driver.md),
  then [a whole SPI driver and its client](docs/journey/18-a-real-system.md). The exact rules are in
  [driver packaging](docs/reference/architecture.md#driver-packaging-class-versus-service), and in the
  [bus](docs/reference/bus-service.md) and [console](docs/reference/console.md) pages for the two kinds
  of service that exist.

### Presets

Presets select a board and configuration variant. Each uses a separate directory under
`build/`. Run `cmake --list-presets` for the full list, defined in
[`cmake/presets/`](cmake/presets/).

```sh
cmake --preset f411disco        # base configuration
cmake --preset f411disco-flat   # MPU enforcement disabled
```

Available variants depend on the board. They include self-test provisioning, telemetry,
shared-kernel multicore builds, isolated cores and AMP partitions with separate kernels.
MPU boards generally provide a `-flat` variant. Sim always uses `mprotect`; MMU targets
select address-space support through their chip configuration.

### Configuration

Kconfig controls kernel settings. A preset loads its initial values from
`boards/<board>/configs/<variant>/defconfig`. Later builds use the saved
`build/<preset>/generated/.config`.

```sh
ninja -C build/frdmk64f menuconfig     # edit the live configuration
ninja -C build/frdmk64f                # apply changes and rebuild
ninja -C build/frdmk64f savedefconfig  # save changes to the source defconfig
ninja -C build/frdmk64f defconfig      # discard local settings and reload defconfig
```

Editing a source defconfig does not update an existing build until it is reloaded. Generated
configuration files stay in the build directory. Add a defconfig and preset for a reusable
variant. Memory enforcement requires a working chip backend and the corresponding linker
layout.

### Version

Configure fixes the version the boot banner prints and the installed package carries:

- the `KICKOS_VERSION` environment variable where it is set: `<major>.<minor>.<patch>` with an
  optional suffix, or `unknown`. Any other value stops configure;
- else the highest valid `v<major>.<minor>.<patch>[suffix]` tag merged into `HEAD`;
- else `unknown`, which is also the answer when the source tree is not the top of its own git
  checkout.

A build from a tarball has no tags, so it sets `KICKOS_VERSION`. A version longer than 16
characters stops configure, since the banner has room for no more. The package version is the
`<major>.<minor>.<patch>` part alone, and `0.0.0` for `unknown`. A new tag or a moved `HEAD`
reconfigures the build on its own. A changed `KICKOS_VERSION` does not: run `cmake` again on
the build directory.

### Toolchains

Every board builds with KickOS's own toolchain (`conan/toolchain/`): GCC, binutils,
newlib and libstdc++ from pinned sources, one compiler per target family, restored from its
release or built once per machine. [Building](#building) gives the two commands that provision it.
`KICKOS_TOOLCHAIN`, which the second sets, is the one variable the toolchain files read; configure
stops without it. Its newlib is the compiler's own. The x86-64 UEFI image is linked
with the `i386pep` linker emulation, which the toolchain's `x86_64-elf` binutils carry. The
Cortex-M family also carries newlib's small-memory nano profile: the `microbit` QEMU test board
defaults to it, every other board to full newlib.

## CI coverage

[The CI workflow](.github/workflows/ci.yml) builds every board and runs the sim and the QEMU targets.
Warnings are errors. The [board reference](docs/reference/boards.md#ci-coverage--cross-toolchains)
has one table of what is run and what is only built, and lists what no CI run can show.

Local emulator tests may report a skip when tools are missing; CTest can still exit
successfully. CI checks the required tools, and the x86-64 job also rejects skipped tests.
Emulator results do not replace hardware validation. See the
[board reference](docs/reference/boards.md) for recorded hardware results and limitations.

## Documentation

Start with the [documentation index](docs/README.md).

- [The Book](docs/book/README.md): concepts and design explanations.
- [The Reference](docs/reference/README.md): interfaces, invariants, porting, boards and drivers.
- [Project state](STATE.md): implementation status and current limitations.
- [Roadmap](roadmap.md): planned milestones.

## License

CeCILL-C V1.0. See [LICENSE](LICENSE). Source files carry
`SPDX-License-Identifier: CECILL-C` headers, except the toolchain patches in
`conan/toolchain/patches/`, which are under the licences of the code they patch: GPL-3 for the
GCC and binutils patches, newlib's notices for the newlib patches. The
[architecture reference](docs/reference/architecture.md) describes the clean-room policy.

A cross-built image also embeds newlib (BSD-family notices; each package ships
`licenses/COPYING.NEWLIB`) and the
GCC runtime libraries it links against (GPL-3 with the GCC Runtime Library Exception). Whoever
distributes such an image carries those notices with it. This states facts about what an image
embeds; it is not legal advice.
