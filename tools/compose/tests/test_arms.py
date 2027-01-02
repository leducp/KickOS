# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

import ast
import contextlib
import io
import os
import re
import shutil
import sys
import tempfile
import types
import unittest
from unittest import mock

from kickos_compose import composition, descriptions, emit, manifest, partition, region, subset, supply
from kickos_compose.composition import admit, region_size
from kickos_compose.descriptions import check_platform
from kickos_compose import manifest_fields
from kickos_compose.manifest import check_manifests
from kickos_compose.__main__ import REFUSED, main
from kickos_compose.subset import RULES

TREE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..")
RIGHTS_HEADER = os.path.join(TREE, "user", "include", "kickos", "sys", "rights.h")


def APERTURES_OF(chip):
    """The `apertures:` block of a chip file, as it stands in the tree."""
    with open(os.path.join(TREE, "platform", chip, "chip.yaml"), encoding="utf-8") as stream:
        text = stream.read()
    start = text.index("apertures:\n")
    return text[start:text.index("\n\n", start) + 1]


# The badge layout every manifest here states, read from the header the export manifest reads.
SELECT_BITS, CLIENT_BITS, RIGHT_BITS = manifest_fields.badge_layout(RIGHTS_HEADER)
PLATFORM = os.path.join(TREE, "platform")
SYSTEMS = os.path.join(TREE, "examples", "composition", "systems")
XMC_DEFAULT = os.path.join("boards", "xmc4800-relax", "composition.yaml")
SOURCES = tuple(os.path.realpath(module.__file__)
                for module in (composition, descriptions, emit, manifest, partition, subset, supply))


def mutate(text, edits):
    """The text with each (old, new) applied once, and the lines each new text spans."""
    lines = set()
    for old, new in edits:
        count = text.count(old)
        if count != 1:
            raise AssertionError("the mutation site %r occurs %d times in the control" % (old, count))
        at = text.index(old)
        text = text[:at] + new + text[at + len(old):]
        first = text[:at].count("\n") + 1
        for line in range(first, first + new.count("\n") + 1):
            lines.add(line)
    return text, lines


def run(paths):
    report, count = check_platform(paths)
    return report.refusals


def run_admit(paths, platform, manifest=None):
    report, count = admit(paths, platform, manifest)
    return report.refusals


def run_manifest(paths):
    report, count = check_manifests(paths)
    return report.refusals


BIG = "1" * 5000
# Thirty-two tasks above `health` in the x86 golden, each watched with `sensor` by WATCHES_33.
WATCHED = ("\n  - name: health\n", "".join("\n  - name: w%d\n    program: w%d_main\n    stack: 4096\n    priority: 7\n"
                                         % (n, n) for n in range(32)) + "\n  - name: health\n")
WATCHES_33 = ", ".join(["sensor"] + ["w%d" % n for n in range(32)])
WATCHES_32 = ", ".join(["w%d" % n for n in range(32)])

# The imx8mp's DTCM split per cluster, the M7's the arena and straddling the 0.5 GB boundary.
IMX_DTCM_SPLIT = ('dtcm: { size: 0x20000, at: { a53: 0x00800000, m7: 0x20000000 }, arena: true, '
                  'ref: "2.2, p.26; 2.3, p.28" }',
                  'dtcm: { size: 0x20000, base: 0x00800000, cluster: a53, ref: "2.2, p.26" }\n'
                  '  dtcm_m7: { size: 0x20000, base: 0x1FFF0000, cluster: m7, arena: true, ref: "2.3, p.28" }')

# The K64F's one unit split over two clusters that share the part's `arch`.
K64F_UNIT = ("{ unit: sysmpu, granule: 32, covers_devices: false, memory_type: false, device_gate: { kind: aips_slot, "
             "size: 0x1000, per_thread: false, ranges: [[0x40000000, 0x80000], [0x40080000, 0x7F000]] } }")
K64F_CLUSTERED = ("protection:\n  unit: sysmpu\n  granule: 32\n  covers_devices: false\n  memory_type: false\n"
                  "  # The two bridges' slots. GPIO at 0x400FF000 is a crossbar slave behind neither.\n"
                  "  device_gate:\n    kind: aips_slot\n    size: 0x1000\n    per_thread: false\n"
                  "    ranges: [[0x40000000, 0x80000], [0x40080000, 0x7F000]]\n",
                  "cores:\n  a:\n    protection: %s\n  b:\n    protection: %s\n" % (K64F_UNIT, K64F_UNIT))

# virt_rv32's kernel-owned blocks, each given up and inside an aperture.
RV32_UNRESERVED = [("[0x02000000, 0x10000], owner: kernel, ", "[0x02000000, 0x10000], "),
                   ("[0x00100000, 0x1000], owner: kernel, ", "[0x00100000, 0x1000], "),
                   ("apertures:\n",
                    "apertures:\n  - { window: [0x00100000, 0x1000] }\n  - { window: [0x02000000, 0x10000] }\n")]

# The K64F's DSPI0 lent the roles of an I2C device, and the pad bits of that class.
K64F_PAD = ("  release: 0x000\n", "  class: { i2c: 0x20 }\n  release: 0x000\n")
K64F_CLASSES = "classes: { spi: [] }"
K64F_ROLES = "classes: { spi: [], i2c: %s }"
K64F_I2C = [K64F_PAD, (K64F_CLASSES, K64F_ROLES % "{ scl: sck, sda: sout }")]

ARMS = [
    (None, "mk64f/chip.yaml", K64F_I2C, False),
    ("chip.pad-word", "sim/chip.yaml", [("0x40040000, 0x10000], classes: { uart: [] }",
                                         "0x40040000, 0x10000], classes: { uart: [tx, rx] }")], True),
    ("form.enum", "mk64f/chip.yaml",
     [K64F_PAD, (K64F_CLASSES, "classes: { spi: [], i2c: { scl: sck, sda: sout }, can: [tx, rx] }")], False),
    ("form.enum", "mk64f/chip.yaml", [("  release: 0x000\n", "  class: { can: 0x20 }\n  release: 0x000\n")], False),
    ("chip.class-roles", "mk64f/chip.yaml", [K64F_PAD, (K64F_CLASSES, K64F_ROLES % "{ sda: sout, scl: sck }")], False),
    ("chip.class-roles", "mk64f/chip.yaml", [K64F_PAD, (K64F_CLASSES, K64F_ROLES % "[scl]")], False),
    ("chip.class-roles", "mk64f/chip.yaml", [K64F_PAD, (K64F_CLASSES, K64F_ROLES % "[scl, sda, alert]")], False),
    ("chip.class-roles", "mk64f/chip.yaml", [(K64F_CLASSES, "classes: { spi: [sck] }")], False),
    ("chip.class-roles", "mk64f/chip.yaml", [(K64F_CLASSES, "classes: { spi: { sck: sck, miso: sin, mosi: sout } }")], False),
    (None, "mk64f/chip.yaml", [(K64F_CLASSES, "classes: { spi: { sck: sck, mosi: sout, miso: sin } }")], False),
    (None, "mk64f/chip.yaml", [(K64F_CLASSES, "classes: { spi: [], uart: [] }")], False),
    ("chip.pad-word", "mk64f/chip.yaml", [("  release: 0x000\n", "  class: { i2c: 0x820 }\n  release: 0x000\n")], False),
    ("chip.pad-word", "mk64f/chip.yaml", [("  release: 0x000\n", "  release: 0x800\n")], False),
    ("form.missing", "mk64f/chip.yaml", [("  release: 0x000\n", "")], True),
    ("chip.class-roles", "mk64f/chip.yaml", [(K64F_CLASSES, "classes: { spi: [], uart: [tx, cts] }")], False),
    (None, "mk64f/chip.yaml", [(K64F_CLASSES, "classes: { spi: [], uart: [tx, rx, cts] }")], False),
    ("chip.pad-word", "mk64f/chip.yaml", [("open_drain: 0x20", "open_drain: 0x80")], False),
    ("chip.pad-word", "imxrt1062/chip.yaml", [("speed: 2 }", "speed: 4 }")], False),
    ("chip.pad-word", "rx72m/chip.yaml", [("drive: [1, 2]", "drive: [1, 3]")], False),
    ("chip.pad-word", "imx8mp/chip.yaml", [("enable: 0x8000", "enable: 0x100000")], False),
    ("form.missing", "rx72m/chip.yaml", [("- { pins: [P35], ", "- { ")], False),
    ("form.name", "mk64f/chip.yaml", [("up: 0x3", "above: 0x3")], False),
    ("form.missing", "xmc4800/chip.yaml", [("as: an output, ", "")], False),
    ("form.name", "esp32/chip.yaml", [("lacks: [GPIO34,", "lacks: [gpio-34,")], False),
    ("chip.line-order", "xmc4800/chip.yaml", [("      sr1: { number: 85, trigger: edge }\n      sr2: { number: 86, trigger: edge }\n",
      "      sr2: { number: 86, trigger: edge }\n      sr1: { number: 85, trigger: edge }\n")], False),
    (None, "rx72m/chip.yaml", [("      rxi: { number: 86", "      rx0: { number: 86")], False),
    ("form.unknown-field", "stm32f411/chip.yaml", [("chip: stm32f411\n", "chip: stm32f411\nvendor: st\n")], False),
    ("form.unknown-field", "stm32f411/chip.yaml",
     [("protection: { unit: pmsav7, granule: 32, covers_devices: true, memory_type: true }",
       "protection: { unit: pmsav7, granule: 32, covers_devices: true, memory_type: true, regions: 8 }")], False),
    ("form.unknown-field", "mk64f/chip.yaml",
     [("    window: [0x4006B000, 0x20]\n", "    window: [0x4006B000, 0x20]\n    irq: 31\n")], False),
    ("form.unknown-field", "xmc4800/chip.yaml",
     [("ch0: { window: [0x40030000, 0x200] }", "ch0: { window: [0x40030000, 0x200], fifo: 64 }")], False),
    ("form.inapplicable", "xmc4800/chip.yaml",
     [("  port14:\n", "  port14:\n    module_gate: true\n")], False),
    ("form.unknown-field", "imx8mp/chip.yaml", [("    smp: true\n", "    smp: true\n    big: true\n")], False),
    ("form.unknown-field", "mk64f/chip.yaml", [("    per_thread: false\n", "    per_thread: false\n    slots: 2\n")], False),
    ("form.unknown-field", "esp32c6/chip.yaml", [("traps: false }", "traps: false, latch: true }")], False),
    ("form.unknown-field", "imx8mp/chip.yaml", [("ocram: { size: 0x90000,", "ocram: { size: 0x90000, ecc: true,")], False),
    ("form.unknown-field", "imx8mp/chip.yaml",
     [("partition_gate: { kind: rdc, device: rdc }", "partition_gate: { kind: rdc, device: rdc, domains: 4 }")], False),
    ("chip.gate-straddle", "esp32c6/chip.yaml", [("ranges: [[0x60000000, 0xB0000]]", "ranges: [[0x60000800, 0xAF800]]")],
     True),
    ("chip.gate-register", "rp2350/chip.yaml", [("    gate_register: 0xA0\n", "    gate_register: 0x98\n")], False),
    ("chip.gate-register", "rp2350/chip.yaml", [("    gate_register: 0x48\n", "    gate_register: 0xA0\n")], False),
    ("form.unknown-field", "q35/chip.yaml",
     [("cores: { count: [1, 12], smp: true }", "cores: { count: [1, 12], smp: true, threads: 2 }")], False),
    ("form.unknown-field", "stm32f411/f411disco.yaml", [("chip: stm32f411\n", "chip: stm32f411\nrevision: 2\n")], False),
    ("form.unknown-field", "xmc4800/xmc4800-relax.yaml",
     [("  device: /raw/usic0/ch0\n", "  device: /raw/usic0/ch0\n  baud: 115200\n")], False),
    ("form.unknown-field", "mk64f/frdmk64f.yaml",
     [("blue: { pin: PTB21, active: low }", "blue: { pin: PTB21, active: low, colour: blue }")], False),
    ("form.unknown-field", "stm32f411/f411disco.yaml",
     [("    chip_select: PE3\n", "    chip_select: PE3\n    address: 0x6B\n")], False),
    ("form.unknown-field", "mk64f/frdmk64f.yaml",
     [("    chip_selects: [PTC4]\n", "    chip_selects: [PTC4]\n    speed: 1000000\n")], False),
    ("form.boolean", "stm32f411/chip.yaml", [("covers_devices: true,", "covers_devices: yes,")], False),
    ("form.boolean", "mps2/chip.yaml", [("exits_on_fault: true", "exits_on_fault: yes")], False),
    ("form.name", "esp32/chip.yaml", [("cpu: lx6", "cpu: LX6")], False),
    ("form.name", "rp2040/chip.yaml", [("dir: arm/chip/rp2xxx,", "dir: ../rp2xxx,")], False),
    ("form.missing", "rp2040/chip.yaml",
     [("sources: [arm/chip/rp2xxx/chip_rp2xxx.cc, arm/chip/rp2xxx/pin_irq.cc, arm/chip/rp2xxx/rom_call.S] }", "sources: [] }")], False),
    ("form.missing", "rp2040/chip.yaml",
     [("family: { dir: arm/chip/rp2xxx, sources: [arm/chip/rp2xxx/chip_rp2xxx.cc, arm/chip/rp2xxx/pin_irq.cc, arm/chip/rp2xxx/rom_call.S] }",
       "family: { dir: arm/chip/rp2xxx }")], False),
    ("form.unknown-field", "rp2040/chip.yaml", [("family: { dir:", "family: { include: x, dir:")], False),
    ("form.missing", "stm32f411/chip.yaml", [("family: none\n", "")], True),
    ("form.missing", "stm32f411/chip.yaml", [("exits_on_fault: false\n", "")], True),
    ("form.missing", "an505/chip.yaml", [("arch: armv7m\n", "")], True),
    ("form.missing", "virt_rv64/chip.yaml",
     [("timebase: { hz: { value: 10000000, ref: \"RISCV_ACLINT_DEFAULT_TIMEBASE_FREQ\" } }\n", "")], True),
    ("chip.stack-limit-arch", "rp2040/chip.yaml",
     [("exits_on_fault: false\n", "exits_on_fault: false\nstack_limit: true\n")], False),
    ("form.enum", "stm32f411/chip.yaml", [("family: none\n", "family: nil\n")], False),
    ("form.boolean", "stm32f411/chip.yaml", [("covers_devices: true,", "covers_devices: no,")], False),
    ("form.boolean", "stm32f411/chip.yaml", [("covers_devices: true,", "covers_devices: on,")], False),
    ("form.boolean", "stm32f411/chip.yaml", [("covers_devices: true,", "covers_devices: off,")], False),
    ("form.boolean", "stm32f411/chip.yaml", [("covers_devices: true,", "covers_devices: True,")], False),
    ("form.boolean", "virt_arm64/chip.yaml", [("    lines: { irq: { number: 48, trigger: edge } }\n    bus_master: true\n", "    lines: { irq: { number: 48, trigger: edge } }\n    bus_master: TRUE\n")], False),
    ("form.type", "cv1800b/chip.yaml", [("usb_device: true", "usb_device: device")], False),
    ("form.anchor", "stm32f411/chip.yaml", [("  spi1: { window", "  spi1: &bus { window")], False),
    (("form.anchor", "form.alias"), "stm32f411/f411disco.yaml",
     [("  pins: { tx: PA2, rx: PA3 }", "  pins: &serial { tx: PA2, rx: PA3 }"),
      ("    pins: [PA5, PA6, PA7]", "    pins: *serial")], False),
    ("form.alias", "stm32f411/f411disco.yaml", [("    pins: [PA5, PA6, PA7]", "    pins: *serial")], False),
    ("form.merge-key", "xmc4800/xmc4800-relax.yaml",
     [("  led2: { pin: P5.8, active: high }", "  led2: { pin: P5.8, active: high, <<: { diagnostic: true } }")], False),
    ("form.duplicate-key", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 35, trigger: level }, global: 39 }")], False),
    ("form.duplicate-key", "stm32f411/chip.yaml", [("arch: armv7m\n", "arch: armv7m\narch: armv7m\n")], False),
    ("form.tag", "stm32f411/chip.yaml", [("chip: stm32f411", "chip: !!str stm32f411")], False),
    ("form.directive", "stm32f411/chip.yaml", [("# SPDX", "%YAML 1.1\n---\n# SPDX")], False),
    ("form.documents", "stm32f411/f411disco.yaml", [("version: 1\n", "version: 1\n---\nversion: 1\n")], False),
    ("form.syntax", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }, ref", "lines: { global: 35 , ref")], True),
    ("form.directive", "stm32f411/chip.yaml", [("# SPDX", "%TAG !e! tag:example.com,2000:\n---\n# SPDX")], False),
    ("form.directive", "stm32f411/chip.yaml", [("# SPDX", "%FOO bar\n---\n# SPDX")], False),
    ("form.anchor", "stm32f411/chip.yaml", [("chip: stm32f411", "chip: &name stm32f411")], False),
    ("form.anchor", "stm32f411/f411disco.yaml", [("pins: [PA5, PA6, PA7]", "pins: &spi [PA5, PA6, PA7]")], False),
    ("form.anchor", "stm32f411/chip.yaml", [("arch: armv7m", "&key arch: armv7m")], False),
    ("form.tag", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: !!map { global: { number: 35, trigger: level } }")], False),
    ("form.tag", "stm32f411/f411disco.yaml", [("pins: [PA5, PA6, PA7]", "pins: !!seq [PA5, PA6, PA7]")], False),
    ("form.type", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: [35]")], False),
    ("form.type", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { [global]: { number: 35, trigger: level } }")], False),
    ("form.type", "stm32f411/f411disco.yaml", [("pins: [PA5, PA6, PA7]", "pins: PA5")], False),
    ("form.type", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[0x40004400, 0x20, 4]")], False),
    ("form.type", "stm32f411/chip.yaml", [("covers_devices: true,", "covers_devices: 1,")], False),
    ("form.range", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[0x40004400, 0x100000000]")], False),
    ("form.range", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[0x10000000000000000, 0x20]")], False),
    ("form.range", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 65536, trigger: level } }")], False),
    ("form.range", "virt_arm64/chip.yaml", [("    count: 24\n", "    count: 0x10000\n")], False),
    ("form.range", "stm32f411/chip.yaml", [("version: 1\n", "version: 65536\n")], False),
    ("form.range", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[0xFFFFFFFFFFFFFFF0, 0x20]")], False),
    ("form.range", "virt_arm64/chip.yaml", [("[0x0A000000, 0x200]", "[0xFFFFFFFFFFFFF000, 0x200]")], False),
    ("form.range", "stm32f411/chip.yaml", [("base: 0x20000000, size", "base: 0xFFFFFFFFFFFF0000, size")], False),
    ("chip.address-width", "stm32f411/chip.yaml", [("[0x40023800, 0x400]", "[0xFFFFFFFFFFFFFC00, 0x400]")], False),
    ("chip.address-width", "stm32f411/chip.yaml", [("base: 0x20000000, size: 0x20000", "base: 0xFFFF0000, size: 0x20000")],
     False),
    (None, "stm32f411/chip.yaml", [("[0x40023800, 0x400]", "[0xFFFFFC00, 0x400]")], False),
    (None, "virt_arm64/chip.yaml", [("[0x09030000, 0x1000]", "[0xFFFFFFFFFFFFE000, 0x1000]")], False),
    ("chip.reserved", "virt_rv32/chip.yaml", RV32_UNRESERVED, True),
    (None, "virt_rv32/chip.yaml",
     RV32_UNRESERVED + [("\ndevices:\n", "\nreserved: none\n\ndevices:\n")], False),
    ("chip.reserved", "xmc4800/chip.yaml", [("\ndevices:\n", "\nreserved: none\n\ndevices:\n")], False),
    ("form.enum", "virt_rv32/chip.yaml", [("\ndevices:\n", "\nreserved: all\n\ndevices:\n")], False),
    ("form.text", "xmc4800/chip.yaml", [('ref: "Table 7-2 Memory Map, p.7-5"', 'ref: "Table 7-2 */ p.7-5"')], False),
    ("form.text", "xmc4800/chip.yaml", [('ref: "Table 7-2 Memory Map, p.7-5"', 'ref: "Table 7-2 \\\\ p.7-5"')], False),
    ("form.text", "xmc4800/chip.yaml", [('ref: "Table 7-2 Memory Map, p.7-5"', 'ref: "Table 7-2, p.7\u20135"')], False),
    ("form.text", "xmc4800/chip.yaml", [('manual: "XMC4700', 'manual: "\\nXMC4700')], False),
    (None, "virt_arm64/chip.yaml",
     [("    count: 24\n", "    count: 0xFFFF\n"), ("    lines: { irq: { number: 48, trigger: edge } }\n", ""),
      ("window: [0x0A003000, 0x1000]", "window: [0x0D000000, 0x1000]")], False),
    (None, "imx8mp/imx8mp-evk.yaml",
     [("dram: { base: 0x40000000, size: 0x4000000,", "dram: { base: 0x40000000, size: 0x100000000,")], False),
    ("form.inapplicable", "q35/chip.yaml", [("memory_type: true, io_ports: true }", "memory_type: true, io_ports: true, driven: false }")],
     False),
    ("form.inapplicable", "esp32c6/chip.yaml", [("  hp:\n", "  hp:\n    line_offset: 0\n")], False),
    ("form.missing", "stm32f411/chip.yaml", [("granule: 32, covers_devices: true,", "granule: 32,")], False),
    ("form.missing", "stm32f411/chip.yaml", [("unit: pmsav7, granule: 32,", "unit: pmsav7,")], False),
    ("form.missing", "esp32c6/chip.yaml", [("      granule: 8\n", "")], True),
    ("chip.granule-size", "stm32f411/chip.yaml", [("granule: 32,", "granule: 24,")], False),
    ("chip.granule-floor", "stm32f411/chip.yaml", [("unit: pmsav7, granule: 32,", "unit: pmsav6, granule: 32,")], False),
    ("chip.zero-size", "rx72m/chip.yaml", [("granule: 16,", "granule: 0,")], False),
    ("form.inapplicable", "virt_rv64/chip.yaml", [("page: 0x1000,", "page: 0x1000, granule: 0x1000,")], False),
    ("form.inapplicable", "nrf51/chip.yaml", [("{ unit: none,", "{ unit: none, granule: 32,")], False),
    ("form.missing", "stm32f411/chip.yaml", [(", memory_type: true }", " }")], False),
    ("form.missing", "esp32c6/chip.yaml", [("      memory_type: false\n", "")], True),
    (None, "esp32c6/chip.yaml", [("{ unit: none, privilege: false }", "{ unit: none, privilege: false, memory_type: false }")],
     False),
    ("form.missing", "virt_rv64/chip.yaml", [("arch: rv64imac\n", "")], True),
    ("form.missing", "virt_rv64/chip.yaml",
     [("protection: { unit: mmu, page: 0x1000, covers_devices: true, memory_type: false }\n", "")], True),
    ("form.missing", "esp32c6/chip.yaml", [("arch: rv32imac\n", "")], True),
    ("form.missing", "virt_arm64/chip.yaml", [("    count: 24\n", "")], True),
    ("form.missing", "virt_arm64/chip.yaml", [("    stride: 0x200\n", "")], True),
    ("form.missing", "virt_arm64/chip.yaml", [("    window: [0x0A000000, 0x200]\n", "")], True),
    ("form.missing", "imx8mp/chip.yaml", [("ocram: { size: 0x90000, at: { a53: 0x00900000, m7: 0x20200000 },",
                                           "ocram: { size: 0x90000,")], False),
    ("form.missing", "imx8mp/chip.yaml", [("at: { a53: 0x00900000, m7: 0x20200000 }", "at: {}")], False),
    ("form.missing", "mk64f/chip.yaml", [("    per_thread: false\n", "")], True),
    ("form.missing", "imx8mp/chip.yaml", [("partition_gate: { kind: rdc, device: rdc }", "partition_gate: { device: rdc }")], False),
    ("form.exclusive", "imx8mp/chip.yaml", [("chip: imx8mp\n", "chip: imx8mp\narch: armv8a\n")], True),
    ("form.type", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[usart, 0x20]")], False),
    ("form.type", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "['0x40004400', 0x20]")], False),
    ("form.type", "stm32f411/chip.yaml", [("chip: stm32f411", "chip: { name: stm32f411 }")], False),
    ("form.type", "stm32f411/f411disco.yaml", [("  device: /raw/usart2\n", "  device:\n")], False),
    ("form.integer", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[0x40004400, 0o40]")], False),
    ("form.integer", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[0x40004400, 032]")], False),
    ("form.integer", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[0x4000_4400, 0x20]")], False),
    ("form.integer", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 3.8e1, trigger: level } }")], False),
    ("form.integer", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: -38, trigger: level } }")], False),
    ("form.integer", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 0b100110, trigger: level } }")], False),
    ("form.path", "stm32f411/f411disco.yaml", [("  device: /raw/usart2\n", "  device: dev/usart2\n")], False),
    ("form.name", "stm32f411/chip.yaml", [("arch: armv7m", "arch: ARMv7-M")], False),
    ("form.name", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { Global: { number: 35, trigger: level } }")], False),
    ("form.name", "mk64f/chip.yaml", [("PTD3: { alt2: dspi0.sin,", "PTD3: { alt2: dspi0,")], False),
    ("form.name", "stm32f411/chip.yaml", [("\npins:\n", "\npins:\n  PD12: { gpio: gpio.d.12 }\n")], False),
    ("form.name", "stm32f411/chip.yaml", [("\npins:\n", "\npins:\n  PD12: { gpio: gpio }\n")], False),
    ("form.enum", "stm32f411/chip.yaml", [("unit: pmsav7", "unit: pmsav9")], False),
    ("form.enum", "stm32f411/f411disco.yaml", [("active: high", "active: on")], False),
    ("form.boolean", "stm32f411/f411disco.yaml", [("active: high, diagnostic: true", "active: high, diagnostic: yes")], False),
    ("form.missing", "stm32f411/chip.yaml", [("chip: stm32f411\n", "")], True),
    ("form.missing", "stm32f411/chip.yaml", [("version: 1\n", "")], True),
    ("form.missing", "stm32f411/f411disco.yaml", [("  device: /raw/usart2\n", "")], True),
    ("form.missing", "virt_rv32/qemu-riscv.yaml", [("  semihosting: true\n", "  semihosting: false\n")], False),
    ("form.exclusive", "virt_rv32/qemu-riscv.yaml",
     [("  semihosting: true\n", "  semihosting: true\n  device: /raw/clint\n")], False),
    ("form.inapplicable", "virt_rv32/qemu-riscv.yaml",
     [("  semihosting: true\n", "  semihosting: true\n  pins: { tx: PA2 }\n")], False),
    ("form.missing", "stm32f411/f411disco.yaml", [("ld4: { pin: PD12, active: high", "ld4: { active: high")], False),
    ("form.missing", "imx8mp/chip.yaml", [("ocram: { size: 0x90000, at:", "ocram: { at:")], False),
    ("form.missing", "virt_rv64/chip.yaml", [("unit: mmu, page: 0x1000,", "unit: mmu,")], False),
    ("form.missing", "imx8mp/chip.yaml", [("    line_offset: 32\n", "")], True),
    ("form.missing", "cv1800b/chip.yaml", [("number: { main: 56 }", "number: {}")], False),
    ("chip.cluster-unknown", "cv1800b/chip.yaml", [("number: { main: 56 }", "number: { big: 56 }")], False),
    ("chip.line-range", "cv1800b/chip.yaml", [("number: { main: 49, second: 32 }", "number: { main: 49, second: 128 }")], False),
    ("form.inapplicable", "cv1800b/chip.yaml",
     [("bus_master: true, lines: { irq: { number: { main: 29, second: 25 }",
       "bus_master: true, cluster: main, lines: { irq: { number: { main: 29, second: 25 }")], False),
    ("form.inapplicable", "cv1800b/chip.yaml", [("  dma: { window: [0x04330000, 0x10000],",
                                                 "  dma: { window: [0x04330000, 0x10000], when: partition,")], False),
    ("form.enum", "cv1800b/chip.yaml", [("    when: partition\n", "    when: doorbell\n")], False),
    ("form.range", "cv1800b/chip.yaml", [("entries: { value: 8,", "entries: { value: 9,")], False),
    ("form.missing", "virt_rv64/chip.yaml", [("kind: pmp, entries: 8,", "kind: pmp,")], False),
    ("form.missing", "cv1800b/chip.yaml", [("devices: [pinmux, rtc_io], ", "")], False),
    ("chip.device-unknown", "cv1800b/chip.yaml", [("devices: [pinmux, rtc_io], ", "devices: [pinmux, gpio0], ")], False),
    ("chip.device-unknown", "cv1800b/chip.yaml", [("switched_by: { value: [clkgen, rstgen, ephy],",
                                                   "switched_by: { value: [clkgen, rstgen, gpio0],")], False),
    ("form.duplicate-entry", "cv1800b/chip.yaml", [("switched_by: { value: [clkgen, rstgen, ephy],",
                                                    "switched_by: { value: [clkgen, rstgen, rstgen],")], False),
    ("form.inapplicable", "cv1800b/chip.yaml", [("  wdt0: {", "  wdt0: { switched_by: [clkgen],")], False),
    ("form.missing", "virt_rv64/chip.yaml", [(", every_node: [clint, plic, test_finisher] }", " }")], False),
    ("form.inapplicable", "virt_rv64/chip.yaml", [("kind: pmp,", "kind: pmp, device: plic,")], False),
    ("form.inapplicable", "imx8mp/chip.yaml", [("kind: rdc, device: rdc }", "kind: rdc, device: rdc, entries: 8 }")], False),
    ("chip.device-unknown", "virt_rv64/chip.yaml", [("[clint, plic,", "[clint, gic,")], False),
    ("chip.gate-shared", "virt_rv64/chip.yaml", [("[clint, plic,", "[clint, rtc, plic,")], False),
    ("chip.gate-shared", "cv1800b/chip.yaml", [("window: [0x70000000, 0x8000000]", "window: [0x70000000, 0x18000000]")], False),
    ("form.version", "stm32f411/chip.yaml", [("version: 1\n", "version: 2\n")], False),
    ("form.version", "stm32f411/f411disco.yaml", [("version: 1\n", "version: 0\n")], False),
    ("form.exclusive", "q35/chip.yaml", [("com1: { ports:", "com1: { window: [0x1000, 8], ports:")], False),
    ("board.pin-reused", "rp2040/picopi.yaml", [("pin: GPIO25,", "pin: GPIO0,")], False),
    (None, "stm32f411/f411disco.yaml",
     [("    pins: [PA5, PA6, PA7]\n", "    pins: [PA5, PA6, PA7]\n  baro:\n    bus: /raw/spi1\n    chip_select: PC13\n"
                                     "    pins: [PA5, PA6, PA7]\n")], False),
    ("board.pin-reused", "stm32f411/f411disco.yaml",
     [("    pins: [PA5, PA6, PA7]\n", "    pins: [PA5, PA6, PA7]\n  baro:\n    bus: /raw/spi1\n    chip_select: PE3\n"
                                     "    pins: [PA5, PA6, PA7]\n")], False),
    ("board.pin-signal", "stm32f411/f411disco.yaml", [("  pins: { tx: PA2, rx: PA3 }\n", "  pins: { tx: PA3, rx: PA2 }\n")], False),
    ("board.memory-overlap", "rp2040/picopi.yaml", [("    base: 0x10000000\n", "    base: 0x20000000\n")], False),
    ("board.flash-size", "esp32/esp32-wroom.yaml", [("flash: { size: 0x400000,", "flash: { size: 0x401000,")],
     False),
    ("form.inapplicable", "stm32f411/f411disco.yaml", [("version: 1\n", "version: 1\nboot: { psci_el1: smc }\n")], False),
    ("form.enum", "virt_arm64/qemu-arm64.yaml", [("psci_el1: hvc", "psci_el1: svc")], False),
    ("form.missing", "virt_arm64/qemu-arm64.yaml", [("boot: { psci_el1: hvc }", "boot: {}")], False),
    ("form.unknown-field", "virt_arm64/qemu-arm64.yaml", [("boot: { psci_el1: hvc }", "boot: { method: elf, psci_el1: hvc }")], False),
    ("form.enum", "virt_arm64/chip.yaml", [("release: psci", "release: spin")], False),
    ("form.enum", "imx8mp/chip.yaml", [("release: chip", "release: src")], False),
    ("form.missing", "virt_arm64/chip.yaml", [(", release: psci }", " }")], False),
    ("form.missing", "imx8mp/chip.yaml",
     [("    count: [1, 4]\n    smp: true\n    # Where no firmware answers PSCI, the SRC's A53 reset and entry "
       "registers (IMX8MPRM 6.5.5).\n    release: chip\n", "    count: [1, 4]\n    smp: true\n")], False),
    ("form.inapplicable", "q35/chip.yaml", [("smp: true }", "smp: true, release: psci }")], False),
    ("form.inapplicable", "imx8mp/chip.yaml", [("    count: [1, 1]\n", "    count: [1, 1]\n    release: chip\n")], False),
    ("board.link-duplicate", "rp2040/picopi.yaml",
     [("link: { region: FLASH, access: rx }", "link: { region: RAM, access: rx }")], False),
    ("board.symbol-collision", "rp2040/picopi.yaml", [("  xip_flash:\n", "  sram:\n")], False),
    ("form.inapplicable", "sim/chip.yaml",
     [("arena: { size: 0x200000, arena: true }",
       "arena: { size: 0x200000, arena: true, link: { region: RAM, access: rwx } }")], False),
    ("form.missing", "sim/chip.yaml", [("  arena: { size: 0x200000, arena: true }\n",
                                        "  arena: { size: 0x200000, arena: true }\n  scratch: { size: 0x1000 }\n")], False),
    ("form.exclusive", "imx8mp/chip.yaml", [("ocram: { size: 0x90000,", "ocram: { size: 0x90000, base: 0x900000,")], False),
    ("form.exclusive", "imx8mp/chip.yaml", [("ocram: { size: 0x90000,", "ocram: { size: 0x90000, cluster: a53,")], False),
    ("form.exclusive", "imx8mp/chip.yaml",
     [("family: none\n", "family: none\nprotection: { unit: mmu, page: 0x1000, covers_devices: true }\n")], False),
    ("form.exclusive", "stm32f411/chip.yaml",
     [("  spi1: { window", "  spi1: { sysreg: true, window")], False),
    ("chip.name-mismatch", "stm32f411/chip.yaml", [("chip: stm32f411", "chip: stm32f401")], False),
    ("chip.name-collision", "xmc4800/chip.yaml", [("      sr1: { number: 85,", "      ch1: { number: 85,")], False),
    ("chip.overlap", "stm32f411/chip.yaml", [("[0x40013000, 0x20]", "[0x40004410, 0x20]")], False),
    ("chip.overlap", "xmc4800/chip.yaml", [("[0x40030200, 0x200]", "[0x40030100, 0x200]")], False),
    ("chip.overlap", "q35/chip.yaml", [("ports: [0x70, 2]", "ports: [0x3FF, 2]")], False),
    ("chip.overlap", "virt_arm64/chip.yaml", [("    stride: 0x200\n", "    stride: 0x100\n")], True),
    ("chip.overlap", "imx8mp/chip.yaml",
     [("mu1_b: { window: [0x30AB0000, 0x10000]", "mu1_b: { window: [0x30860000, 0x10000]")], False),
    (["chip.overlap", "chip.aperture-memory"], "imx8mp/chip.yaml", [("m7: 0x20200000", "m7: 0x30AB0000")], True),
    (None, "imx8mp/chip.yaml", [("mu1_b: { window: [0x30AB0000, 0x10000]", "mu1_b: { window: [0x30AA0000, 0x10000]")], False),
    (None, "imx8mp/chip.yaml", [("mu1_b: { window: [0x30AB0000, 0x10000]", "mu1_b: { window: [0x00900000, 0x10000]")], False),
    (None, "stm32f411/chip.yaml", [("[0x40013000, 0x20]", "[0x40004420, 0x20]")], False),
    ("chip.cluster-unknown", "imx8mp/chip.yaml", [("cluster: m7, lines", "cluster: m4, lines")], False),
    ("chip.cluster-unknown", "imx8mp/chip.yaml", [("m7: 0x20200000", "m4: 0x20200000")], False),
    ("chip.cluster-unknown", "stm32f411/chip.yaml", [("  spi1: { window", "  spi1: { cluster: m4, window")], False),
    ("chip.kernel-window", "stm32f411/chip.yaml", [("\ndevices:\n", "\ndevices:\n  kwdg: { owner: kernel }\n")], False),
    (["chip.memory-required", "form.missing"], "q35/chip.yaml",
     [("unit: mmu, page: 0x1000, covers_devices: true,", "unit: pmp, granule: 8, covers_devices: true,")], True),
    # The bus apertures a device window lies in.
    ("form.missing", "stm32f411/chip.yaml", [(APERTURES_OF("stm32f411"), "")], True),
    (("form.missing", "chip.aperture-outside"), "mps2/chip.yaml", [(APERTURES_OF("mps2"), "apertures: []\n")], True),
    ("form.inapplicable", "esp32/chip.yaml",
     [("exits_on_fault: false\n", "exits_on_fault: false\napertures:\n  - { window: [0x3FF40000, 0x1000] }\n")], False),
    ("chip.aperture-memory", "stm32f411/chip.yaml",
     [("- { window: [0x50000000, 0x40000]", "- { window: [0x20000000, 0x40000]")], False),
    ("chip.aperture-outside", "stm32f411/chip.yaml",
     [("- { window: [0x40000000, 0x6000]", "- { window: [0x40000000, 0x441F]")], True),
    (None, "stm32f411/chip.yaml", [("- { window: [0x40000000, 0x6000]", "- { window: [0x40000000, 0x4420]")], False),
    ("chip.address-width", "stm32f411/chip.yaml",
     [("- { window: [0x50000000, 0x40000]", "- { window: [0xFFFFFFFFFFFC0000, 0x40000]")], False),
    ("board.memory-overlap", "rp2040/picopi.yaml",
     [("    base: 0x10000000\n    size: 0x200000\n", "    base: 0x40034000\n    size: 0x4000\n")], False),
    ("chip.arena", "stm32f411/chip.yaml", [("arena: true", "arena: false")], True),
    ("chip.map-boundary", "mk64f/chip.yaml", [("arena: true, bank_line: 0x20000000,", "arena: true,")], False),
    ("chip.arena", "mk64f/chip.yaml", [("bank_line: 0x20000000, link: { region: RAM,",
                                         "bank_line: 0x20000000, link: { region: SRAM,")], False),
    ("chip.bank-line", "stm32f411/chip.yaml",
     [("size: 0x20000, arena: true,", "size: 0x20000, arena: true, bank_line: 0x20010000,")], False),
    ("chip.bank-line", "stm32f411/chip.yaml",
     [("size: 0x20000, arena: true,", "size: 0x20000, arena: true, bank_line: 0x20020000,")], False),
    ("chip.bank-line", "stm32f411/chip.yaml",
     [("size: 0x80000, link: { region: FLASH", "size: 0x80000, bank_line: 0x08040000, link: { region: FLASH")],
     False),
    ("chip.bank-line", "rx72m/chip.yaml", [("    arena: true\n", "    arena: true\n    bank_line: 0x40000\n")], False),
    (("chip.bank-line", "chip.map-boundary"), "mk64f/chip.yaml", [K64F_CLUSTERED], True),
    ("chip.bank-line", "imx8mp/chip.yaml", [("m7: 0x20000000 }, arena: true,", "m7: 0x20000000 }, arena: true, bank_line: 0x20010000,")],
     False),
    (None, "imx8mp/chip.yaml", [IMX_DTCM_SPLIT, ("arena: true, ref: \"2.3, p.28\" }",
                                                  "arena: true, bank_line: 0x20000000, ref: \"2.3, p.28\" }")], False),
    (None, "mk64f/chip.yaml", [K64F_CLUSTERED, ("sram: { base: 0x1FFF0000, size: 0x40000, arena: true, bank_line: 0x20000000,",
                                                "sram: { base: 0x20000000, size: 0x30000, arena: true,")], True),
    ("chip.bank-line", "sim/chip.yaml",
     [("arena: { size: 0x200000, arena: true }", "arena: { size: 0x200000, arena: true, bank_line: 0x100000 }")],
     False),
    ("chip.arena", "stm32f411/chip.yaml",
     [("\nmemory:\n", "\nmemory:\n  ccm: { base: 0x10000000, size: 0x10000, arena: true }\n")], True),
    ("chip.arena", "q35/chip.yaml",
     [("\ndevices:\n", "\nmemory:\n  dram: { base: 0x80000000, size: 0x1000, arena: true }\n\ndevices:\n")], False),
    ("chip.page-unit", "stm32f411/chip.yaml",
     [("memory_type: true }", "memory_type: true, page: 0x1000 }")], False),
    ("chip.core-count", "q35/chip.yaml", [("count: [1, 12]", "count: [12, 1]")], False),
    ("chip.core-count", "q35/chip.yaml", [("count: [1, 12]", "count: [0, 12]")], False),
    ("chip.zero-size", "virt_arm64/chip.yaml", [("    stride: 0x200\n", "    stride: 0\n")], False),
    ("chip.zero-size", "stm32f411/chip.yaml", [("size: 0x20000, arena", "size: 0, arena")], False),
    ("chip.zero-size", "mk64f/chip.yaml", [("    size: 0x1000\n", "    size: 0\n")], False),
    ("form.type", "mk64f/chip.yaml", [("[[0x40000000, 0x80000], [", "[[0x40000000], [")], False),
    ("form.type", "mk64f/chip.yaml", [("ranges: [[0x40000000, 0x80000], [0x40080000, 0x7F000]]", "ranges: 0x40000000")], False),
    ("chip.zero-size", "mk64f/chip.yaml", [("[0x40080000, 0x7F000]]", "[0x40080000, 0]]")], False),
    ("form.range", "mk64f/chip.yaml", [("[0x40080000, 0x7F000]]", "[0x40080000, 0x100000000]]")], False),
    ("form.range", "mk64f/chip.yaml", [("[0x40080000, 0x7F000]]", "[0xFFFFFFFFFFFFF000, 0x7F000]]")], False),
    ("form.missing", "mk64f/chip.yaml", [("ranges: [[0x40000000, 0x80000], [0x40080000, 0x7F000]]", "ranges: []")], False),
    ("chip.gate-straddle", "mk64f/chip.yaml", [("[[0x40000000, 0x80000], [", "[[0x40000000, 0x6A010], [")], True),
    (None, "mk64f/chip.yaml", [("[[0x40000000, 0x80000], [", "[[0x40000000, 0x6A020], [")], False),
    ("form.range", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: %s, trigger: level } }" % BIG)], False),
    ("chip.device-unknown", "stm32f411/chip.yaml", [("\npins:\n", "\npins:\n  PE3: { gpio: gpio.%s.3 }\n" % BIG)], False),
    ("board.device-unknown", "virt_arm64/qemu-arm64.yaml", [("  device: /raw/uart0", "  device: /raw/virtio/%s" % BIG)], False),
    ("chip.zero-size", "virt_rv64/chip.yaml", [("page: 0x1000,", "page: 0,")], False),
    ("chip.page-size", "virt_rv64/chip.yaml", [("page: 0x1000,", "page: 0x1800,")], False),
    ("chip.register-outside", "xmc4800/chip.yaml", [("ccr: 0x040 }\n  usic1:", "ccr: 0x200 }\n  usic1:")], False),
    ("chip.register-outside", "q35/chip.yaml",
     [("    ports: [0x70, 2]\n", "    ports: [0x70, 2]\n    privileged_registers: { index: 0x0 }\n")], False),
    ("chip.register-outside", "imx8mp/chip.yaml",
     [("sysreg: true }", "sysreg: true, privileged_registers: { ctl: 0x0 } }")], False),
    ("chip.zero-size", "stm32f411/chip.yaml", [("[0x40004400, 0x20]", "[0x40004400, 0]")], False),
    ("chip.zero-size", "virt_arm64/chip.yaml", [("    count: 24\n", "    count: 0\n")], False),
    ("chip.device-unknown", "mk64f/chip.yaml", [("dspi0.sin", "dspi1.sin")], False),
    ("chip.device-unknown", "imx8mp/chip.yaml", [("device: rdc }", "device: rdc2 }")], False),
    ("chip.device-unknown", "mk64f/chip.yaml", [("  PTC4: { alt3: uart1.tx }\n", "  PTC4: { gpio: gpioc.4 }\n")], False),
    ("chip.device-unknown", "xmc4800/chip.yaml", [("\npins:\n", "\npins:\n  P5.8: { gpio: gpio.5.8 }\n")], False),
    ("chip.device-unknown", "stm32f411/chip.yaml", [("\npins:\n", "\npins:\n  PE3: { gpio: gpio.5.3 }\n")], False),
    ("chip.device-unknown", "stm32f411/chip.yaml", [("\npins:\n", "\npins:\n  PE3: { gpio: gpio.3 }\n")], False),
    ("chip.device-unknown", "esp32c6/chip.yaml", [("\npins:\n", "\npins:\n  GPIO8: { gpio: gpio.0.8 }\n")], False),
    ("form.duplicate-entry", "stm32f411/chip.yaml", [("\npins:\n", "\npins:\n  PE3: { gpio: gpioh.3 }\n")], True),
    ("form.missing", "stm32f411/chip.yaml", [("\npins:\n", "\npins:\n  PE3: { gpio: usart2.3 }\n")], False),
    ("form.range", "stm32f411/chip.yaml", [("\npins:\n", "\npins:\n  PE3: { gpio: gpio.4.16 }\n")], False),
    # The names a port device gives its pins.
    ("form.missing", "esp32c6/chip.yaml", [("0x40], pins: 31, pin_names", "0x40], pin_names")], False),
    ("form.range", "stm32f411/chip.yaml", [("ports: [A, B, C, D, E] }", "ports: [A, B, C, D] }")], False),
    ("form.range", "stm32f411/chip.yaml", [("ports: [A, B, C, D, E] }", "ports: [A, B, C, D, E], bits: [0xFFFF] }")],
     False),
    ("form.range", "imxrt1062/chip.yaml", [("format: \"GPIO_AD_{port}_{bit:02}\", ports: [B0, B1]",
                                            "format: \"GPIO_AD_{port}_{bit:02}\", ports: [B0, B1, B2]")], False),
    ("form.range", "imxrt1062/chip.yaml", [("    window: [0x401C0000, 0x4000]\n    pins: 32\n",
                                            "    window: [0x401C0000, 0x4000]\n    pins: 27\n")], False),
    ("form.range", "imxrt1062/chip.yaml", [("format: \"GPIO_AD_{port}_{bit:02}\", ports: [B0, B1]",
                                            "format: \"GPIO_AD_{port}_{bit:02}\", ports: []")], False),
    ("form.inapplicable", "stm32f411/chip.yaml", [("ports: [A, B, C, D, E] }", "ports: [A, B, C, D, E], first: 1 }")],
     False),
    ("form.text", "stm32f411/chip.yaml", [("format: \"PH{bit}\"", "format: \"PH{pin}\"")], False),
    ("form.text", "stm32f411/chip.yaml", [("format: \"PH{bit}\"", "format: \"PH-{bit}\"")], False),
    ("form.duplicate-entry", "stm32f411/chip.yaml", [("format: \"PH{bit}\"", "format: \"PE{bit}\"")], False),
    ("chip.device-unknown", "esp32c6/chip.yaml", [("uart1.tx: 9", "uart2.tx: 9")], False),
    ("chip.device-unknown", "stm32f411/chip.yaml", [("    drives: gpioh\n", "    drives: gpio\n")], False),
    ("chip.device-unknown", "stm32f411/chip.yaml", [("    drives: gpioh\n", "    drives: usart1\n")], False),
    ("chip.pad-word", "mk64f/chip.yaml", [("input: { word: 0x100 }", "input: { word: 0x1000 }")], False),
    ("form.missing", "mk64f/chip.yaml", [("gpio: { input: { word: 0x100 },", "gpio: {")], False),
    ("form.enum", "xmc4800/chip.yaml", [("without: [pull]", "without: [pulls]")], False),
    ("form.enum", "virt_arm64/chip.yaml", [("triggers: [rise,", "triggers: [rises,")], False),
    ("chip.cluster-unknown", "esp32c6/chip.yaml", [("channel: pin, cluster: hp,", "channel: pin, cluster: mp,")], False),
    ("chip.cluster-unknown", "virt_arm64/chip.yaml", [("channel: pin,", "channel: pin, cluster: hp,")], False),
    ("form.missing", "virt_arm64/chip.yaml", [("low], channel: pin,", "low],")], False),
    ("form.enum", "virt_arm64/chip.yaml", [("channel: pin,", "channel: pins,")], False),
    (None, "virt_arm64/chip.yaml", [("channel: pin,", "channel: { GPIO1: 0, GPIO2: [0, 3] },")], False),
    ("chip.pad-word", "virt_arm64/chip.yaml", [("channel: pin,", "channel: { GPIO8: 0 },")], False),
    ("form.type", "virt_arm64/chip.yaml", [("channel: pin,", "channel: { GPIO1: [0, 1, 2] },")], False),
    ("form.missing", "xmc4800/chip.yaml", [("low: 0x200, high: 0x400, ", "low: 0x200, ")], False),
    ("chip.pad-word", "xmc4800/chip.yaml", [("low: 0x200, high: 0x400,", "low: 0x200, high: 0x1000,")], False),
    ("chip.pad-word", "esp32/chip.yaml", [("  input_only: [GPIO34,", "  input_only: [GPIO24,")], False),
    ("board.name-mismatch", "stm32f411/f411disco.yaml", [("board: f411disco", "board: blackpill")], False),
    ("board.chip-unknown", "stm32f411/f411disco.yaml", [("chip: stm32f411", "chip: stm32f412")], False),
    ("board.device-unknown", "stm32f411/f411disco.yaml", [("  device: /raw/usart2\n", "  device: /raw/usart3\n")], False),
    ("board.device-unknown", "xmc4800/xmc4800-relax.yaml", [("  device: /raw/usic0/ch0\n", "  device: /raw/usic0\n")], False),
    ("board.device-unknown", "xmc4800/xmc4800-relax.yaml", [("  device: /raw/usic0/ch0\n", "  device: /raw/usic0/sr0\n")], False),
    ("board.device-unknown", "virt_arm64/qemu-arm64.yaml", [("  device: /raw/uart0", "  device: /raw/virtio/24")], False),
    ("board.device-unknown", "stm32f411/f411disco.yaml", [("bus: /raw/spi1", "bus: /raw/spi2")], False),
    ("board.device-unknown", "virt_arm64/qemu-arm64.yaml", [("  device: /raw/uart0", "  device: /raw/virtio/\u00b2")], False),
    (None, "virt_arm64/qemu-arm64.yaml", [("  device: /raw/uart0", "  device: /raw/virtio/23")], False),
    ("board.pin-unknown", "stm32f411/f411disco.yaml", [("  pins: { tx: PA2, rx: PA3 }\n", "  pins: { tx: PA2, rx: PA16 }\n")], False),
    ("board.pin-unknown", "stm32f411/f411disco.yaml", [("pin: PD12", "pin: PD16")], False),
    ("board.pin-unknown", "stm32f411/f411disco.yaml", [("chip_select: PE3", "chip_select: PE16")], False),
    ("board.pin-unknown", "mk64f/frdmk64f.yaml", [("chip_selects: [PTC4]", "chip_selects: [PTC32]")], False),
    ("form.inapplicable", "xmc4800/chip.yaml", [("  wdt: { window: [0x50008000, 0x4000],", "  wdt: { window: [0x50008000, 0x4000], select_lines: [selo0],")], False),
    ("form.duplicate-entry", "xmc4800/chip.yaml", [("  usic0:\n    module_gate: true\n    classes: { uart: { tx: dout0, rx: dx0 }, spi: [] }\n    select_lines: [selo0, selo1,",
                                                    "  usic0:\n    module_gate: true\n    classes: { uart: { tx: dout0, rx: dx0 }, spi: [] }\n    select_lines: [selo0, selo0,")], False),
    # A controller's own line, by a name its chip file lists, once.
    (None, "xmc4800/xmc4800-relax.yaml", [("chip_selects: [selo0]", "chip_selects: [selo7, selo0]")], False),
    ("form.duplicate-entry", "xmc4800/xmc4800-relax.yaml", [("chip_selects: [selo0]", "chip_selects: [selo0, selo0]")], False),
    ("form.name", "xmc4800/xmc4800-relax.yaml", [("chip_selects: [selo0]", "chip_selects: [selo8]")], False),
    ("board.pin-unknown", "esp32c6/esp32c6-wroom.yaml", [("GPIO15: strapping", "GPIO31: strapping")], False),
    ("board.pin-unknown", "virt_arm64/qemu-arm64.yaml",
     [("  device: /raw/uart0\n", "  device: /raw/uart0\n  pins: { tx: TX0 }\n")], False),
    ("board.pin-reused", "xmc4800/xmc4800-relax.yaml", [("pin: P5.8,", "pin: P1.4,")], False),
    ("board.pin-function", "stm32f411/f411disco.yaml", [("  pins: { tx: PA2, rx: PA3 }\n", "  pins: { tx: PC13, rx: PA3 }\n")], False),
    ("board.led-diagnostic", "xmc4800/xmc4800-relax.yaml",
     [("led2: { pin: P5.8, active: high }", "led2: { pin: P5.8, active: high, diagnostic: true }")], False),
    ("form.inapplicable", "esp32/chip.yaml", [("\npins:\n", "\npins:\n  GPIO2: { gpio: { function: gpio.2 } }\n")], False),
    ("form.missing", "rp2040/chip.yaml", [("GPIO0: { f1: spi0.rx, f2: uart0.tx }", "GPIO0: { f1: spi0.rx, f2: { input_select: 1 } }")], False),
    (None, "rp2040/chip.yaml", [("GPIO0: { f1: spi0.rx, f2: uart0.tx }", "GPIO0: { f1: spi0.rx, f2: { function: uart0.tx, input_select: 1, ref: \"p.1\" } }")],
     False),
    # An input select wider than the DAISY field its chip file declares.
    ("form.range", "imx8mp/chip.yaml", [("uart4.rx, input_bits: 4,", "uart4.rx, input_bits: 3,")], False),
    ("form.range", "imx8mp/chip.yaml", [("uart4.rx, input_bits: 4,", "uart4.rx, input_bits: 0,")], False),
    ("form.inapplicable", "imx8mp/chip.yaml", [("uart4.tx, gpio:", "{ function: uart4.tx, input_bits: 4 }, gpio:")], False),
    ("board.pin-function", "mk64f/frdmk64f.yaml", [("[PTD1, PTD2, PTD3]", "[PTD1, PTD2, PTB16]")],
     False),
    ("board.pin-function", "xmc4800/xmc4800-relax.yaml", [("  device: /raw/usic0/ch0\n", "  device: /raw/usic0/ch1\n")], True),
    ("board.pin-function", "stm32f411/f411disco.yaml", [("pins: [PA5, PA6, PA7]", "pins: [PA5, PA6, PC13]")], False),
    ("board.reserved-pin-used", "esp32c6/esp32c6-wroom.yaml", [("led2: { pin: GPIO8,", "led2: { pin: GPIO24,")], False),
    ("board.reserved-pin-used", "esp32c6/esp32c6-wroom.yaml", [("led2: { pin: GPIO8,", "led2: { pin: GPIO9,")], False),
    (None, "imx8mp/imx8mp-evk.yaml", [("phy: { address: 1, mode: rgmii } }", "phy: { address: 31, mode: mii } }")], False),
    ("form.range", "imx8mp/imx8mp-evk.yaml", [("address: 1, mode", "address: 32, mode")], False),
    ("form.enum", "imx8mp/imx8mp-evk.yaml", [("mode: rgmii", "mode: sgmii")], False),
    ("form.missing", "imx8mp/imx8mp-evk.yaml", [(", phy: { address: 1, mode: rgmii } }", " }")], False),
    ("form.missing", "imx8mp/imx8mp-evk.yaml", [("address: 1, ", "")], True),
    (None, "imxrt1062/teensy41.yaml", [(", part: dp83825, reset: GPIO_B0_14", "")], False),
    ("form.enum", "imxrt1062/teensy41.yaml", [("part: dp83825", "part: dp83848")], False),
    ("form.unknown-field", "imxrt1062/teensy41.yaml", [("reset: GPIO_B0_14", "rst: GPIO_B0_14")], False),
    ("board.pin-unknown", "imxrt1062/teensy41.yaml", [("reset: GPIO_B0_14", "reset: GPIO_B0_44")], False),
    ("form.inapplicable", "imx8mp/imx8mp-evk.yaml", [("mode: rgmii", "mode: rgmii, reset: UART2_TXD")], False),
    # The reset of the PHY is the kernel's: nothing else of the board may name it.
    ("board.reserved-pin-used", "imxrt1062/teensy41.yaml", [("reset: GPIO_B0_14", "reset: GPIO_B0_15")], False),
    ("board.reserved-pin-used", "imxrt1062/teensy41.yaml", [("reset: GPIO_B0_14", "reset: GPIO_B0_03")], True),
    ("board.device-class", "imx8mp/imx8mp-evk.yaml", [("/dev/eth0: { device: /raw/enet1", "/dev/eth0: { device: /raw/sdma1")], False),
    ("form.inapplicable", "stm32f411/f411disco.yaml",
     [("  /dev/spi0:\n", "  /dev/spi0:\n    phy: { address: 1, mode: mii }\n")], False),
    ("form.inapplicable", "esp32c6/esp32c6-wroom.yaml", [("kind: addressable,", "kind: addressable, active: high,")],
     False),
    ("form.missing", "esp32/esp32-wroom.yaml", [("pin: GPIO2, active: high,", "pin: GPIO2,")], False),
    (None, "esp32c6/esp32c6-wroom.yaml", [("kind: addressable,", "kind: level, active: high,")], False),
    ("form.enum", "esp32c6/chip.yaml", [("led: [level, addressable]", "led: [level, rgb]")], False),
    ("form.type", "esp32c6/chip.yaml", [("led: [level, addressable]", "led: addressable")], False),
    ("board.led-kind", "esp32/esp32-wroom.yaml", [("pin: GPIO2, active: high,", "pin: GPIO2, kind: addressable,")],
     False),
    ("board.led-kind", "rp2350/pizero2350.yaml",
     [("chip: rp2350\n", "chip: rp2350\nleds:\n  led: { pin: GPIO25, active: high, diagnostic: true }\n")], False),
    ("chip.cluster-unknown", "esp32c6/chip.yaml", [("led_cluster: hp", "led_cluster: hq")], False),
    ("name.reserved", "mk64f/frdmk64f.yaml", [("  blue: { pin: PTB21", "  none: { pin: PTB21")], False),
    ("form.enum", "esp32c6/esp32c6-wroom.yaml", [("kind: addressable,", "kind: rgb,")], False),
    (None, "esp32/esp32-wroom.yaml", [("pin: GPIO2, active: high,", "pin: GPIO2, kind: level, active: high,")], False),
    ("chip.block-outside", "stm32f411/chip.yaml",
     [("  rcc: { window: [0x40023800, 0x400],", "  rcc: { window: [0x40023800, 0x400], blocks: { cr: 0x400 },")], False),
    (None, "stm32f411/chip.yaml",
     [("  rcc: { window: [0x40023800, 0x400],", "  rcc: { window: [0x40023800, 0x400], blocks: { cr: 0x3FC },")], False),
    ("chip.block-outside", "xmc4800/chip.yaml",
     [('    ref: "Table 18-21, p.18-157"\n    channels:\n      ch0: { window: [0x40030000,',
       '    ref: "Table 18-21, p.18-157"\n    blocks: { status: 0x0 }\n    channels:\n      ch0: { window: [0x40030000,')],
     False),
    (None, "stm32f411/chip.yaml",
     [("  rcc: { window: [0x40023800, 0x400],",
       "  rcc: { window: [0x40023800, 0x400], symbol: RCC_REGS, blocks: { cr: { offset: 0x4, ref: p.2, "
       "symbol: RCC_CR } },")], False),
    ("form.unknown-field", "stm32f411/chip.yaml",
     [("  rcc: { window: [0x40023800, 0x400],", "  rcc: { window: [0x40023800, 0x400], blocks: { cr: { offset: 0x4, "
       "size: 4 } },")], False),
    ("form.missing", "stm32f411/chip.yaml",
     [("  rcc: { window: [0x40023800, 0x400],", "  rcc: { window: [0x40023800, 0x400], blocks: { cr: { ref: p.2 } },")],
     False),
    ("chip.line-range", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 86, trigger: level } }")], False),
    (None, "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 85, trigger: level } }")], False),
    ("chip.line-range", "virt_arm64/chip.yaml", [("    lines: { irq: { number: 48, trigger: edge } }\n", "    lines: { irq: { number: 288, trigger: edge } }\n")], False),
    ("chip.line-range", "virt_arm64/chip.yaml", [("    lines: { irq: { number: 48, trigger: edge } }\n", "    lines: { irq: { number: 265, trigger: edge } }\n")], False),
    (None, "virt_arm64/chip.yaml", [("    lines: { irq: { number: 48, trigger: edge } }\n", "    lines: { irq: { number: 256, trigger: edge } }\n")], False),
    ("chip.line-range", "esp32c6/chip.yaml", [("soft_only_from: 26", "soft_only_from: 32")], False),
    (None, "esp32c6/chip.yaml", [("soft_only_from: 26", "soft_only_from: 31")], False),
    ("chip.line-range", "virt_arm64/chip.yaml", [("free_from: 200", "free_from: 288")], False),
    (None, "virt_arm64/chip.yaml", [("free_from: 200", "free_from: 287")], False),
    (None, "stm32f411/chip.yaml",
     [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 35, trigger: level, ref: p.3, symbol: SPI1_IRQ } }")], False),
    ("form.missing", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { trigger: level, ref: p.3 } }")], False),
    # Every line a task may take states how its device raises it.
    ("form.missing", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: 35 }")], False),
    ("form.missing", "stm32f411/chip.yaml", [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 35 } }")], False),
    ("form.enum", "stm32f411/chip.yaml", [("{ number: 35, trigger: level }", "{ number: 35, trigger: pulse }")], False),
    ("form.missing", "stm32f411/chip.yaml", [('manual: "RM0383 STM32F411xC/E Reference Manual, Rev 4 (May 2025)"\n', "")],
     True),
    ("form.missing", "stm32f411/chip.yaml", [('interrupts: { count: { value: 86, ref: "Table 37 Vector table, p.205" }, free_from: 11 }\n', "")],
     True),
    ("form.missing", "stm32f411/chip.yaml", [('interrupts: { count: { value: 86, ref: "Table 37 Vector table, p.205" }, free_from: 11 }',
                                          "interrupts: { }")], False),
    ("form.missing", "stm32f411/chip.yaml", [("count: { value: 86,", "count: {")], False),
    ("chip.link-duplicate", "xmc4800/chip.yaml",
     [("\n# The word kos_pinmux_set takes is a PCx", "  psram: { base: 0x1FFE8000, size: 0x18000, link: { region: RAM, access: rwx } }\n\n# The word kos_pinmux_set takes is a PCx")],
     False),
    (None, "xmc4800/chip.yaml",
     [("\n# The word kos_pinmux_set takes is a PCx", "  psram: { base: 0x1FFE8000, size: 0x18000, link: { region: RAM2, access: rw } }\n\n# The word kos_pinmux_set takes is a PCx")],
     False),
    ("form.name", "xmc4800/chip.yaml", [("link: { region: RAM, access: rwx }", "link: { region: RAM, access: wr }")], False),
    ("form.name", "xmc4800/chip.yaml", [("link: { region: RAM, access: rwx }", "link: { region: ram, access: rw }")], False),
    ("chip.symbol-collision", "stm32f411/chip.yaml",
     [("  spi1: { window: [0x40013000, 0x20],", "  spi1: { window: [0x40013000, 0x20], symbol: USART2_BASE,")], False),
    ("chip.symbol-collision", "stm32f411/chip.yaml",
     [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 35, trigger: level, symbol: USART2_IRQ } }")], False),
    ("chip.symbol-collision", "stm32f411/chip.yaml",
     [("  sram: { base: 0x20000000,", "  sram: { symbol: TIM2_BASE, base: 0x20000000,")], False),
    ("chip.symbol-collision", "stm32f411/chip.yaml",
     [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 35, trigger: level, symbol: SPI_BASE } }"),
      ("  tim2:\n", "  line_spi: { window: [0x40013400, 0x20] }\n  tim2:\n")],
     False),
    (None, "stm32f411/chip.yaml",
     [("lines: { global: { number: 35, trigger: level } }", "lines: { global: { number: 35, trigger: level, symbol: SPI_LINE } }"),
      ("  tim2:\n", "  line_spi: { window: [0x40013400, 0x20] }\n  tim2:\n")],
     False),
    ("chip.symbol-collision", "stm32f411/chip.yaml",
     [("  sram: { base: 0x20000000,", "  gpio0: { base: 0x30000000, size: 0x1000 }\n  sram: { base: 0x20000000,")], False),
    (None, "stm32f411/chip.yaml",
     [("  sram: { base: 0x20000000,", "  gpio9: { base: 0x30000000, size: 0x1000 }\n  sram: { base: 0x20000000,")], False),
    (None, "stm32f411/chip.yaml",
     [("c: { led: [level] }\n", "c: { namespace: kickos::stm, line_enum: \"irq_num : int\" }\n")],
     False),
    ("form.name", "stm32f411/chip.yaml", [("c: { led: [level] }\n", "c: { namespace: \"stm::x\" }\n")],
     False),
    ("form.name", "stm32f411/chip.yaml",
     [("c: { led: [level] }\n", "c: { line_enum: \"irq_num: int\" }\n")], False),
    ("form.unknown-field", "stm32f411/chip.yaml", [("c: { led: [level] }\n", "c: { prefix: STM }\n")],
     False),
    ("form.boolean", "stm32f411/chip.yaml", [("data_cache: false\n", "data_cache: yes\n")], False),
    ("form.name", "stm32f411/chip.yaml",
     [("  spi1: { window: [0x40013000, 0x20],", "  spi1: { window: [0x40013000, 0x20], symbol: 1SPI,")], False),
]


# A task no init starts, holding nothing its creator would pass.
ON_REQUEST = ("    maps: { /shm/history: ro }\n",
              "    maps: { /shm/history: ro }\n\n  - name: spare\n    program: spare_main\n    stack: 4096\n"
              "    priority: 3\n    start: on_request\n")

# The same task serving the endpoint its creator passes it.
ON_REQUEST_SERVING = (ON_REQUEST[0], ON_REQUEST[1].replace("    start: on_request\n", "    serves: /svc/spare\n    start: on_request\n"))


def spare_named_by(field):
    """A task after `spare` whose `field` names it."""
    return ("    start: on_request\n", "    start: on_request\n\n  - name: late\n    program: late_main\n    stack: 4096\n"
            "    priority: 2\n    %s\n" % field)


def sensor_args(text):
    """A golden's `sensor` taking `args: <text>`."""
    return ("    program: sensor\n", "    program: sensor\n    args: %s\n" % text)


# The kernel build's bounds on a task's argv.
def argv_bounds(strings, size):
    return ("  KICKOS_MAX_SPAWN_GRANTS: 6\n",
            "  KICKOS_MAX_SPAWN_GRANTS: 6\n  KICKOS_MAX_ARGC: %d\n  KICKOS_ARGV_MAX: %d\n" % (strings, size))

# The arm64 golden's console, held and served by a program.
ARM64_PROGRAM_CONSOLE = [
    ("stdout: kernel", "stdout: /svc/console"),
    ("\ntasks:\n", "\ntasks:\n  - name: console\n    program: uart\n    stack: 4096\n    priority: 12\n"
     "    cores: [1]\n    devices: [/raw/console]\n    watches: [/dev/uart0]\n"
     "    serves: /svc/console\n    restart: { max: 1 }\n")]
# The arm64 golden's `sensor` driving the board's second UART, and watching it.
ARM64_OWN_UART = ("    devices: [/raw/rtc]\n", "    devices: [/raw/rtc, /raw/uart1]\n    watches: [/dev/uart1]\n")
# The arm64 golden's `health` using the sensor it watches, declared past `watches`.
ARM64_HEALTH_USES = ("    watches: [sensor]\n", "    watches: [sensor]\n    uses: [/svc/sensor]\n")

def app_stdout(path):
    """The arm64 golden's `app` printing to `path`."""
    return ("    cores: [2]\n", "    cores: [2]\n    stdout: %s\n" % path)


COMPOSITION_ARMS = [
    ("form.unknown-field", "xmc4800-relax.yaml", [("ends: never\n", "ends: never\nlog: verbose\n")], False),
    ("form.unknown-field", "xmc4800-relax.yaml", [("    priority: 12\n", "    priority: 12\n    weight: 1\n")], False),
    ("form.unknown-field", "qemu-arm64.yaml", [("    size: 64\n", "    size: 64\n    align: 8\n")], False),
    ("form.unknown-field", "qemu-arm64.yaml", [("restart: { max: 3 }", "restart: { max: 3, delay: 1 }")], False),
    ("form.missing", "qemu-arm64.yaml", [("stdout: kernel\n", "")], True),
    ("form.missing", "qemu-arm64.yaml", [("ends: never\n", "")], True),
    ("form.missing", "qemu-x86_64.yaml", [("    priority: 8\n", "")], True),
    ("form.missing", "qemu-x86_64.yaml", [("    program: main\n", "")], True),
    ("form.missing", "qemu-x86_64.yaml", [("    stack: 8192\n", "")], True),
    ("form.missing", "qemu-arm64.yaml", [("    cache: cached # shared by tasks of this image only, on coherent memory\n", "")],
     True),
    ("form.missing", "qemu-arm64.yaml", [("restart: { max: 3 }", "restart: {}")], False),
    ("form.version", "qemu-arm64.yaml", [("version: 1\n", "version: 2\n")], False),
    ("form.inapplicable", "xmc4800-relax.yaml", [("board: xmc4800-relax\n", "board: xmc4800-relax\ncluster: m4\n")], False),
    (None, "qemu-x86_64.yaml", [("program: main", "program: app.elf-1+")], False),
    ("form.name", "qemu-x86_64.yaml", [("program: main", "program: app/main")], False),
    ("form.missing", "qemu-x86_64.yaml", [("    program: main\n    stack: 8192\n", "    program: app\n")], True),
    ("form.name", "qemu-x86_64.yaml", [("  - name: app\n", "  - name: App\n")], False),
    ("form.name", "qemu-arm64.yaml", [("ends: never", "ends: Never")], False),
    ("form.type", "qemu-arm64.yaml", [("uses: [/svc/sensor]", "uses: /svc/sensor")], False),
    ("form.path", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [dev/rtc]")], False),
    ("form.path", "xmc4800-relax.yaml", [("stdout: /svc/console", "stdout: console")], False),
    ("form.duplicate-key", "qemu-arm64.yaml",
     [("maps: { /shm/history: ro }", "maps: { /shm/history: ro, /shm/history: rw }")], False),
    ("form.range", "qemu-x86_64.yaml", [("    priority: 8\n", "    priority: 256\n")], False),
    ("form.range", "qemu-x86_64.yaml", [("    stack: 8192\n", "    stack: 0x100000000\n")], False),
    ("form.range", "qemu-arm64.yaml", [("restart: { max: 3 }", "restart: { max: 256 }")], False),
    ("form.range", "qemu-arm64.yaml", [("restart: { max: 3 }", "restart: { max: 255 }")], False),
    (None, "qemu-arm64.yaml", [("restart: { max: 3 }", "restart: { max: 254 }")], False),
    (None, "qemu-arm64.yaml", [("restart: { max: 3 }", "restart: always")], False),
    ("form.enum", "qemu-arm64.yaml", [("restart: { max: 3 }", "restart: never")], False),
    ("form.type", "qemu-arm64.yaml", [("restart: { max: 3 }", "restart: [always]")], False),
    ("form.range", "qemu-arm64.yaml", [("    size: 64\n", "    size: 0x100000000\n")], False),
    ("form.range", "qemu-arm64.yaml", [("heap: 65536\n", "heap: 0x100000000\n")], False),
    ("form.range", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [32]\n")], False),
    ("form.range", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [0x10000]\n")], False),
    (None, "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [31]\n")], False),
    (None, "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2, 3]\n")], False),
    ("form.type", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: 2\n")], False),
    ("form.unknown-field", "qemu-arm64.yaml", [("    cores: [2]\n", "    core: 2\n")], False),
    ("form.duplicate-entry", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2, 3, 2]\n")], False),
    ("form.range", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: []\n")], False),
    ("form.range", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2, 32]\n")], False),
    (None, "qemu-arm64.yaml", [("heap: 65536\n", "heap: 0xFFFFFFFF\n")], False),
    ("form.missing", "qemu-arm64.yaml", [("heap: 65536\n", "")], True),
    (None, "qemu-arm64.yaml", [("heap: 65536\n", "heap: 0\n")], False),
    ("form.enum", "qemu-arm64.yaml", [("cache: cached", "cache: write_back")], False),
    (None, "qemu-arm64.yaml", [("cache: cached", "cache: uncached")], False),
    ("form.enum", "qemu-arm64.yaml", [("maps: { /shm/history: ro }", "maps: { /shm/history: rx }")], False),
    ("form.enum", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2]\n    authority: [root]\n")], False),
    (None, "qemu-arm64.yaml",
     [("    cores: [2]\n", "    cores: [2]\n    authority: [memory, pstate, irq, system, console, tasks]\n")], False),
    ("form.enum", "qemu-arm64.yaml", [("ends: never\n", "ends: never\naccepts: [no_cache]\n")], False),
    ("form.duplicate-entry", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/rtc]")], False),
    ("form.duplicate-entry", "qemu-arm64.yaml", [("uses: [/svc/sensor]", "uses: [/svc/sensor, /svc/sensor]")], False),
    ("form.duplicate-entry", "qemu-arm64.yaml", [("watches: [sensor]", "watches: [sensor, sensor]")], False),
    ("form.duplicate-entry", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2]\n    authority: [memory, memory]\n")], False),
    (None, "qemu-arm64.yaml",
     [("ends: never\n", "ends: never\naccepts: [no_protection, no_protection]\n")], False),
    ("form.scope", "qemu-arm64.yaml", [("ends: never\n", "ends: never\naccepts: [bus_master]\n")], False),
    ("form.scope", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2]\n    accepts: [no_protection]\n")], False),
    (None, "qemu-arm64.yaml",
     [("ends: never\n", "ends: never\naccepts: [no_protection, no_privilege_split, cached_incoherent]\n")], False),
    (None, "qemu-arm64.yaml",
     [("    cores: [2]\n", "    cores: [2]\n    accepts: [device_not_isolated, coarse_gate, bus_master]\n")], False),
    ("name.board-unknown", "qemu-arm64.yaml", [("board: qemu-arm64", "board: qemu-arm32")], False),
    ("name.board-unknown", "qemu-arm64.yaml", [("board: qemu-arm64", "board: chip")], False),
    ("name.device-unknown", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/virtio/03]")], False),
    ("name.device-unknown", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/virtio/%s]" % BIG)], False),
    ("name.line-unknown", "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { irq: /raw/virtio/%s/irq }" % BIG)], False),
    ("form.range", "qemu-x86_64.yaml", [("    priority: 8\n", "    priority: %s\n" % BIG)], False),
    ("name.device-unknown", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/rtc9]")], False),
    ("name.device-unknown", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/sys/rtc]")], False),
    ("name.device-unknown", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/virtio]")], False),
    ("name.device-unknown", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/virtio/24]")], False),
    ("name.device-unknown", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/rtc/0]")], False),
    ("name.device-unknown", "xmc4800-relax.yaml", [("devices: [/raw/usic0/ch1]", "devices: [/raw/usic0]")], False),
    ("name.device-unknown", "xmc4800-relax.yaml", [("devices: [/raw/usic0/ch1]", "devices: [/raw/usic0/ch2]")], False),
    ("name.device-unknown", "xmc4800-relax.yaml", [("devices: [/raw/usic0/ch1]", "devices: [/raw/usic0/sr1]")], False),
    ("name.device-unknown", "qemu-x86_64.yaml", [("devices: [/raw/cmos_rtc]", "devices: [/raw/cmos_rtc/0]")], False),
    (None, "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/virtio/23, /raw/gpio]\n    accepts: [bus_master, coarse_gate]")],
     False),
    ("name.line-unknown", "xmc4800-relax.yaml", [("    watches: [/dev/spi0]\n    lines: { irq: /raw/usic0/sr1 }", "    lines: { irq: /raw/usic0/sr9 }")], False),
    ("name.line-unknown", "xmc4800-relax.yaml", [("    watches: [/dev/spi0]\n    lines: { irq: /raw/usic0/sr1 }", "    lines: { irq: /raw/usic0/ch1 }")], False),
    ("name.line-unknown", "xmc4800-relax.yaml",
     [("    watches: [/dev/spi0]\n    lines: { irq: /raw/usic0/sr1 }", "    lines: { irq: /raw/usic0/ch1/sr1 }")], False),
    ("name.line-unknown", "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { irq: /raw/virtio/irq }")], False),
    ("name.line-unknown", "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { irq: /raw/virtio/24/irq }")], False),
    ("name.line-unknown", "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { alarm: /raw/rtc/0/alarm }")], False),
    (None, "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { alarm: /raw/rtc/alarm, irq: /raw/virtio/23/irq }")],
     False),
    ("name.namespace", "qemu-x86_64.yaml", [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    serves: /svc//app\n")],
     False),
    ("name.namespace", "qemu-x86_64.yaml", [("uses: [/svc/sensor]", "uses: [/svc/sensor/]")], False),
    ("name.namespace", "qemu-x86_64.yaml", [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    serves: /amp\n")], False),
    (None, "qemu-x86_64.yaml", [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    serves: /shm/app\n")], False),
    (None, "xmc4800-relax.yaml", [("    serves: /dev/spi0\n", "    serves: /yolo/my_spi\n"),
                                  ("uses: [{ path: /dev/spi0,", "uses: [{ path: /yolo/my_spi,")], False),
    ("name.reserved", "xmc4800-relax.yaml", [("    serves: /dev/spi0\n", "    serves: /raw/usic0/ch1\n"),
                                             ("uses: [{ path: /dev/spi0,", "uses: [{ path: /raw/usic0/ch1,")], False),
    (None, "xmc4800-relax.yaml", [("    serves: /dev/spi0\n", "    serves: /svc/My-spi.0\n"),
                                  ("uses: [{ path: /dev/spi0,", "uses: [{ path: /svc/My-spi.0,")], False),
    (None, "xmc4800-relax.yaml", [("    serves: /dev/spi0\n", "    serves: /rawhide/spi\n"),
                                  ("uses: [{ path: /dev/spi0,", "uses: [{ path: /rawhide/spi,")], False),
    ("order.undeclared", "xmc4800-relax.yaml", [("uses: [{ path: /dev/spi0,", "uses: [{ path: /yolo/my_spi,")], False),
    ("name.reserved", "qemu-arm64.yaml", [("maps: { /shm/history: ro }", "maps: { /self/status: ro }")], False),
    ("name.device-unknown", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/dev/rtc]")], False),
    ("name.device-unknown", "xmc4800-relax.yaml", [("devices: [/raw/usic0/ch1]", "devices: [/dev/spi0]")], False),
    ("name.namespace", "qemu-arm64.yaml", [("maps: { /shm/history: ro }", "maps: { /svc/history: ro }")], False),
    ("name.namespace", "xmc4800-relax.yaml", [("stdout: /svc/console", "stdout: /amp/console")], False),
    ("name.reserved", "xmc4800-relax.yaml", [("stdout: /svc/console", "stdout: /raw/usic0/ch0")], False),
    (("name.namespace", "order.undeclared"), "qemu-arm64.yaml",
     [("  - name: /shm/history\n", "  - name: /svc/history\n")], True),
    ("name.reserved", "qemu-x86_64.yaml", [("uses: [/svc/sensor]", "uses: [/svc/sensor, /self/events]")], False),
    ("name.reserved", "qemu-x86_64.yaml", [("stdout: kernel", "stdout: /self")], False),
    ("name.reserved", "qemu-x86_64.yaml", [("  - name: app\n", "  - name: never\n")], False),
    ("name.duplicate", "qemu-x86_64.yaml", [("  - name: app\n", "  - name: sensor\n")], False),
    ("name.duplicate", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2]\n    serves: /svc/sensor\n")], False),
    ("name.duplicate", "qemu-arm64.yaml",
     [("    cache: cached #", "    cache: cached\n  - name: /shm/history\n    size: 32\n    cache: uncached #")], False),
    ("order.undeclared", "qemu-x86_64.yaml", [("uses: [/svc/sensor]", "uses: [/svc/sensors]")], False),
    # A use names any task of the file: one further down, one that uses its user, and the task itself.
    (None, "xmc4800-relax.yaml",
     [("    serves: /dev/spi0\n", "    serves: /dev/spi0\n    uses: [/svc/sensor]\n")],
     False),
    (None, "xmc4800-relax.yaml", [("uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]", "uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }, /svc/sensor]")], False),
    # A task's own standard output is a path a task serves with plain sends.
    (None, "qemu-arm64.yaml", [app_stdout("/svc/sensor")], False),
    (None, "qemu-arm64.yaml", ARM64_PROGRAM_CONSOLE + [app_stdout("/svc/console")], False),
    (None, "qemu-arm64.yaml", [app_stdout("/svc/sensor\n    watches: [/svc/sensor]"),
                               ("    uses: [/svc/sensor]\n", "")], False),
    ("order.undeclared", "qemu-arm64.yaml", [app_stdout("/svc/sensors")], False),
    (None, "qemu-arm64.yaml", [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    stdout: /svc/sensor\n")],
     False),
    (None, "qemu-arm64.yaml", [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    stdout: /svc/app\n"),
                               ("    cores: [2]\n", "    cores: [2]\n    serves: /svc/app\n")], False),
    ("form.path", "qemu-arm64.yaml", [app_stdout("kernel")], False),
    ("name.reserved", "qemu-arm64.yaml", [app_stdout("/raw/uart1")], False),
    ("form.inapplicable", "qemu-arm64.yaml", [app_stdout("/amp/3")], False),
    ("form.inapplicable", "qemu-arm64.yaml", [ON_REQUEST_SERVING, spare_named_by("stdout: /svc/spare")], True),
    ("form.inapplicable", "qemu-arm64.yaml",
     [ON_REQUEST, ("    start: on_request\n", "    start: on_request\n    stdout: /svc/sensor\n")], False),
    ("order.undeclared", "qemu-x86_64.yaml", [("watches: [sensor]", "watches: [sensors]")], False),
    (None, "qemu-x86_64.yaml", [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    watches: [health]\n")],
     False),
    ("form.inapplicable", "qemu-x86_64.yaml", [("watches: [sensor]", "watches: [sensor, health]")], False),
    (None, "qemu-arm64.yaml", [ARM64_HEALTH_USES, ("watches: [sensor]", "watches: [/svc/sensor]")], False),
    (None, "qemu-arm64.yaml", [ARM64_HEALTH_USES, ("watches: [sensor]", "watches: [/svc/sensor, sensor]")], False),
    # What a server tells is for its clients.
    ("form.inapplicable", "qemu-arm64.yaml", [("watches: [sensor]", "watches: [/svc/sensor]")], False),
    ("order.undeclared", "qemu-arm64.yaml", [("watches: [sensor]", "watches: [/svc/sensors]")], False),
    ("order.undeclared", "qemu-arm64.yaml", [("watches: [sensor]", "watches: [/raw/rtc]")], False),
    ("order.undeclared", "qemu-arm64.yaml", [("watches: [sensor]", "watches: [/dev/uart1]")], False),
    ("form.inapplicable", "qemu-arm64.yaml", [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    watches: [/svc/sensor]\n")],
     False),
    (None, "qemu-arm64.yaml",
     [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    uses: [/svc/app]\n    watches: [/svc/app]\n"),
      ("    cores: [2]\n", "    cores: [2]\n    serves: /svc/app\n")], False),
    ("form.inapplicable", "qemu-arm64.yaml", [ON_REQUEST_SERVING, spare_named_by("watches: [/svc/spare]\n    uses: [/svc/spare]")], True),
    # A device it drives itself gives it its lines, named by its /dev or its /raw path, or as its `lines` choose.
    (None, "qemu-arm64.yaml", [ARM64_OWN_UART], False),
    (None, "qemu-arm64.yaml", [ARM64_OWN_UART, ("watches: [/dev/uart1]", "watches: [/raw/uart1, /raw/rtc]")], False),
    ("form.inapplicable", "qemu-arm64.yaml", [ARM64_OWN_UART, ("watches: [/dev/uart1]", "watches: [/dev/uart1, /raw/uart1]")],
     False),
    ("form.inapplicable", "qemu-x86_64.yaml",
     [("    devices: [/raw/cmos_rtc]", "    watches: [/raw/cmos_rtc]\n    devices: [/raw/cmos_rtc]")], False),
    (None, "qemu-arm64.yaml",
     [ARM64_OWN_UART, ("    watches: [/dev/uart1]\n", "    watches: [/dev/uart1]\n    lines: { irq: /raw/uart1/global }\n")], False),
    ("order.undeclared", "qemu-arm64.yaml", [("maps: { /shm/history: ro }", "maps: { /shm/histories: ro }")], False),
    ("order.undeclared", "qemu-arm64.yaml", [("ends: never", "ends: main")], False),
    (None, "qemu-arm64.yaml", [("ends: never", "ends: sensor")], False),
    (None, "qemu-arm64.yaml", [("ends: never", "ends: sensor"), ("restart: { max: 3 }", "restart: always")], False),
    (None, "xmc4800-relax.yaml", [sensor_args('[/dev/uart1, -v, yes, "115200", \'true\', "", "a b", "\\u00e9\\n"]')], False),
    (None, "xmc4800-relax.yaml", [sensor_args("[]")], False),
    ("form.type", "xmc4800-relax.yaml", [sensor_args("/dev/uart1")], False),
    ("form.type", "xmc4800-relax.yaml", [sensor_args("[[/dev/uart1]]")], False),
    ("form.type", "xmc4800-relax.yaml", [sensor_args("[115200]")], False),
    ("form.type", "xmc4800-relax.yaml", [sensor_args("[1.5]")], False),
    ("form.type", "xmc4800-relax.yaml", [sensor_args("[true]")], False),
    ("form.type", "xmc4800-relax.yaml", [sensor_args("[2026-12-29]")], False),
    ("form.type", "xmc4800-relax.yaml", [sensor_args("[~]")], False),
    ("form.text", "xmc4800-relax.yaml", [sensor_args('["a\\0b"]')], False),
    ("form.text", "xmc4800-relax.yaml", [sensor_args('["\\ud800"]')], False),
    ("form.inapplicable", "qemu-arm64.yaml",
     [(ON_REQUEST[0], ON_REQUEST[1].replace("    start: on_request\n", "    start: on_request\n    args: [a]\n"))], True),
    (None, "qemu-arm64.yaml", [ON_REQUEST], False),
    (None, "qemu-arm64.yaml", [ON_REQUEST_SERVING], False),
    ("form.inapplicable", "qemu-arm64.yaml",
     [(ON_REQUEST_SERVING[0], ON_REQUEST_SERVING[1].replace("    start: on_request\n", "    start: on_request\n    uses: [/svc/sensor]\n"))],
     True),
    ("form.inapplicable", "qemu-arm64.yaml", [ON_REQUEST, ("ends: never", "ends: spare")], True),
    # The init never starts `spare`, so a client of it would wait for ever and a watcher hear nothing.
    ("form.inapplicable", "qemu-arm64.yaml", [ON_REQUEST_SERVING, spare_named_by("uses: [/svc/spare]")], False),
    ("form.inapplicable", "qemu-arm64.yaml", [ON_REQUEST, spare_named_by("watches: [spare]")], False),
    ("form.inapplicable", "qemu-arm64.yaml", [("    cores: [2]\n    uses:", "    cores: [2]\n    start: on_request\n    uses:")],
     True),
    ("form.enum", "qemu-arm64.yaml", [("    cores: [2]\n    uses:", "    cores: [2]\n    start: later\n    uses:")], False),
    (None, "qemu-arm64.yaml", [("ends: never", "ends: sensor"), ("    restart: { max: 3 }\n", "")], False),
    (None, "qemu-arm64.yaml", [("ends: never", "ends: health")], False),
    (None, "xmc4800-relax.yaml", [("    priority: 12\n", "    priority: 12\n    restart: { max: 1 }\n")], False),
    (None, "xmc4800-relax.yaml", [("    priority: 12\n", "    priority: 12\n    restart: { max: 0 }\n")], False),
    ("encoding.watches", "qemu-x86_64.yaml", [WATCHED, ("watches: [sensor]", "watches: [%s]" % WATCHES_33)], False),
    (None, "qemu-x86_64.yaml", [WATCHED, ("watches: [sensor]", "watches: [%s]" % WATCHES_32)], False),
    ("order.undeclared", "xmc4800-relax.yaml", [("stdout: /svc/console", "stdout: /svc/uart")], False),
    ("ownership.device", "qemu-x86_64.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    devices: [/raw/cmos_rtc]\n")], False),
    ("ownership.device", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2]\n    devices: [/raw/rtc]\n")], False),
    (None, "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2]\n    devices: [/raw/gpio]\n")], False),
    (None, "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2]\n    pins: [GPIO3]\n    lines: { sync: /pin/GPIO3 }\n")], False),
    ("ownership.pin", "qemu-arm64.yaml",
     [("    cores: [2]\n", "    cores: [2]\n    pins: [GPIO4]\n    lines: { sync: /pin/GPIO3 }\n")], False),
    ("ownership.line", "qemu-arm64.yaml",
     [("    cores: [2]\n", "    cores: [2]\n    pins: [GPIO3]\n    lines: { a: /pin/GPIO3, b: /pin/GPIO3 }\n")], False),
    ("name.line-unknown", "qemu-arm64.yaml",
     [("    cores: [2]\n", "    cores: [2]\n    pins: [GPIO3]\n    lines: { sync: /pin/GPIO9 }\n")], False),
    # A GPIO device's line, taken by a watch or by name, carries the interrupts of every pin of it.
    ("ownership.line", "qemu-arm64.yaml",
     [("    cores: [2]\n", "    cores: [2]\n    devices: [/raw/gpio]\n    watches: [/raw/gpio]\n    lines: { sync: /pin/GPIO0 }\n")],
     False),
    ("ownership.line", "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { port: /raw/gpio/global }"),
      ("    cores: [2]\n", "    cores: [2]\n    pins: [GPIO3]\n    lines: { sync: /pin/GPIO3 }\n")], False),
    (None, "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2]\n    devices: [/raw/gpio]\n    watches: [/raw/gpio]\n")], False),
    (None, "qemu-arm64.yaml",
     [("    cores: [2]\n", "    cores: [2]\n    devices: [/raw/gpio]\n    lines: { sync: /pin/GPIO0 }\n")], False),
    (None, "qemu-x86_64.yaml", [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    devices: [/raw/com2]\n")], False),
    ("ownership.line", "xmc4800-relax.yaml", [("lines: { irq: /raw/usic0/sr1 }", "lines: { irq: /raw/usic0/sr0 }")], False),
    ("ownership.line", "xmc4800-relax.yaml",
     [("lines: { irq: /raw/usic0/sr1 }", "lines: { irq: /raw/usic0/sr1, rx: /raw/usic0/sr1 }")], False),
    (None, "xmc4800-relax.yaml",
     [("lines: { irq: /raw/usic0/sr1 }", "lines: { irq: /raw/usic0/sr1, rx: /raw/usic0/sr2 }")], False),
    ("ownership.line", "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { a: /raw/virtio/3/irq }"),
      ("    cores: [2]\n", "    cores: [2]\n    lines: { b: /raw/virtio/3/irq }\n")], False),
    (None, "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { a: /raw/virtio/3/irq }"),
      ("    cores: [2]\n", "    cores: [2]\n    lines: { b: /raw/virtio/4/irq }\n")], False),
    ("ownership.gate", "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/virtio/0]"), ("    cores: [2]\n", "    cores: [2]\n    devices: [/raw/virtio/1]\n")],
     False),
    (None, "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/virtio/0]"), ("    cores: [2]\n", "    cores: [2]\n    devices: [/raw/virtio/8]\n")],
     False),
    ("ownership.kernel", "xmc4800-relax.yaml", [("devices: [/raw/usic0/ch1]", "devices: [/raw/usic0/ch1, /raw/scu]")], False),
    # A task runs a program, whose `main` is its entry.
    ("form.unknown-field", "qemu-x86_64.yaml", [("    program: main\n", "    program: main\n    entry: kickos_main\n")], False),
    ("ownership.kernel", "qemu-x86_64.yaml", [("devices: [/raw/cmos_rtc]", "devices: [/raw/cmos_rtc, /raw/pit]")], False),
    ("ownership.console", "qemu-x86_64.yaml", [("devices: [/raw/cmos_rtc]", "devices: [/raw/cmos_rtc, /raw/com1]")], False),
    ("ownership.kernel", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/timer]")], False),
    ("ownership.kernel", "qemu-arm64.yaml",
     [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { tick: /raw/timer/el1_phys }")], False),
    ("ownership.console", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/uart0]")], False),
    (None, "xmc4800-relax.yaml", [("devices: [/raw/usic0/ch0]", "devices: [/raw/usic0/ch0] # stdout's own")], False),
    (("ownership.console", "ownership.device", "ownership.pin"), "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    devices: [/raw/usic0/ch0]\n")], False),
    (("ownership.console", "ownership.device", "ownership.pin"), "xmc4800-relax.yaml",
     [("devices: [/raw/usic0/ch1]", "devices: [/raw/usic0/ch1, /raw/usic0/ch0]")], False),
    ("ownership.console", "xmc4800-relax.yaml",
     [("    devices: [/raw/usic0/ch0]\n    watches: [/dev/uart0]\n    lines: { irq: /raw/usic0/sr0 }\n", ""),
      ("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    devices: [/raw/usic0/ch0]\n")], False),
]


# A manifest as tools/manifest/genmanifest.py writes it, beside a copy of platform/.
MANIFEST = """version: 1
abi:
  table: 18
  cap_reserved: 1
  cap_chunk: 8
  cap_width_max: 248
  symbol_prefix: ""
%s
target:
  board: xmc4800-relax
  chip: xmc4800
  arch: armv7m
  cores: 2
  kernel_cores: 1
  amp:
    node: 0
    nodes: 2
    ports: [[0, 2], [1, 3]]
    share: 0x4000
    window_cache: uncached
protection:
  enforced: true
  window_rule: pow2
  smallest_window: 32
  thread_windows: 4
pools:
  KICKOS_MAX_SPAWN_GRANTS: 6
budgets:
  threads: { default: 8, pool: threads }
  ram_bytes: { default: 0, pool: none }
  ram_blocks: { default: 24, pool: ram_owners }
  pages: none
  endpoints: { default: 4, pool: endpoints }
  notifications: { default: 7, pool: notifies }
  irq_bindings: { default: 7, pool: irq_bindings }
  frame_runs: none
  cap_slots: { default: 64, pool: cap_slab }
ceilings:
  threads: 254
  tasks: 254
  domains: 65534
  endpoints: 65534
  notifies: 65534
  irq_bindings: 254
  frame_runs: 65534
  ram_owners: 65534
threads:
  priority: [1, 31]
  min_stack: 960
  user_stack: 4096
  idle_stack: 512
  root_stack: 4096
  stack_align: 16
init:
  status_record_size: 12
  private_record_size: 64
  free_regions: 5
descriptions:
  chip: platform/xmc4800/chip.yaml
  board: platform/xmc4800/xmc4800-relax.yaml
""" % ("  select_bits: %d\n  client_bits: %d\n  rights:\n%s"
       % (SELECT_BITS, CLIENT_BITS, "\n".join("    %s: %d" % (name, bit) for name, bit in RIGHT_BITS.items())))

MANIFEST_DEFAULT = ("descriptions:\n", "default:\n  composition: boards/xmc4800-relax/composition.yaml\ndescriptions:\n")
MANIFEST_AMP = "  amp:\n    node: 0\n    nodes: 2\n    ports: [[0, 2], [1, 3]]\n    share: 0x4000\n    window_cache: uncached\n"

XMC_TARGET = ("  board: xmc4800-relax\n  chip: xmc4800\n  arch: armv7m\n  cores: 2\n  kernel_cores: 1\n"
              "  amp:\n    node: 0\n    nodes: 2\n    ports: [[0, 2], [1, 3]]\n"
              "    share: 0x4000\n    window_cache: uncached\n")
XMC_PROTECTION = ("protection:\n  enforced: true\n  window_rule: pow2\n  smallest_window: 32\n  thread_windows: 4\n")
XMC_POOLS = ("  KICKOS_MAX_SPAWN_GRANTS: 6\nbudgets:\n"
             "  threads: { default: 8, pool: threads }\n  ram_bytes: { default: 0, pool: none }\n"
             "  ram_blocks: { default: 24, pool: ram_owners }\n  pages: none\n"
             "  endpoints: { default: 4, pool: endpoints }\n  notifications: { default: 7, pool: notifies }\n"
             "  irq_bindings: { default: 7, pool: irq_bindings }\n  frame_runs: none\n"
             "  cap_slots: { default: 64, pool: cap_slab }\n")
XMC_THREADS = "  min_stack: 960\n  user_stack: 4096\n  idle_stack: 512\n  root_stack: 4096\n  stack_align: 16\n"
XMC_DESCRIPTIONS = "  chip: platform/xmc4800/chip.yaml\n  board: platform/xmc4800/xmc4800-relax.yaml\n"
# A node of a two-node partition that names no crossing and states a user share.
SHARE_AMP = "  amp:\n    node: 0\n    nodes: 2\n    ports: []\n    share: 0x4000\n    window_cache: cached\n"
XMC_SHARE = [("  kernel_cores: 1\n", "  kernel_cores: 1\n" + SHARE_AMP)]
ARM64_SHARE = [("  kernel_cores: 4\n", "  kernel_cores: 1\n" + SHARE_AMP)]
ARM64_UNPINNED = [("    cores: [1]\n", ""), ("    cores: [2]\n", "")]
# One thread per task, so the init's space is the one a short range count binds.
ARM64_ONE_THREAD = [("  threads: { default: 16, pool: threads }\n", "  threads: { default: 1, pool: threads }\n")]
TRANSLATING = "protection:\n  enforced: true\n  window_rule: none\n  thread_windows: 4\n"


def pools_of(threads, endpoints, translating):
    """The bounds and default budgets a kernel build of the fleet's exports, as their figures."""
    region = ("  ram_bytes: { default: 0, pool: none }\n  ram_blocks: { default: 24, pool: ram_owners }\n"
              "  pages: none\n")
    mapped = "  frame_runs: none\n"
    if translating:
        region = ("  ram_bytes: { default: 0, pool: none }\n  ram_blocks: { default: 24, pool: none }\n"
                  "  pages: { default: 1024, pool: none }\n")
        mapped = "  frame_runs: { default: 7, pool: frame_runs }\n"
    return ("  KICKOS_MAX_SPAWN_GRANTS: 6\n  KICKOS_ASPACE_RANGES: 64\n"
            "budgets:\n  threads: { default: %d, pool: threads }\n%s"
            "  endpoints: { default: %d, pool: endpoints }\n  notifications: { default: 7, pool: notifies }\n"
            "  irq_bindings: { default: 7, pool: irq_bindings }\n%s  cap_slots: { default: %d, pool: cap_slab }\n"
            % (threads, region, endpoints, mapped, 8 * threads))


REGION_POOLS = pools_of(8, 4, False)
ARM64_POOLS = pools_of(16, 3, True)
Q35_POOLS = pools_of(32, 12, True)
C6_POOLS = pools_of(16, 3, False)


def manifest_of(board, chip, arch, protection, cores, pools, stacks):
    """MANIFEST as the kernel build of `board` writes it, with `cores` kernel cores and `stacks`
    (min, user, idle, root)."""
    return mutate(MANIFEST, [
        (XMC_TARGET, "  board: %s\n  chip: %s\n  arch: %s\n  cores: %d\n  kernel_cores: %d\n"
         % (board, chip, arch, cores, cores)),
        (XMC_PROTECTION, protection),
        (XMC_POOLS, pools),
        (XMC_THREADS, "  min_stack: %d\n  user_stack: %d\n  idle_stack: %d\n  root_stack: %d\n  stack_align: 16\n"
         % stacks),
        (XMC_DESCRIPTIONS, "  chip: platform/%s/chip.yaml\n  board: platform/%s/%s.yaml\n" % (chip, chip, board)),
    ])[0]


# Each golden system's control manifest, as its preset writes it.
MANIFESTS = {
    "xmc4800-relax.yaml": manifest_of("xmc4800-relax", "xmc4800", "armv7m", XMC_PROTECTION, 1, REGION_POOLS,
                                        (960, 4096, 512, 4096)),
    "qemu-arm64.yaml": manifest_of("qemu-arm64", "virt_arm64", "armv8a", TRANSLATING, 4, ARM64_POOLS,
                                     (2816, 12288, 4096, 20480)),
    "qemu-x86_64.yaml": manifest_of("qemu-x86_64", "q35", "x86_64", TRANSLATING, 2, Q35_POOLS,
                                      (3328, 65536, 65536, 65536)),
}
XMC_MANIFEST = MANIFESTS["xmc4800-relax.yaml"]
K64F_MANIFEST = manifest_of("frdmk64f", "mk64f", "armv7m", XMC_PROTECTION.replace("pow2", "granule"), 1, REGION_POOLS,
                            (960, 8192, 512, 8192))
C6_MANIFEST = manifest_of("esp32c6-wroom", "esp32c6", "rv32imac", XMC_PROTECTION.replace("32", "8"), 1, C6_POOLS,
                          (1024, 8192, 512, 8192))
IMX_MANIFEST = manifest_of("imx8mp-evk", "imx8mp", "armv8a", TRANSLATING, 1, ARM64_POOLS, (2816, 12288, 4096, 20480))
# The M7 cluster's kernel build of the same board.
IMX_M7_MANIFEST = manifest_of("imx8mp-evk", "imx8mp", "armv7m", XMC_PROTECTION, 1, REGION_POOLS, (960, 8192, 512, 8192))
# Two cores of which the kernel schedules one, so no rule of a shared kernel applies.
IMX_MANIFEST_2 = mutate(IMX_MANIFEST, [("  cores: 1\n  kernel_cores: 1\n", "  cores: 2\n  kernel_cores: 1\n")])[0]
RV64_MANIFEST = manifest_of("qemu-riscv64", "virt_rv64", "rv64imac", TRANSLATING, 1, ARM64_POOLS, (2304, 12288, 4096, 20480))
XMC_ENDPOINTS_2 = XMC_MANIFEST.replace("  endpoints: { default: 4,", "  endpoints: { default: 2,")
XMC_ARENA = "    size: 0x40000\n    arena: true\n"
UNENFORCED = [("  enforced: true\n", "  enforced: false\n")]
NO_PROTECTION = ("ends: never\n", "ends: never\naccepts: [no_protection]\n")
PORTS = ("    maps: { /shm/history: rw }\n", "    maps: { /shm/history: rw }\n    devices: [/raw/port/3, /raw/port/4, /raw/port/6]\n")
SENSOR_ALARM = ("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { alarm: /raw/rtc/alarm }")
XMC_CONSOLE = ("    devices: [/raw/usic0/ch0]\n    watches: [/dev/uart0]\n    lines: { irq: /raw/usic0/sr0 }\n"
               "    serves: /svc/console\n    stack: 4096\n    priority: 12\n")
# Each USIC0 task's `accepts: [coarse_gate]`, dropped.
XMC_CONSOLE_ACCEPTS = (XMC_CONSOLE + "    accepts: [coarse_gate]\n", XMC_CONSOLE)
# Two I2C buses, the sensor's with two clients and the app's with one.
XMC_TWO_I2C = [("    uses: [/svc/sensor]\n", "    serves: /svc/second\n"
                "    uses: [{ path: /svc/sensor, addresses: [0x68, 0x268], rights: [read] }]\n"),
               ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n"
                "    uses: [{ path: /svc/second, addresses: [0x2A, 0x68], rights: [write] },\n"
                "           { path: /svc/sensor, addresses: [0x1E, 0x68], rights: [read, write] }]\n")]
XMC_SPI_ACCEPTS = ("    restart: { max: 3 }\n    accepts: [coarse_gate]\n", "    restart: { max: 3 }\n")



# The console left on the kernel: USIC0's channel 0 is then the kernel's.
XMC_KERNEL_CONSOLE = [("stdout: /svc/console", "stdout: kernel"),
                      ("  - name: console\n    program: uart\n    args: [/dev/uart0, /svc/console]\n" + XMC_CONSOLE
                       + "    accepts: [coarse_gate]\n\n", "")]
# The app holding both channels of USIC1, a module nothing else touches.
XMC_APP_USIC1 = ("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    devices: [/raw/usic1/ch0, /raw/usic1/ch1]\n")
XMC_SPI = ("    devices: [/raw/usic0/ch1]\n    watches: [/dev/spi0]\n    lines: { irq: /raw/usic0/sr1 }\n    serves: /dev/spi0\n"
           "    stack: 4096\n    priority: 11\n    restart: { max: 3 }\n")
SENSOR_LINES = ("    maps: { /shm/history: rw }\n", "    maps: { /shm/history: rw }\n    lines: { a: /raw/usic0/sr2, b: /raw/usic0/sr3 }\n")


# A service above the console that the console uses.
CONSOLE_USES_LOG = [
    ("\ntasks:\n", "\ntasks:\n  - name: log\n    program: log\n    stack: 2048\n    priority: 5\n    serves: /svc/log\n"),
    ("    serves: /svc/console\n", "    serves: /svc/console\n    uses: [/svc/log]\n")]


# A golden system against its control manifest, each with edits: (rules, system, edits, manifest
# edits, anywhere).
ADMISSION_ARMS = [
    # A kernel build of no partition has no node to watch.
    ("order.undeclared", "qemu-arm64.yaml", [("watches: [sensor]", "watches: [sensor, /amp/node1]")], [], False),
    # A task started on request takes the console `stdout` names, whatever is declared before it.
    (None, "qemu-arm64.yaml", [ON_REQUEST_SERVING, ("stdout: kernel", "stdout: /svc/spare")], [], False),
    # A program serves the standard output: on the board's console device, or on none, which leaves the
    # device unused.
    (None, "qemu-arm64.yaml", ARM64_PROGRAM_CONSOLE, [], False),
    (None, "qemu-arm64.yaml", [("stdout: kernel", "stdout: /svc/sensor")], [], False),
    ("ownership.console", "qemu-arm64.yaml", ARM64_PROGRAM_CONSOLE[1:], [], False),
    ("ownership.console", "qemu-arm64.yaml",
     [("stdout: kernel", "stdout: /svc/sensor")] + ARM64_PROGRAM_CONSOLE[1:], [], False),
    (None, "qemu-arm64.yaml",
     [ARM64_PROGRAM_CONSOLE[0], ("    watches: [sensor]\n", "    serves: /svc/console\n    watches: [sensor]\n")], [], False),
    # `/raw/console` names the board's console device, here USIC0's channel 0.
    (None, "xmc4800-relax.yaml", [("devices: [/raw/usic0/ch0]", "devices: [/raw/console]")], [], False),
    ("scheduling.line-core", "qemu-arm64.yaml",
     [("    watches: [sensor]\n", "    devices: [/raw/uart1]\n    watches: [sensor, /dev/uart1]\n")], [], False),
    ("encoding.window", "xmc4800-relax.yaml", [], [("  smallest_window: 32\n", "  smallest_window: 0x2000\n")], True),
    ("encoding.window", "xmc4800-relax.yaml", [NO_PROTECTION],
     UNENFORCED + [("  smallest_window: 32\n", "  smallest_window: 0x2000\n")], True),
    (None, "xmc4800-relax.yaml", [NO_PROTECTION], UNENFORCED + [("  smallest_window: 32\n", "  smallest_window: 0x200\n")],
     False),
    (None, "xmc4800-relax.yaml", [], [("  smallest_window: 32\n", "  smallest_window: 0x200\n")], False),
    ("encoding.window", "xmc4800-relax.yaml", [],
     [("window_rule: pow2", "window_rule: granule"), ("  smallest_window: 32\n", "  smallest_window: 0x400\n")], True),
    (None, "xmc4800-relax.yaml", [],
     [("window_rule: pow2", "window_rule: granule"), ("  smallest_window: 32\n", "  smallest_window: 0x100\n")], False),
    ("encoding.budget", "xmc4800-relax.yaml", [PORTS], [("  thread_windows: 4\n", "  thread_windows: 3\n")], True),
    (None, "xmc4800-relax.yaml", [PORTS], [], False),
    ("encoding.budget", "xmc4800-relax.yaml", [NO_PROTECTION, PORTS],
     UNENFORCED + [("  thread_windows: 4\n", "  thread_windows: 3\n")], True),
    ("encoding.budget", "qemu-arm64.yaml", [("    maps: { /shm/history: rw }\n", "")],
     [("  thread_windows: 4\n", "  thread_windows: 1\n")], True),
    (None, "qemu-arm64.yaml", [("    maps: { /shm/history: rw }\n", ""), ("    watches: [sensor]\n", "")],
     [("  thread_windows: 4\n", "  thread_windows: 1\n")], False),
    ("supply.init-windows", "xmc4800-relax.yaml", [], [("  free_regions: 5\n", "  free_regions: 3\n")], True),
    (None, "xmc4800-relax.yaml", [], [("  free_regions: 5\n", "  free_regions: 4\n")], False),
    ("supply.init-windows", "xmc4800-relax.yaml", [NO_PROTECTION],
     UNENFORCED + [("  free_regions: 5\n", "  free_regions: 3\n")], True),
    (None, "xmc4800-relax.yaml", [NO_PROTECTION], UNENFORCED + [("  free_regions: 5\n", "  free_regions: 4\n")], False),
    (None, "qemu-arm64.yaml", [], [("  free_regions: 5\n", "  free_regions: 0\n")], False),
    ("enforcement.port-bank", "xmc4800-relax.yaml",
     [("    maps: { /shm/history: rw }\n", "    maps: { /shm/history: rw }\n    devices: [/raw/port/1]\n")], [], False),
    (None, "xmc4800-relax.yaml",
     [("    maps: { /shm/history: rw }\n", "    maps: { /shm/history: rw }\n    devices: [/raw/port/1]\n    accepts: [coarse_gate]\n")],
     [], False),
    (None, "xmc4800-relax.yaml",
     [("    maps: { /shm/history: rw }\n", "    maps: { /shm/history: rw }\n    devices: [/raw/port/3]\n")],
     [], False),
    ("enforcement.coarse-gate", "xmc4800-relax.yaml", [XMC_CONSOLE_ACCEPTS], [], False),
    (None, "xmc4800-relax.yaml", XMC_KERNEL_CONSOLE, [], False),
    (None, "xmc4800-relax.yaml", [XMC_APP_USIC1], [], False),
    # spi0 unresolved: it counts as no holder, so the console needs no `coarse_gate`.
    ("name.device-unknown", "xmc4800-relax.yaml",
     [XMC_CONSOLE_ACCEPTS, ("devices: [/raw/usic0/ch1]", "devices: [/raw/usic0/ch1, /raw/usic9]")], [], False),
    # And the chip selects of a bus are not judged by the devices that are left.
    ("name.device-unknown", "xmc4800-relax.yaml", [("devices: [/raw/usic0/ch1]", "devices: [/raw/usic9]")], [], False),
    ("enforcement.coarse-gate", "xmc4800-relax.yaml", XMC_KERNEL_CONSOLE + [(XMC_SPI + "    accepts: [coarse_gate]\n", XMC_SPI)], [],
     False),
    ("enforcement.no-protection", "xmc4800-relax.yaml", [], UNENFORCED, True),
    (None, "xmc4800-relax.yaml", [NO_PROTECTION], UNENFORCED, False),
    (None, "xmc4800-relax.yaml", [("ends: never\n", "ends: never\naccepts: [no_protection]\n")], [], False),
    # A limitation nothing here needs may be accepted, by the composition or by a task.
    (None, "qemu-arm64.yaml", [("ends: never\n", "ends: never\naccepts: [no_protection]\n")], [], False),
    (None, "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    accepts: [bus_master]")], [], False),
    ("encoding.page", "qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/virtio/23]\n    accepts: [bus_master]"),
                                          ("cache: cached", "cache: uncached")], [], False),
    ("encoding.page", "qemu-arm64.yaml",
     [("ends: never\n", "ends: never\naccepts: [bus_master, cached_incoherent]\ndynamic_devices: [/raw/virtio/23]\n")], [], False),
    (None, "qemu-arm64.yaml", [("cache: cached", "cache: uncached")], [], False),
    ("enforcement.coarse-gate", "xmc4800-relax.yaml",
     [("heap: 16384\n", "heap: 16384\ndynamic_devices: [/raw/usic1/ch0, /raw/usic1/ch1]\n")], [], False),
    (None, "xmc4800-relax.yaml",
     [("heap: 16384\n", "heap: 16384\naccepts: [coarse_gate]\ndynamic_devices: [/raw/usic1/ch0, /raw/usic1/ch1]\n")], [],
     False),
    (None, "qemu-x86_64.yaml", [("cache: cached", "cache: uncached")], [], False),
    (None, "xmc4800-relax.yaml", [("    stack: 4096\n    priority: 8\n", "    stack: 4096\n    priority: 8\n    authority: [irq]\n")],
     [], False),
    ("scheduling.init-priority-range", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\ninit: { priority: 32 }\n")], [],
     False),
    ("scheduling.init-priority-range", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\ninit: { priority: 0 }\n")], [],
     False),
    (None, "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\ninit: { priority: 31 }\n")], [], False),
    (("scheduling.init-priority-range", "scheduling.priority"), "xmc4800-relax.yaml", [],
     [("  priority: [1, 31]\n", "  priority: [1, 1]\n")], True),
    (None, "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\ninit: { priority: 1 }\n")], [], False),
    ("form.unknown-field", "xmc4800-relax.yaml",
     [("heap: 16384\n", "heap: 16384\ninit: { priority: 5, stack: 4096 }\n")], [], False),
    ("form.type", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\ninit: 5\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    program: sensor\n", "    program: sensor\n    heap: 0\n")], [], False),
    ("form.type", "xmc4800-relax.yaml", [("    program: sensor\n", "    program: sensor\n    heap: small\n")], [], False),
    ("form.integer", "xmc4800-relax.yaml", [("    program: sensor\n", "    program: sensor\n    heap: 4k\n")], [], False),
    ("form.range", "xmc4800-relax.yaml", [("    program: sensor\n", "    program: sensor\n    heap: 0x100000000\n")], [], False),
    (("scheduling.priority", "scheduling.ceiling"), "xmc4800-relax.yaml",
     [("    priority: 10\n", "    priority: 32\n    ceiling: 32\n")], [], False),
    ("scheduling.priority", "xmc4800-relax.yaml", [("    priority: 8\n", "    priority: 0\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    priority: 8\n", "    priority: 1\n")], [], False),
    ("scheduling.ceiling", "xmc4800-relax.yaml", [("    stack: 4096\n    priority: 8\n", "    stack: 4096\n    priority: 8\n    ceiling: 7\n")],
     [], False),
    ("scheduling.ceiling", "xmc4800-relax.yaml",
     [("    stack: 4096\n    priority: 8\n", "    stack: 4096\n    priority: 8\n    ceiling: 32\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    stack: 4096\n    priority: 8\n", "    stack: 4096\n    priority: 8\n    ceiling: 31\n")],
     [], False),
    (None, "qemu-x86_64.yaml", [("    priority: 8\n", "    priority: 8\n    ceiling: 31\n")], [], False),
    # Absent, it is the priority, so one refusal is enough for the two.
    ("scheduling.priority", "xmc4800-relax.yaml", [("    priority: 10\n", "    priority: 32\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    priority: 10\n", "    priority: 31\n")], [], False),
    (None, "xmc4800-relax.yaml",
     [("\ntasks:\n", "\ntasks:\n  - name: early\n    program: early_main\n    stack: 2048\n    priority: 5\n")], [], False),
    # Nothing starts below the console before it serves: a server it may wait for first comes above it, and so does
    # one that server may wait for.
    ("scheduling.stdout-order", "xmc4800-relax.yaml",
     [("    serves: /svc/console\n", "    serves: /svc/console\n    uses: [/svc/sensor]\n")], [], False),
    ("scheduling.stdout-order", "xmc4800-relax.yaml",
     [("    serves: /svc/console\n", "    serves: /svc/console\n    stdout: /svc/sensor\n")], [], False),
    (None, "xmc4800-relax.yaml", CONSOLE_USES_LOG, [], False),
    ("scheduling.stdout-order", "xmc4800-relax.yaml",
     CONSOLE_USES_LOG + [("    serves: /svc/log\n", "    serves: /svc/log\n    uses: [/svc/sensor]\n")], [], False),
    (None, "xmc4800-relax.yaml",
     CONSOLE_USES_LOG + [("    serves: /svc/log\n", "    serves: /svc/log\n    uses: [/svc/console]\n")], [], False),
    ("ownership.console", "xmc4800-relax.yaml", [("stdout: /svc/console", "stdout: kernel")], [], True),
    # A task's stated budget below what its composition gives it to hold: the sensor serves an
    # endpoint and uses another. Its standard output, the console, counts in no budget.
    ("supply.budget", "xmc4800-relax.yaml",
     [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { endpoints: 2 }\n")], [], False),
    (None, "xmc4800-relax.yaml",
     [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { endpoints: 3 }\n")], [], False),
    ("supply.budget", "xmc4800-relax.yaml",
     [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { threads: 0 }\n")], [], False),
    ("supply.budget", "xmc4800-relax.yaml", [SENSOR_LINES,
     ("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { irq_bindings: 1 }\n")], [], False),
    (None, "xmc4800-relax.yaml", [SENSOR_LINES,
     ("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { irq_bindings: 2 }\n")], [], False),
    # A kind the kernel build lists is accepted where the build charges none of it, so one
    # composition runs on every backend; a kind it does not list is refused.
    ("supply.budget-kind", "xmc4800-relax.yaml",
     [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { pagez: 4 }\n")], [], False),
    (None, "xmc4800-relax.yaml",
     [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { pages: 4 }\n")], [], False),
    ("supply.budget-kind", "xmc4800-relax.yaml", [("budgets: { threads: 1 }\n", "budgets: { thread: 4 }\n")], [],
     False),
    ("supply.budget-kind", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\nreserve: { thread: 4 }\n")], [],
     False),
    # No kind for a task beyond the declared ones, nor for a program loaded at run time.
    ("supply.budget-kind", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\nreserve: { instances: 1 }\n")],
     [], False),
    ("supply.budget-kind", "xmc4800-relax.yaml", [("budgets: { threads: 1 }\n", "budgets: { programs: 1 }\n")],
     [], False),
    ("form.type", "xmc4800-relax.yaml", [("budgets: { threads: 1 }\n", "budgets: 4\n")], [], False),
    ("form.type", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\nreserve: { threads: four }\n")], [], False),
    ("form.range", "xmc4800-relax.yaml", [("budgets: { threads: 1 }\n", "budgets: { ram_bytes: 0x100000000 }\n")], [],
     False),
    # Every pool is the sum of its budgets: past its type ceiling it is refused, naming it.
    ("supply.ceiling", "xmc4800-relax.yaml", [("budgets: { threads: 1 }\n", "budgets: { threads: 100 }\n")], [],
     False),
    (None, "xmc4800-relax.yaml", [("budgets: { threads: 1 }\n", "budgets: { threads: 40 }\n")], [], False),
    ("supply.ceiling", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\nreserve: { threads: 250 }\n")], [],
     False),
    (None, "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\nreserve: { threads: 200 }\n")], [], False),
    ("supply.ceiling", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\nreserve: { irq_bindings: 250 }\n")], [],
     False),
    ("supply.pool", "xmc4800-relax.yaml", [], [("  threads: { default: 8, pool: threads }", "  threads: { default: 8, pool: tables }")],
     True),
    ("form.missing", "xmc4800-relax.yaml", [],
     [("  cap_slots: { default: 64, pool: cap_slab }\n", "  cap_slots: { pool: cap_slab }\n")], True),
    # A task's capability table: whole chunks within the widest one, its CAP_SLOTS budget stated there
    # alone.
    ("supply.cap-width", "xmc4800-relax.yaml", [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    caps: 249\n")],
     [], False),
    (None, "xmc4800-relax.yaml", [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    caps: 248\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    caps: 9\n")], [], False),
    ("form.type", "xmc4800-relax.yaml",
     [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    caps: { slots: 8 }\n")], [], False),
    ("form.type", "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\ncaps: many\n")], [], False),
    (None, "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\ncaps: 64\n")], [], False),
    ("supply.budget-kind", "xmc4800-relax.yaml",
     [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { cap_slots: 8 }\n")], [], False),
    ("supply.budget-kind", "xmc4800-relax.yaml", [("budgets: { threads: 1 }\n", "budgets: { cap_slots: 8 }\n")], [], False),
    (None, "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 16384\nreserve: { cap_slots: 8 }\n")], [], False),
    # A task is passed its endpoint, its notification and its line, above the reserved indices.
    ("supply.cap-width", "xmc4800-relax.yaml", [("    priority: 12\n", "    priority: 12\n    caps: 3\n")],
     [("  cap_chunk: 8\n", "  cap_chunk: 1\n")], False),
    (None, "xmc4800-relax.yaml", [("    priority: 12\n", "    priority: 12\n    caps: 4\n")],
     [("  cap_chunk: 8\n", "  cap_chunk: 1\n")], False),
    # Three strings and 7 + 11 + 9 bytes, the name and every NUL counted.
    (None, "qemu-arm64.yaml", [sensor_args("[/dev/uart1, /svc/gps]")], [argv_bounds(3, 27)], False),
    ("supply.args", "qemu-arm64.yaml", [sensor_args("[/dev/uart1, /svc/gps]")], [argv_bounds(2, 27)], False),
    ("supply.args", "qemu-arm64.yaml", [sensor_args("[/dev/uart1, /svc/gps]")], [argv_bounds(3, 26)], False),
    # In UTF-8, two bytes to the letter.
    (None, "qemu-arm64.yaml", [sensor_args('["\\u00e9"]')], [argv_bounds(2, 10)], False),
    ("supply.args", "qemu-arm64.yaml", [sensor_args('["\\u00e9"]')], [argv_bounds(2, 9)], False),
    ("supply.stack", "xmc4800-relax.yaml", [("    stack: 4096\n    priority: 9\n", "    stack: 4104\n    priority: 9\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    stack: 4096\n    priority: 9\n", "    stack: 4112\n    priority: 9\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    stack: 4096\n    priority: 9\n", "    stack: 8192\n    priority: 9\n")], [], False),
    (None, "qemu-arm64.yaml", [("    stack: 4096\n    priority: 9\n", "    stack: 0x10000\n    priority: 9\n")], [], False),
    ("scheduling.line-core", "xmc4800-relax.yaml", [], [("  cores: 1\n  kernel_cores: 1\n", "  cores: 2\n  kernel_cores: 2\n")], True),
    (None, "xmc4800-relax.yaml", [("    priority: 12\n", "    priority: 12\n    cores: [0]\n"), ("    priority: 11\n", "    priority: 11\n    cores: [1]\n")],
     [("  cores: 1\n  kernel_cores: 1\n", "  cores: 2\n  kernel_cores: 2\n")], False),
    ("scheduling.core", "xmc4800-relax.yaml", [("    uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]\n", "    uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]\n    cores: [1]\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]\n", "    uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]\n    cores: [0]\n")], [], False),
    # A second client of the bus, on the sensor's chip select, on none, and on both.
    (None, "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, { path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, { path: /dev/spi0, chip_selects: [none], rights: [transfer] }]\n")], [], False),
    (None, "xmc4800-relax.yaml", [("chip_selects: [selo0], rights", "chip_selects: [selo0, none], rights")], [], False),
    ("form.missing", "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, { path: /dev/spi0, rights: [transfer] }]\n")], [], False),
    # A path no use of which names a chip select is no bus.
    (None, "xmc4800-relax.yaml", [("uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]", "uses: [{ path: /dev/spi0 }]")], [], False),
    # The rights of a use are the ones <kickos/sys/rights.h> names, whatever serves the path and whatever
    # it checks, and a use may name none.
    (None, "xmc4800-relax.yaml",
     [("uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]", "uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [read] }]")], [],
     False),
    (None, "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, rights: [write, read] }]\n")], [], False),
    (None, "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, /svc/console]\n")], [], False),
    ("name.right-unknown", "xmc4800-relax.yaml",
     [("uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]", "uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [erase] }]")], [],
     False),
    ("name.right-unknown", "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, rights: [write, erase] }]\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor }]\n")], [], False),
    (None, "xmc4800-relax.yaml",
     [("uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]", "uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [] }]")], [], False),
    ("form.duplicate-entry", "xmc4800-relax.yaml",
     [("uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer] }]", "uses: [{ path: /dev/spi0, chip_selects: [selo0], rights: [transfer, transfer] }]")],
     [], False),
    # A bus of a program that holds none of the board's: it wires no chip select.
    (None, "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, chip_selects: [none] }]\n")], [], False),
    ("driver.chip-select", "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, chip_selects: [selo0] }]\n")], [], False),
    # What a badge holds: chip selects below the bit that stands for none, and the number of the client.
    ("form.range", "xmc4800-relax.yaml", [], [("  select_bits: %d\n" % SELECT_BITS, "  select_bits: 1\n")], True),
    (None, "xmc4800-relax.yaml", [], [("  select_bits: %d\n" % SELECT_BITS, "  select_bits: 2\n")], False),
    ("form.range", "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, { path: /dev/spi0, chip_selects: [none], rights: [transfer] }]\n")],
     [("  client_bits: %d\n" % CLIENT_BITS, "  client_bits: 1\n")], False),
    # A line of the controller the board does not name, a pin of another device, and a place for a name.
    ("driver.chip-select", "xmc4800-relax.yaml", [("chip_selects: [selo0], rights", "chip_selects: [selo1], rights")], [], False),
    ("driver.chip-select", "xmc4800-relax.yaml", [("chip_selects: [selo0], rights", "chip_selects: [P5.8], rights")], [], False),
    ("driver.chip-select", "xmc4800-relax.yaml", [("chip_selects: [selo0], rights", "chip_selects: [0], rights")], [], False),
    (None, "xmc4800-relax.yaml", [("chip_selects: [selo0], rights", "chip_selects: [], rights")], [], False),
    ("form.duplicate-entry", "xmc4800-relax.yaml", [("chip_selects: [selo0], rights", "chip_selects: [selo0, selo0], rights")], [], False),
    ("form.unknown-field", "xmc4800-relax.yaml", [("chip_selects: [selo0], rights", "chip_selects: [selo0], slots: [0], rights")], [], False),
    (("form.inapplicable", "partition.port"), "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, { path: /amp/3, chip_selects: [none] }]\n")], [], False),
    # An I2C bus is a path whose uses name addresses, and each of them does.
    (None, "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [0x01, 0x7F, 0x80, 1023], rights: [read] }]\n")], [], False),
    ("form.range", "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [0x00], rights: [read] }]\n")], [], False),
    ("form.range", "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [0x400], rights: [read] }]\n")], [], False),
    (None, "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [], rights: [read] }]\n")], [], False),
    ("form.type", "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [gyro], rights: [read] }]\n")], [], False),
    ("form.duplicate-entry", "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [0x68, 104], rights: [read] }]\n")], [], False),
    ("form.missing", "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [0x68], rights: [read] }]\n"),
      ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n    uses: [{ path: /svc/sensor, rights: [read] }]\n")], [], False),
    # A badge has one bit per different address of the bus: two tasks may name one.
    (None, "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [%s], rights: [read] }]\n" % ", ".join(map(str, range(1, SELECT_BITS + 1)))),
      ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n    uses: [{ path: /svc/sensor, addresses: [%d], rights: [read] }]\n" % SELECT_BITS)], [], False),
    ("form.range", "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [%s], rights: [read] }]\n" % ", ".join(map(str, range(1, SELECT_BITS + 1)))),
      ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n    uses: [{ path: /svc/sensor, addresses: [%d], rights: [read] }]\n" % (SELECT_BITS + 1))], [], False),
    # A bus has chip selects or addresses, in one use as in two.
    ("form.inapplicable", "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, chip_selects: [none], addresses: [0x68], rights: [read] }]\n")], [], False),
    ("form.inapplicable", "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [0x68], rights: [read] }]\n"),
      ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n    uses: [{ path: /svc/sensor, chip_selects: [none] }]\n")], [], False),
    (("form.inapplicable", "partition.port"), "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, { path: /amp/3, addresses: [0x68] }]\n")], [], False),
    # A bus takes no plain send, whether its program or a use of it tells.
    ("form.inapplicable", "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    stdout: /dev/spi0\n")], [], False),
    ("form.inapplicable", "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [0x68], rights: [read] }]\n"
       "    stdout: /svc/sensor\n")], [], False),
    # It is one endpoint more of its task's budget, unless a use of its path counts it.
    ("supply.budget", "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    stdout: /svc/console\n    budgets: { endpoints: 1 }\n")], [],
     False),
    (None, "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    stdout: /svc/sensor\n    budgets: { endpoints: 1 }\n")], [],
     False),
    # A crossing hands its server no badge, so a right of one is refused whether or not it exists.
    (("form.inapplicable", "partition.port"), "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, { path: /amp/3, rights: [write] }]\n")], [], False),
    (("form.inapplicable", "partition.port"), "xmc4800-relax.yaml",
     [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, { path: /amp/3, rights: [wriet] }]\n")], [], False),
    ("supply.spawn-grants", "xmc4800-relax.yaml", [], [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 1\n")],
     True),
    ("supply.spawn-grants", "xmc4800-relax.yaml",
     XMC_KERNEL_CONSOLE,
     [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 2\n")], True),
    ("supply.spawn-grants", "xmc4800-relax.yaml", [],
     [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 3\n")], True),
    (None, "xmc4800-relax.yaml", [], [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 4\n")], False),
    ("supply.spawn-grants", "qemu-arm64.yaml", [("    watches: [sensor]\n", "    watches: [sensor]\n    uses: [/svc/sensor]\n")],
     [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 1\n")], True),
    ("supply.stack", "xmc4800-relax.yaml", [], [("  min_stack: 960\n", "  min_stack: 8192\n")], True),
    (None, "xmc4800-relax.yaml", [], [("  min_stack: 960\n", "  min_stack: 2048\n")], False),
    ("supply.arena", "xmc4800-relax.yaml", [], [("  root_stack: 4096\n", "  root_stack: 0x40000\n")], True),
    (None, "xmc4800-relax.yaml", [], [("  user_stack: 4096\n", "  user_stack: 0x2000\n")], False),
    (None, "xmc4800-relax.yaml", [("heap: 16384\n", "heap: 0x18000\n")], [], False),
    # What a task states of `ram_bytes` is set aside: past the arena, or with the blocks past it.
    ("supply.ram-bytes", "xmc4800-relax.yaml",
     [("budgets: { threads: 1 }\n", "budgets: { threads: 1, ram_bytes: 0x10000 }\n")], [], True),
    ("supply.arena", "xmc4800-relax.yaml",
     [("budgets: { threads: 1 }\n", "budgets: { threads: 1, ram_bytes: 0x8000 }\n")],
     [("  root_stack: 4096\n", "  root_stack: 0x20000\n")], True),
    (None, "xmc4800-relax.yaml", [],
     [("  root_stack: 4096\n", "  root_stack: 0x20000\n")], False),
    (None, "xmc4800-relax.yaml",
     [("budgets: { threads: 1 }\n", "budgets: { threads: 1, ram_bytes: 0x4000 }\n")], [], False),
    # On a translating board it is a ceiling, and no arena is asked.
    (None, "qemu-arm64.yaml", [], [("  ram_bytes: { default: 0, pool: none }\n",
                                    "  ram_bytes: { default: 0x7FFFFFFF, pool: none }\n")], False),
    ("supply.ranges", "qemu-arm64.yaml", [], ARM64_ONE_THREAD + [("  KICKOS_ASPACE_RANGES: 64\n", "  KICKOS_ASPACE_RANGES: 8\n")], True),
    (None, "qemu-arm64.yaml", [], ARM64_ONE_THREAD + [("  KICKOS_ASPACE_RANGES: 64\n", "  KICKOS_ASPACE_RANGES: 9\n")], False),
    # The init's space holds the partition's user share, seated in root before the init runs.
    (None, "qemu-arm64.yaml", ARM64_UNPINNED, ARM64_ONE_THREAD + [("  KICKOS_ASPACE_RANGES: 64\n", "  KICKOS_ASPACE_RANGES: 9\n")], False),
    ("supply.ranges", "qemu-arm64.yaml", ARM64_UNPINNED,
     ARM64_ONE_THREAD + ARM64_SHARE + [("  KICKOS_ASPACE_RANGES: 64\n", "  KICKOS_ASPACE_RANGES: 9\n")], True),
    (None, "qemu-arm64.yaml", ARM64_UNPINNED,
     ARM64_ONE_THREAD + ARM64_SHARE + [("  KICKOS_ASPACE_RANGES: 64\n", "  KICKOS_ASPACE_RANGES: 10\n")], False),
    ("supply.size", "qemu-arm64.yaml", [("    size: 64\n", "    size: 0xFFFFFFFF\n")], [], False),
    ("form.range", "qemu-arm64.yaml", [("    size: 64\n", "    size: 0\n")], [], False),
    (None, "qemu-arm64.yaml", [("    size: 64\n", "    size: 1\n")], [], False),
    (None, "qemu-arm64.yaml", [("    size: 64\n", "    size: 0xFFFFF000\n")], [], False),
    ("scheduling.core", "qemu-arm64.yaml", [], [("  kernel_cores: 4\n", "  kernel_cores: 2\n")], True),
    ("scheduling.core", "qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [2, 4]\n")], [], False),
    ("scheduling.line-core", "qemu-arm64.yaml",
     [("    watches: [sensor]\n", "    watches: [sensor]\n    cores: [2, 3]\n    lines: { irq: /raw/gpio/global }\n")], [], False),
    (None, "qemu-arm64.yaml", [], [("  kernel_cores: 4\n", "  kernel_cores: 3\n")], False),
    ("scheduling.line-core", "qemu-arm64.yaml",
     [("    watches: [sensor]\n", "    watches: [sensor]\n    lines: { irq: /raw/gpio/global }\n")], [], False),
    (None, "qemu-arm64.yaml",
     [("    watches: [sensor]\n", "    watches: [sensor]\n    cores: [3]\n    lines: { irq: /raw/gpio/global }\n")], [], False),
]


# Minimal pairs on MANIFEST.
MANIFEST_ARMS = [
    ("form.unknown-field", [("version: 1\n", "version: 1\nkernel: 0.5.1\n")], False),
    ("form.unknown-field", [("  table: 18\n", "  table: 18\n  lookups: 1\n")], False),
    ("form.unknown-field", [("  arch: armv7m\n", "  arch: armv7m\n  fpu: true\n")], False),
    ("form.unknown-field", [("    nodes: 2\n", "    nodes: 2\n    peers: [1]\n")], False),
    ("form.unknown-field", [("  enforced: true\n", "  enforced: true\n  unit: pmsav7\n")], False),
    ("form.unknown-field", [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 6\n  KICKOS_HEAP_SIZE: 4096\n")], False),
    ("form.unknown-field", [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 6\n  KICKOS_MAX_THREAD_WINDOWS: 4\n")],
     False),
    ("form.unknown-field", [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 6\n  KICKOS_TASK_ENDPOINT_BUDGET: 3\n")],
     False),
    ("form.unknown-field", [("  threads: { default: 8, pool: threads }\n", "  threads: { default: 8, pool: threads, max: 9 }\n")],
     False),
    ("form.unknown-field", [("  ram_owners: 65534\n", "  ram_owners: 65534\n  slabs: 4\n")], False),
    ("form.missing", [("  threads: { default: 8, pool: threads }\n", "  threads: { default: 8 }\n")], False),
    ("form.missing", [("  ram_owners: 65534\n", "")], True),
    ("form.type", [("  threads: { default: 8, pool: threads }\n", "  threads: { default: eight, pool: threads }\n")], False),
    ("form.unknown-field", [("  user_stack: 4096\n", "  user_stack: 4096\n  policies: [fifo]\n")], False),
    ("form.unknown-field", [("  board: platform/xmc4800/xmc4800-relax.yaml\n",
                             "  board: platform/xmc4800/xmc4800-relax.yaml\n  memory: arena\n")], False),
    ("form.missing", [("  arch: armv7m\n", "")], True),
    ("form.missing", [("pools:\n  KICKOS_MAX_SPAWN_GRANTS: 6\n", "")], True),
    ("form.missing", [('  symbol_prefix: ""\n', "")], True),
    ("form.name", [('  symbol_prefix: ""\n', "  symbol_prefix: x\n")], False),
    (None, [('  symbol_prefix: ""\n', "  symbol_prefix: _\n")], False),
    ("form.missing", [("  window_rule: pow2\n", "")], True),
    (None, [("  window_rule: pow2\n  smallest_window: 32\n", "  window_rule: none\n")], False),
    ("form.missing", [("  window_rule: pow2\n  smallest_window: 32\n", "")], True),
    ("form.missing", [("  enforced: true\n  window_rule: pow2\n  smallest_window: 32\n", "  enforced: false\n")], True),
    ("form.enum", [("window_rule: pow2", "window_rule: napot")], False),
    ("form.version", [("version: 1\n", "version: 2\n")], False),
    ("form.version", [("  table: 18\n", "  table: 9\n")], False),
    ("form.boolean", [("  enforced: true\n", "  enforced: yes\n")], False),
    ("form.type", [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: six\n")], False),
    ("form.type", [("  chip: platform/xmc4800/chip.yaml\n", "  chip: [platform/xmc4800/chip.yaml]\n")], False),
    ("form.range", [("  table: 18\n", "  table: 0x10000\n")], False),
    ("form.range", [("  thread_windows: 4\n", "  thread_windows: 256\n")], False),
    ("form.name", [("  board: xmc4800-relax\n", "  board: XMC4800\n")], False),
    ("form.missing", [("  select_bits: %d\n" % SELECT_BITS, "")], True),
    ("form.missing", [("  client_bits: %d\n" % CLIENT_BITS, "")], True),
    ("form.missing", [("  rights:\n" + "".join("    %s: %d\n" % pair for pair in RIGHT_BITS.items()), "")], True),
    (None, [("descriptions:\n  chip: platform/xmc4800/chip.yaml\n  board: platform/xmc4800/xmc4800-relax.yaml\n",
             "")], False),
    (None, [("  kernel_cores: 1\n", "  kernel_cores: 2\n"), (MANIFEST_AMP, "")], False),
    ("form.type", [("    window_cache: uncached\n", "    window_cache: uncached\n    slices: [0x20000000, 0x40000]\n")],
     False),
    ("form.missing", [("    share: 0x4000\n", "")], True),
    ("form.range", [("    share: 0x4000\n", "    share: 0x100000000\n")], False),
    ("form.missing", [("    window_cache: uncached\n", "")], True),
    ("form.enum", [("    window_cache: uncached\n", "    window_cache: writeback\n")], False),
    (None, [("window_rule: pow2", "window_rule: granule")], False),
    ("form.missing", [("init:\n  status_record_size: 12\n  private_record_size: 64\n  free_regions: 5\n", "")],
     True),
    ("form.missing", [("  free_regions: 5\n", "")], True),
    ("form.range", [("  free_regions: 5\n", "  free_regions: 256\n")], False),
    (None, [("  status_record_size: 12\n", "  status_record_size: 0xFFFF\n")], False),
    ("form.missing", [("  status_record_size: 12\n", "")], True),
    ("form.missing", [("  private_record_size: 64\n", "")], True),
    ("form.unknown-field", [("  private_record_size: 64\n", "  private_record_size: 64\n  stack: 4096\n")], False),
    ("form.range", [("  status_record_size: 12\n", "  status_record_size: 0x10000\n")], False),
    (None, [("  enforced: true\n", "  enforced: false\n")], False),
    (None, [("  enforced: true\n", "  enforced: false\n"), ("window_rule: pow2", "window_rule: granule")], False),
    (None, [("  enforced: true\n  window_rule: pow2\n  smallest_window: 32\n",
             "  enforced: false\n  window_rule: none\n")], False),
    ("manifest.description-unknown", [("  board: xmc4800-relax\n", "  board: xmc4800-kit\n"),
                                      ("  board: platform/xmc4800/xmc4800-relax.yaml\n",
                                       "  board: platform/xmc4800/xmc4800-kit.yaml\n")], True),
    (None, [MANIFEST_DEFAULT], False),
    ("form.missing", [(MANIFEST_DEFAULT[0], "default: {}\n" + MANIFEST_DEFAULT[0])], False),
]


def arm_fault(rules, refusals, lines, anywhere):
    """Why the refusals do not satisfy the arm, or None when they do."""
    if rules is None:
        if refusals:
            return "a mutation the rules admit was refused"
        return None
    if isinstance(rules, str):
        rules = (rules,)
    if not refusals:
        return "nothing refused"
    found = sorted(set(r.rule for r in refusals))
    if found != sorted(rules):
        return "refused under %s" % ", ".join(found)
    if not anywhere:
        for refusal in refusals:
            if refusal.line not in lines:
                return "refused on line %d, off the mutation" % refusal.line
    return None


def exact_fault(expected, refusals):
    """`expected` holds (path, line, rule), or (path, line, rule, text the message must carry)."""
    found = sorted((r.path, r.line, r.rule) for r in refusals)
    if found != sorted(entry[:3] for entry in expected):
        return "refused as %s" % found
    for entry in expected:
        if len(entry) == 4 and not any((r.path, r.line, r.rule) == entry[:3] and entry[3] in r.message
                                       for r in refusals):
            return "the %s refusal on line %d does not name %s" % (entry[2], entry[1], entry[3])
    return None


def read(path):
    with open(path, encoding="utf-8") as stream:
        return stream.read()


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as stream:
        stream.write(text)


def line_starting(path, prefix):
    starts = [n + 1 for n, line in enumerate(read(path).split("\n")) if line.startswith(prefix)]
    if len(starts) != 1:
        raise AssertionError("%d lines of %s begin with %r" % (len(starts), path, prefix))
    return starts[0]


def no_document(root):
    board = os.path.join(root, "stm32f411", "f411disco.yaml")
    write(board, "# a board yet to be described\n")
    return run([board]), [(board, 1, "form.documents")]


def stray_file(root):
    stray = os.path.join(root, "stm32f411", "notes.txt")
    write(stray, "a board note\n")
    return run([root]), [(stray, 1, "form.layout")]


def nested_chip(root):
    nested = os.path.join(root, "stm32f411", "b", "chip.yaml")
    write(nested, read(os.path.join(root, "stm32f411", "chip.yaml")).replace("chip: stm32f411", "chip: b"))
    return run([nested]), [(nested, 1, "form.layout")]


def deep_board(root):
    deep = os.path.join(root, "stm32f411", "boards", "f411disco.yaml")
    write(deep, read(os.path.join(root, "stm32f411", "f411disco.yaml")))
    return run([root]), [(deep, 1, "form.layout")]


def missing_path(root):
    missing = os.path.join(root, "stm32f411", "absent.yaml")
    return run([missing]), [(missing, 1, "form.layout")]


def unreadable_file(root):
    chip = os.path.join(root, "stm32f411", "chip.yaml")
    with open(chip, "wb") as stream:
        stream.write(b"chip: \xff\n")
    return run([chip]), [(chip, 1, "form.unreadable")]


def unreadable_chip(root):
    with open(os.path.join(root, "stm32f411", "chip.yaml"), "wb") as stream:
        stream.write(b"chip: \xff\n")
    board = os.path.join(root, "stm32f411", "f411disco.yaml")
    return run([board]), [(board, line_starting(board, "chip: "), "board.chip-unreadable")]


def chip_folder(root):
    moved = os.path.join(root, "mk64f", "f411disco.yaml")
    shutil.move(os.path.join(root, "stm32f411", "f411disco.yaml"), moved)
    return run([moved]), [(moved, line_starting(moved, "chip: "), "board.chip-folder")]


def board_collision(root):
    twin = os.path.join(root, "mk64f", "f411disco.yaml")
    write(twin, read(os.path.join(root, "mk64f", "frdmk64f.yaml")).replace("board: frdmk64f", "board: f411disco"))
    board = os.path.join(root, "stm32f411", "f411disco.yaml")
    return run([twin, board]), [(board, line_starting(board, "board: "), "board.name-collision")]


def board_alone_broken_chip(root):
    chip = os.path.join(root, "stm32f411", "chip.yaml")
    write(chip, read(chip) + "extra: 1\n")
    board = os.path.join(root, "stm32f411", "f411disco.yaml")
    return run([board]), [(chip, line_starting(chip, "extra: "), "form.unknown-field")]


def console_on_instance(root):
    board = os.path.join(root, "stm32f411", "f411disco.yaml")
    write(board, read(board).replace("\n  device: /raw/usart2", "\n  device: /raw/gpio/0"))
    line = line_starting(board, "  pins: ")
    return run([os.path.join(root, "stm32f411", "chip.yaml"), board]), [
        (board, line, "board.pin-function"), (board, line, "board.pin-function")]


def f411_ports(a="0xFFFF", d="0xFFFF", e="0xFFFF"):
    """The F411's ports with the pins `a`, `d` and `e` leave to A, D and E."""
    return ("ports: [A, B, C, D, E] }", "ports: [A, B, C, D, E], bits: [%s, 0xFFFF, 0xFFFF, %s, %s] }" % (a, d, e))


def without_gpio(chip, edits, board, prefix, pin=None, also=None):
    """A pin the chip lists without `gpio`, named where the board needs one, the refusal naming
    `pin` where given, and on the line `also` begins."""
    def scenario(root):
        chip_path = os.path.join(root, chip)
        board_path = os.path.join(root, board)
        write(chip_path, mutate(read(chip_path), edits)[0])
        expected = (board_path, line_starting(board_path, prefix), "board.pin-not-gpio")
        if pin is not None:
            expected += ("`%s`" % pin,)
        expected = [expected]
        if also is not None:
            expected.append((board_path, line_starting(board_path, also), "board.pin-not-gpio"))
        return run([chip_path, board_path]), expected
    return scenario


K64F_SPI_ROW = "    device: /raw/dspi0\n    pins: [PTD1, PTD2, PTD3]\n    chip_selects: [PTC4]\n"


def board_device(row, expect, chip_edits=K64F_I2C, name="/dev/i2c0"):
    """`expect` lists each refusal as (line prefix, rule, text its message carries)."""
    def scenario(root):
        chip_path = os.path.join(root, "mk64f", "chip.yaml")
        board_path = os.path.join(root, "mk64f", "frdmk64f.yaml")
        write(chip_path, mutate(read(chip_path), chip_edits)[0])
        entry = "  %s:\n%s" % (name, row)
        write(board_path, mutate(read(board_path), [("  /dev/spi0:\n" + K64F_SPI_ROW, entry)])[0])
        # A line is looked for in the entry alone, the board having other rows.
        text = read(board_path)
        before = text[:text.index(entry)].count("\n")
        entry_path = os.path.join(root, "entry")
        write(entry_path, entry)
        expected = [(board_path, before + line_starting(entry_path, prefix), rule, names)
                    for prefix, rule, names in expect]
        return run([chip_path, board_path]), expected
    return scenario


def gpio_device(device, pins, expect, chip_edits=()):
    return board_device("    device: %s\n    pins: %s\n" % (device, pins), [("    pins: ",) + e for e in expect],
                        chip_edits=list(chip_edits), name="/dev/gpio1")


def gpio_ports_apart(root):
    """Two pins of the RX72M's one port device, on two of its ports."""
    board = os.path.join(root, "rx72m", "rx72m.yaml")
    write(board, mutate(read(board), [("pins: [P80]", "pins: [P80, P90]")])[0])
    return run([os.path.join(root, "rx72m", "chip.yaml"), board]), [
        (board, line_starting(board, "  /dev/gpio0: "), "board.pin-function", "`P90` is on another port than `P80`")]


def gpio_on_the_kernels_half(root):
    """The F411's ports by the device whose pins they are, which the kernel keeps."""
    board = os.path.join(root, "stm32f411", "f411disco.yaml")
    write(board, mutate(read(board), [("device: /raw/gpio_data/3", "device: /raw/gpio/3")])[0])
    return run([os.path.join(root, "stm32f411", "chip.yaml"), board]), [
        (board, line_starting(board, "  /dev/gpio0: "), "board.device-class", "driven through `/raw/gpio_data/3`")]


def uart_device(pins, expect):
    return board_device("    device: /raw/uart1\n    pins: %s\n" % pins, expect, chip_edits=[], name="/dev/uart1")


def pad_row(board, raw, pins, text=None, rule="board.pad-setting"):
    """`board`, as <chip>/<name>, with a device of raw device `raw` whose `pins` are refused with `text` in the
    message, or accepted where it is None."""
    def scenario(root):
        path = os.path.join(root, board + ".yaml")
        entry = "  /dev/%s7:\n    device: %s\n    pins: %s\n" % ("i2c" if "scl" in pins else "uart", raw, pins)
        have = read(path)
        if "\ndevices:\n" in have:
            write(path, have.replace("\ndevices:\n", "\ndevices:\n" + entry))
        else:
            write(path, have.rstrip("\n") + "\ndevices:\n" + entry)
        expected = []
        if text is not None:
            expected = [(path, line_starting(path, "    pins: %s" % pins), rule, text)]
        return run([os.path.join(os.path.dirname(path), "chip.yaml"), path]), expected
    return scenario


def systems_of(root):
    return os.path.join(os.path.dirname(root), "systems")


def golden(root, name):
    return os.path.join(systems_of(root), name)


def absent_composition(root):
    path = golden(root, "absent.yaml")
    return run_admit([path], root), [(path, 1, "form.layout")]


def unreadable_composition(root):
    path = golden(root, "qemu-arm64.yaml")
    with open(path, "wb") as stream:
        stream.write(b"board: \xff\n")
    return run_admit([path], root), [(path, 1, "form.unreadable")]


def unreadable_board(root):
    board = os.path.join(root, "virt_arm64", "qemu-arm64.yaml")
    with open(board, "wb") as stream:
        stream.write(b"board: \xff\n")
    return run_admit([golden(root, "qemu-arm64.yaml")], root), [(board, 1, "form.unreadable")]


def ambiguous_board(root):
    shutil.copy(os.path.join(root, "virt_arm64", "qemu-arm64.yaml"), os.path.join(root, "q35", "qemu-arm64.yaml"))
    path = golden(root, "qemu-arm64.yaml")
    return run_admit([path], root), [(path, line_starting(path, "board: "), "name.board-ambiguous")]


def broken_board(root):
    board = os.path.join(root, "virt_arm64", "qemu-arm64.yaml")
    write(board, read(board) + "colour: green\n")
    return run_admit([golden(root, "qemu-arm64.yaml")], root), [
        (board, line_starting(board, "colour: "), "form.unknown-field")]


IMX_BOARD = """version: 1
board: imx8mp-evk
chip: imx8mp
console:
  device: /raw/uart1
"""

IMX_SYSTEM = """version: 1
board: imx8mp-evk
cluster: a53
stdout: kernel
ends: never
heap: 0
tasks:
  - name: audio
    program: audio_main
    stack: 4096
    priority: 9
    devices: [/raw/sai5, /raw/sai6]
    lines: { irq: /raw/sai5/shared }
"""

K64F_SYSTEM = """version: 1
board: frdmk64f
stdout: kernel
ends: never
heap: 0
tasks:
  - name: spi
    program: spi_main
    stack: 2048
    priority: 9
    devices: [/raw/dspi0]
    accepts: [device_not_isolated, coarse_gate]
  - name: leds
    program: leds_main
    stack: 1024
    priority: 8
    devices: [/raw/gpio/1] # leds
    accepts: [device_not_isolated, coarse_gate]
"""

RX_SYSTEM = """version: 1
board: rx72m
stdout: kernel
ends: never
heap: 0
tasks:
  - name: pins
    program: pins_main
    stack: 1024
    priority: 9
    devices: [/raw/port]
    accepts: [coarse_gate]
"""

C6_SYSTEM = """version: 1
board: esp32c6-wroom
stdout: kernel
ends: never
heap: 0
accepts: [no_protection, no_privilege_split]
shared:
  - name: /shm/state
    size: 16
    cache: uncached
tasks:
  - name: blink
    program: blink_main
    stack: 1024
    priority: 9
    devices: [/raw/gpio]
    maps: { /shm/state: rw }
"""

RV64_SYSTEM = """version: 1
board: qemu-riscv64
stdout: kernel
ends: never
heap: 0
shared:
  - name: /shm/state
    size: 16
    cache: cached
tasks:
  - name: clock
    program: clock_main
    stack: 4096
    priority: 9
    devices: [/raw/rtc]
    maps: { /shm/state: rw }
"""


def composed(name, text, edits, expect, board=None, platform_edits=(), names=None, manifest=None):
    """A composition written beside the golden ones, and admitted against `manifest` when one is
    given. `expect` names each refusal by the line it begins and its rule, as (prefix, rule) in the
    composition or (platform file, prefix, rule), and `names` is text every refusal's message
    carries."""
    def scenario(root):
        if board is not None:
            write(os.path.join(root, board[0]), board[1])
        for target, target_edits in platform_edits:
            target_path = os.path.join(root, target)
            write(target_path, mutate(read(target_path), target_edits)[0])
        path = golden(root, name)
        write(path, mutate(text, edits)[0])
        expected = []
        for entry in expect:
            where = path
            if len(entry) == 3:
                where = os.path.normpath(os.path.join(root, entry[0]))
            found = (where, line_starting(where, entry[-2]), entry[-1])
            if names is not None:
                found = found + (names,)
            expected.append(found)
        manifest_path = None
        if manifest is not None:
            manifest_path = os.path.join(os.path.dirname(root), "manifest.yaml")
            write(manifest_path, manifest)
        return run_admit([path], root, manifest_path), expected
    scenario.__name__ = "composed_%s" % name
    return scenario


def on_imx(edits, expect, manifest=None):
    return composed("imx8mp-evk.yaml", IMX_SYSTEM, edits, expect, ("imx8mp/imx8mp-evk.yaml", IMX_BOARD), manifest=manifest)


def on_k64f(edits, expect, chip_edits=(), names=None, manifest=None):
    platform_edits = ()
    if chip_edits:
        platform_edits = (("mk64f/chip.yaml", chip_edits),)
    return composed("frdmk64f.yaml", K64F_SYSTEM, edits, expect, platform_edits=platform_edits, names=names,
                    manifest=manifest)


def on_rx(edits, expect):
    return composed("rx72m.yaml", RX_SYSTEM, edits, expect)


def on_arm64(edits, expect, chip_edits, manifest=None, names=None):
    return composed("qemu-arm64.yaml", read(os.path.join(SYSTEMS, "qemu-arm64.yaml")), edits, expect,
                    platform_edits=(("virt_arm64/chip.yaml", chip_edits),), names=names, manifest=manifest)


with open(os.path.join(PLATFORM, "virt_arm64", "chip.yaml"), encoding="utf-8") as _stream:
    PL061_INTERRUPTS = next(line for line in _stream if line.startswith("pin_interrupts:"))
PIN_SYNC = ("    cores: [2]\n", "    cores: [2]\n    pins: [GPIO3]\n    lines: { sync: /pin/GPIO3 }\n")
PIN_PAIR = ("    cores: [2]\n", "    cores: [2]\n    pins: [GPIO3, GPIO4]\n    lines: { a: /pin/GPIO3, b: /pin/GPIO4 }\n")


def pl061_channels(channel):
    return "pin_interrupts: { triggers: [rise], channel: %s }\n" % channel


PSCI_NONE_BOARD = [("psci_el1: hvc", "psci_el1: none")]


def on_arm64_board(edits, expect, board_edits):
    return composed("qemu-arm64.yaml", read(os.path.join(SYSTEMS, "qemu-arm64.yaml")), edits, expect,
                    platform_edits=(("virt_arm64/qemu-arm64.yaml", board_edits),), manifest=MANIFESTS["qemu-arm64.yaml"])


# The C6 golden naming no board and leaving its heap, accepts and stack to the board's default.
BOARD_LESS_C6 = [("board: esp32c6-wroom\n", ""), ("heap: 0\n", ""), ("accepts: [no_protection, no_privilege_split]\n", ""),
                 ("    stack: 1024\n", "")]


def defaulted(manifest, board):
    """`manifest` naming `board`'s default composition."""
    return mutate(manifest, [(MANIFEST_DEFAULT[0], MANIFEST_DEFAULT[1].replace("xmc4800-relax", board))])[0]


def on_c6(edits, expect, chip_edits=(), names=None, manifest=C6_MANIFEST):
    platform_edits = ()
    if chip_edits:
        platform_edits = (("esp32c6/chip.yaml", chip_edits),)
    return composed("esp32c6-wroom.yaml", C6_SYSTEM, edits, expect, platform_edits=platform_edits, names=names,
                    manifest=manifest)


F411_MANIFEST = manifest_of("f411disco", "stm32f411", "armv7m", XMC_PROTECTION, 1, REGION_POOLS,
                            (960, 4096, 512, 4096))
F411_DEFAULT = read(os.path.join(TREE, "boards", "f411disco", "composition.yaml"))
F411_DMA = ("heap: 8192\n", "heap: 8192\ndynamic_devices: [/raw/dma1]\n")
F411_RAM_BYTES = ("    ceiling: 31\n", "    ceiling: 31\n    budgets: { ram_bytes: 0xC000 }\n")
F411_BUS_MASTER = ("accepts: [no_protection]", "accepts: [no_protection, bus_master]")


K64F_DSPI1 = ("  dspi0: {", "  dspi1: { window: [0x4002D000, 0x40], classes: { spi: [] } }\n  dspi0: {")
TWO_SPI = """version: 1
board: frdmk64f
stdout: kernel
ends: never
heap: 0
tasks:
  - name: first
    program: first_main
    stack: 4096
    priority: 9
    devices: [/raw/dspi0]
    accepts: [coarse_gate, device_not_isolated]
  - name: second
    program: second_main
    stack: 4096
    priority: 9
    devices: [/raw/dspi1]
    accepts: [coarse_gate, device_not_isolated]
"""


def F411_HOLDS_DMA(size):
    return (F411_DMA[0], F411_DMA[1] + "dma: { /raw/dma1: %s }\n" % size)


def on_f411(edits, expect, names=None):
    """The F411 Discovery board's default composition."""
    return composed("f411disco.yaml", F411_DEFAULT, edits, expect, names=names, manifest=F411_MANIFEST)


# Its pin by name too, beside its board device's.
C6BLINK = read(os.path.join(TREE, "user", "apps", "esp32c6-wroom", "c6blink", "system.yaml")).replace(
    "    devices: [/raw/gpio]\n", "    devices: [/raw/gpio]\n    pins: [GPIO10]\n")


def c6blink(edits, expect, names=None):
    """c6blink's own composition over the C6 board's default."""
    return composed("esp32c6-wroom.yaml", C6BLINK, edits, expect, names=names,
                    manifest=defaulted(C6_MANIFEST, "esp32c6-wroom"))


ARM64_ALONE = """version: 1
board: qemu-arm64
stdout: kernel
ends: never
heap: 0
tasks:
    - name: probe
      program: probe_main
      stack: 4096
      priority: 9
      devices: [/raw/rtc, /raw/gpio, /raw/uart1, /raw/dma]
      accepts: [bus_master]
      budgets: { threads: 1 }
"""


ARM64_WATCHER = """version: 1
board: qemu-arm64
stdout: kernel
ends: never
heap: 0
shared:
  - name: /shm/state
    size: 64
    cache: uncached
tasks:
    - name: probe
      program: probe_main
      stack: 4096
      priority: 9
      budgets: { threads: 1 }
    - name: watcher
      program: watcher_main
      stack: 4096
      priority: 8
      devices: [/raw/rtc, /raw/gpio, /raw/uart1, /raw/dma]
      accepts: [bus_master]
      watches: [probe]
      maps: { /shm/state: rw }
      budgets: { threads: 1 }
"""

ARM64_ALONE_DMA = ("heap: 0\n", "heap: 0\ndma: { /raw/dma: 0x2000 }\n")


def on_arm64_watcher(ranges, expect):
    """A watcher whose space holds nine ranges, its image's two, its stack, four devices, its map
    and its /self/status, while the init's holds eight."""
    manifest = mutate(MANIFESTS["qemu-arm64.yaml"],
                      [("  KICKOS_ASPACE_RANGES: 64\n", "  KICKOS_ASPACE_RANGES: %d\n" % ranges),
                       ("  thread_windows: 4\n", "  thread_windows: 6\n")])[0]
    return composed("qemu-arm64.yaml", ARM64_WATCHER, [], expect, platform_edits=(("virt_arm64/chip.yaml", ARM64_DMA),),
                    manifest=manifest)


def on_arm64_alone(ranges, expect, threads=1, edits=()):
    """One task whose space holds seven ranges, its image's two, its stack and four windows, and a
    stack per thread of its THREADS budget past the first, while the init's holds six, its image's
    two, its stack, its two blocks and the task's stack."""
    manifest = MANIFESTS["qemu-arm64.yaml"].replace("  KICKOS_ASPACE_RANGES: 64\n", "  KICKOS_ASPACE_RANGES: %d\n" % ranges)
    text = ARM64_ALONE.replace("budgets: { threads: 1 }", "budgets: { threads: %d }" % threads)
    return composed("qemu-arm64.yaml", text, list(edits), expect, platform_edits=(("virt_arm64/chip.yaml", ARM64_DMA),),
                    manifest=manifest)


RV64_HOLDS_DMA = ("ends: never\n", "ends: never\naccepts: [bus_master, cached_incoherent]\ndynamic_devices: [/raw/virtio/7]\n"
                  "dma: { /raw/virtio/7: 4096 }\n")


def on_rv64(edits, expect, chip_edits=()):
    platform_edits = ()
    if chip_edits:
        platform_edits = (("virt_rv64/chip.yaml", chip_edits),)
    return composed("qemu-riscv64.yaml", RV64_SYSTEM, edits, expect, platform_edits=platform_edits, manifest=RV64_MANIFEST)


def on_xmc(edits, expect, chip_edits, manifest, names=None):
    return composed("xmc4800-relax.yaml", read(os.path.join(SYSTEMS, "xmc4800-relax.yaml")), edits, expect,
                    platform_edits=(("xmc4800/chip.yaml", chip_edits),), manifest=manifest, names=names)


def on_xmc_board(edits, expect, board_edits):
    return composed("xmc4800-relax.yaml", read(os.path.join(SYSTEMS, "xmc4800-relax.yaml")), edits, expect,
                    platform_edits=(("xmc4800/xmc4800-relax.yaml", board_edits),), manifest=XMC_MANIFEST)


# The board's console moved to USIC1's channel 0, and its driver on `/raw/console`.
XMC_CONSOLE_USIC1 = [("  device: /raw/usic0/ch0\n  pins: { dout0: P1.5, dx0: P1.4 }\n", "  device: /raw/usic1/ch0\n")]
# A second bus, whose chip selects are others, held by the server of the first and named before it.
XMC_SPI1 = [("  /dev/uart0: { device: /raw/usic0/ch0,", "  /dev/spi1: { device: /raw/usic1/ch0, chip_selects: [selo2] }\n  /dev/uart0: { device: /raw/usic0/ch0,")]
XMC_TWO_BUSES = ("    devices: [/raw/usic0/ch1]\n", "    devices: [/raw/usic1/ch0, /raw/usic0/ch1]\n")
XMC_ALIASED = ("    devices: [/raw/usic0/ch0]\n    watches: [/dev/uart0]\n    lines: { irq: /raw/usic0/sr0 }\n",
               "    devices: [/raw/console]\n    watches: [/raw/console]\n    lines: { irq: /raw/console/sr0 }\n")
# USIC0 with no interrupt line.
with open(os.path.join(PLATFORM, "xmc4800", "chip.yaml"), encoding="utf-8") as _stream:
    _usic0 = _stream.read().split("\n  usic0:\n")[1]
XMC_NO_LINES = [(_usic0[_usic0.index("    lines:\n"):_usic0.index("    ref: \"Table 18-21")], "")]
# The board with no console device, its console on semihosting.
XMC_NO_CONSOLE = [("console:\n  device: /raw/usic0/ch0\n  pins: { dout0: P1.5, dx0: P1.4 }\n",
                   "console:\n  semihosting: true\n")]
# USIC0's channels and USIC1's, each module's other channel left unheld.
XMC_UNSHARED = [XMC_SPI_ACCEPTS, ("    priority: 12\n    accepts: [coarse_gate]\n",
                                  "    priority: 12\n")]


K64F_SCRATCH = [("  dspi0: { window: [0x4002C000, 0x40],",
                 "  scratch: { window: [0x4002C800, 0x40] }\n  dspi0: { window: [0x4002C000, 0x40],")]
K64F_BESIDE_PIT = [("  dspi0: { window: [0x4002C000, 0x40],",
                    "  scratch: { window: [0x40037800, 0x40] }\n  dspi0: { window: [0x4002C000, 0x40],")]
K64F_UNRANGED = [("    ranges: [[0x40000000, 0x80000], [0x40080000, 0x7F000]]\n", "")]
K64F_LEDS = "# leds\n    accepts: [device_not_isolated, coarse_gate]\n"
K64F_LEDS_ISOLATED = (K64F_LEDS, "# leds\n    accepts: [device_not_isolated]\n")
K64F_SELECTS = [("chip_selects: [PTC4]", "chip_selects: [PTC4, PTD0]")]


def on_selects(devices, expect, names=None, board_edits=(), select="PTC4"):
    """The K64F SPI task serving a bus over `devices`, whose client names chip select `select`."""
    edits = [("    devices: [/raw/dspi0]\n", "    serves: /svc/spi\n    devices: %s\n" % devices),
             ("    devices: [/raw/gpio/1] # leds\n",
              "    devices: [/raw/gpio/1] # leds\n    uses: [{ path: /svc/spi, chip_selects: [%s] }]\n" % select)]
    platform_edits = ()
    if board_edits:
        platform_edits = (("mk64f/frdmk64f.yaml", board_edits),)
    return composed("frdmk64f.yaml", K64F_SYSTEM, edits, [("    devices: %s" % devices, rule) for rule in expect],
                    platform_edits=platform_edits, names=names, manifest=K64F_MANIFEST)


K64F_SHARED = ("stdout: kernel\n", "stdout: kernel\nshared:\n  - name: /shm/state\n    size: 16\n    cache: uncached\n")
K64F_CACHED = [("\ndata_cache: false\n", "\n")]
ARM64_SCRATCH = [("  gpio: { window", "  scratch: { window: [0x09020000, 0x100] }\n  gpio: { window")]
ARM64_UNCACHED = [("cores: { count", "data_cache: false\ncores: { count")]
# A bus master whose window is one whole page, which QEMU's machine has none of.
ARM64_DMA = [("  gpio: { window", "  dma: { window: [0x09020000, 0x1000], bus_master: true }\n  gpio: { window")]


def ARM64_DMA_BYTES(size):
    return ("ends: never\n", "ends: never\naccepts: [cached_incoherent]\ndma: { /raw/dma: %s }\n" % size)


ARM64_HOLDS_DMA = ("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/dma]\n    accepts: [bus_master]")
K64F_HOLDS_DMA = [("heap: 0\n", "heap: 0\naccepts: [bus_master, device_not_isolated, coarse_gate]\ndynamic_devices: [/raw/dma]\n"
                   "dma: { /raw/dma: 256 }\n")]
CACHED_ACCEPT = ("ends: never\n", "ends: never\naccepts: [cached_incoherent]\n")
C6_BANK = ("    maps: { /shm/state: rw }\n", "    maps: { /shm/state: rw }\n    accepts: [coarse_gate]\n")
K64F_UNENFORCED = mutate(K64F_MANIFEST, UNENFORCED)[0]
XMC_UNENFORCED = mutate(XMC_MANIFEST, UNENFORCED)[0]
# A region build whose seam states no unit: the kernel rounds and encodes at 16 bytes.
NO_UNIT = UNENFORCED + [("  smallest_window: 32\n", "  smallest_window: 16\n")]
K64F_NO_UNIT = mutate(K64F_MANIFEST, NO_UNIT)[0]
XMC_NO_UNIT = mutate(XMC_MANIFEST, NO_UNIT + [("window_rule: pow2", "window_rule: granule")])[0]
K64F_UNGUARDED = [("ends: never\n", "ends: never\naccepts: [no_protection]\n"),
                  ("[/raw/dspi0]\n    accepts: [device_not_isolated, coarse_gate]", "[/raw/dspi0]")]
XMC_ODD_REGION = [NO_PROTECTION, ("    size: 64\n", "    size: 0x41\n")]
# A heap past the arena: the link places it, below the arena.
HEAP = ("heap: 16384\n", "heap: 0x18000\n")
C6_FREE = C6_MANIFEST.replace("  free_regions: 5\n", "  free_regions: %d\n")
# Two watchers of blink, each reserving and self-granting a status block of its own.
C6_WATCHERS = [("    maps: { /shm/state: rw }\n",
                "    maps: { /shm/state: rw }\n"
                "  - name: first\n    program: first_main\n    stack: 1024\n    priority: 8\n    watches: [blink]\n"
                "  - name: second\n    program: second_main\n    stack: 1024\n    priority: 8\n    watches: [blink]\n")]
LP_PROTECTED = [("{ unit: none, privilege: false }",
                 "{ unit: pmp, granule: 8, covers_devices: true, memory_type: false }")]


def diagnostic_app(name, grants, expect):
    """The golden XMC system plus one task granting what the app `name` grants, which the SPI
    bus service's task already holds."""
    def scenario(root):
        path = golden(root, "xmc4800-relax.yaml")
        text = read(path)
        task = "\n  - name: %s\n    program: %s_main\n    stack: 2048\n    priority: 10\n%s" % (name, name, grants)
        write(path, text + task)
        first = text.count("\n") + 1
        expected = []
        for n, line in enumerate(task.split("\n")):
            for prefix, rule in expect:
                if line.startswith(prefix):
                    expected.append((path, first + n, rule, "task `spi0`"))
        return run_admit([path], root), expected
    scenario.__name__ = "diagnostic_app_%s" % name
    return scenario


def manifest_beside(root):
    path = os.path.join(os.path.dirname(root), "manifest.yaml")
    write(path, MANIFEST)
    return path


def unreadable_manifest(root):
    path = manifest_beside(root)
    with open(path, "wb") as stream:
        stream.write(b"version: \xff\n")
    return run_manifest([path]), [(path, 1, "form.unreadable")]


def manifest_broken_board(root):
    board = os.path.join(root, "xmc4800", "xmc4800-relax.yaml")
    write(board, read(board) + "colour: green\n")
    return run_manifest([manifest_beside(root)]), [(board, line_starting(board, "colour: "), "form.unknown-field")]


def manifest_missing_default(root):
    shutil.rmtree(os.path.join(os.path.dirname(root), "boards"))
    path = os.path.join(os.path.dirname(root), "manifest.yaml")
    write(path, mutate(MANIFEST, [MANIFEST_DEFAULT])[0])
    return run_manifest([path]), [(path, line_starting(path, "  composition: "), "manifest.default-unknown")]


def manifest_missing_chip(root):
    os.remove(os.path.join(root, "xmc4800", "chip.yaml"))
    path = manifest_beside(root)
    return run_manifest([path]), [(path, line_starting(path, "  chip: platform/"), "manifest.description-unknown")]


def edited_platform_beside(root):
    """A platform tree that would refuse, passed beside a manifest whose own descriptions admit."""
    manifest_path = os.path.join(os.path.dirname(root), "manifest.yaml")
    write(manifest_path, XMC_MANIFEST)
    edited = os.path.join(os.path.dirname(root), "edited")
    shutil.copytree(root, edited)
    chip = os.path.join(edited, "xmc4800", "chip.yaml")
    write(chip, mutate(read(chip), [(XMC_ARENA, XMC_ARENA.replace("size: 0x40000", "size: 0x4000"))])[0])
    return run_admit([golden(root, "xmc4800-relax.yaml")], edited, manifest_path), []


def table_limits(counts, fields, strings, names):
    """The XMC golden's table against narrower limits than the format's: every row past them is
    refused, each naming its row."""
    def scenario(root):
        path = golden(root, "xmc4800-relax.yaml")
        manifest_path = os.path.join(os.path.dirname(root), "manifest.yaml")
        write(manifest_path, MANIFESTS["xmc4800-relax.yaml"])
        with mock.patch.object(emit, "COUNT_LIMIT", counts), mock.patch.object(emit, "FIELD_LIMIT", fields), \
                mock.patch.object(emit, "STRINGS_LIMIT", strings):
            report, table = emit.table_of(path, manifest_path)
        line = line_starting(path, "version: ")
        return report.refusals, [(path, line, "encoding.table", name) for name in names]
    scenario.__name__ = "table_limits_%d_%d_%d" % (counts, fields, strings)
    return scenario


U0C1 = "    devices: [/raw/usic0/ch1]\n"

# The app and `health` each holding and watching a channel of USIC1.
XMC_BOTH_CHANNELS = [("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    devices: [/raw/usic1/ch0]\n    watches: [/raw/usic1/ch0]\n"),
                     ("    watches: [spi0, sensor]\n", "    devices: [/raw/usic1/ch1]\n    watches: [/raw/usic1/ch1]\n")]
# The app holding and watching USIC0's channel 1, the SPI program moved off it.
XMC_BESIDE_KERNEL = [("    devices: [/raw/usic0/ch1]\n    watches: [/dev/spi0]\n    lines: { irq: /raw/usic0/sr1 }\n",
                      "    devices: [/raw/usic1/ch0]\n    lines: { irq: /raw/usic1/sr0 }\n"),
                     ("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    devices: [/raw/usic0/ch1]\n    watches: [/raw/usic0/ch1]\n")]


def imx_sai5_line(number):
    """The imx8mp chip file with every source a 16-bit count reaches and SAI5 raising `number`."""
    return (("imx8mp/chip.yaml", [("count: { value: 160,", "count: { value: 0xFFFF,"),
                                  ("sai5: { window: [0x30C50000, 0x1000], lines: { shared: { number: 90, trigger: level } }",
                                   "sai5: { window: [0x30C50000, 0x1000], lines: { shared: { number: %d, trigger: level } }" % number)]),)


def amp_of(text, kernel_cores, ports, share, cache, slices, window):
    """`text`, a manifest, as node 0's build of a partition of two writes it."""
    return mutate(text, [("  kernel_cores: %d\n" % kernel_cores,
                          "  kernel_cores: 1\n  amp:\n    node: 0\n    nodes: 2\n"
                          "    ports: %s\n    share: %s\n    window_cache: %s\n    slices: %s\n    window: %s\n"
                          % (ports, share, cache, slices, window))])[0]


ARM64_AMP = amp_of(MANIFESTS["qemu-arm64.yaml"], 4, "[[0, 2], [1, 3], [1, 4]]", "0x200000", "uncached",
                   "[[0x40000000, 0x4000000], [0x44000000, 0x4000000]]", "[0x48000000, 0x400000]")
C6_AMP = amp_of(C6_MANIFEST, 1, "[[0, 2], [1, 3]]", "0x4000", "cached",
                "[[0x40800000, 0x3C000], [0x4083C000, 0x3C000]]", "[0x40878000, 0x8000]")
RP_MANIFEST = manifest_of("pizero2350", "rp2350", "armv7m", XMC_PROTECTION, 1, REGION_POOLS,
                          (960, 8192, 512, 8192))
RP_AMP = amp_of(RP_MANIFEST, 1, "[[0, 2], [1, 3]]", "0x4000", "cached",
                "[[0x20000000, 0x3C000], [0x2003C000, 0x3C000]]", "[0x20078000, 0x8000]")
# Each node's kernel driving one core, as one image per node does.
ARM64_AMP_ONE_CORE = mutate(ARM64_AMP, [("  cores: 4\n", "  cores: 1\n")])[0]
IMX_AMP = amp_of(manifest_of("imx8mp-evk", "imx8mp", "armv8a", XMC_PROTECTION.replace("enforced: true", "enforced: false"),
                             1, ARM64_POOLS, (2816, 12288, 4096, 20480)),
                 1, "[[0, 2], [1, 3]]", "0x10000", "uncached",
                 "[[0x40000000, 0x4000000], [0x44000000, 0x4000000]]", "[0x48000000, 0x20000]")
IMX_CACHED_AMP = mutate(IMX_AMP, [("    window_cache: uncached\n", "    window_cache: cached\n")])[0]
RP_CONSOLES = mutate(RP_AMP, [("    nodes: 2\n", "    nodes: 2\n    consoles: [/raw/uart1, none]\n")])[0]
RP_OWN_CONSOLE = [("stdout: kernel", "stdout: /svc/console"),
                  ("tasks:\n", "tasks:\n  - name: con\n    program: uart\n    stack: 4096\n    devices: [/raw/uart1]\n"
                   "    lines: { irq: /raw/console/irq }\n    serves: /svc/console\n    priority: 12\n")]

PING = """version: 1
board: %s
stdout: kernel
ends: main
heap: 0
%sshared:
  - name: /shm/book
    size: 64
    partition: true
tasks:
  - name: main
    program: ping_main
    stack: %d
    priority: 9
    uses: [/amp/3]
    maps: { /shm/book: rw }
"""

PONG = """version: 1
board: %s
stdout: kernel
ends: never
heap: 0
%sshared:
  - name: /shm/book
    size: 64
    partition: true
tasks:
  - name: serve
    program: serve_main
    stack: %d
    priority: 9
    serves: /amp/3
    maps: { /shm/book: rw }
"""

C6_ACCEPTS = "accepts: [no_protection, no_privilege_split]\n"
ARM64_PAIR = (PING % ("qemu-arm64", "", 8192), PONG % ("qemu-arm64", "", 8192))
C6_PAIR = (PING % ("esp32c6-wroom", C6_ACCEPTS, 1024), PONG % ("esp32c6-wroom", C6_ACCEPTS, 1024))
RP_PAIR = (PING % ("pizero2350", "", 1024), PONG % ("pizero2350", "", 1024))
# Every watcher holds the init's status block read-only.
RP_WATCHER = """version: 1
board: pizero2350
stdout: kernel
ends: main
heap: 0
tasks:
  - name: witness
    program: witness_main
    stack: 1024
    priority: 3
    ceiling: 9
    restart: { max: 1 }
  - name: main
    program: main
    stack: 1024
    priority: 2
    ceiling: 9
    watches: [witness]
"""
IMX_PAIR = (PING % ("imx8mp-evk", "cluster: a53\naccepts: [no_protection]\n", 8192),
            PONG % ("imx8mp-evk", "cluster: m7\naccepts: [no_protection]\n", 8192))
# All a composition can accept.
IMX_ACCEPT = [("accepts: [no_protection]", "accepts: [no_protection, cached_incoherent]")]
# Two qemu-arm64 nodes on one coherent cluster over a cached share, node 0 holding a bus master.
ARM64_CACHED_AMP = mutate(ARM64_AMP, [("    window_cache: uncached\n", "    window_cache: cached\n")])[0]
ARM64_MASTER = [("    maps: { /shm/book: rw }\n", "    maps: { /shm/book: rw }\n    devices: [/raw/dma]\n"
                 "    accepts: [bus_master]\n")]
ARM64_DMA_CHIP = [("virt_arm64/chip.yaml", ARM64_DMA)]
ARM64_ACCEPT = ("shared:\n", "accepts: [cached_incoherent]\nshared:\n")


def accepting(*names):
    return ("shared:\n", "accepts: [%s]\nshared:\n" % ", ".join(names))


def with_authority(names):
    return ("    maps: { /shm/book: rw }\n", "    maps: { /shm/book: rw }\n    authority: [%s]\n" % names)


RUN_TIME_MASTER = with_authority("memory, tasks, bus_master")
MEMORY_ALONE = with_authority("memory, tasks")
MASTER_ALONE = with_authority("tasks, bus_master")
# The emulated RV64 pair, and a pair of the CV1800B's two cores, whose locked PMP entries hold each node.
RV64_AMP = amp_of(RV64_MANIFEST, 1, "[[0, 2], [1, 3]]", "0x200000", "cached",
                  "[[0x80000000, 0x2000000], [0x82000000, 0x1C00000]]", "[0x83C00000, 0x400000]")
RV64_CONSOLES = mutate(RV64_AMP, [("    nodes: 2\n", "    nodes: 2\n    consoles: [/raw/uart0, none]\n")])[0]
RV64_PAIR = (PING % ("qemu-riscv64", "", 8192), PONG % ("qemu-riscv64", "", 8192))
DUO_MANIFEST = manifest_of("milkv-duo", "cv1800b", "rv64imac",
                           TRANSLATING.replace("thread_windows: 4", "thread_windows: 8"), 1, ARM64_POOLS, (2304, 12288, 4096, 20480))
DUO_AMP = amp_of(DUO_MANIFEST, 1, "[[0, 2], [1, 3]]", "0x100000", "uncached",
                 "[[0x80000000, 0x2000000], [0x82000000, 0x1E00000]]", "[0x83E00000, 0x200000]")
DUO_CONSOLES = mutate(DUO_AMP, [("    nodes: 2\n", "    nodes: 2\n    consoles: [/raw/uart0, none]\n")])[0]
DUO_THREE = mutate(DUO_CONSOLES, [("    nodes: 2\n    consoles: [/raw/uart0, none]\n", "    nodes: 3\n    consoles: [/raw/uart0, none, none]\n"),
                                  ("[0x82000000, 0x1E00000]]", "[0x82000000, 0x1000000], [0x83000000, 0xE00000]]")])[0]
DUO_PAIR = (PING % ("milkv-duo", "", 8192), PONG % ("milkv-duo", "", 8192))

# UART1 and I2C0, which the board wires to the same two pins.
DUO_SHARED_PINS = """version: 1
board: milkv-duo
stdout: kernel
ends: never
heap: 0
tasks:
  - name: bus
    program: bus_main
    stack: 8192
    priority: 9
    ceiling: 9
    devices: [/raw/i2c0]
    accepts: [bus_master]
  - name: port
    program: port_main
    stack: 8192
    priority: 9
    ceiling: 9
    devices: [/raw/uart1]
"""


# The pads open to every node, as no chip file states them, so that a closed node may hold pins.
DUO_PADS_OPEN = ("cv1800b/chip.yaml", [("    - mailbox\n", "    - mailbox\n    - pinmux\n    - rtc_io\n")])


def duo_unswitched(*names):
    """The edit of the CV1800B's chip file that leaves out what switches the devices `names`, so that a closed node
    may hold them."""
    with open(os.path.join(PLATFORM, "cv1800b", "chip.yaml"), encoding="utf-8") as stream:
        lines = [line for line in stream if line.split(":")[0].strip() in names and "switched_by" in line]
    if len(lines) != len(names):
        raise AssertionError("%d of %s state a `switched_by` on one line" % (len(lines), names))
    return ("cv1800b/chip.yaml", [(line, re.sub(r" switched_by: \{[^}]*\},", "", line)) for line in lines])


# A node closed to every device but its own.
CLOSED = ("heap: 0\n", "heap: 0\nown_devices_only: true\n")


def panic_led(name):
    return ("heap: 0\n", "panic_led: %s\nheap: 0\n" % name)


def on_duo(node0, node1, expect, names=None, platform_edits=(), manifest=DUO_CONSOLES, paths=None, closed=False):
    """A pair on the CV1800B, each node's one task with the lines given after its crossing, node 1's
    standard output through node 0 and node 1 `closed` to every device but its own."""
    edits = {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    serves: /amp/2\n" + (node0 or ""))],
             1: [("stdout: kernel", "stdout: /amp/2"), ("    serves: /amp/3\n", "    serves: /amp/3\n" + (node1 or ""))]}
    if closed:
        edits[1].append(CLOSED)
    return partitioned("duo", DUO_PAIR, edits, expect, manifest, platform_edits, names=names, paths=paths)


FAR_STDOUT = {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    serves: /amp/2\n")],
              1: [("stdout: kernel", "stdout: /amp/2")]}
SPARE = ("    maps: { /shm/book: rw }\n", "    maps: { /shm/book: rw }\n  - name: spare\n    program: spare_main\n"
         "    stack: 8192\n    priority: 8\n    serves:  /amp/3\n")
C6_HP_SMALL = [("regions: { value: 16,", "regions: { value: 2,")]
# The HP gate fronting less than timg1.
C6_HP_NARROW = [("ranges: [[0x60000000, 0xB0000]]", "ranges: [[0x60000000, 0x9000]]")]
# A node's one task watching `paths`, written behind `after`.
def watching(paths, after="    uses: [/amp/3]\n"):
    return (after, after + "    watches: [%s]\n" % paths)


# Two UART0 instances one ACCESSCTRL register assigns.
RP_UART_REPEAT = [("    window: [0x40070000, 0x4000]\n    gate_register: 0xA0\n",
                   "    window: [0x40070000, 0x4000]\n    count: 2\n    stride: 0x4000\n    gate_register: 0xA0\n"),
                  ('    lines: { irq: { number: 33, trigger: level, ref: "Table 95 System-level interrupts, p.82" } }\n', "")]
# A node composition with neither crossing nor partition region.
LONE = [("shared:\n  - name: /shm/book\n    size: 64\n    partition: true\n", ""),
        ("    uses: [/amp/3]\n", ""), ("    maps: { /shm/book: rw }\n", "")]
# The arm64 node 0 holding its crossing and no partition region, and the build of a shared image,
# whose peers run no kernel.
ARM64_CROSSING_ONLY = [("shared:\n  - name: /shm/book\n    size: 64\n    partition: true\n", ""),
                       ("    maps: { /shm/book: rw }\n", "")]
def with_cache(cache):
    return ("    partition: true\n", "    cache: %s\n    partition: true\n" % cache)


LOCAL = ("    partition: true\n", "    cache: cached\n")
ARM64_AMP3 = mutate(ARM64_AMP, [("    nodes: 2\n", "    nodes: 3\n"),
                                ("[[0x40000000, 0x4000000], [0x44000000, 0x4000000]]",
                                 "[[0x40000000, 0x4000000], [0x44000000, 0x4000000], [0x48000000, 0x4000000]]"),
                                ("[0x48000000, 0x400000]", "[0x4C000000, 0x400000]")])[0]
# Node 0's console driver holding the node's console UART and serving its stdout.
OWN_CONSOLE = [("stdout: kernel", "stdout: /svc/console"),
               ("tasks:\n", "tasks:\n  - name: con\n    program: uart\n    stack: 4096\n    devices: [/raw/uart0]\n"
                "    lines: { irq: /raw/uart0/global }\n    serves: /svc/console\n    priority: 12\n")]
ARM64_CONSOLES = mutate(ARM64_AMP, [("    nodes: 2\n", "    nodes: 2\n    consoles: [/raw/uart0, /raw/uart1]\n")])[0]
ARM64_NONE1 = ARM64_CONSOLES.replace("[/raw/uart0, /raw/uart1]", "[/raw/uart0, none]")
ARM64_NONE0 = ARM64_CONSOLES.replace("[/raw/uart0, /raw/uart1]", "[none, /raw/uart1]")
# Node 0's standard output through node 1's `serve`, and node 1's through node 0's port 2.
STDOUT_LOOP = {0: [("stdout: kernel", "stdout: /amp/3")] + FAR_STDOUT[0], 1: FAR_STDOUT[1]}
# Node 2's standard output through node 1's `serve`, node 1's through node 0's port 2.
STDOUT_CHAIN = {0: FAR_STDOUT[0], 1: FAR_STDOUT[1], 2: [("stdout: kernel", "stdout: /amp/3")]}
ARM64_CHAIN = mutate(ARM64_AMP3, [("    nodes: 3\n", "    nodes: 3\n    consoles: [/raw/uart0, none, none]\n")])[0]
ARM64_SHARED = mutate(ARM64_AMP, [("    window_cache: uncached\n", "    window_cache: uncached\n    image: shared\n")])[0]
ARM64_AMP_OWNER1 = mutate(ARM64_AMP, [("    nodes: 2\n", "    nodes: 2\n    reset_owner: 1\n")])[0]
BOOTLOADER = ("    maps: { /shm/book: rw }\n", "    maps: { /shm/book: rw }\n    authority: [system, bootloader]\n")


def partitioned(name, texts, edits, expect, manifest, platform_edits=(), paths=None, names=None):
    """Node compositions written beside the golden ones and admitted together against `manifest`,
    node 0's. `edits` maps a node to its (old, new) list; `expect` names each refusal as (node, the
    prefix of its line, rule), a node of None naming the manifest's first line, and `names` is text
    every refusal's message carries."""
    def scenario(root):
        for target, target_edits in platform_edits:
            target_path = os.path.join(root, target)
            write(target_path, mutate(read(target_path), target_edits)[0])
        written = []
        for k, text in enumerate(texts):
            path = golden(root, "%s-node%d.yaml" % (name, k))
            write(path, mutate(text, edits.get(k, []))[0])
            written.append(path)
        manifest_path = os.path.join(os.path.dirname(root), "manifest.yaml")
        write(manifest_path, manifest)
        expected = []
        for k, prefix, rule in expect:
            if k is None:
                found = (manifest_path, 1, rule)
            else:
                found = (written[k], line_starting(written[k], prefix), rule)
            if names is not None:
                found = found + (names,)
            expected.append(found)
        if paths is not None:
            return paths(written, manifest_path), expected
        report, found = partition.admit_partition(written, manifest_path)
        return report.refusals, expected
    scenario.__name__ = "partitioned_%s" % name
    return scenario


def single_emit(written, manifest_path):
    report, texts = emit.emit_system(written[0], manifest_path)
    return report.refusals


def three_nodes(written, manifest_path):
    report, found = partition.admit_partition(written + [written[1]], manifest_path)
    return report.refusals


I2C_ROW = "    device: /raw/dspi0\n    pins: { scl: PTD1, sda: PTD2 }\n"


def on_i2c(use, rules, names=None, devices="[/raw/dspi0]", program="bus_main"):
    """`program` serving /svc/bus over `devices` of a K64F whose `/raw/dspi0` is its /dev/i2c0, and whose other board
    device a task may hold is the GPIO port /raw/gpio/1. `rules` are those the use `use` is refused under."""
    edits = [("    program: spi_main\n", "    program: %s\n    serves: /svc/bus\n" % program),
             ("    devices: [/raw/dspi0]\n", "    devices: %s\n" % devices),
             ("    devices: [/raw/gpio/1] # leds\n", "    devices: [/raw/gpio/3] # leds\n    uses: [%s]\n" % use)]
    platform_edits = (("mk64f/chip.yaml", K64F_I2C),
                      ("mk64f/frdmk64f.yaml", [("  /dev/spi0:\n" + K64F_SPI_ROW, "  /dev/i2c0:\n" + I2C_ROW)]))
    return composed("frdmk64f.yaml", K64F_SYSTEM, edits, [("    uses: ", rule) for rule in rules],
                    platform_edits=platform_edits, names=names, manifest=K64F_MANIFEST)


I2C_USE = "{ path: /svc/bus, addresses: [0x68], rights: [read, write] }"
CHIP_SELECT_USE = "{ path: /svc/bus, chip_selects: [none], rights: [transfer] }"

SCENARIOS = [
    (None, board_device(I2C_ROW, [])),
    (None, board_device(K64F_SPI_ROW, [], name="/dev/spi0")),
    (None, board_device(K64F_SPI_ROW + "  /dev/spi1:\n" + K64F_SPI_ROW, [], chip_edits=[], name="/dev/spi0")),
    # A device row spends no pin, so rows on two devices may name one chip select.
    (None, board_device(K64F_SPI_ROW + "  /dev/spi1:\n    device: /raw/dspi1\n    chip_selects: [PTC4]\n", [],
                        chip_edits=[K64F_DSPI1], name="/dev/spi0")),
    (None, board_device("    device: /raw/uart1\n", [], chip_edits=[], name="/dev/uart1")),
    ("form.path", board_device(I2C_ROW, [("  i2c0:", "form.path", "is a path, which begins with `/`")], name="i2c0")),
    ("board.device-class", board_device(I2C_ROW, [("  /dev/foo0:", "board.device-class", "is named for no class")],
                                        name="/dev/foo0")),
    ("board.device-class", board_device(I2C_ROW, [("  /svc/i2c0:", "board.device-class", "is named for no class")],
                                        name="/svc/i2c0")),
    ("board.device-class", board_device(I2C_ROW, [("    device: ", "board.device-class",
                                                   "is of class `i2c` on `/raw/dspi0`, which its chip lists as `spi`")],
                                        chip_edits=[K64F_PAD])),
    ("board.device-class", board_device(K64F_SPI_ROW, [("    device: ", "board.device-class",
                                                        "is of class `spi` on `/raw/dspi0`, which its chip lists as `uart`")],
                                        chip_edits=[(K64F_CLASSES, "classes: { uart: [] }")], name="/dev/spi0")),
    ("board.device-class", board_device("    device: /raw/lptmr0\n", [("    device: ", "board.device-class",
                                                                      "on `/raw/lptmr0`, whose chip entry lists no class")],
                                        chip_edits=[], name="/dev/uart1")),
    ("board.pin-reused", board_device(K64F_SPI_ROW.replace("PTD2", "PTD1"),
                                      [("    pins: ", "board.pin-reused", "is `PTD1`, which device `/dev/spi0` pin")],
                                      chip_edits=[], name="/dev/spi0")),
    # PTB21 is the blue LED's too, which a row may name, once.
    (None, board_device(K64F_SPI_ROW.replace("[PTC4]", "[PTB21]"), [], chip_edits=[], name="/dev/spi0")),
    ("board.pin-reused", board_device(K64F_SPI_ROW.replace("[PTC4]", "[PTB21, PTB21]"),
                                      [("    chip_selects: ", "board.pin-reused",
                                        "is `PTB21`, which device `/dev/spi0` chip select")],
                                      chip_edits=[], name="/dev/spi0")),
    ("board.pin-reused", board_device(K64F_SPI_ROW + "  /dev/spi1:\n    device: /raw/dspi1\n    chip_selects: [PTC4, PTC4]\n",
                                      [("    chip_selects: [PTC4, PTC4]", "board.pin-reused",
                                        "is `PTC4`, which device `/dev/spi1` chip select")],
                                      chip_edits=[K64F_DSPI1], name="/dev/spi0")),
    ("form.inapplicable", board_device("    device: /raw/uart1\n    chip_selects: [PTC4]\n",
                                       [("    chip_selects: ", "form.inapplicable", "is of class `uart`, which has no chip select")],
                                       chip_edits=[], name="/dev/uart1")),
    ("board.pin-signal", board_device("    device: /raw/dspi0\n    pins: { scl: PTD1 }\n",
                                      [("    pins: ", "board.pin-signal",
                                        "leave out `sda`, and the device takes `scl`, `sda`")])),
    ("board.pin-signal", board_device("    device: /raw/dspi0\n    pins: { scl: PTD1, sda: PTD2, smba: PTD3 }\n",
                                      [("    pins: ", "board.pin-signal",
                                        "name `smba`, and the device takes `scl`, `sda`")])),
    ("form.type", board_device("    device: /raw/dspi0\n    pins: [PTD1, PTD2]\n", [("    pins: ", "form.type", "must be a mapping")])),
    # A UART's pins by role, RTS and CTS where the board wires them.
    (None, uart_device("{ tx: PTC4, rx: PTC3 }", [])),
    (None, uart_device("{ tx: PTC4, rx: PTC3, cts: PTC2 }", [])),
    (None, uart_device("{ tx: PTE0, rx: { pin: PTE1, pull: up }, rts: PTE3, cts: PTE2 }", [])),
    (None, uart_device("{ tx: PTC4 }", [])),
    (None, uart_device("{ rx: PTC3 }", [])),
    ("board.pin-signal", uart_device("{ tx: PTC4, ri: PTC3 }", [("    pins: ", "board.pin-signal",
                                                                 "name `ri`, and the device takes `tx`, `rx`, `rts`, `cts`")])),
    ("board.pin-signal", pad_row("rx72m/rx72m", "/raw/sci6", "{ tx: PB1, rx: PB0, rts: PB2, cts: PJ3 }",
        "wire `rts` and `cts`, which are one signal of the device, `sci6.ctsrts`", rule="board.pin-signal")),
    ("board.pin-signal", uart_device("{ tx: PTC3, rx: PTC4 }",
                                     [("    pins: ", "board.pin-signal", "`PTC3` carries `uart1.rx`, not `uart1.tx`"),
                                      ("    pins: ", "board.pin-signal", "`PTC4` carries `uart1.tx`, not `uart1.rx`")])),
    ("board.pin-function", uart_device("{ tx: PTB17, rx: PTC3 }",
                                       [("    pins: ", "board.pin-function", "`PTB17` has no function of `uart1`")])),
    # What a pad cannot do, each setting on a chip or a pin that lacks it.
    (None, pad_row("mk64f/frdmk64f", "/raw/uart1", "{ tx: { pin: PTC4, pull: up, open_drain: true, drive: 1, slew: 1 }, rx: PTC3 }")),
    ("board.pad-setting", pad_row("mk64f/frdmk64f", "/raw/uart1", "{ tx: { pin: PTC4, pull: keeper }, rx: PTC3 }",
        "states `pull: keeper`, and on chip `mk64f` that pad takes `pull` none, up, down alone")),
    ("board.pad-setting", pad_row("mk64f/frdmk64f", "/raw/uart1", "{ tx: { pin: PTC4, drive: 2 }, rx: PTC3 }",
        "that pad takes `drive` 0, 1 alone")),
    ("board.pad-setting", pad_row("mk64f/frdmk64f", "/raw/uart1", "{ tx: { pin: PTC4, slew: 2 }, rx: PTC3 }",
        "that pad takes `slew` 0, 1 alone")),
    ("board.pad-setting", pad_row("mk64f/frdmk64f", "/raw/uart1", "{ tx: { pin: PTC4, speed: 1 }, rx: PTC3 }",
        "that pad has no `speed` to set")),
    ("form.type", pad_row("mk64f/frdmk64f", "/raw/uart1", "{ tx: { pin: PTC4, open_drain: 1 }, rx: PTC3 }",
        "`open_drain`", rule="form.type")),
    ("form.name", pad_row("mk64f/frdmk64f", "/raw/uart1", "{ tx: { pin: PTC4, pull: high }, rx: PTC3 }",
        "`pull`", rule="form.name")),
    ("form.unknown-field", pad_row("mk64f/frdmk64f", "/raw/uart1", "{ tx: { pin: PTC4, bias: up }, rx: PTC3 }",
        "has no field `bias`", rule="form.unknown-field")),
    (None, pad_row("stm32f411/blackpill", "/raw/usart2", "{ tx: { pin: PA2, pull: down, open_drain: true, speed: 3 }, rx: PA3 }")),
    ("board.pad-setting", pad_row("stm32f411/blackpill", "/raw/usart2", "{ tx: { pin: PA2, speed: 4 }, rx: PA3 }",
        "that pad takes `speed` 0, 1, 2, 3 alone")),
    ("board.pad-setting", pad_row("stm32f411/blackpill", "/raw/usart2", "{ tx: { pin: PA2, drive: 1 }, rx: PA3 }",
        "that pad has no `drive` to set")),
    ("board.pad-setting", pad_row("stm32f411/blackpill", "/raw/usart2", "{ tx: { pin: PA2, pull: keeper }, rx: PA3 }",
        "that pad takes `pull` none, up, down alone")),
    (None, pad_row("rx72m/rx72m", "/raw/sci6", "{ tx: { pin: PB1, drive: 2, open_drain: true }, rx: { pin: PB0, pull: up } }")),
    ("board.pad-setting", pad_row("rx72m/rx72m", "/raw/sci6", "{ tx: PB1, rx: { pin: PB0, pull: down } }",
        "that pad takes `pull` none, up alone")),
    ("board.pad-setting", pad_row("rx72m/rx72m", "/raw/riic1", "{ scl: { pin: P21, drive: 0 }, sda: P20 }",
        "pin `scl` `P21` states `drive: 0`, and on chip `rx72m` that pad takes `drive` 1, 2 alone")),
    ("board.pad-setting", pad_row("rx72m/rx72m", "/raw/riic0", "{ scl: { pin: P12, slew: 1 }, sda: P13 }",
        "that pad has no `slew` to set")),
    ("board.pad-setting", pad_row("rx72m/rx72m", "/raw/sci1", "{ tx: { pin: P16, drive: 2 }, rx: P15 }",
        "that pad takes `drive` 1 alone")),
    (None, pad_row("xmc4800/xmc4800-relax", "/raw/usic0/ch0", "{ tx: { pin: P1.5, drive: 5, open_drain: true }, rx: { pin: P1.4, pull: up } }")),
    ("board.pad-setting", pad_row("xmc4800/xmc4800-relax", "/raw/usic0/ch0", "{ tx: { pin: P1.5, drive: 2 }, rx: P1.4 }",
        "that pad takes `drive` 0, 1, 4, 5 alone")),
    ("board.pad-setting", pad_row("xmc4800/xmc4800-relax", "/raw/usic0/ch0", "{ tx: { pin: P1.5, pull: up }, rx: P1.4 }",
        "a pin at `alt2` is an output and has no `pull` to set")),
    ("board.pad-setting", pad_row("xmc4800/xmc4800-relax", "/raw/usic0/ch0", "{ tx: P1.5, rx: { pin: P1.4, open_drain: true } }",
        "a pin at `in` is an input and has no `open_drain` to set")),
    (None, pad_row("esp32/esp32-wroom", "/raw/uart2", "{ tx: { pin: GPIO4, drive: 3, open_drain: true }, rx: { pin: GPIO34, pull: none } }")),
    ("board.pad-setting", pad_row("esp32/esp32-wroom", "/raw/uart2", "{ tx: GPIO4, rx: { pin: GPIO34, pull: up } }",
        "that pad has no `pull` to set")),
    ("board.pad-setting", pad_row("esp32/esp32-wroom", "/raw/uart2", "{ tx: GPIO4, rx: { pin: GPIO34, drive: 1 } }",
        "that pad has no `drive` to set")),
    ("board.pin-function", pad_row("esp32/esp32-wroom", "/raw/uart2", "{ tx: GPIO34, rx: GPIO4 }",
        "`GPIO34` has no function of `uart2`", rule="board.pin-function")),
    (None, pad_row("esp32c6/esp32c6-wroom", "/raw/uart1", "{ tx: { pin: GPIO4, drive: 0 }, rx: { pin: GPIO5, pull: up }, cts: GPIO6 }")),
    ("board.pad-setting", pad_row("esp32c6/esp32c6-wroom", "/raw/uart1", "{ tx: { pin: GPIO4, slew: 1 }, rx: GPIO5 }",
        "that pad has no `slew` to set")),
    ("board.pad-setting", pad_row("esp32c6/esp32c6-wroom", "/raw/uart1", "{ tx: { pin: GPIO4, pull: keeper }, rx: GPIO5 }",
        "that pad takes `pull` none, up, down alone")),
    (None, pad_row("imxrt1062/teensy41", "/raw/lpuart6", "{ tx: { pin: GPIO_AD_B0_02, pull: up_22k, open_drain: true, drive: 7, slew: 1, speed: 3 }, rx: GPIO_AD_B0_03 }")),
    ("board.pad-setting", pad_row("imxrt1062/teensy41", "/raw/lpuart6", "{ tx: { pin: GPIO_AD_B0_02, drive: 8 }, rx: GPIO_AD_B0_03 }",
        "that pad takes `drive` 0, 1, 2, 3, 4, 5, 6, 7 alone")),
    ("board.pad-setting", pad_row("imxrt1062/teensy41", "/raw/lpuart6", "{ tx: { pin: GPIO_AD_B0_02, pull: down_22k }, rx: GPIO_AD_B0_03 }",
        "that pad takes `pull` none, keeper, down, up, up_47k, up_22k alone")),
    (None, pad_row("imx8mp/imx8mp-evk", "/raw/uart2", "{ tx: { pin: UART2_TXD, pull: down, open_drain: true, drive: 3, slew: 1 }, rx: UART2_RXD }")),
    ("board.pad-setting", pad_row("imx8mp/imx8mp-evk", "/raw/uart2", "{ tx: { pin: UART2_TXD, drive: 4 }, rx: UART2_RXD }",
        "that pad takes `drive` 0, 1, 2, 3 alone")),
    ("board.pad-setting", pad_row("imx8mp/imx8mp-evk", "/raw/uart2", "{ tx: { pin: UART2_TXD, speed: 0 }, rx: UART2_RXD }",
        "that pad has no `speed` to set")),
    (None, pad_row("rp2040/picopi", "/raw/uart1", "{ tx: { pin: GPIO4, pull: keeper, open_drain: false, drive: 3, slew: 1 }, rx: GPIO5, rts: GPIO7, cts: GPIO6 }")),
    ("board.pad-setting", pad_row("rp2040/picopi", "/raw/uart1", "{ tx: { pin: GPIO4, open_drain: true }, rx: GPIO5, rts: GPIO7, cts: GPIO6 }",
        "that pad has no `open_drain` to set")),
    (None, pad_row("rp2350/pizero2350", "/raw/uart0", "{ tx: { pin: GPIO2, pull: up }, rx: GPIO3 }")),
    ("board.pad-setting", pad_row("rp2350/pizero2350", "/raw/uart0", "{ tx: { pin: GPIO2, open_drain: true }, rx: GPIO3 }",
        "that pad has no `open_drain` to set")),
    (None, pad_row("sam3x8e/due", "/raw/uart", "{ tx: { pin: PA9, open_drain: true }, rx: { pin: PA8, pull: none } }")),
    ("board.pad-setting", pad_row("sam3x8e/due", "/raw/uart", "{ tx: PA9, rx: { pin: PA8, pull: down } }",
        "that pad takes `pull` up, none alone")),
    ("board.pad-setting", pad_row("sam3x8e/due", "/raw/uart", "{ tx: { pin: PA9, drive: 1 }, rx: PA8 }",
        "that pad has no `drive` to set")),
    ("board.pin-signal", board_device("    device: /raw/dspi0\n    pins: { scl: PTD2, sda: PTD1 }\n",
                                      [("    pins: ", "board.pin-signal", "`PTD2` carries `dspi0.sout`, not `dspi0.sck`"),
                                       ("    pins: ", "board.pin-signal", "`PTD1` carries `dspi0.sck`, not `dspi0.sout`")])),
    (None, gpio_device("/raw/gpio/2", "[{ pin: PTC1, pull: up }, PTC2]", [])),
    (None, gpio_device("/raw/gpio/2", "[{ pin: PTC1, open_drain: true, drive: 1 }]", [])),
    ("form.missing", board_device("    device: /raw/gpio/2\n", [("    device: /raw/gpio/2", "form.missing", "needs `pins`")],
                                  chip_edits=[], name="/dev/gpio1")),
    ("form.missing", gpio_device("/raw/gpio/2", "[]", [("form.missing", "list none, and the device is the pins it drives")])),
    ("board.device-class", gpio_on_the_kernels_half),
    ("board.pin-function", gpio_device("/raw/gpio/2", "[PTC1, PTD1]", [
        ("board.pin-function", "`PTD1` is a pin of `/raw/gpio/3`, not of `/raw/gpio/2`")])),
    ("board.pin-not-gpio", gpio_device("/raw/gpio/2", "[PTC1]", [("board.pin-not-gpio", "`PTC1` has no `gpio` function")],
                                       [("bits: [0x3F0FFFFF, 0x00FF3FFF, 0x000FFFFF,", "bits: [0x3F0FFFFF, 0x00FF3FFF, 0x000FFFFD,")])),
    ("board.pad-setting", gpio_device("/raw/gpio/2", "[{ pin: PTC1, pull: keeper }]", [
        ("board.pad-setting", "takes `pull` none, up, down alone")])),
    ("board.device-class", board_device("    device: /raw/uart1\n    pins: [PTC4]\n",
                                        [("    device: /raw/uart1", "board.device-class", "is of class `gpio` on `/raw/uart1`")],
                                        chip_edits=[], name="/dev/gpio1")),
    ("board.pin-function", gpio_ports_apart),
    ("form.missing", board_device("    device: /raw/dspi0\n",
                                  [("    device: ", "form.missing", "needs `pins`: `scl`, `sda`")])),
    ("form.unknown-field", board_device("    device: /raw/dspi0\n    protocol: i2c\n    pins: { scl: PTD1, sda: PTD2 }\n",
                                        [("    protocol: ", "form.unknown-field", "has no field `protocol`")])),
    ("form.inapplicable", board_device(I2C_ROW + "    chip_selects: [PTC4]\n",
                                       [("    chip_selects: ", "form.inapplicable", "has no chip select")])),
    ("form.unreadable", unreadable_manifest),
    ("form.unknown-field", manifest_broken_board),
    ("manifest.description-unknown", manifest_missing_chip),
    ("manifest.default-unknown", manifest_missing_default),
    ("form.documents", no_document),
    ("form.layout", stray_file),
    ("form.layout", nested_chip),
    ("form.layout", deep_board),
    ("form.layout", missing_path),
    ("form.unreadable", unreadable_file),
    ("board.chip-unreadable", unreadable_chip),
    ("board.chip-folder", chip_folder),
    ("board.name-collision", board_collision),
    ("form.unknown-field", board_alone_broken_chip),
    ("board.pin-function", console_on_instance),
    ("board.pin-not-gpio", without_gpio("stm32f411/chip.yaml", [f411_ports(d="0xEFFF"), ("\npins:\n", "\npins:\n  PD12: {}\n")],
                                        "stm32f411/f411disco.yaml", "  ld4: ", also="  /dev/gpio0: ")),
    ("board.pin-not-gpio", without_gpio("stm32f411/chip.yaml", [f411_ports(e="0xFFF7"), ("\npins:\n", "\npins:\n  PE3: {}\n")],
                                        "stm32f411/f411disco.yaml", "    chip_select: ", also="    chip_selects: ")),
    ("board.pin-not-gpio", without_gpio("mk64f/chip.yaml", [("0x000FFFFF, 0x0000FFFF,", "0x000FFFEF, 0x0000FFFF,")],
                                        "mk64f/frdmk64f.yaml", "    chip_selects: ")),
    ("board.pin-not-gpio", without_gpio("stm32f411/chip.yaml", [f411_ports(a="0xFFFB")],
                                        "stm32f411/f411disco.yaml", "  pins: { tx", "PA2")),
    ("board.pin-not-gpio", without_gpio("esp32/chip.yaml", [("[0xFF0EFFFFFF]", "[0xFF0EFFFFBF]")],
                                        "esp32/esp32-wroom.yaml", "  GPIO6: ", "GPIO6")),
    ("form.layout", absent_composition),
    ("form.unreadable", unreadable_composition),
    ("form.unreadable", unreadable_board),
    ("name.board-ambiguous", ambiguous_board),
    ("form.unknown-field", broken_board),
    (None, on_imx([], [])),
    ("form.missing", on_imx([("cluster: a53\n", "")], [("version: ", "form.missing")])),
    ("name.cluster-unknown", on_imx([("cluster: a53", "cluster: m4")], [("cluster: ", "name.cluster-unknown")])),
    ("name.cluster-unknown", on_imx([("cluster: a53", "cluster: m4\nboot: { psci_el1: smc }")],
                                    [("cluster: ", "name.cluster-unknown")])),
    ("name.device-unknown", on_imx([("[/raw/sai5, /raw/sai6]", "[/raw/sai5, /raw/sai6, /raw/mu1_b]")],
                                   [("    devices: ", "name.device-unknown")])),
    ("ownership.kernel", on_imx([("[/raw/sai5, /raw/sai6]", "[/raw/sai5, /raw/sai6, /raw/mu1_a]")],
                                [("    devices: ", "ownership.kernel")])),
    (None, on_rx([], [])),
    (None, on_c6([("    devices: [/raw/gpio]", "    devices: [/raw/gpio, /raw/rmt]")], [])),
    ("encoding.bus-master", on_c6([("    devices: [/raw/gpio]", "    devices: [/raw/gpio, /raw/gdma]\n    authority: [bus_master]")],
                                       [("    devices: ", "encoding.bus-master")])),
    (None, on_c6([("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/uart1]\n")], [])),
    ("ownership.device", on_c6([("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/gpio]\n")], [("dynamic_devices: ", "ownership.device")])),
    ("ownership.console", on_c6([("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/uart0]\n")], [("dynamic_devices: ", "ownership.console")])),
    ("encoding.bus-master", on_c6([("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/gdma]\n")], [("dynamic_devices: ", "encoding.bus-master")])),
    ("ownership.kernel", on_c6([("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/lp_tee]\n")], [("dynamic_devices: ", "ownership.kernel")])),
    ("name.device-unknown", on_c6([("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/uart9]\n")], [("dynamic_devices: ", "name.device-unknown")])),
    ("form.duplicate-entry", on_c6([("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/uart1, /raw/uart1]\n")], [("dynamic_devices: ", "form.duplicate-entry")])),
    (None, on_c6([("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/uart1]\n"),
                  ("accepts: [no_protection, no_privilege_split]",
                   "accepts: [no_protection, no_privilege_split, coarse_gate]")], [])),
    (None, on_f411([], [])),
    ("enforcement.bus-master", on_f411([F411_DMA], [("dynamic_devices: ", "enforcement.bus-master")],
                                       names="the composition's `dynamic_devices` holds `/raw/dma1`")),
    (None, on_f411([F411_DMA, F411_BUS_MASTER], [])),
    (None, on_f411([("heap: 8192\n", "heap: 8192\ndynamic_devices: [/raw/usart1]\n")], [])),
    ("ownership.kernel", on_f411([("heap: 8192\n", "heap: 8192\ndynamic_devices: [/raw/gpio/3]\n")],
                                 [("dynamic_devices: ", "ownership.kernel")], names="through `/raw/gpio_data/3`")),
    ("form.scope", on_f411([F411_BUS_MASTER], [("accepts: ", "form.scope")])),
    # A device's DMA memory comes off the arena before the tasks' ranges and stacks are held to it.
    (None, on_f411([F411_HOLDS_DMA("0x10000"), F411_BUS_MASTER], [])),
    (None, on_f411([F411_RAM_BYTES], [])),
    ("supply.arena", on_f411([F411_HOLDS_DMA("0x10000"), F411_BUS_MASTER, F411_RAM_BYTES], [("version: ", "supply.arena")],
                             names="device `/raw/dma1` 0x10000")),
    ("supply.dma", on_f411([F411_HOLDS_DMA("0x40000"), F411_BUS_MASTER], [("dma: ", "supply.dma")])),
    ("supply.dma", on_f411([F411_HOLDS_DMA("0"), F411_BUS_MASTER], [("dma: ", "supply.dma")], names="0 bytes")),
    ("form.type", on_f411([("heap: 8192\n", "heap: 8192\ndma: 4096\n")], [("dma: ", "form.type")])),
    ("form.path", on_f411([("heap: 8192\n", "heap: 8192\ndma: { dma1: 4096 }\n")], [("dma: ", "form.path")])),
    ("memory.dma-device", on_f411([("heap: 8192\n", "heap: 8192\ndma: { /raw/dma1: 4096 }\n")],
                                  [("dma: ", "memory.dma-device")], names="neither a task's `devices`")),
    ("memory.dma-device", on_f411([("heap: 8192\n", "heap: 8192\ndynamic_devices: [/raw/usart1]\ndma: { /raw/usart1: 64 }\n")],
                                  [("dma: ", "memory.dma-device")], names="no `bus_master`")),
    ("memory.uncached", on_k64f(K64F_HOLDS_DMA, [("dma: ", "memory.uncached")], K64F_CACHED, manifest=K64F_MANIFEST)),
    (None, on_k64f(K64F_HOLDS_DMA, [], manifest=K64F_MANIFEST)),
    # A page entry with no memory type: a region cannot be uncached, and with no data cache a DMA block is
    # reached as it is.
    (None, on_rv64([RV64_HOLDS_DMA], [])),
    ("memory.uncached", on_rv64([RV64_HOLDS_DMA], [("dma: ", "memory.uncached")],
                                [("data_cache: false\n", "")])),
    # On a board that translates, the kernel's link holds the total against the frame pool.
    (None, on_arm64([ARM64_HOLDS_DMA, ARM64_DMA_BYTES("0x300000")], [], ARM64_DMA, MANIFESTS["qemu-arm64.yaml"])),
    ("form.duplicate-entry",
     on_arm64([("ends: never\n", "ends: never\ndma:\n  /raw/uart0: 64\n  /raw/console: 64\n")],
              [("  /raw/uart0: ", "memory.dma-device"), ("  /raw/console: ", "form.duplicate-entry")], ARM64_DMA,
              MANIFESTS["qemu-arm64.yaml"])),
    # The DMA memory of a device a task holds is one more range of its space.
    ("supply.ranges", on_arm64_alone(7, [("    - name: probe", "supply.ranges")], edits=[ARM64_ALONE_DMA])),
    (None, on_arm64_alone(8, [], edits=[ARM64_ALONE_DMA])),
    ("ownership.kernel", on_c6([("    devices: [/raw/gpio]", "    devices: [/raw/gpio, /raw/gpio_matrix]")],
                               [("    devices: ", "ownership.kernel")])),
    ("ownership.kernel", on_c6([("    devices: [/raw/gpio]", "    devices: [/raw/gpio, /raw/lp_tee]")],
                               [("    devices: ", "ownership.kernel")])),
    ("ownership.kernel", on_rx([("[/raw/port]", "[/raw/port, /raw/mpc]")], [("    devices: ", "ownership.kernel")])),
    # A watched channel gives its task every line of the module, which one task at a time takes.
    # Two buses in one server: the chip selects are those of the one its `args` name.
    (None, on_xmc_board([XMC_TWO_BUSES], [], XMC_SPI1)),
    ("driver.chip-select", on_xmc_board([XMC_TWO_BUSES, ("chip_selects: [selo0]", "chip_selects: [selo2]")],
                                        [("    uses: [{ path: /dev/spi0", "driver.chip-select")], XMC_SPI1)),
    ("driver.chip-select", on_xmc_board([XMC_TWO_BUSES, ("    args: [/dev/spi0, /dev/spi0]\n", "    args: [/svc/none, /svc/none]\n")],
                                        [("    devices: [/raw/usic1/ch0, /raw/usic0/ch1]", "driver.chip-select")], XMC_SPI1)),
    ("ownership.line", on_xmc(XMC_BOTH_CHANNELS, [("    watches: [/raw/usic1/ch1]", "ownership.line")], [], None,
                              names="name the ones it takes in its `lines`")),
    (None, on_xmc(XMC_BOTH_CHANNELS + [("    watches: [/raw/usic1/ch0]\n", "    watches: [/raw/usic1/ch0]\n    lines: { irq: /raw/usic1/sr0 }\n"),
                                       ("    watches: [/raw/usic1/ch1]\n", "    watches: [/raw/usic1/ch1]\n    lines: { irq: /raw/usic1/sr1 }\n")],
                  [], [], None)),
    ("form.inapplicable", on_xmc([XMC_APP_USIC1, ("    devices: [/raw/usic1/ch0, /raw/usic1/ch1]\n",
                                                  "    devices: [/raw/usic1/ch0, /raw/usic1/ch1]\n"
                                                  "    watches: [/raw/usic1/ch0, /raw/usic1/ch1]\n")],
                                 [("    watches: [/raw/usic1/ch0, ", "form.inapplicable")], [], None, names="watch one of them")),
    # The kernel's console, on USIC0's channel 0, is raised on a line of the module.
    ("ownership.kernel", on_xmc(XMC_KERNEL_CONSOLE + XMC_BESIDE_KERNEL, [("    watches: [/raw/usic0/ch1]", "ownership.kernel")], [],
                                None, names="the kernel holds `/raw/usic0/sr0` for its console `/raw/usic0/ch0`: name the others")),
    (None, on_xmc(XMC_KERNEL_CONSOLE + XMC_BESIDE_KERNEL
                  + [("    watches: [/raw/usic0/ch1]\n", "    watches: [/raw/usic0/ch1]\n    lines: { irq: /raw/usic0/sr1 }\n")],
                  [], [], None)),
    ("ownership.kernel", on_xmc(XMC_KERNEL_CONSOLE + [("lines: { irq: /raw/usic0/sr1 }", "lines: { irq: /raw/usic0/sr0 }")],
                                [("    lines: { irq: /raw/usic0/sr0 }", "ownership.kernel")], [], None,
                                names="task `spi0` takes `/raw/usic0/sr0`, which the kernel holds for its console `/raw/usic0/ch0`")),
    # A console module with no line states none the kernel could hold.
    (None, on_xmc(XMC_KERNEL_CONSOLE + [("    watches: [/dev/spi0]\n    lines: { irq: /raw/usic0/sr1 }\n", "")], [],
                  XMC_NO_LINES, None)),
    ("supply.spawn-grants",
     on_xmc([XMC_APP_USIC1, ("/raw/usic1/ch1]\n", "/raw/usic1/ch1]\n    watches: [/raw/usic1/ch0]\n")],
            [("  - name: app", "supply.spawn-grants")], [], XMC_MANIFEST,
            names="a watched device gives it every line, 6 here: name the ones it takes in its `lines`")),
    ("ownership.kernel", on_arm64([ARM64_OWN_UART], [("    watches: [/dev/uart1]", "ownership.kernel")],
                                  [("lines: { global: { number: 40, ", "lines: { global: { number: 30, ")])),
    # The line of a pin's port, taken by a watch or by name.
    ("ownership.line", on_arm64([("    cores: [2]\n", "    cores: [2]\n    devices: [/raw/gpio]\n    watches: [/raw/gpio]\n"
                                                   "    lines: { sync: /pin/GPIO0 }\n")],
                                [("    lines: { sync: ", "ownership.line")], [],
                                names="and task `app` watches `/raw/gpio` on line")),
    ("ownership.line", on_arm64([("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { port: /raw/gpio/global }"), PIN_SYNC],
                                [("    lines: { sync: ", "ownership.line")], [],
                                names="`/raw/gpio/global`, which task `sensor` takes on line")),
    # Two devices that raise one line.
    (None, on_imx([("    lines: { irq: /raw/sai5/shared }\n", "    watches: [/raw/sai6]\n")], [])),
    ("form.inapplicable", on_imx([("    lines: { irq: /raw/sai5/shared }\n", "    watches: [/raw/sai5, /raw/sai6]\n")],
                                 [("    watches: ", "form.inapplicable")])),
    ("ownership.line", on_imx([("    lines: { irq: /raw/sai5/shared }\n",
                                "    lines: { irq: /raw/sai5/shared }\n  - name: echo\n    program: echo_main\n"
                                "    stack: 4096\n    priority: 8\n    lines: { irq: /raw/sai6/shared }\n")],
                              [("    lines: { irq: /raw/sai6", "ownership.line")])),
    ("name.line-unknown", on_arm64([PIN_SYNC], [("    lines: { sync: /pin/GPIO3 }", "name.line-unknown")],
                                   [(PL061_INTERRUPTS, "")])),
    ("name.line-unknown", on_arm64([PIN_SYNC], [("    lines: { sync: /pin/GPIO3 }", "name.line-unknown")],
                                   [(PL061_INTERRUPTS, pl061_channels("{ GPIO4: 1 }"))])),
    (None, on_arm64([PIN_SYNC], [], [(PL061_INTERRUPTS, pl061_channels("{ GPIO3: 0, GPIO4: [1, 2] }"))])),
    ("ownership.line", on_arm64([PIN_PAIR], [("    lines: { a: /pin/GPIO3,", "ownership.line")],
                                [(PL061_INTERRUPTS, pl061_channels("{ GPIO3: 1, GPIO4: [1, 2] }"))])),
    (None, on_arm64([PIN_PAIR], [], [(PL061_INTERRUPTS, pl061_channels("bit"))])),
    # Two board devices over one UART, so over the same line.
    ("form.inapplicable", on_arm64_board([(ARM64_OWN_UART[0], ARM64_OWN_UART[1].replace("/dev/uart1]", "/dev/uart1, /dev/uart2]")
                                           + "    lines: { irq: /raw/uart1/global }\n")],
                                         [("    watches: [/dev/uart1", "form.inapplicable")],
                                         [("  /dev/uart1: { device: /raw/uart1 }\n",
                                           "  /dev/uart1: { device: /raw/uart1 }\n  /dev/uart2: { device: /raw/uart1 }\n")])),
    (None, on_k64f([], [])),
    (None, on_k64f([("[/raw/dspi0]", "[/raw/gpio/0]")], [])),
    ("name.device-unknown", on_k64f([("[/raw/dspi0]", "[/dev/spi0]")], [("    devices: [/dev/spi0]", "name.device-unknown")],
                                    names="is no device path of chip `mk64f`: a grant names a device window under /raw")),
    ("ownership.gate", on_k64f([("[/raw/gpio/1] # leds", "[/raw/scratch] # leds")],
                               [("    devices: [/raw/scratch]", "ownership.gate")], K64F_SCRATCH)),
    ("ownership.gate", on_k64f([("[/raw/dspi0]", "[/raw/gpio/0]")], [("    devices: [/raw/gpio/1]", "ownership.gate")],
                               K64F_UNRANGED)),
    ("ownership.gate", on_k64f([("[/raw/gpio/1] # leds", "[/raw/scratch] # leds")],
                               [("    devices: [/raw/scratch]", "ownership.gate")], K64F_BESIDE_PIT, "`pit`")),
    ("ownership.kernel", on_arm64([("devices: [/raw/rtc]", "devices: [/raw/rtc]\n    lines: { alarm: /raw/rtc/alarm }")],
                                  [("    lines: { alarm", "ownership.kernel")],
                                  [("alarm: { number: 34,", "alarm: { number: 30,")])),
    ("form.name", on_arm64([], [("virt_arm64/chip.yaml", "  Rtc: ", "form.name")],
                           [("  rtc: { window", "  Rtc: { window")])),
    ("ownership.device", on_k64f([("[/raw/dspi0]", "[/raw/gpio/3]"), ("[/raw/gpio/1] #", "[/raw/gpio/3] #")],
                                 [("    devices: [/raw/gpio/3] #", "ownership.device")])),
    (None, on_k64f([], [], manifest=K64F_MANIFEST)),
    (None, on_k64f([("[/raw/gpio/1] # leds", "[/raw/gpio/4] # leds"),
                    (K64F_LEDS, "# leds\n    accepts: [device_not_isolated]\n")], [], manifest=K64F_MANIFEST)),
    ("enforcement.device-not-isolated",
     on_k64f([(K64F_LEDS, "# leds\n    accepts: [coarse_gate]\n")],
             [("    devices: [/raw/gpio/1]", "enforcement.device-not-isolated")], manifest=K64F_MANIFEST)),
    ("enforcement.port-bank", on_k64f([K64F_LEDS_ISOLATED], [("    devices: [/raw/gpio/1]", "enforcement.port-bank")],
                                      manifest=K64F_MANIFEST, names="console pin `rx`")),
    (None, on_k64f([("[/raw/gpio/1] # leds", "[/raw/gpio/4] # leds"), K64F_LEDS_ISOLATED], [], manifest=K64F_MANIFEST)),
    ("enforcement.port-bank", on_k64f([("[/raw/gpio/1] # leds", "[/raw/gpio/4] # leds"), K64F_LEDS_ISOLATED,
                                       ("devices: [/raw/dspi0]\n", "devices: [/raw/dspi0]\n    pins: [PTE24]\n")],
                                      [("    devices: [/raw/gpio/4]", "enforcement.port-bank")],
                                      manifest=K64F_MANIFEST, names="`PTE24`, task `spi`'s")),
    (None, on_k64f([("[/raw/gpio/1] # leds", "[/raw/gpio/4] # leds"),
                    (K64F_LEDS, "# leds\n    accepts: [device_not_isolated]\n    pins: [PTE24]\n")], [],
                   manifest=K64F_MANIFEST)),
    ("enforcement.coarse-gate",
     on_k64f([("[/raw/dspi0]\n    accepts: [device_not_isolated, coarse_gate]", "[/raw/dspi0]\n    accepts: [device_not_isolated]")],
             [("    devices: [/raw/dspi0]", "enforcement.coarse-gate")], manifest=K64F_MANIFEST)),
    ("encoding.window", on_k64f([], [("    devices: [/raw/dspi0]", "encoding.window")],
                                [("[0x4002C000, 0x40]", "[0x4002C000, 0x44]")], manifest=K64F_MANIFEST)),
    ("encoding.window", on_k64f([], [("    devices: [/raw/dspi0]", "encoding.window")],
                                [("[0x4002C000, 0x40]", "[0x4002C010, 0x40]")], manifest=K64F_MANIFEST)),
    (None, on_k64f([], [], [("[0x4002C000, 0x40]", "[0x4002C020, 0x40]")], manifest=K64F_MANIFEST)),
    (None, on_k64f([], [], [("[0x4002C000, 0x40]", "[0x4002C001, 0x41]")],
                   manifest=K64F_MANIFEST.replace("smallest_window: 32", "smallest_window: 1"))),
    ("encoding.window", on_k64f([], [("    devices: [/raw/dspi0]", "encoding.window")], [("[0x4002C000, 0x40]", "[0x4002C000, 0x10]")],
                                manifest=K64F_MANIFEST.replace("granule", "pow2"))),
    (None, on_k64f([], [], [("[0x4002C000, 0x40]", "[0x4002C000, 0x20]")], manifest=K64F_MANIFEST.replace("granule", "pow2"))),
    ("memory.uncached", on_k64f([K64F_SHARED], [("    cache: uncached", "memory.uncached")], K64F_CACHED, manifest=K64F_MANIFEST)),
    # The server of a bus holds the port of each chip select the board wires to it, whichever its clients name.
    (None, on_selects("[/raw/dspi0, /raw/gpio/2]", [])),
    ("driver.chip-select", on_selects("[/raw/dspi0]", ["driver.chip-select"], "is on `/raw/gpio/2`, and its `devices` lack")),
    ("driver.chip-select", on_selects("[/raw/dspi0]", ["driver.chip-select"], "whose chip select `PTC4`", select="none")),
    ("driver.chip-select", on_selects("[/raw/dspi0, /raw/gpio/3]", ["driver.chip-select"], "/raw/gpio/2")),
    (None, on_selects("[/raw/dspi0, /raw/gpio/3, /raw/gpio/2]", [], board_edits=K64F_SELECTS)),
    ("driver.chip-select", on_selects("[/raw/dspi0, /raw/gpio/2]", ["driver.chip-select"],
                                      "board device `/dev/spi0`, whose chip select `PTD0` is on `/raw/gpio/3`",
                                      K64F_SELECTS)),
    # The i2c program serves an I2C bus, and another program KickOS ships none.
    (None, on_i2c(I2C_USE, [], program="i2c")),
    ("form.missing", on_i2c("{ path: /svc/bus, rights: [read] }", ["form.missing"], "runs the program `i2c`",
                            program="i2c")),
    ("form.inapplicable", on_i2c(CHIP_SELECT_USE, ["form.inapplicable"], "runs the program `i2c`", program="i2c")),
    ("form.inapplicable", on_i2c(I2C_USE, ["form.inapplicable"], "runs the program `spi`", program="spi")),
    # A program of the project's own serves what it likes over an I2C device: the bus, or a protocol of its own.
    (None, on_i2c(I2C_USE, [])),
    (None, on_i2c("/svc/bus", [])),
    (None, on_i2c("{ path: /svc/bus, addresses: [0x68] }", [])),
    (None, on_i2c(I2C_USE, [], devices="[/raw/gpio/1]")),
    # The i2c program checks `read` and `write` alone, and a use states which it has, or that it has none.
    ("form.missing", on_i2c("{ path: /svc/bus, addresses: [0x68] }", ["form.missing"], "names no `rights`",
                            program="i2c")),
    (None, on_i2c("{ path: /svc/bus, addresses: [0x68], rights: [] }", [], program="i2c")),
    (None, on_i2c("{ path: /svc/bus, addresses: [], rights: [read] }", [], program="i2c")),
    ("form.inapplicable", on_i2c("{ path: /svc/bus, addresses: [0x68], rights: [read, config] }", ["form.inapplicable"],
                                 "names right `config`", program="i2c")),
    # A task that drives the bus for itself serves none.
    (None, on_k64f([], [], manifest=K64F_MANIFEST)),
    (None, on_k64f([K64F_SHARED], [], manifest=K64F_MANIFEST)),
    (None, on_k64f([K64F_SHARED, ("ends: never\n", "ends: never\naccepts: [no_protection]\n"),
                    ("[/raw/dspi0]\n    accepts: [device_not_isolated, coarse_gate]", "[/raw/dspi0]"),
                    (K64F_LEDS, "# leds\n")], [], K64F_CACHED, manifest=K64F_UNENFORCED)),
    (None, on_k64f([("ends: never\n", "ends: never\naccepts: [no_protection]\n"),
                    ("[/raw/dspi0]\n    accepts: [device_not_isolated, coarse_gate]", "[/raw/dspi0]")],
                   [], manifest=K64F_UNENFORCED)),
    ("name.device-unknown", on_k64f([("[/raw/gpio/1] # leds", "[/raw/gpio/5] # leds")],
                                    [("    devices: [/raw/gpio/5]", "name.device-unknown")], manifest=K64F_MANIFEST)),
    ("manifest.target", on_k64f([], [("board: ", "manifest.target")], manifest=XMC_MANIFEST)),
    (None, on_k64f([("board: frdmk64f\n", "")], [], manifest=K64F_MANIFEST)),
    (None, on_c6([("board: esp32c6-wroom\n", "")], [])),
    ("name.device-unknown", on_k64f([("board: frdmk64f\n", ""), ("[/raw/gpio/1] # leds", "[/raw/usic0/ch1] # leds")],
                                    [("    devices: [/raw/usic0", "name.device-unknown")], manifest=K64F_MANIFEST)),
    ("manifest.target", on_k64f([("board: frdmk64f\n", "")], [("version: ", "manifest.target")],
                                manifest=mutate(K64F_MANIFEST, [("descriptions:\n  chip: platform/mk64f/chip.yaml\n"
                                                                 "  board: platform/mk64f/frdmk64f.yaml\n", "")])[0])),
    (None, on_c6(BOARD_LESS_C6, [], manifest=defaulted(C6_MANIFEST, "esp32c6-wroom"))),
    ("form.missing", composed("esp32c6-wroom.yaml", C6_SYSTEM, BOARD_LESS_C6,
                              [("../boards/esp32c6-wroom/composition.yaml", "version: ", "form.missing"),
                               ("../boards/esp32c6-wroom/composition.yaml", "work:", "form.unknown-field"),
                               ("version: ", "form.missing"), ("version: ", "enforcement.no-protection"),
                               ("version: ", "enforcement.no-privilege-split"), ("  - name: blink", "form.missing")],
                              platform_edits=(("../boards/esp32c6-wroom/composition.yaml", [("\ntasks:\n", "\nwork:\n")]),),
                              manifest=defaulted(C6_MANIFEST, "esp32c6-wroom"))),
    ("form.missing", on_c6(BOARD_LESS_C6, [("version: ", "form.missing"), ("version: ", "enforcement.no-protection"),
                                           ("version: ", "enforcement.no-privilege-split"),
                                           ("  - name: blink", "form.missing")])),
    ("enforcement.no-privilege-split", on_c6([("board: esp32c6-wroom\n", ""), ("heap: 0\n", ""),
                                              ("[no_protection, no_privilege_split]", "[no_protection]")],
                                             [("version: ", "enforcement.no-privilege-split")], names="every cluster's",
                                             manifest=defaulted(C6_MANIFEST, "esp32c6-wroom"))),
    ("form.missing", on_k64f([("heap: 0\n", "")], [("version: ", "form.missing")], manifest=K64F_MANIFEST)),
    (None, on_imx([("board: imx8mp-evk\ncluster: a53\n", "")], [], manifest=defaulted(IMX_MANIFEST, "imx8mp-evk"))),
    ("form.missing", on_imx([("board: imx8mp-evk\ncluster: a53\n", "")],
                            [("version: ", "form.missing")], manifest=IMX_MANIFEST)),
    ("manifest.target", on_k64f([], [("board: ", "manifest.target")],
                                manifest=mutate(K64F_MANIFEST, [("  chip: mk64f\n  arch", "  chip: stm32f411\n  arch"),
                                                                ("descriptions:\n  chip: platform/mk64f/chip.yaml\n"
                                                                 "  board: platform/mk64f/frdmk64f.yaml\n", "")])[0])),
    (None, on_c6([], [])),
    ("enforcement.no-protection", on_c6([("[no_protection, no_privilege_split]", "[no_privilege_split]")],
                                        [("version: ", "enforcement.no-protection")], names="every cluster's")),
    ("enforcement.no-privilege-split", on_c6([("[no_protection, no_privilege_split]", "[no_protection]")],
                                             [("version: ", "enforcement.no-privilege-split")], names="every cluster's")),
    (None, on_c6([("accepts: [no_protection, no_privilege_split]\n", ""), C6_BANK], [], LP_PROTECTED)),
    ("enforcement.port-bank", on_c6([("accepts: [no_protection, no_privilege_split]\n", "")],
                                    [("    devices: [/raw/gpio]", "enforcement.port-bank")], LP_PROTECTED)),
    (None, c6blink([], [])),
    ("ownership.pin", c6blink([("    pins: [GPIO10]\n", "    pins: [GPIO10, GPIO16]\n")],
                              [("    pins: ", "ownership.pin")], names="the kernel's console drives")),
    ("ownership.pin", c6blink([("    pins: [GPIO10]\n", "    pins: [GPIO24]\n")],
                              [("    pins: ", "ownership.pin")], names="the board keeps for the system (flash)")),
    # A pin the board merely reserves is the composition's to take by name.
    (None, c6blink([("    pins: [GPIO10]\n", "    pins: [GPIO10, GPIO9]\n")], [])),
    ("ownership.pin", c6blink([("    pins: [GPIO10]\n", "    pins: [GPIO10]\n  - name: second\n    program: second_main\n"
                                "    priority: 9\n    pins:  [GPIO10]\n")],
                              [("    pins:  ", "ownership.pin")], names="which task `c6blink` holds on line")),
    ("board.pin-unknown", c6blink([("    pins: [GPIO10]\n", "    pins: [GPIO31]\n")], [("    pins: ", "board.pin-unknown")])),
    ("form.duplicate-entry", c6blink([("    pins: [GPIO10]\n", "    pins: [GPIO10, GPIO10]\n")],
                                     [("    pins: ", "form.duplicate-entry")])),
    ("form.enum", c6blink([("    authority: [tasks]\n", "    authority: [pinmux]\n")],
                          [("    authority: ", "form.enum")])),
    # A task that holds the console device may name the console's pins.
    (None, on_xmc([("    lines: { irq: /raw/usic0/sr0 }\n", "    lines: { irq: /raw/usic0/sr0 }\n    pins: [P1.5]\n")],
                  [], [], XMC_MANIFEST)),
    ("ownership.pin", on_xmc([("    lines: { irq: /raw/usic0/sr0 }\n", "    lines: { irq: /raw/usic0/sr0 }\n    pins: [P1.5]\n"),
                              ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n    pins:  [P1.5]\n")],
                             [("    pins:  ", "ownership.pin")], [], XMC_MANIFEST, names="which task `console` holds")),
    # Two board devices on two raw devices may name one chip select; two tasks holding them may not.
    ("ownership.pin", composed("frdmk64f.yaml", TWO_SPI, [], [("    devices: [/raw/dspi1]", "ownership.pin")],
                               platform_edits=(("mk64f/chip.yaml", [K64F_DSPI1]),
                                               ("mk64f/frdmk64f.yaml", [("    chip_selects: [PTC4]\n", "    chip_selects: [PTC4]\n"
                                                                         "  /dev/spi1:\n    device: /raw/dspi1\n"
                                                                         "    chip_selects: [PTC4]\n")])),
                               manifest=K64F_MANIFEST, names="pin `PTC4` of board device `/dev/spi1`, which task `first`")),
    ("ownership.pin", composed("milkv-duo.yaml", DUO_SHARED_PINS, [], [("    devices: [/raw/uart1]", "ownership.pin")] * 2,
                               manifest=DUO_MANIFEST, names="of board device `/dev/uart1`, which task `bus` holds")),
    (None, composed("milkv-duo.yaml", DUO_SHARED_PINS, [("    devices: [/raw/uart1]\n", "")], [], manifest=DUO_MANIFEST)),
    (None, composed("milkv-duo.yaml", DUO_SHARED_PINS, [("    devices: [/raw/i2c0]\n    accepts: [bus_master]\n", "")], [],
                    manifest=DUO_MANIFEST)),
    (None, on_rv64([], [])),
    ("memory.uncached", on_rv64([("cache: cached", "cache: uncached")], [("    cache: uncached", "memory.uncached")])),
    ("encoding.page", on_arm64([("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/scratch]")],
                               [("    devices: [/raw/rtc, /raw/scratch]", "encoding.page")], ARM64_SCRATCH, MANIFESTS["qemu-arm64.yaml"])),
    (None, on_arm64([("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/scratch]")], [],
                    [("  gpio: { window", "  scratch: { window: [0x09020000, 0x1000] }\n  gpio: { window")],
                    MANIFESTS["qemu-arm64.yaml"])),
    ("enforcement.bus-master", on_arm64([("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/dma]"), CACHED_ACCEPT],
                                        [("    devices: [/raw/rtc, /raw/dma]", "enforcement.bus-master")], ARM64_DMA,
                                        MANIFESTS["qemu-arm64.yaml"])),
    ("memory.cached-incoherent", on_arm64([ARM64_HOLDS_DMA], [("    cache: ", "memory.cached-incoherent")], ARM64_DMA,
                                          MANIFESTS["qemu-arm64.yaml"])),
    (None, on_arm64([ARM64_HOLDS_DMA, CACHED_ACCEPT], [], ARM64_DMA, MANIFESTS["qemu-arm64.yaml"])),
    (None, on_arm64([ARM64_HOLDS_DMA, ("cache: cached", "cache: uncached")], [], ARM64_DMA, MANIFESTS["qemu-arm64.yaml"])),
    (None, on_arm64([ARM64_HOLDS_DMA], [], ARM64_DMA + ARM64_UNCACHED, MANIFESTS["qemu-arm64.yaml"])),
    (None, on_imx([], [], IMX_MANIFEST)),
    ("manifest.target", on_imx([], [("cluster: ", "manifest.target")], IMX_M7_MANIFEST)),
    ("manifest.target", on_imx([("board: imx8mp-evk\ncluster: a53\n", "")], [("version: ", "manifest.target")],
                               manifest=defaulted(IMX_M7_MANIFEST, "imx8mp-evk"))),
    ("enforcement.bus-master", on_imx([("[/raw/sai5, /raw/sai6]", "[/raw/sai5, /raw/sai6, /raw/sdma1]")],
                                      [("    devices: ", "enforcement.bus-master")], IMX_MANIFEST)),
    (None, on_imx([("[/raw/sai5, /raw/sai6]", "[/raw/sai5, /raw/sai6, /raw/sdma1]\n    accepts: [bus_master]")], [],
                  IMX_MANIFEST)),
    ("memory.cached-incoherent",
     on_imx([("[/raw/sai5, /raw/sai6]", "[/raw/sai5, /raw/sai6, /raw/sdma1]\n    accepts: [bus_master]"),
             ("ends: never\n", "ends: never\nshared:\n  - name: /shm/ring\n    size: 64\n    cache: cached\n")],
            [("    cache: cached", "memory.cached-incoherent")], IMX_MANIFEST)),
    ("memory.cached-incoherent",
     on_imx([("ends: never\n", "ends: never\naccepts: [bus_master]\ndynamic_devices: [/raw/sdma1]\n"
              "shared:\n  - name: /shm/ring\n    size: 64\n    cache: cached\n")],
            [("    cache: cached", "memory.cached-incoherent")], IMX_MANIFEST)),
    # The alias follows the console the board file names.
    (None, on_xmc_board([XMC_ALIASED] + XMC_UNSHARED, [], XMC_CONSOLE_USIC1)),
    # `/raw/console` on a board with no console is no device.
    ("name.device-unknown", on_xmc_board(XMC_KERNEL_CONSOLE + [XMC_SPI_ACCEPTS, ("    uses: [/svc/sensor]\n",
                                                                "    uses: [/svc/sensor]\n    devices: [/raw/console]\n")],
                                         [("    devices: [/raw/console]", "name.device-unknown")], XMC_NO_CONSOLE)),
    ("encoding.window", on_xmc([], [("    devices: [/raw/usic0/ch1]", "encoding.window")],
                               [("ch1: { window: [0x40030200, 0x200] }", "ch1: { window: [0x40030280, 0x100] }")], XMC_MANIFEST)),
    (None, on_xmc([], [], [("ch1: { window: [0x40030200, 0x200] }", "ch1: { window: [0x40030280, 0x100] }")],
                  XMC_MANIFEST.replace("window_rule: pow2", "window_rule: granule"))),
    ("form.range", composed("imx8mp-evk.yaml", IMX_SYSTEM, [], [("    lines: { irq", "form.range")],
                            ("imx8mp/imx8mp-evk.yaml", IMX_BOARD), imx_sai5_line(0xFFE0))),
    ("form.range", composed("imx8mp-evk.yaml", IMX_SYSTEM, [], [("    lines: { irq", "form.range")],
                            ("imx8mp/imx8mp-evk.yaml", IMX_BOARD), imx_sai5_line(0xFFDF))),
    (None, composed("imx8mp-evk.yaml", IMX_SYSTEM, [], [], ("imx8mp/imx8mp-evk.yaml", IMX_BOARD), imx_sai5_line(0xFFDE))),
    ("encoding.table", table_limits(0, 0, 0, ["5 tasks", "19 grants", "4 refs",
                                               "1 regions", "holds 2 pins", "bytes of strings",
                                               "line 1 of a device"])),
    (None, table_limits(19, 1, 0xFFFFFFFF, [])),
    ("supply.budget", on_xmc([("    uses: [/svc/sensor]\n",
                               "    uses: [/svc/sensor, { path: /dev/spi0, chip_selects: [none], rights: [transfer] },\n"
                               "           { path: /svc/console, rights: [write] }]\n"
                               "    budgets: { endpoints: 2 }\n")],
                             [("    budgets: {", "supply.budget")], [], XMC_ENDPOINTS_2, names="holds 4 of them")),
    ("supply.arena", on_xmc([], [("version: ", "supply.arena")],
                            [(XMC_ARENA, XMC_ARENA.replace("size: 0x40000", "size: 0x6FF0"))], XMC_MANIFEST)),
    (None, on_xmc([], [], [(XMC_ARENA, XMC_ARENA.replace("size: 0x40000", "size: 0x7000"))], XMC_MANIFEST)),
    (None, on_xmc([], [], [(XMC_ARENA, XMC_ARENA.replace("size: 0x40000", "size: 0x8000"))], XMC_MANIFEST)),
    (None, on_xmc([HEAP], [], [(XMC_ARENA, XMC_ARENA.replace("size: 0x40000", "size: 0x8000"))], XMC_MANIFEST)),

    ("supply.ranges", on_arm64_alone(6, [("    - name: probe", "supply.ranges")])),
    (None, on_arm64_alone(7, [])),
    ("supply.ranges", on_arm64_alone(8, [("    - name: probe", "supply.ranges")], threads=3)),
    (None, on_arm64_alone(9, [], threads=3)),
    ("supply.ranges", on_arm64_watcher(8, [("    - name: watcher", "supply.ranges")])),
    (None, on_arm64_watcher(9, [])),
    ("supply.init-windows", on_c6(C6_WATCHERS, [("version: ", "supply.init-windows")], manifest=C6_FREE % 2)),
    (None, on_c6(C6_WATCHERS, [], manifest=C6_FREE % 3)),
    (None, edited_platform_beside),
    ("encoding.window", on_k64f(K64F_UNGUARDED, [("    devices: [/raw/dspi0]", "encoding.window")],
                                [("[0x4002C000, 0x40]", "[0x4002C008, 0x40]")], manifest=K64F_NO_UNIT)),
    (None, on_k64f(K64F_UNGUARDED, [], [("[0x4002C000, 0x40]", "[0x4002C010, 0x40]")], manifest=K64F_NO_UNIT)),
    ("supply.arena", on_xmc(XMC_ODD_REGION, [("version: ", "supply.arena")],
                            [(XMC_ARENA, XMC_ARENA.replace("size: 0x40000", "size: 0x6400"))], XMC_NO_UNIT)),
    (None, on_xmc(XMC_ODD_REGION, [], [(XMC_ARENA, XMC_ARENA.replace("size: 0x40000", "size: 0x6410"))], XMC_NO_UNIT)),
    ("ownership.device", diagnostic_app("pvprobe", U0C1, [("    devices: ", "ownership.device")])),
    ("ownership.device", diagnostic_app("inprstorm", U0C1, [("    devices: ", "ownership.device")])),
    (None, partitioned("arm64", ARM64_PAIR, {}, [], ARM64_AMP)),
    # A node's console UART is refused to every other node's tasks; on its own node the single-board
    # rule holds, so only the task serving `stdout` takes it.
    ("ownership.console", partitioned("arm64", ARM64_PAIR,
                                      {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/uart1]\n")]},
                                      [(0, "    devices: ", "ownership.console")], ARM64_CONSOLES)),
    ("ownership.console", partitioned("arm64", ARM64_PAIR,
                                      {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/uart0]\n")]},
                                      [(1, "    devices: ", "ownership.console")], ARM64_CONSOLES)),
    (None, partitioned("arm64", ARM64_PAIR,
                       {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    serves: /amp/2\n    devices: [/raw/uart1]\n")],
                        1: FAR_STDOUT[1]}, [], ARM64_NONE1)),
    (None, partitioned("arm64", ARM64_PAIR, {0: OWN_CONSOLE}, [], ARM64_CONSOLES)),
    # Node 1's console driver on the UART the partition gives its kernel.
    (None, partitioned("arm64", ARM64_PAIR, {1: [(old, new.replace("uart0", "uart1")) for old, new in OWN_CONSOLE]}, [],
                       ARM64_CONSOLES)),
    (None, partitioned("arm64", ARM64_PAIR,
                       {1: [(old, new.replace("[/raw/uart0]", "[/raw/console]").replace("/raw/uart0/", "/raw/console/"))
                            for old, new in OWN_CONSOLE]}, [], ARM64_CONSOLES)),
    # `/raw/console` on a node whose console is `none` is no device.
    ("name.device-unknown", partitioned("arm64", ARM64_PAIR,
                                        {0: FAR_STDOUT[0],
                                         1: FAR_STDOUT[1] + [("    serves: /amp/3\n",
                                                              "    serves: /amp/3\n    devices: [/raw/console]\n")]},
                                        [(1, "    devices: ", "name.device-unknown")], ARM64_NONE1)),
    ("ownership.console", partitioned("arm64", ARM64_PAIR,
                                      {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/uart0]\n")]},
                                      [(0, "    devices: ", "ownership.console")], ARM64_CONSOLES)),
    ("partition.device", partitioned("arm64", ARM64_PAIR,
                                     {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/rtc]\n")],
                                      1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/rtc]\n")]},
                                     [(1, "    devices: ", "partition.device")], ARM64_AMP)),
    # One interrupt source is one node's: a line names it whether or not its device is held, and
    # the i.MX clusters number source 90 as 122 and as 90.
    ("partition.line", partitioned("arm64", ARM64_PAIR,
                                   {0: [("    uses: [/amp/3]\n",
                                         "    uses: [/amp/3]\n    devices: [/raw/rtc]\n"
                                         "    lines: { irq: /raw/rtc/alarm }\n")],
                                    1: [("    serves: /amp/3\n", "    serves: /amp/3\n    lines: { irq: /raw/rtc/alarm }\n")]},
                                   [(1, "    lines: ", "partition.line")], ARM64_AMP)),
    ("partition.line", partitioned("arm64", ARM64_PAIR,
                       {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    pins: [GPIO2]\n    lines: { irq: /pin/GPIO2 }\n")],
                        1: [("    serves: /amp/3\n", "    serves: /amp/3\n    pins: [GPIO3]\n    lines: { irq: /pin/GPIO3 }\n")]},
                       [(1, "    lines: ", "partition.line")], ARM64_AMP)),
    (None, partitioned("rp", RP_PAIR,
                       {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    pins: [GPIO2]\n    lines: { irq: /pin/GPIO2 }\n")],
                        1: [("    serves: /amp/3\n", "    serves: /amp/3\n    pins: [GPIO3]\n    lines: { irq: /pin/GPIO3 }\n")]},
                       [], RP_AMP)),
    (None, partitioned("arm64", ARM64_PAIR,
                       {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    lines: { irq: /raw/rtc/alarm }\n")],
                        1: [("    serves: /amp/3\n", "    serves: /amp/3\n    lines: { irq: /raw/gpio/global }\n")]},
                       [], ARM64_AMP)),
    ("partition.line", partitioned("imx", IMX_PAIR,
                                   {0: [("    uses: [/amp/3]\n",
                                                     "    uses: [/amp/3]\n    lines: { irq: /raw/sai5/shared }\n")],
                                    1: [("    serves: /amp/3\n",
                                                     "    serves: /amp/3\n    lines: { irq: /raw/sai6/shared }\n")]},
                                   [(1, "    lines: ", "partition.line")], IMX_AMP)),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {0: [("uses: [/amp/3]", "uses: [/amp/9]")]},
                                   [(0, "    uses: ", "partition.port")], ARM64_AMP)),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {0: [("uses: [/amp/3]", "uses: [/amp/1]")]},
                                   [(0, "    uses: ", "partition.port")], ARM64_AMP)),
    # A node watched from each side, beside a task.
    (None, partitioned("arm64", ARM64_PAIR, {0: [watching("/amp/node1")], 1: [watching("/amp/node0", "    serves: /amp/3\n")]},
                       [], ARM64_AMP)),
    (None, partitioned("arm64", ARM64_PAIR + ARM64_PAIR[:1], {0: [watching("/amp/node2, /amp/node1")]}, [], ARM64_AMP3)),
    ("order.undeclared", partitioned("arm64", ARM64_PAIR, {0: [watching("/amp/node2")]},
                                     [(0, "    watches: ", "order.undeclared")], ARM64_AMP,
                                     names="the partition has 2 nodes, the last of them `/amp/node1`")),
    ("form.inapplicable", partitioned("arm64", ARM64_PAIR, {0: [watching("/amp/node0")]},
                                      [(0, "    watches: ", "form.inapplicable")], ARM64_AMP,
                                      names="which is this composition's own node")),
    ("form.inapplicable", partitioned("arm64", ARM64_PAIR, {1: [watching("/amp/node1", "    serves: /amp/3\n")]},
                                      [(1, "    watches: ", "form.inapplicable")], ARM64_AMP)),
    ("form.duplicate-entry", partitioned("arm64", ARM64_PAIR, {0: [watching("/amp/node1, /amp/node1")]},
                                         [(0, "    watches: ", "form.duplicate-entry")], ARM64_AMP)),
    ("name.namespace", partitioned("arm64", ARM64_PAIR, {0: [watching("/amp/node01")]},
                                   [(0, "    watches: ", "name.namespace")], ARM64_AMP)),
    ("name.namespace", partitioned("arm64", ARM64_PAIR, {0: [("uses: [/amp/3]", "uses: [/amp/3, /amp/node1]")]},
                                   [(0, "    uses: ", "name.namespace")], ARM64_AMP,
                                   names="/amp/node<index>, is named in `watches` alone")),
    # A port is no node.
    ("order.undeclared", partitioned("arm64", ARM64_PAIR, {0: [watching("/amp/3")]},
                                     [(0, "    watches: ", "order.undeclared")], ARM64_AMP,
                                     names="which no task of this composition serves")),
    ("partition.unserved", partitioned("arm64", ARM64_PAIR, {0: [("uses: [/amp/3]", "uses: [/amp/0, /amp/3]")]},
                                       [(0, "    uses: ", "partition.unserved")],
                                       ARM64_AMP.replace("[[0, 2], [1, 3], [1, 4]]", "[[0, 2], [1, 0], [1, 3], [1, 4]]"))),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {1: [("serves: /amp/3", "serves: /amp/2")]},
                                   [(1, "    serves: ", "partition.port")], ARM64_AMP)),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {1: [SPARE]}, [(1, "    serves:  /amp/3", "partition.port")],
                                   ARM64_AMP)),
    (None, partitioned("arm64", ARM64_PAIR, FAR_STDOUT, [], ARM64_AMP)),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {1: [("stdout: kernel", "stdout: /amp/9")]},
                                   [(1, "stdout: ", "partition.port")], ARM64_AMP)),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {1: [("stdout: kernel", "stdout: /amp/1")]},
                                   [(1, "stdout: ", "partition.port")], ARM64_AMP)),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {1: [("stdout: kernel", "stdout: /amp/3")]},
                                   [(1, "stdout: ", "partition.port")], ARM64_AMP)),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {1: [("stdout: kernel", "stdout: /amp/3")]},
                                   [(0, "    uses: ", "partition.port"), (1, "stdout: ", "partition.port"),
                                    (1, "    serves: ", "partition.port")],
                                   ARM64_AMP.replace("[[0, 2], [1, 3], [1, 4]]", "[[0, 3], [1, 3]]"))),
    ("partition.unserved", partitioned("arm64", ARM64_PAIR, {1: FAR_STDOUT[1]},
                                       [(1, "stdout: ", "partition.unserved")], ARM64_AMP)),
    # Every node's standard output reaches a console: its UART, or a console driver, through a chain
    # of relays that ends there and does not loop.
    (None, partitioned("arm64", ARM64_PAIR, FAR_STDOUT, [], ARM64_NONE1)),
    (None, partitioned("arm64", ARM64_PAIR + ARM64_PAIR[:1], STDOUT_CHAIN, [], ARM64_CHAIN)),
    (None, partitioned("arm64", ARM64_PAIR, {0: OWN_CONSOLE + FAR_STDOUT[0], 1: FAR_STDOUT[1]}, [],
                       ARM64_CONSOLES.replace("[/raw/uart0, /raw/uart1]", "[none, none]"))),
    ("partition.stdout", partitioned("arm64", ARM64_PAIR, {}, [(1, "stdout: ", "partition.stdout")], ARM64_NONE1)),
    ("partition.stdout", partitioned("arm64", ARM64_PAIR, FAR_STDOUT,
                                     [(0, "stdout: ", "partition.stdout"), (1, "stdout: ", "partition.stdout")],
                                     ARM64_NONE0)),
    ("partition.stdout", partitioned("arm64", ARM64_PAIR + ARM64_PAIR[:1], STDOUT_CHAIN,
                                     [(0, "stdout: ", "partition.stdout"), (1, "stdout: ", "partition.stdout"),
                                      (2, "stdout: ", "partition.stdout")],
                                     ARM64_CHAIN.replace("[/raw/uart0, none, none]", "[none, none, /raw/uart1]"))),
    ("partition.stdout", partitioned("arm64", ARM64_PAIR, STDOUT_LOOP,
                                     [(0, "stdout: ", "partition.stdout"), (1, "stdout: ", "partition.stdout")],
                                     ARM64_CONSOLES)),
    ("partition.port", composed("qemu-arm64.yaml", read(os.path.join(SYSTEMS, "qemu-arm64.yaml")),
                                [("stdout: kernel", "stdout: /amp/3")], [("stdout: ", "partition.port")],
                                manifest=MANIFESTS["qemu-arm64.yaml"])),
    # `bootloader` is the reset owner's alone: node 0 by default, node 1 where the manifest says.
    (None, partitioned("arm64", ARM64_PAIR, {0: [BOOTLOADER]}, [], ARM64_AMP)),
    ("partition.bootloader", partitioned("arm64", ARM64_PAIR, {1: [BOOTLOADER]},
                                         [(1, "    authority: ", "partition.bootloader")], ARM64_AMP)),
    (None, partitioned("arm64", ARM64_PAIR, {1: [BOOTLOADER]}, [], ARM64_AMP_OWNER1)),
    ("partition.bootloader", partitioned("arm64", ARM64_PAIR, {0: [BOOTLOADER]},
                                         [(0, "    authority: ", "partition.bootloader")], ARM64_AMP_OWNER1)),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {}, [(0, "    uses: ", "partition.port"),
                                                             (1, "    serves: ", "partition.port")],
                                   ARM64_AMP.replace("[[0, 2], [1, 3], [1, 4]]", "[[0, 3], [1, 3]]"))),
    ("partition.unserved", partitioned("arm64", ARM64_PAIR, {1: [("    serves: /amp/3\n", "")]},
                                       [(0, "    uses: ", "partition.unserved")], ARM64_AMP)),
    ("partition.region", partitioned("arm64", ARM64_PAIR, {1: [("size: 64", "size: 128")]},
                                     [(1, "    size: ", "partition.region")], ARM64_AMP)),
    ("partition.region", partitioned("arm64", ARM64_PAIR, {1: [LOCAL]},
                                     [(1, "  - name: /shm/book", "partition.region")], ARM64_AMP)),
    ("partition.region", partitioned("arm64", ARM64_PAIR, {0: [LOCAL]},
                                     [(0, "  - name: /shm/book", "partition.region")], ARM64_AMP)),
    ("partition.region", partitioned("arm64", ARM64_PAIR + ARM64_PAIR[:1], {1: [LOCAL], 2: [LOCAL]},
                                     [(1, "  - name: /shm/book", "partition.region"),
                                      (2, "  - name: /shm/book", "partition.region")], ARM64_AMP3)),
    (None, partitioned("arm64", ARM64_PAIR, {0: [LOCAL], 1: [LOCAL]}, [], ARM64_AMP)),
    ("partition.region", partitioned("arm64", ARM64_PAIR, {0: [("size: 64", "size: 0x300000")],
                                                           1: [("size: 64", "size: 0x300000")]},
                                     [(0, "  - name: /shm/book", "partition.region"),
                                      (1, "  - name: /shm/book", "partition.region")], ARM64_AMP)),
    (None, partitioned("arm64", ARM64_PAIR, {0: [("size: 64", "size: 0x200000")], 1: [("size: 64", "size: 0x200000")]},
                       [], ARM64_AMP)),
    # A partition region has the window's type and states none, the right one included.
    ("form.inapplicable", partitioned("arm64", ARM64_PAIR, {0: [with_cache("uncached")], 1: [with_cache("cached")]},
                                      [(0, "    cache: ", "form.inapplicable"),
                                       (1, "    cache: ", "form.inapplicable")], ARM64_AMP)),
    # The A53 and the M7 see one memory through caches that are not coherent, so their window is uncached,
    # and nothing in a composition accepts a cached one. The board states `psci_el1: none`, and node 1 is
    # the M7, which PSCI does not start.
    (None, partitioned("imx", IMX_PAIR, {}, [], IMX_AMP)),
    ("partition.window-cached", partitioned("imx", IMX_PAIR, {0: IMX_ACCEPT, 1: IMX_ACCEPT},
                                            [(None, None, "partition.window-cached")], IMX_CACHED_AMP)),
    (None, partitioned("arm64", ARM64_PAIR, {}, [], ARM64_CACHED_AMP)),
    ("partition.window-cached", partitioned("arm64", ARM64_PAIR, {}, [(None, None, "partition.window-cached")],
                                            ARM64_CACHED_AMP,
                                            [("virt_arm64/chip.yaml", [("smp: true", "smp: false")])])),
    # With no partition region: the kernels' own objects are in the window.
    ("partition.window-cached", partitioned("arm64", ARM64_PAIR, {0: ARM64_CROSSING_ONLY, 1: ARM64_CROSSING_ONLY},
                                            [(None, None, "partition.window-cached")],
                                            ARM64_CACHED_AMP,
                                            [("virt_arm64/chip.yaml", [("smp: true", "smp: false")])])),
    (None, partitioned("arm64", ARM64_PAIR, {0: ARM64_MASTER + [ARM64_ACCEPT],
                                             1: [accepting("cached_incoherent", "peer_bus_master")]}, [],
                       ARM64_CACHED_AMP, ARM64_DMA_CHIP)),
    # The node whose memory the device can write is the one that accepts it, by its own composition.
    (None, partitioned("arm64", ARM64_PAIR, {0: ARM64_MASTER, 1: [accepting("peer_bus_master")]}, [],
                       ARM64_AMP, ARM64_DMA_CHIP)),
    ("partition.bus-master", partitioned("arm64", ARM64_PAIR, {0: ARM64_MASTER + [accepting("peer_bus_master")]},
                                         [(0, "    devices: ", "partition.bus-master")], ARM64_AMP, ARM64_DMA_CHIP,
                                         names="so it can write to the memory of node(s) 1: each needs `peer_bus_master`")),
    ("partition.bus-master", partitioned("arm64", ARM64_PAIR,
                                         {1: [("    serves: /amp/3\n",
                                               "    serves: /amp/3\n    devices: [/raw/dma]\n    accepts: [bus_master]\n")]},
                                         [(1, "    devices: ", "partition.bus-master")], ARM64_AMP, ARM64_DMA_CHIP,
                                         names="memory of node(s) 0:")),
    ("partition.bus-master", partitioned("arm64", ARM64_PAIR + ARM64_PAIR[:1],
                                         {0: ARM64_MASTER, 1: [accepting("peer_bus_master")]},
                                         [(0, "    devices: ", "partition.bus-master")], ARM64_AMP3, ARM64_DMA_CHIP,
                                         names="memory of node(s) 2:")),
    ("partition.bus-master", partitioned("arm64", ARM64_PAIR,
                                         {0: [("heap: 0\n", "heap: 0\naccepts: [bus_master]\ndynamic_devices: [/raw/dma]\n")]},
                                         [(0, "dynamic_devices: ", "partition.bus-master")], ARM64_AMP, ARM64_DMA_CHIP)),
    # A task that may take one at run time counts as holding one: `memory` alone takes none, nor does `bus_master` alone.
    ("partition.bus-master", partitioned("arm64", ARM64_PAIR, {0: [RUN_TIME_MASTER]}, [(0, "    authority: ", "partition.bus-master")],
                                         ARM64_AMP, names="so it may take `/raw/virtio/0` at run time, a bus master")),
    ("partition.bus-master", partitioned("arm64", ARM64_PAIR, {1: [RUN_TIME_MASTER]}, [(1, "    authority: ", "partition.bus-master")],
                                         ARM64_AMP)),
    (None, partitioned("arm64", ARM64_PAIR, {0: [RUN_TIME_MASTER], 1: [accepting("peer_bus_master")]}, [], ARM64_AMP)),
    (None, partitioned("arm64", ARM64_PAIR, {0: [MEMORY_ALONE]}, [], ARM64_AMP)),
    (None, partitioned("arm64", ARM64_PAIR, {0: [MASTER_ALONE]}, [], ARM64_AMP)),
    ("partition.bus-master", partitioned("imx", IMX_PAIR, {0: [RUN_TIME_MASTER]}, [(0, "    authority: ", "partition.bus-master")],
                                         IMX_AMP)),
    # Each node reaches every device, but where its composition closes it to them.
    ("partition.bus-master", partitioned("rv64", RV64_PAIR, {0: [RUN_TIME_MASTER]}, [(0, "    authority: ", "partition.bus-master")],
                                         RV64_AMP)),
    ("partition.bus-master", partitioned("rv64", RV64_PAIR, {1: [RUN_TIME_MASTER]}, [(1, "    authority: ", "partition.bus-master")],
                                         RV64_AMP)),
    (None, partitioned("rv64", RV64_PAIR, {1: [RUN_TIME_MASTER, CLOSED]}, [], RV64_AMP)),
    # No task can start the RP2350's, and the ESP32-C6's kernel gives none.
    (None, partitioned("rp", RP_PAIR, {0: [RUN_TIME_MASTER], 1: [RUN_TIME_MASTER]}, [], RP_AMP)),
    (None, partitioned("c6", C6_PAIR, {0: [RUN_TIME_MASTER], 1: [RUN_TIME_MASTER]}, [], C6_AMP)),
    # The RP2350's gate gives its DMA controller to no node, whatever a peer accepts.
    ("partition.gate-budget", partitioned("rp", RP_PAIR,
                                          {0: [("    uses: [/amp/3]\n",
                                                "    uses: [/amp/3]\n    devices: [/raw/dma]\n    accepts: [bus_master]\n")]},
                                          [(0, "    devices: ", "partition.gate-budget")], RP_AMP)),
    ("encoding.bus-master", partitioned("c6", C6_PAIR,
                                        {0: [("    uses: [/amp/3]\n",
                                              "    uses: [/amp/3]\n    devices: [/raw/gdma]\n    accepts: [bus_master]\n")]},
                                        [(0, "    devices: ", "encoding.bus-master")], C6_AMP)),
    (None, on_duo(None, None, [])),
    # The number of a line is its cluster's: 30 is USB0 on the main core and UART0 on the second.
    (None, on_duo("    lines: { irq: /raw/usb0/irq }\n", "    lines: { irq: /raw/uart0/irq }\n", [])),
    ("partition.line", on_duo("    lines: { irq: /raw/gpio0/irq }\n", "    lines: { irq: /raw/gpio0/irq }\n",
                              [(1, "    lines: ", "partition.line")], names="takes as `/raw/gpio0/irq` on node 0")),
    ("name.line-unknown", on_duo(None, "    lines: { irq: /raw/spi2/irq }\n", [(1, "    lines: ", "name.line-unknown")],
                                 names="does not exist on cluster `second` of chip `cv1800b`, where this composition runs: "
                                       "the line reaches `main` alone")),
    (None, on_duo("    lines: { irq: /raw/spi2/irq }\n", None, [])),
    # A task may still poll the device.
    (None, on_duo(None, "    devices: [/raw/spi3]\n", [])),
    ("form.inapplicable", on_duo(None, "    devices: [/raw/spi3]\n    watches: [/raw/spi3]\n",
                                 [(1, "    watches: ", "form.inapplicable")], names="reached from cluster `second`")),
    ("name.line-unknown", on_duo(None, "    pins: [PAD_MIPIRX4N]\n    lines: { irq: /pin/PAD_MIPIRX4N }\n",
                                 [(1, "    lines: ", "name.line-unknown")], names="its port `gpio2`, which has no line on cluster",
                                 platform_edits=[("cv1800b/chip.yaml", [("number: { main: 62, second: 43 }", "number: { main: 62 }")])])),
    # Its own number, on the cluster it runs on, is one the kernel's mailbox raises.
    ("ownership.kernel", on_duo(None, "    lines: { irq: /raw/gpio1/irq }\n", [(1, "    lines: ", "ownership.kernel")],
                                names="is interrupt line 61, which kernel-owned device `mailbox` raises too",
                                platform_edits=[("cv1800b/chip.yaml", [("number: { main: 61, second: 42 }",
                                                                        "number: { main: 61, second: 61 }")])])),
    # The clocks, the resets and the pads are the kernel's on every node.
    ("ownership.kernel", on_duo("    devices: [/raw/rstgen]\n", None, [(0, "    devices: ", "ownership.kernel")],
                                names="`rstgen`, which the kernel holds for life")),
    ("ownership.kernel", on_duo(None, "    devices: [/raw/clkgen]\n", [(1, "    devices: ", "ownership.kernel")],
                                names="`clkgen`, which the kernel holds for life")),
    ("ownership.kernel", on_duo(None, "    devices: [/raw/plic]\n", [(1, "    devices: ", "ownership.kernel")],
                                names="`plic`, which the kernel holds for life", closed=True)),
    # Node 1 has what node 0 has: the devices the kernel switches, for a task at boot or at run time, the ports and the
    # pins, more ranges than there are entries.
    (None, on_duo(None, "    devices: [/raw/i2c1, /raw/i2c3, /raw/gpio1, /raw/gpio3, /raw/spi0, /raw/spi3]\n"
                  "    accepts: [coarse_gate]\n", [])),
    (None, partitioned("duo", DUO_PAIR, {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/spi1]\n")]},
                       [], DUO_CONSOLES)),
    (None, on_duo(None, "    pins: [AUX0]\n    lines: { irq: /pin/AUX0 }\n", [])),
    (None, on_duo(None, "    devices: [/raw/gpio0]\n    accepts: [coarse_gate]\n", [])),
    (None, on_duo(None, "    devices: [/raw/i2c1]\n    lines: { irq: /raw/i2c1/irq }\n", [])),
    # But no device, and no pin, that node 0 has.
    ("partition.device", on_duo("    devices: [/raw/i2c1]\n", "    devices: [/raw/i2c1]\n", [(1, "    devices: ", "partition.device")])),
    ("partition.pin", on_duo("    pins: [AUX0]\n", "    pins: [AUX0]\n", [(1, "    pins: ", "partition.pin")])),
    # What a node closes to itself: only one other than node 0 can, on a chip whose cores have the entries for it.
    ("form.inapplicable", partitioned("duo", DUO_PAIR, {0: FAR_STDOUT[0] + [CLOSED], 1: FAR_STDOUT[1]},
                                      [(0, "own_devices_only: ", "form.inapplicable")], DUO_CONSOLES,
                                      names="and node 0 starts the others and reaches every device")),
    ("form.inapplicable", partitioned("arm64", ARM64_PAIR, {1: [CLOSED]}, [(1, "own_devices_only: ", "form.inapplicable")],
                                      ARM64_AMP, names="no core of chip `virt_arm64` has entries")),
    ("form.inapplicable", partitioned("rp", RP_PAIR, {1: [CLOSED]}, [(1, "own_devices_only: ", "form.inapplicable")],
                                      RP_AMP, names="no core of chip `rp2350` has entries")),
    ("form.inapplicable", composed("milkv-duo.yaml", DUO_SHARED_PINS,
                                   [("    devices: [/raw/uart1]\n", ""), CLOSED], [("own_devices_only: ", "form.inapplicable")],
                                   manifest=DUO_MANIFEST, names="this composition is no node of an AMP partition")),
    (None, on_duo(None, None, [], closed=True)),
    # Three ranges of its own fill what a C906 has. I2C2 and I2C3 make one block.
    (None, on_duo(None, "    devices: [/raw/i2c2, /raw/i2c3, /raw/gpio1, /raw/spi0]\n    accepts: [coarse_gate]\n", [],
                  platform_edits=[duo_unswitched("i2c2", "i2c3", "spi0")], closed=True)),
    ("partition.gate-budget", on_duo(None, "    devices: [/raw/i2c1, /raw/i2c3, /raw/gpio1, /raw/spi0]\n    accepts: [coarse_gate]\n",
                                     [(1, "    devices: ", "partition.gate-budget")],
                                     names="node 1 needs 9 locked PMP entries, and a core of chip `cv1800b` has 8: the "
                                           "partition's window 1, its slice 1, `/raw/mailbox` 1, ",
                                     platform_edits=[duo_unswitched("i2c1", "i2c3", "spi0")], closed=True)),
    # Closed to the clocks and the resets, it has no device they switch.
    ("ownership.kernel", on_duo(None, "    devices: [/raw/i2c1]\n", [(1, "    devices: ", "ownership.kernel")],
                                names="task `serve` holds `/raw/i2c1`, and this node's kernel can switch that device neither on nor "
                                      "off, so it would run on once its holder is dead: the composition's `own_devices_only` closes "
                                      "`clkgen` and `rstgen` to it", closed=True)),
    ("ownership.kernel", partitioned("duo", DUO_PAIR, {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [CLOSED, ("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/spi1]\n")]},
                                     [(1, "dynamic_devices: ", "ownership.kernel")], DUO_CONSOLES,
                                     names="the composition's `dynamic_devices` holds `/raw/spi1`, and")),
    ("ownership.kernel", on_duo(None, "    devices: [/raw/i2c1]\n", [(1, "    devices: ", "ownership.kernel")],
                                names="closes `rstgen` to it", closed=True,
                                platform_edits=[("cv1800b/chip.yaml", [("    - mailbox\n", "    - mailbox\n    - clkgen\n")])])),
    (None, on_duo(None, "    devices: [/raw/i2c1]\n", [], closed=True,
                  platform_edits=[("cv1800b/chip.yaml", [("    - mailbox\n", "    - mailbox\n    - clkgen\n    - rstgen\n")])])),
    (None, on_duo("    devices: [/raw/i2c1]\n", None, [])),
    # A chip whose cores have fewer entries: no device to name.
    ("partition.gate-budget", on_duo(None, None, [(1, "version: ", "partition.gate-budget")],
                                     names="node 1 needs 4 locked PMP entries, and a core of chip `cv1800b` has 3: the partition's "
                                           "window 1, its slice 1, every device 1, everything else 1",
                                     platform_edits=[("cv1800b/chip.yaml", [("entries: { value: 8,", "entries: { value: 3,")])])),
    # Closed to the pads, it has no pins: named, for their interrupt, or of a board device.
    ("ownership.pin", on_duo(None, "    pins: [AUX0, SPINOR_SCK]\n", [(1, "    pins: ", "ownership.pin")] * 2,
                             names="and this node's kernel cannot set a pad: the composition's `own_devices_only` closes "
                                   "`pinmux` and `rtc_io` to it", closed=True)),
    ("ownership.pin", on_duo(None, "    pins: [AUX0]\n    lines: { irq: /pin/AUX0 }\n", [(1, "    pins: ", "ownership.pin")], closed=True)),
    ("ownership.pin", on_duo(None, "    devices: [/raw/gpio0]\n    accepts: [coarse_gate]\n", [(1, "    devices: ", "ownership.pin")],
                             names="holds pin `SD0_PWR_EN`, `SPK_EN`, and", closed=True)),
    (None, on_duo("    pins: [AUX0]\n    lines: { irq: /pin/AUX0 }\n", None, [])),
    # Its port, with the port's own line, is still one it may have, where the board wires no device to it.
    (None, on_duo(None, "    devices: [/raw/gpio1]\n    lines: { irq: /raw/gpio1/irq }\n    accepts: [coarse_gate]\n", [], closed=True)),
    ("ownership.pin", on_duo(None, "    pins: [AUX0]\n", [(1, "    pins: ", "ownership.pin")],
                             names="closes `rtc_io` to it", closed=True,
                             platform_edits=[("cv1800b/chip.yaml", [("    - mailbox\n", "    - mailbox\n    - pinmux\n")])])),
    # The kernel drives the port of a pin its task takes interrupts from, on either node.
    ("partition.gate-budget", on_duo("    devices: [/raw/gpio0]\n    accepts: [coarse_gate]\n",
                                     "    pins: [AUX0]\n    lines: { irq: /pin/AUX0 }\n",
                                     [(1, "    lines: ", "partition.gate-budget")], names="and node 0 has them, for `/raw/gpio0`")),
    ("partition.gate-budget", on_duo("    pins: [ADC1]\n    lines: { irq: /pin/ADC1 }\n",
                                     "    devices: [/raw/gpio1]\n    accepts: [coarse_gate]\n",
                                     [(0, "    lines: ", "partition.gate-budget")], names="and node 1 has them, for `/raw/gpio1`")),
    (None, on_duo(None, "    pins: [AUX0, SPINOR_SCK]\n    lines: { a: /pin/AUX0, b: /pin/SPINOR_SCK }\n", [])),
    ("partition.gate-budget", on_duo(None, "    devices: [/raw/i2c1]\n    pins: [AUX0]\n"
                                     "    lines: { irq: /pin/AUX0 }\n",
                                     [(1, "    devices: ", "partition.gate-budget")], names="the port of `/pin/AUX0` 1",
                                     platform_edits=[DUO_PADS_OPEN, duo_unswitched("i2c1")], closed=True)),
    # The blue LED is on gpio2: who holds the port of a kernel's LED is the composition's choice.
    (None, on_duo(None, "    devices: [/raw/gpio2]\n    accepts: [coarse_gate]\n", [])),
    (None, on_duo("    devices: [/raw/gpio2]\n    accepts: [coarse_gate]\n", None, [])),
    (None, partitioned("duo", DUO_PAIR, {0: FAR_STDOUT[0] + [panic_led("none")], 1: FAR_STDOUT[1] + [panic_led("blue")]}, [],
                       DUO_CONSOLES)),
    (None, partitioned("duo", DUO_PAIR, {0: FAR_STDOUT[0] + [panic_led("blue")], 1: FAR_STDOUT[1] + [panic_led("blue")]}, [],
                       DUO_CONSOLES)),
    ("name.device-unknown", partitioned("duo", DUO_PAIR, {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [panic_led("green")]},
                                        [(1, "panic_led: ", "name.device-unknown")], DUO_CONSOLES,
                                        names="`panic_led: green` names no LED of the board, whose LEDs are blue")),
    ("name.device-unknown", composed("milkv-duo.yaml", DUO_SHARED_PINS, [("    devices: [/raw/uart1]\n", ""), panic_led("green")],
                                     [("panic_led: ", "name.device-unknown")], manifest=DUO_MANIFEST)),
    ("form.name", composed("milkv-duo.yaml", DUO_SHARED_PINS, [("    devices: [/raw/uart1]\n", ""), panic_led("PAD_AUD_AOUTR")],
                           [("panic_led: ", "form.name")], manifest=DUO_MANIFEST)),
    # No code of the ESP32-C6's LP core drives a LED, nor any of the RX72M's.
    ("form.inapplicable", partitioned("c6", C6_PAIR, {1: [panic_led("led2")]}, [(1, "panic_led: ", "form.inapplicable")], C6_AMP,
                                      names="has the code for it on cluster `hp` alone")),
    (None, partitioned("c6", C6_PAIR, {0: [panic_led("led2")], 1: [panic_led("none")]}, [], C6_AMP)),
    ("form.inapplicable", composed("milkv-duo.yaml", DUO_SHARED_PINS, [("    devices: [/raw/uart1]\n", ""), panic_led("blue")],
                                   [("panic_led: ", "form.inapplicable")], manifest=DUO_MANIFEST,
                                   names="chip `cv1800b` has no code for a LED of `kind: level`",
                                   platform_edits=[("cv1800b/chip.yaml", [("c: { led: [level] }\n", "")]),
                                                   ("cv1800b/milkv-duo.yaml", [(", diagnostic: true", "")])])),
    ("partition.core", partitioned("duo", DUO_PAIR + DUO_PAIR[1:], {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    serves: /amp/2\n")],
                                                                     1: FAR_STDOUT[1], 2: [("stdout: kernel", "stdout: /amp/2"), ("    serves: /amp/3\n", "")]},
                                   [(2, "version: ", "partition.core")], DUO_THREE,
                                   names="node 2 has no core of its own: cluster `second` of chip `cv1800b` has 1, and node(s) 1 run")),
    (None, partitioned("rv64", RV64_PAIR, {0: FAR_STDOUT[0],
                                           1: FAR_STDOUT[1] + [("    serves: /amp/3\n",
                                                                "    serves: /amp/3\n    devices: [/raw/rtc]\n")]},
                       [], RV64_CONSOLES)),
    ("ownership.console", partitioned("rv64", RV64_PAIR,
                                      {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/uart0]\n")]},
                                      [(1, "    devices: ", "ownership.console")], RV64_CONSOLES)),
    ("partition.cached-incoherent", partitioned("arm64", ARM64_PAIR, {0: ARM64_MASTER + [ARM64_ACCEPT],
                                                                       1: [accepting("peer_bus_master")]},
                                                [(1, "  - name: /shm/book", "partition.cached-incoherent")], ARM64_CACHED_AMP,
                                                ARM64_DMA_CHIP, names="`/raw/dma` on node 0")),
    # The chip starts its A53 cores itself, so two A53 nodes and two A53 cores stand on `none`.
    (None, partitioned("imx", IMX_PAIR, {1: [("cluster: m7", "cluster: a53")]}, [], IMX_AMP)),
    (None, composed("imx8mp-evk.yaml", IMX_SYSTEM, [], [],
                    ("imx8mp/imx8mp-evk.yaml", IMX_BOARD + "boot: { psci_el1: none }\n"), manifest=IMX_MANIFEST_2)),
    # Where PSCI starts them, a kernel of several cores and node 0 of a partition need a conduit,
    # and every node the one conduit.
    ("manifest.psci", on_arm64([("version: 1\n", "version: 1\nboot: { psci_el1: none }\n")],
                               [("boot: ", "manifest.psci")], (), MANIFESTS["qemu-arm64.yaml"])),
    ("manifest.psci", on_arm64_board([], [("board: ", "manifest.psci")], PSCI_NONE_BOARD)),
    (None, on_arm64_board([("version: 1\n", "version: 1\nboot: { psci_el1: smc }\n")], [], PSCI_NONE_BOARD)),
    ("manifest.psci", partitioned("arm64", ARM64_PAIR, {0: [("version: 1\n", "version: 1\nboot: { psci_el1: none }\n")]},
                                  [(0, "boot: ", "manifest.psci")], ARM64_AMP)),
    ("manifest.psci", partitioned("arm64", ARM64_PAIR, {0: [("version: 1\n", "version: 1\nboot: { psci_el1: none }\n")]},
                                  [(0, "boot: ", "manifest.psci")], ARM64_AMP_ONE_CORE)),
    ("manifest.psci", partitioned("arm64", ARM64_PAIR, {1: [("version: 1\n", "version: 1\nboot: { psci_el1: smc }\n")]},
                                  [(0, "board: ", "manifest.psci")], ARM64_AMP)),
    ("form.inapplicable", partitioned("imx", IMX_PAIR, {1: [("version: 1\n", "version: 1\nboot: { psci_el1: smc }\n")]},
                                      [(1, "boot: ", "form.inapplicable")], IMX_AMP)),
    (None, partitioned("c6", C6_PAIR, {}, [], C6_AMP)),
    (None, partitioned("c6", C6_PAIR,
                       {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    pins: [GPIO5]\n    lines: { irq: /pin/GPIO5 }\n")]},
                       [], C6_AMP)),
    ("name.line-unknown", partitioned("c6", C6_PAIR,
                       {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    pins: [GPIO5]\n    lines: { irq: /pin/GPIO5 }\n")]},
                       [(1, "    lines: ", "name.line-unknown")], C6_AMP,
                       names="interrupt its `hp` cluster alone, and this node runs on `lp`")),
    # A node's own console UART, to its own console driver: the gate assigns it that node.
    (None, partitioned("rp", RP_PAIR, {0: RP_OWN_CONSOLE + FAR_STDOUT[0], 1: FAR_STDOUT[1]}, [], RP_CONSOLES)),
    # A node the partition did not give that UART is refused it.
    ("ownership.console", partitioned("rp", RP_PAIR,
                                      {0: RP_OWN_CONSOLE + FAR_STDOUT[0],
                                       1: FAR_STDOUT[1] + [("    serves: /amp/3\n",
                                                            "    serves: /amp/3\n    devices: [/raw/uart1]\n")]},
                                      [(1, "    devices: ", "ownership.console")], RP_CONSOLES)),
    ("ownership.console", partitioned("rp", RP_PAIR,
                                      {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/uart1]\n")]},
                                      [(1, "    devices: ", "ownership.console")], RP_CONSOLES)),
    ("partition.gate-budget", partitioned("c6", C6_PAIR, {1: [("    serves: /amp/3\n",
                                                                "    serves: /amp/3\n    devices: [/raw/lp_uart]\n")]},
                                          [(1, "    devices: ", "partition.gate-budget")], C6_AMP)),
    (None, partitioned("c6", C6_PAIR, {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/timg1]\n")]},
                       [], C6_AMP)),
    (None, partitioned("c6", C6_PAIR, {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/rmt]\n")]}, [], C6_AMP)),
    ("partition.pin", partitioned("c6", C6_PAIR, {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    pins: [GPIO10]\n")],
                                                  1: [("    serves: /amp/3\n", "    serves: /amp/3\n    pins: [GPIO10]\n")]},
                                  [(1, "    pins: ", "partition.pin")], C6_AMP, names="holds it on node 0")),
    ("partition.pin", partitioned("rp", RP_PAIR, {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [
                                      ("    serves: /amp/3\n", "    serves: /amp/3\n    pins: [GPIO4]\n")]},
                                  [(1, "    pins: ", "partition.pin")], RP_CONSOLES,
                                  names="its kernel holds it on node 0")),
    (None, partitioned("c6", C6_PAIR, {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    pins: [GPIO10]\n")],
                                       1: [("    serves: /amp/3\n", "    serves: /amp/3\n    pins: [GPIO9]\n")]},
                       [], C6_AMP)),
    (None, partitioned("c6", C6_PAIR, {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/gpio]\n")]},
                       [], C6_AMP)),
    (None, partitioned("c6", C6_PAIR, {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/rmt, /raw/gpio]\n")]},
                       [], C6_AMP)),
    (None, partitioned("c6", C6_PAIR, {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/rmt]\n")]},
                       [], C6_AMP, [("esp32c6/esp32c6-wroom.yaml", [("kind: addressable,", "active: high,")])])),
    ("partition.gate-budget", partitioned("c6", C6_PAIR, {}, [(0, "version: ", "partition.gate-budget")], C6_AMP,
                                          [("esp32c6/chip.yaml", C6_HP_SMALL)])),
    ("partition.gate-budget", partitioned("c6", C6_PAIR, {0: LONE}, [(0, "version: ", "partition.gate-budget")],
                                          C6_AMP, [("esp32c6/chip.yaml", C6_HP_SMALL)], paths=single_emit)),
    (None, partitioned("c6", C6_PAIR, {0: LONE}, [], C6_AMP, paths=single_emit)),
    ("partition.lone", partitioned("c6", C6_PAIR, {0: [("    uses: [/amp/3]\n", "")]},
                                   [(0, "  - name: /shm/book", "partition.lone")], C6_AMP, paths=single_emit)),
    ("partition.lone", partitioned("c6", C6_PAIR, {0: [LONE[0], LONE[2]]},
                                   [(0, "    uses: ", "partition.lone")], C6_AMP, paths=single_emit)),
    ("partition.lone", partitioned("arm64", ARM64_PAIR, {0: ARM64_CROSSING_ONLY},
                                   [(0, "    uses: ", "partition.lone")], ARM64_AMP, paths=single_emit)),
    (None, partitioned("arm64", ARM64_PAIR, {0: ARM64_CROSSING_ONLY}, [], ARM64_SHARED, paths=single_emit)),
    ("form.inapplicable", partitioned("arm64", ARM64_PAIR, {0: ARM64_CROSSING_ONLY + [watching("/amp/node1")]},
                                      [(0, "    watches: ", "form.inapplicable")], ARM64_SHARED, paths=single_emit,
                                      names="share one image")),
    ("partition.port", partitioned("c6", C6_PAIR, {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    uses: [/amp/3]\n")]},
                                   [(1, "    uses: ", "partition.port")], C6_AMP)),
    ("partition.region", partitioned("arm64", ARM64_PAIR, {0: [("    uses: [/amp/3]\n", "")]},
                                     [(0, "  - name: /shm/book", "partition.region")], MANIFESTS["qemu-arm64.yaml"],
                                     paths=single_emit)),
    (None, partitioned("rp", RP_PAIR, {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/uart0]\n")]},
                       [], RP_AMP)),
    ("partition.gate-budget", partitioned("rp", RP_PAIR,
                                          {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/uart0]\n")]},
                                          [(0, "    devices: ", "partition.gate-budget")], RP_AMP,
                                          [("rp2350/chip.yaml", [("    gate_register: 0xA0\n", "")])])),
    ("manifest.amp", partitioned("arm64", ARM64_PAIR, {}, [(0, "version: ", "manifest.amp")], ARM64_AMP,
                                 paths=three_nodes)),
    ("partition.gate-budget", partitioned("c6", C6_PAIR, {1: [("    serves: /amp/3\n",
                                                                "    serves: /amp/3\n    devices: [/raw/timg1]\n")]},
                                          [(1, "    devices: ", "partition.gate-budget")], C6_AMP,
                                          [("esp32c6/chip.yaml", C6_HP_NARROW)])),
    (None, partitioned("rp", RP_PAIR, {0: [("    maps: { /shm/book: rw }", "    maps: { /shm/book: ro }")]}, [], RP_AMP)),
    (None, composed("pizero2350.yaml", RP_WATCHER, [], [], manifest=RP_MANIFEST)),
    ("ownership.kernel", composed("pizero2350.yaml", RP_WATCHER, [("    watches: [witness]\n", "    devices: [/raw/watchdog]\n")],
                                  [("    devices: ", "ownership.kernel")], manifest=RP_MANIFEST,
                                  names="device `watchdog`, which the kernel holds for life")),
    (None, partitioned("rp", RP_PAIR, {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/uart0/0, /raw/uart0/1]\n")]},
                       [], RP_AMP, [("rp2350/chip.yaml", RP_UART_REPEAT)])),
    ("partition.gate-budget", partitioned("rp", RP_PAIR,
                                          {0: [("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/uart0/0]\n")],
                                           1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/uart0/1]\n")]},
                                          [(1, "    devices: ", "partition.gate-budget")], RP_AMP,
                                          [("rp2350/chip.yaml", RP_UART_REPEAT)])),
    # An instance of the device whose register is node 0's kernel console's, held on node 1.
    ("partition.gate-budget", partitioned("rp", RP_PAIR,
                                          {1: [("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/uart0/1]\n")]},
                                          [(1, "    devices: ", "partition.gate-budget")],
                                          RP_CONSOLES.replace("[/raw/uart1, none]", "[/raw/uart0, /raw/uart1]"),
                                          [("rp2350/chip.yaml", RP_UART_REPEAT)],
                                          names="register 0xA0 of partition gate `accessctrl` already assigns its "
                                                "kernel's console to node 0")),
    ("form.unknown-field", composed("xmc4800-relax.yaml", read(os.path.join(SYSTEMS, "xmc4800-relax.yaml")), [("heap: 16384\n", "heap: 16384\nhaep: 1\n")],
                                    [("haep: ", "form.unknown-field")],
                                    names="no field `haep` (did you mean `heap`?); its fields are `version`, ")),
    ("form.missing", composed("xmc4800-relax.yaml", read(os.path.join(SYSTEMS, "xmc4800-relax.yaml")), [("heap: 16384\n", "")], [("version: ", "form.missing")],
                              names="the bytes of libc heap of each task that states none (0 for none); a composition naming no "
                                    "`board` inherits its build board's")),
    ("scheduling.ceiling", composed("xmc4800-relax.yaml", read(os.path.join(SYSTEMS, "xmc4800-relax.yaml")), [("    stack: 4096\n    priority: 8\n", "    stack: 4096\n    priority: 8\n    ceiling: 7\n")],
                                    [("    ceiling: 7", "scheduling.ceiling")],
                                    names="the highest priority its threads may take, is below its priority 8")),
    ("scheduling.ceiling", on_xmc([("    stack: 4096\n    priority: 8\n", "    stack: 4096\n    priority: 8\n    ceiling: 32\n")],
                                  [("    ceiling: 32", "scheduling.ceiling")], [], XMC_MANIFEST,
                                  names="is outside the kernel build's range [1, 31]")),
    ("partition.port", partitioned("arm64", ARM64_PAIR, {0: [("uses: [/amp/3]", "uses: [/amp/9]")]},
                                   [(0, "    uses: ", "partition.port")], ARM64_AMP,
                                   names="does not name; it names port 2..4")),
    ("partition.lone", partitioned("arm64", ARM64_PAIR, {0: ARM64_CROSSING_ONLY},
                                   [(0, "    uses: ", "partition.lone")], ARM64_AMP, paths=single_emit,
                                   names="`kickos_compose partition`, or kickos_compose(... PARTITION ...) in CMake")),
]


def refusal_sites():
    """Every `refuse` call in the tool, as (file, first line, last line)."""
    sites = set()
    for source in SOURCES:
        tree = ast.parse(read(source))
        for function in ast.walk(tree):
            if not isinstance(function, ast.FunctionDef) or function.name == "refuse":
                continue
            for node in ast.walk(function):
                if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == "refuse":
                    sites.add((source, node.lineno, node.end_lineno))
    return sorted(sites)


def recording_sites():
    """Report.refuse, patched to stamp each refusal with the source line that made it."""
    original = subset.Report.refuse

    def refuse(report, path, line, rule, message):
        original(report, path, line, rule, message)
        frame = sys._getframe(1)
        if frame.f_code is subset.File.refuse.__code__:
            frame = frame.f_back
        report.refusals[-1].site = (os.path.realpath(frame.f_code.co_filename), frame.f_lineno)

    return mock.patch.object(subset.Report, "refuse", refuse)


def at_site(refusal, site):
    source, first, last = site
    return refusal.site[0] == source and first <= refusal.site[1] <= last


class Case:
    def __init__(self, label, rules, refusals, judge):
        self.label = label
        self.rules = rules
        self.refusals = refusals
        self.judge = judge


def run_cases():
    cases = []
    scratch = tempfile.mkdtemp(prefix="kickos-compose-")
    try:
        root = os.path.join(scratch, "platform")
        shutil.copytree(PLATFORM, root)
        systems = os.path.join(scratch, "systems")
        shutil.copytree(SYSTEMS, systems)
        os.makedirs(os.path.join(scratch, os.path.dirname(XMC_DEFAULT)))
        shutil.copyfile(os.path.join(TREE, XMC_DEFAULT), os.path.join(scratch, XMC_DEFAULT))
        goldens = [os.path.join(systems, name) for name in sorted(os.listdir(systems))]
        control = run([root]) + run_admit(goldens, root)
        control = control + run_admit([os.path.join(SYSTEMS, name) for name in sorted(os.listdir(SYSTEMS))], root)
        for rules, target, edits, anywhere in ARMS:
            path = os.path.join(root, target)
            text = read(path)
            mutated, lines = mutate(text, edits)
            write(path, mutated)
            try:
                refusals = run([path])
            finally:
                write(path, text)
            judge = lambda found, rules=rules, lines=lines, anywhere=anywhere: arm_fault(rules, found, lines, anywhere)
            cases.append(Case("%s %s %r" % (rules, target, edits), rules, refusals, judge))
        for rules, target, edits, anywhere in COMPOSITION_ARMS:
            path = os.path.join(systems, target)
            text = read(path)
            mutated, lines = mutate(text, edits)
            write(path, mutated)
            try:
                refusals = run_admit([path], root)
            finally:
                write(path, text)
            judge = lambda found, rules=rules, lines=lines, anywhere=anywhere: arm_fault(rules, found, lines, anywhere)
            cases.append(Case("%s %s %r" % (rules, target, edits), rules, refusals, judge))
        manifest_path = os.path.join(scratch, "manifest.yaml")
        for name, text in sorted(MANIFESTS.items()):
            write(manifest_path, text)
            control = control + run_admit([os.path.join(systems, name)], root, manifest_path)
        for rules, target, edits, manifest_edits, anywhere in ADMISSION_ARMS:
            path = os.path.join(systems, target)
            text = read(path)
            mutated, lines = mutate(text, edits)
            write(path, mutated)
            write(manifest_path, mutate(MANIFESTS[target], manifest_edits)[0])
            try:
                refusals = run_admit([path], root, manifest_path)
            finally:
                write(path, text)
            judge = lambda found, rules=rules, lines=lines, anywhere=anywhere: arm_fault(rules, found, lines, anywhere)
            cases.append(Case("%s %s %r %r" % (rules, target, edits, manifest_edits), rules, refusals, judge))
        write(manifest_path, MANIFEST)
        control = control + run_manifest([manifest_path])
        for rules, edits, anywhere in MANIFEST_ARMS:
            mutated, lines = mutate(MANIFEST, edits)
            write(manifest_path, mutated)
            try:
                refusals = run_manifest([manifest_path])
            finally:
                write(manifest_path, MANIFEST)
            judge = lambda found, rules=rules, lines=lines, anywhere=anywhere: arm_fault(rules, found, lines, anywhere)
            cases.append(Case("%s manifest %r" % (rules, edits), rules, refusals, judge))
        for n, (rule, scenario) in enumerate(SCENARIOS):
            fresh = os.path.join(scratch, "fresh%d" % n, "platform")
            shutil.copytree(PLATFORM, fresh)
            shutil.copytree(SYSTEMS, systems_of(fresh))
            shutil.copytree(os.path.join(TREE, "boards"), os.path.join(os.path.dirname(fresh), "boards"))
            refusals, expected = scenario(fresh)
            judge = lambda found, expected=expected: exact_fault(expected, found)
            cases.append(Case("%s %s" % (rule, scenario.__name__), rule, refusals, judge))
    finally:
        shutil.rmtree(scratch)
    return control, cases


class Arms(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with recording_sites():
            cls.control, cls.cases = run_cases()

    def test_controls_pass(self):
        self.assertEqual([str(r) for r in self.control], [])

    def test_arms(self):
        for case in self.cases:
            with self.subTest(case=case.label):
                self.assertEqual(case.judge(case.refusals), None, [str(r) for r in case.refusals])

    def test_every_rule_has_an_arm(self):
        armed = set()
        for case in self.cases:
            if case.rules is None:
                continue
            if isinstance(case.rules, str):
                armed.add(case.rules)
            else:
                armed.update(case.rules)
        self.assertEqual(sorted(set(RULES) - armed), [])
        self.assertEqual(sorted(armed - set(RULES)), [])

    def test_every_refusal_site_reddens_an_arm(self):
        """Dropping what one `refuse` call reports must turn at least one green arm red."""
        unarmed = []
        for site in refusal_sites():
            reddened = False
            for case in self.cases:
                if case.rules is None or case.judge(case.refusals) is not None:
                    continue
                kept = [r for r in case.refusals if not at_site(r, site)]
                if case.judge(kept) is not None:
                    reddened = True
                    break
            if not reddened:
                unarmed.append("%s:%d" % (os.path.basename(site[0]), site[1]))
        self.assertEqual(unarmed, [])


class Reload(unittest.TestCase):
    def test_a_refused_text_is_refused_on_every_load(self):
        text = "chip: a\nchip: b\n"
        for path in ("first.yaml", "second.yaml"):
            report = subset.Report()
            subset.File(path, report).load(text)
            self.assertEqual([(r.path, r.rule) for r in report.refusals], [(path, "form.duplicate-key")])


class NeverAssigned(unittest.TestCase):
    def test_the_chip_file_and_the_chip_code_name_the_same_registers(self):
        report = descriptions.Report()
        path = os.path.join(PLATFORM, "rp2350", "chip.yaml")
        chip = descriptions.check_chip(path, read(path), report)
        self.assertEqual([str(r) for r in report.refusals], [])
        code = read(os.path.join(TREE, "arch", "arm", "chip", "rp2350", "regs", "accessctrl.h"))
        listed = code[code.index("NEVER_ASSIGNED[] = {"):]
        listed = listed[:listed.index("};")]
        constants = [int(word[:-1], 16) for word in listed.replace(",", " ").split() if word.startswith("0x")]
        self.assertEqual(sorted(constants), sorted(chip.partition_gate.never_assigned))


class KernelConsoleRegister(unittest.TestCase):
    def derive(self, consoles, grants):
        uart = types.SimpleNamespace(gate_register=0xA4, window=(0x40078000, 0x4000))
        chip = types.SimpleNamespace(partition_gate=types.SimpleNamespace(kind="accessctrl", device="accessctrl"),
                                     devices={"uart1": uart})
        task = types.SimpleNamespace(label=lambda: "task `serve`")
        held = [(node, types.SimpleNamespace(device=uart, path=path, task=task, base=0x40078000, size=0x4000))
                for node, path in grants]
        refused = []
        rows = partition.derive_gate(chip, types.SimpleNamespace(amp_consoles=consoles), held, 2,
                                     lambda node, grant, message: refused.append((node, message)))
        return [(row.node, row.register) for row in rows], refused

    def test_a_kernel_console_has_its_row_whether_or_not_a_task_holds_it(self):
        self.assertEqual(self.derive(["/raw/uart1", "none"], []), ([(0, 0xA4)], []))
        self.assertEqual(self.derive(["/raw/uart1", "none"], [(0, "/raw/uart1")]), ([(0, 0xA4)], []))
        self.assertEqual(self.derive(["none", "none"], [(1, "/raw/uart1")]), ([(1, 0xA4)], []))


class Rounding(unittest.TestCase):
    def chip(self, chip):
        report = descriptions.Report()
        path = os.path.join(PLATFORM, chip, "chip.yaml")
        return descriptions.check_chip(path, read(path), report)

    def rule(self, rule, smallest):
        found = manifest.Manifest()
        found.enforced = True
        found.window_rule = rule
        found.smallest_window = smallest
        return found

    def test_shared_regions_round_up(self):
        xmc = self.chip("xmc4800")
        arm64 = self.chip("virt_arm64")
        self.assertEqual(region_size(64, xmc, None, self.rule("pow2", 32)), 64)
        self.assertEqual(region_size(65, xmc, None, self.rule("pow2", 32)), 128)
        self.assertEqual(region_size(8, xmc, None, self.rule("pow2", 32)), 32)
        self.assertEqual(region_size(65, xmc, None, self.rule("granule", 32)), 96)
        self.assertEqual(region_size(0, xmc, None, self.rule("granule", 32)), 0)
        self.assertEqual(region_size(0, xmc, None, self.rule("pow2", 32)), 32)
        self.assertEqual(region_size(65, xmc, None, self.rule("none", None)), 65)
        self.assertEqual(region_size(64, arm64, None, self.rule("none", None)), 0x1000)
        self.assertEqual(region_size(0x1001, arm64, None, self.rule("none", None)), 0x2000)
        self.assertEqual(region_size(0x80000000, xmc, None, self.rule("pow2", 32)), 0x80000000)
        self.assertEqual(region_size(0x80000001, xmc, None, self.rule("pow2", 32)), 0x100000000)
        self.assertEqual(region_size(0xFFFFFFFF, xmc, None, self.rule("granule", 32)), 0x100000000)
        self.assertEqual(region_size(0xFFFFF001, arm64, None, self.rule("none", None)), 0x100000000)

    def test_a_region_build_with_no_unit_rounds_at_16(self):
        rule = self.rule("granule", 16)
        self.assertEqual((region.ram_size(0x41, rule), region.ram_align(0x41, rule)), (0x50, 16))
        self.assertEqual((region.ram_size(8, rule), region.ram_align(8, rule)), (16, 16))

    def boot(self, *wants, min_region=32, pow2=1, word_bits=32):
        said = io.StringIO()
        arguments = ["region", "--min-region", str(min_region), "--pow2", str(pow2),
                     "--word-bits", str(word_bits)] + [str(want) for want in wants]
        with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
            status = main(arguments)
        return status, said.getvalue().split()

    def test_the_boot_figures_are_the_rule_s(self):
        self.assertEqual(self.boot(512, 100), (0, ["16", "512", "512", "128", "128"]))
        self.assertEqual(self.boot(100, min_region=0), (0, ["16", "112", "16"]))
        self.assertEqual(self.boot(0, min_region=0), (0, ["16", "0", "16"]))
        self.assertEqual(self.boot(0), (0, ["16", "32", "32"]))
        self.assertEqual(self.boot(100, pow2=0), (0, ["16", "128", "32"]))

    # arch_ram_region_size hands such a block back unrounded, so no figure could model it.
    def test_a_boot_figure_past_the_address_space_is_refused(self):
        self.assertEqual(self.boot(0x80000000)[0], 0)
        self.assertEqual(self.boot(0x80000001)[0], REFUSED)
        self.assertEqual(self.boot(0xFFFFFFF0, pow2=0)[0], REFUSED)
        self.assertEqual(self.boot(0x80000001, word_bits=64)[0], 0)


class Versions(unittest.TestCase):
    """Each format reads the versions of its own list, so a version one format takes up is still
    refused in the other three."""

    FORMATS = (("chip", descriptions, "CHIP_VERSIONS"), ("board", descriptions, "BOARD_VERSIONS"),
               ("composition", composition, "COMPOSITION_VERSIONS"), ("manifest", manifest, "MANIFEST_VERSIONS"))

    def refused_at_2(self, scratch, root):
        """Each format's name, mapped to whether its file at version 2 is refused as form.version."""
        chip = os.path.join(root, "stm32f411", "chip.yaml")
        board = os.path.join(root, "stm32f411", "f411disco.yaml")
        system = os.path.join(scratch, "qemu-arm64.yaml")
        manifest_path = os.path.join(scratch, "manifest.yaml")
        files = {"chip": (chip, read(chip), lambda: run([chip])),
                 "board": (board, read(board), lambda: run([board])),
                 "composition": (system, read(os.path.join(SYSTEMS, "qemu-arm64.yaml")),
                                 lambda: run_admit([system], root)),
                 "manifest": (manifest_path, MANIFEST, lambda: run_manifest([manifest_path]))}
        refused = {}
        for name, (path, text, check) in files.items():
            write(path, mutate(text, [("version: 1\n", "version: 2\n")])[0])
            try:
                refused[name] = "form.version" in [r.rule for r in check()]
            finally:
                write(path, text)
        return refused

    def test_each_format_reads_its_own_versions(self):
        scratch = tempfile.mkdtemp(prefix="kickos-versions-")
        try:
            root = os.path.join(scratch, "platform")
            shutil.copytree(PLATFORM, root)
            for name, module, known in self.FORMATS:
                with self.subTest(format=name), mock.patch.object(module, known, (1, 2)):
                    want = {other: other != name for other, _, _ in self.FORMATS}
                    self.assertEqual(self.refused_at_2(scratch, root), want)
        finally:
            shutil.rmtree(scratch)


if __name__ == "__main__":
    unittest.main()
