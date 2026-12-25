# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The kernel's chip headers, tables and link values, written from a chip file for the built
# cluster, the board's console and LED pins from its board file, and the symbol compare that
# proves a generated header against a hand-written one.

import os
import re
import subprocess
import tempfile

from .descriptions import (
    APERTURE_UNITS, POW2_UNITS, check_board, check_chip, device_layout, device_symbols, line_macro, line_symbols, memory_layout,
    memory_symbol, reaches, unit_views,
)
from .subset import Report, index_below, read_utf8

FAMILIES = {
    "armv6m": "arm", "armv7m": "arm", "armv8a": "arm64", "rxv3": "rx", "rv32imac": "riscv",
    "rv64imac": "riscv",
    "lx6": "xtensa", "x86_64": "x86", "sim": "sim",
}
LIMITS = (
    ("count", "KICKOS_MAX_IRQ"),
    ("soft_only_from", "KICKOS_IRQ_SOFT_ONLY_BASE"),
    ("free_from", "KICKOS_IRQ_FREE_BASE"),
    ("vectors", "KICKOS_RX_INTB_ENTRIES"),
)
# The fields `interrupts` states in lines, which the built cluster's line_offset moves.
LINE_LIMITS = ("count", "soft_only_from", "free_from")
INCLUDE_OUTPUTS = ("chip_mmap.h", "chip_limits.h")
CHIP_OUTPUTS = ("irq.h", "chip_layout.h", "chip_tables.h", "chip.cmake", "board_pins.h", "board_devices.h")
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
NAME_NUMBER = re.compile(r"[a-z]+?([0-9]+)")


class Failure(Exception):
    """A request the tool cannot serve, as against a chip file it refuses."""


class View:
    """The chip as one build sees it: the cluster it runs on, or None for the whole part."""

    def __init__(self, chip, cluster, board=None):
        self.chip = chip
        self.cluster = cluster
        self.offset = chip.line_offsets.get(cluster, 0)
        self.board = board

    def memory(self):
        if self.board is None:
            return self.chip.memory
        return self.chip.memory + self.board.memory

    def reaches(self, device):
        return reaches(device, self.cluster)

    def devices(self):
        return [device for device in self.chip.devices.values() if self.reaches(device)]

    def base(self, entry):
        """The memory entry's base in this view, or None where the view does not reach it."""
        if self.cluster is not None:
            return entry.bases.get(self.cluster)
        for base in entry.bases.values():
            return base
        return None

    def units(self):
        """The protection units this build's cores carry."""
        return [unit for view, unit in unit_views(self.chip, self.cluster)]


def read(path, report):
    """(Chip, Board) a chip file or a board file describes, the Board None for a chip file, or
    (None, None) once refused."""
    text = read_utf8(path, report)
    if text is None:
        return None, None
    if os.path.basename(path) == "chip.yaml":
        return check_chip(path, text, report), None
    board = check_board(path, text, report, {}, {})
    if board is None:
        return None, None
    board.name = os.path.splitext(os.path.basename(path))[0]
    return board.chip, board


def view_of(chip, arch, board=None):
    if arch not in FAMILIES:
        raise Failure("`%s` is no architecture the kernel builds; they are %s" % (arch, ", ".join(FAMILIES)))
    if not chip.multi_arch:
        if chip.arch != arch:
            raise Failure("chip `%s` is `%s`, not `%s`" % (chip.name, chip.arch, arch))
        return View(chip, None, board)
    clusters = [cluster for cluster, cluster_arch in chip.cluster_arch.items() if cluster_arch == arch]
    if len(clusters) != 1:
        raise Failure("chip `%s` has no one cluster of arch `%s`; its clusters are %s"
                      % (chip.name, arch, ", ".join("%s (%s)" % item for item in chip.cluster_arch.items())))
    return View(chip, clusters[0], board)


def namespace(chip):
    return chip.namespace or "kickos::%s" % chip.name


def line_enum(chip):
    return chip.line_enum or "irq_num"


def arch_of(view):
    if view.cluster is not None:
        return view.chip.cluster_arch[view.cluster]
    return view.chip.arch


def hex_u(value):
    return "0x%Xu" % value


def comment(ref, style):
    if ref is None:
        return ""
    if style == "c":
        return " /* %s */" % ref
    return " // %s" % ref


def mmap_symbols(view):
    """[(symbol, value, ref)] of chip_mmap.h."""
    symbols = []
    for device in view.devices():
        symbols.extend(device_symbols(device))
    for entry in view.memory():
        base = view.base(entry)
        if base is not None:
            symbols.append((memory_symbol(entry), base, entry.ref))
    return symbols


def device_lines(view):
    """[(device, symbol, line, ref, when)] of every line, each moved by the cluster's offset."""
    lines = []
    for device in view.devices():
        for (symbol, number, ref), line in zip(line_symbols(device), device.sources):
            lines.append((device, symbol, number + view.offset, ref, device.line_names[line].when))
    return lines


def irq_symbols(view):
    """[(symbol, line, ref)] of irq.h."""
    return [(symbol, number, ref) for _, symbol, number, ref, _ in device_lines(view)]


def kernel_lines(view, when):
    """["SYMBOL=line"] of the kernel's devices' lines that exist under `when`, None for always, each
    instance k of a repeated device's as SYMBOL_k at its line plus k."""
    lines = []
    for device, symbol, number, _, condition in device_lines(view):
        if device.owner != "kernel" or condition != when:
            continue
        if device.count is None:
            lines.append("%s=%d" % (symbol, number))
            continue
        for k in range(device.count):
            lines.append("%s_%d=%d" % (symbol, k, number + k))
    return lines


def region_rule(view):
    """(granule, pow2) arch_mpu_min_region and arch_mpu_region_pow2 answer on this build, or None where
    the granule is the page of the host the build runs on. A unit the build does not drive rounds nothing."""
    units = view.units()
    if any(unit.unit == "mprotect" for unit in units):
        return None
    rules = {(unit.granule, int(unit.unit in POW2_UNITS)) for unit in units
             if unit.granule is not None and unit.driven is not False}
    if len(rules) > 1:
        raise Failure("chip `%s`'s cores state the region rules %s; one build rounds by one"
                      % (view.chip.name, ", ".join("%d/%d" % rule for rule in sorted(rules))))
    if not rules:
        return 0, 0
    return rules.pop()


def silent_gate(view):
    """Whether a core of this build sits behind a bus gate that refuses without a fault."""
    return any(unit.silent_gate for unit in view.units())


def limit_values(view):
    """[(macro, value, ref)] of chip_limits.h."""
    chip = view.chip
    values = []
    for field, macro in LIMITS:
        if field in chip.interrupts and chip.interrupts[field] is not None:
            value = chip.interrupts[field]
            if field in LINE_LIMITS:
                value = value + view.offset
            values.append((macro, value, chip.refs.get(field)))
    if chip.timebase_hz is not None:
        values.append(("KICKOS_CHIP_TIMEBASE_HZ", chip.timebase_hz, chip.refs.get("timebase_hz")))
    values.append(("KICKOS_CHIP_DCACHE", int(chip.data_cache), None))
    values.append(("KICKOS_CHIP_MEMORY_TYPE", int(any(unit.memory_type for unit in view.units())), None))
    values.append(("KICKOS_CHIP_SILENT_BUS_GATE", int(silent_gate(view)), None))
    rule = region_rule(view)
    if rule is not None:
        values.append(("KICKOS_CHIP_REGION_GRANULE", rule[0], None))
        values.append(("KICKOS_CHIP_REGION_POW2", rule[1], None))
    numbered = pin_ids(chip)
    if chip.pinmux is None:
        for pin, number in numbered:
            for selector in chip.pins[pin]:
                if selector != "gpio" and selector_value(selector) is not None:
                    raise Failure("chip `%s` gives pin `%s` the function `%s` and states no `pinmux`, which "
                                  "tells the kernel where a word carries it" % (chip.name, pin, selector))
    if numbered and port_number(chip, numbered[0][0]) is not None:
        values.append(("KICKOS_CHIP_PORT_PINS", port_pins(chip), None))
    if numbered:
        values.append(("KICKOS_CHIP_PIN_COUNT", pin_count(chip), None))
    for pin, number in numbered:
        values.append(("KICKOS_PIN_%s" % pin.replace(".", "_"), number, None))
    return values


def opening(view, style):
    chip = view.chip
    banner = "Generated by kickos_compose chip from platform/%s/chip.yaml" % chip.name
    if view.board is not None and view.board.memory:
        banner += " and platform/%s/%s.yaml" % (chip.name, view.board.name)
    if style == "c":
        return "/* %s */\n/* %s */\n" % (banner, chip.manual)
    if style == "cmake":
        return "# %s\n" % banner
    return "// %s\n// %s\n" % (banner, chip.manual)


def emit_mmap(view):
    chip = view.chip
    lines = [opening(view, "cxx"),
             "\n#ifndef KICKOS_CHIP_MMAP_H\n#define KICKOS_CHIP_MMAP_H\n\n#include <stdint.h>\n\n",
             "namespace %s::mmap\n{\n" % namespace(chip)]
    for symbol, value, ref in mmap_symbols(view):
        lines.append("    constexpr uintptr_t %s = %s;%s\n" % (symbol, hex_u(value), comment(ref, "cxx")))
    lines.append("}\n\n#endif\n")
    return "".join(lines)


def irq_guard(view):
    return "KICKOS_ARCH_%s_CHIP_%s_IRQ_H" % (FAMILIES[arch_of(view)].upper(), view.chip.name.upper())


def emit_irq(view):
    chip = view.chip
    guard = irq_guard(view)
    lines = [opening(view, "cxx"), "\n#ifndef %s\n#define %s\n\n" % (guard, guard),
             "namespace %s::irq\n{\n    enum %s\n    {\n" % (namespace(chip), line_enum(chip))]
    for symbol, number, ref in irq_symbols(view):
        lines.append("        %s = %d,%s\n" % (symbol, number, comment(ref, "cxx")))
    lines.append("    };\n}\n\n#endif\n")
    return "".join(lines)


def function_window(chip, function):
    """The base of the window of the device a pin's function names, or None where it has none."""
    parts = function.split(".")
    device = chip.devices[parts[0]]
    if len(parts) > 2 and parts[1] in device.channel_windows:
        return device.channel_windows[parts[1]][0]
    if device.window is None:
        return None
    if len(parts) > 2 and device.count is not None and parts[1].isdigit():
        return instance_base(device, int(parts[1]))
    return device.window[0]


def pinmux_selectors(chip):
    """The PinMux of each selector a kos_pinmux_set word carries, in the order the kernel judges."""
    selectors = []
    mux = chip.pinmux
    while mux is not None:
        selectors.append(mux)
        mux = mux.matrix
    return selectors


def pin_functions(chip):
    """[(pin number or None for any, place in pinmux_selectors, selector value, window base or 0 for
    the GPIO, what)] of each function a word may name, less one whose device has no window."""
    rows = []
    selectors = pinmux_selectors(chip)
    for place, mux in enumerate(selectors):
        rows.extend((None, place, value, 0, "GPIO") for value in mux.gpio)
        rows.extend((None, place, value, function_window(chip, function), function)
                    for function, value in mux.signals.items())
    for pin, number in pin_ids(chip):
        for selector, function in chip.pins[pin].items():
            value = selector_value(selector)
            if selector != "gpio" and value is not None:
                rows.append((number, 0, value, function_window(chip, function), "%s %s: %s" % (pin, selector, function)))
    for number, place, value, base, what in rows:
        mux = selectors[place]
        if value > mux.mask:
            raise Failure("%s is the selector %d, past the `pinmux` mask 0x%X" % (what, value, mux.mask))
        # The kernel admits a GPIO selector on any pin first, whatever device a later row names.
        if what != "GPIO" and value in mux.gpio and mux.matrix is None and not mux.gpio_matrix:
            raise Failure("%s is the selector %d, one of the `pinmux` GPIO's" % (what, value))
    return [row for row in rows if row[3] is not None]


def emit_limits(view):
    lines = [opening(view, "c"), "\n#ifndef KICKOS_CHIP_LIMITS_H\n#define KICKOS_CHIP_LIMITS_H\n\n"]
    for macro, value, ref in limit_values(view):
        lines.append("#define %s %d%s\n" % (macro, value, comment(ref, "c")))
    numbers = {number for pin, number in pin_ids(view.chip)}
    if numbers:
        words = [sum(1 << bit for bit in range(32) if base + bit in numbers)
                 for base in range(0, pin_count(view.chip), 32)]
        lines.append("/* Bit n of word k: the chip has a pin 32k + n. */\n#define KICKOS_PIN_PRESENT%s\n"
                     % "".join(" 0x%08X," % word for word in words))
    if view.chip.pinmux is not None and numbers:
        lines.append("/* {the bits that say the selector routes the pin, their value, shift, mask}, */\n"
                     "#define KICKOS_PINMUX_SELECTORS")
        for mux in pinmux_selectors(view.chip):
            lines.append(" \\\n    {0x%X, 0x%X, %d, 0x%X},%s" % (mux.when + (mux.shift, mux.mask, comment(mux.ref, "c"))))
        lines.append("\n/* {pin, selector, its value, device window or 0}, */\n#define KICKOS_PIN_ANY 0xFFFF\n"
                     "#define KICKOS_PIN_FUNCTIONS")
        for number, place, value, base, what in pin_functions(view.chip):
            if number is None:
                number = "KICKOS_PIN_ANY"
            lines.append(" \\\n    {%s, %d, %d, 0x%X},%s" % (number, place, value, base, comment(what, "c")))
        lines.append("\n")
    lines.append("\n#endif\n")
    return "".join(lines)


def layout_values(view):
    """[(macro, value, ref)] of chip_layout.h: each memory entry's and device window's base and size,
    and the arena's bank line where it has one."""
    values = []
    for entry in view.memory():
        base = view.base(entry)
        if base is not None:
            values.extend(memory_layout(entry, base))
        elif entry.host_placed:
            values.append(memory_layout(entry, 0)[1])
    line = view.chip.arena_line.get(view.cluster)
    if line is not None:
        values.append(("KICKOS_LAYOUT_BANK_LINE", line, None))
    for device in view.devices():
        values.extend(device_layout(device))
    return values


def emit_layout(view):
    lines = [opening(view, "c"), "\n#ifndef KICKOS_CHIP_LAYOUT_H\n#define KICKOS_CHIP_LAYOUT_H\n\n"]
    for macro, value, ref in layout_values(view):
        lines.append("#define %s 0x%X%s\n" % (macro, value, comment(ref, "c")))
    for symbol, number, ref in irq_symbols(view):
        lines.append("#define %s %d%s\n" % (line_macro(symbol), number, comment(ref, "c")))
    for entry in view.memory():
        base = view.base(entry)
        if base is None or entry.link is None:
            continue
        region, access = entry.link
        lines.append("#define KICKOS_LINK_%s %s (%s) : ORIGIN = 0x%X, LENGTH = 0x%X\n"
                     % (region, region, access, base, entry.size))
    if view.board is not None and view.board.flash is not None:
        size, ref = view.board.flash
        lines.append("#define KICKOS_LAYOUT_BOARD_FLASH_SIZE 0x%X%s\n" % (size, comment(ref, "c")))
    lines.append("\n#endif\n")
    return "".join(lines)


def window_rows(device):
    """[(base, size)] a device's windows cover, a repeat whose instances touch being one row."""
    if device.window is not None and device.count is not None:
        base, size = device.window
        if device.stride == size:
            return [(base, size * device.count)]
        return [(base + k * device.stride, size) for k in range(device.count)]
    if device.window is not None:
        return [device.window]
    return list(device.channel_windows.values())


def table_rows(view):
    """{table: [(base, size, ref)]} of chip_tables.h. A device window lies in a window aperture: on a
    translating build a grantable device's own window, on any other the chip's `apertures`."""
    units = view.units()
    translating = any(unit.unit == "mmu" for unit in units)
    ports = any(unit.io_ports for unit in units)
    tables = {"reserved_blocks": [], "window_apertures": [], "bus_master_apertures": [], "port_apertures": []}
    if not translating and any(unit.unit in APERTURE_UNITS for unit in units):
        tables["window_apertures"].extend(view.chip.apertures)
    for device in view.devices():
        kernel = device.owner == "kernel"
        rows = [(base, size, device.ref) for base, size in window_rows(device)]
        if kernel:
            tables["reserved_blocks"].extend(rows)
        elif translating:
            tables["window_apertures"].extend(rows)
        if device.bus_master and not kernel:
            tables["bus_master_apertures"].extend(rows)
        if device.ports is not None and not kernel and ports:
            tables["port_apertures"].append((device.ports[0], device.ports[1], device.ref))
    return tables


def priv_register_rows(view):
    """[(window base, offset, ref)] of every privileged register of each grantable device window."""
    rows = []
    for device in view.devices():
        if device.owner == "kernel" or device.ports is not None:
            continue
        windows = window_rows(device)
        if device.window is not None and device.count is not None:
            windows = [(device.window[0] + k * device.stride, device.window[1]) for k in range(device.count)]
        for base, size in windows:
            for offset in device.registers:
                rows.append((base, offset, device.ref))
    return rows


def emit_tables(view):
    lines = [opening(view, "cxx"),
             "\n#ifndef KICKOS_CHIP_TABLES_H\n#define KICKOS_CHIP_TABLES_H\n\n"
             "#include <kickos/arch/arch.h>\n\nnamespace kickos::chip\n{\n"]
    for table, rows in table_rows(view).items():
        if not rows:
            lines.append("    inline constexpr struct arch_reserved_span %s{};\n" % table)
            continue
        lines.append("    inline constexpr struct arch_reserved_block %s_rows[] = {\n" % table)
        for base, size, ref in rows:
            lines.append("        {%s, %s},%s\n" % (hex_u(base), hex_u(size), comment(ref, "cxx")))
        lines.append("    };\n    inline constexpr struct arch_reserved_span %s{%s_rows};\n"
                     % (table, table))
    privs = priv_register_rows(view)
    if privs:
        lines.append("    // Each privileged register of a grantable device window, as {window base, offset}.\n"
                     "    inline constexpr uintptr_t priv_registers[][2] = {\n")
        for base, offset, ref in privs:
            lines.append("        {%s, %s},%s\n" % (hex_u(base), hex_u(offset), comment(ref, "cxx")))
        lines.append("    };\n")
    lines.append("}\n\n#endif\n")
    return "".join(lines)


def device_selector(chip, entry, pin):
    """The mux value of the selector at which `pin` carries the board device's raw device."""
    selectors = [selector for selector, function in chip.pins[pin].items()
                 if selector != "gpio" and function.startswith(entry.function_prefix + ".")]
    if len(selectors) != 1:
        raise Failure("device `%s` pin `%s` carries `%s` at the selectors %s, and a device pin names one"
                      % (entry.name, pin, entry.path, ", ".join("`%s`" % s for s in selectors)))
    value = selector_value(selectors[0])
    if value is None:
        raise Failure("device `%s` pin `%s` carries `%s` at `%s`, which names no mux value"
                      % (entry.name, pin, entry.path, selectors[0]))
    return selectors[0], value


def device_pad_word(chip, entry, pin, selector):
    """The word kos_pinmux_set takes to route `pin` onto a device of a class with roles."""
    value = selector_value(selector)
    if value is None:
        raise Failure("device `%s` pin `%s` carries `%s` at `%s`, which names no mux value"
                      % (entry.name, pin, entry.path, selector))
    pad = chip.pad
    select = value << pad.select_shift
    if select & ~pad.mask:
        raise Failure("device `%s` pin `%s` selector `%s` is 0x%X at the chip's `pad` select_shift, outside its mask 0x%X"
                      % (entry.name, pin, selector, select, pad.mask))
    return select | pad.function | pad.classes.get(entry.role_class, 0)


def device_input_select(chip, pin, selector):
    select = None
    if (pin, selector) in chip.pin_details:
        select = chip.pin_details[(pin, selector)][0]
    if select is None:
        return "INPUT_SELECT_NONE"
    return "%du" % select


def device_pin_id(chip, entry, pin):
    if "gpio" not in chip.pins[pin]:
        raise Failure("device `%s` pin `%s` has no `gpio` function to name its port" % (entry.name, pin))
    return pin_id(chip, pin)


def emit_devices(view):
    chip = view.chip
    banner = "Generated by kickos_compose chip from platform/%s/chip.yaml" % chip.name
    entries = []
    if view.board is not None:
        banner += " and platform/%s/%s.yaml" % (chip.name, view.board.name)
        entries = [entry for entry in view.board.devices if view.reaches(chip.devices[entry.path.split("/")[2]])]
    lines = ["// %s\n// %s\n" % (banner, chip.manual),
             "\n#ifndef KICKOS_BOARD_DEVICES_H\n#define KICKOS_BOARD_DEVICES_H\n\n#include <stdint.h>\n\n",
             "namespace %s::board\n{\n" % namespace(chip),
             "    // pin is the number kos_pinmux_set names it by.\n"
             "    // select is the whole kos_pinmux_set word, pad bits included; release returns the pin to an\n"
             "    // undriven input. input_select is NONE where the pin states none, since 0 is a selector.\n"
             "    // A class with no roles carries the mux value alone in select, as in board_pins.h.\n"
             "    inline constexpr uint32_t INPUT_SELECT_NONE = 0xFFFFFFFFu;\n\n"
             "    struct device_pin\n    {\n        uint32_t pin;\n"
             "        uint32_t select;\n        uint32_t release;\n        uint32_t input_select;\n    };\n\n"
             "    // name is the path a class opens the device as, device the grant that reaches its window.\n"
             "    // An I2C device lists SCL, then SDA.\n"
             "    struct device\n    {\n        char const* name;\n        char const* device;\n"
             "        device_pin const* pins;\n        uint32_t pin_count;\n"
             "        uint32_t const* chip_selects;\n        uint32_t chip_select_count;\n    };\n"]
    rows = []
    for entry in entries:
        stem = entry.name[len("/dev/"):]
        pins = "nullptr"
        if entry.pins:
            pins = "%s_pins" % stem
            lines.append("\n    inline constexpr device_pin %s[] = {\n" % pins)
            for index, pin in enumerate(entry.pins):
                number = device_pin_id(chip, entry, pin)
                if entry.role_class is None:
                    selector, value = device_selector(chip, entry, pin)
                    words = "%du, 0u, INPUT_SELECT_NONE" % value
                else:
                    selector = entry.selectors[index]
                    words = "%s, %s, %s" % (hex_u(device_pad_word(chip, entry, pin, selector)),
                                            hex_u(chip.pad.release), device_input_select(chip, pin, selector))
                ref = "%s %s: %s" % (pin, selector, chip.pins[pin][selector])
                lines.append("        {%du, %s},%s\n" % (number, words, comment(ref, "c")))
            lines.append("    };\n")
        selects = "nullptr"
        if entry.chip_selects:
            selects = "%s_chip_selects" % stem
            lines.append("    inline constexpr uint32_t %s[] = {\n" % selects)
            for pin in entry.chip_selects:
                lines.append("        %du,%s\n" % (device_pin_id(chip, entry, pin), comment(pin, "c")))
            lines.append("    };\n")
        window = window_of(chip, entry.path)
        if window is None:
            raise Failure("device `%s` raw device `%s` has no window of its own" % (entry.name, entry.path))
        rows.append('        {"%s", "%s", %s, %du, %s, %du},\n'
                    % (entry.name, entry.path, pins, len(entry.pins), selects, len(entry.chip_selects)))
    if rows:
        lines.append("\n    inline constexpr device device_rows[] = {\n")
        lines.extend(rows)
        lines.append("    };\n    inline constexpr device const* devices = device_rows;\n")
    else:
        lines.append("\n    inline constexpr device const* devices = nullptr;\n")
    lines.append("    inline constexpr uint32_t device_count = %du;\n" % len(rows))
    lines.append("}\n\n#endif\n")
    return "".join(lines)


def esptool_size(size):
    """esptool's spelling of a flash size: a power of two from 1 to 128 MiB."""
    megabytes = size >> 20
    if size % (1 << 20) != 0 or megabytes not in (1, 2, 4, 8, 16, 32, 64, 128):
        raise Failure("the board's flash size 0x%X is not one esptool takes: 1, 2, 4, 8, 16, 32, 64 or 128 MiB"
                      % size)
    return "%dMB" % megabytes


def emit_cmake(view):
    units = view.units()
    regions = sorted({unit.unit for unit in units if unit.unit not in ("mmu", "none") and unit.driven is not False})
    if len(regions) > 1:
        raise Failure("chip `%s`'s cores carry the region units %s; one build drives one"
                      % (view.chip.name, ", ".join(regions)))
    translating = "OFF"
    if any(unit.unit == "mmu" for unit in units):
        translating = "ON"
    links = []
    lengths = {}
    for entry in view.memory():
        base = view.base(entry)
        if base is None or entry.link is None:
            continue
        region = entry.link[0]
        lengths[region] = entry.size
        links.append("set(KICKOS_CHIP_LINK_%s_ORIGIN 0x%X)\nset(KICKOS_CHIP_LINK_%s_LENGTH 0x%X)\n"
                     % (region, base, region, entry.size))
    privilege = "OFF"
    if not units or any(unit.privilege is not False for unit in units):
        privilege = "ON"
    tables = table_rows(view)
    facts = ["set(KICKOS_CHIP_NAMESPACE \"%s\")\n" % namespace(view.chip),
             "set(KICKOS_CHIP_PRIVILEGE %s)\n" % privilege]
    # A spawn's device window outside every aperture answers -KOS_EINVAL before any reserved-block
    # test, so only a block inside one is refused -KOS_EPERM for its overlap.
    inside = [(base, size) for base, size, ref in tables["reserved_blocks"]
              if any(a <= base and base + size <= a + span for a, span, aref in tables["window_apertures"])]
    if inside:
        facts.append("set(KICKOS_CHIP_RESERVED_IN_APERTURE0 0x%X 0x%X)\n" % inside[0])
    for table, name in (("window_apertures", "APERTURE0"), ("bus_master_apertures", "BUS_MASTER0")):
        if tables[table]:
            facts.append("set(KICKOS_CHIP_%s 0x%X 0x%X)\n" % (name, tables[table][0][0], tables[table][0][1]))
    facts.append("set(KICKOS_CHIP_KERNEL_LINES \"%s\")\n" % ";".join(kernel_lines(view, None)))
    facts.append("set(KICKOS_CHIP_DOORBELL_KERNEL_LINES \"%s\")\n"
                 % ";".join(kernel_lines(view, "doorbell")))
    if view.chip.esptool_image is not None:
        esptool = list(view.chip.esptool_image)
        if view.board is not None and view.board.flash is not None:
            esptool.extend(["--flash-size", esptool_size(view.board.flash[0])])
        facts.append("set(KICKOS_CHIP_ESPTOOL_IMAGE \"%s\")\n" % ";".join(esptool))
    exits = "OFF"
    if view.chip.exits_on_fault:
        exits = "ON"
    facts.append("set(KICKOS_CHIP_EXITS_ON_FAULT %s)\n" % exits)
    stack_limit = "OFF"
    if view.chip.stack_limit:
        stack_limit = "ON"
    facts.append("set(KICKOS_CHIP_STACK_LIMIT %s)\n" % stack_limit)
    silent = "OFF"
    if silent_gate(view):
        silent = "ON"
    facts.append("set(KICKOS_CHIP_SILENT_BUS_GATE %s)\n" % silent)
    if view.chip.family is not None:
        facts.append("set(KICKOS_CHIP_FAMILY_DIR \"%s\")\nset(KICKOS_CHIP_FAMILY_SOURCES \"%s\")\n"
                     % (view.chip.family[0], ";".join(view.chip.family[1])))
    if view.chip.cpu is not None:
        facts.append("set(KICKOS_CHIP_CPU \"%s\")\n" % view.chip.cpu)
    rule = region_rule(view)
    if rule is not None:
        facts.append("set(KICKOS_CHIP_REGION_GRANULE %d)\nset(KICKOS_CHIP_REGION_POW2 %d)\n" % rule)
    if view.board is not None:
        for macro, value, ref in board_values(view):
            if macro == "KICKOS_BOARD_CONSOLE_BASE":
                facts.append("set(KICKOS_BOARD_CONSOLE_BASE 0x%X)\n" % value)
    if view.board is not None and view.board.emulator is not None:
        facts.extend(emulator_cmake(view, view.board.emulator, lengths))
    return "%s%s%sset(KICKOS_CHIP_REGION_UNIT \"%s\")\nset(KICKOS_CHIP_TRANSLATES %s)\n" % (
        opening(view, "cmake"), "".join(links), "".join(facts), "".join(regions), translating)


def emulator_cmake(view, emulator, lengths):
    """The QEMU binary, machine and options of a board an emulator runs, as chip.cmake sets them."""
    options = list(emulator["options"])
    if "ram_global" in emulator:
        if "RAM" not in lengths:
            raise Failure("the board's emulator sets `%s` to the RAM link region's length, and chip `%s` links "
                          "no RAM" % (emulator["ram_global"], view.chip.name))
        options.extend(["-global", "%s=%d" % (emulator["ram_global"], lengths["RAM"])])
    out = ["set(KICKOS_QEMU_BINARY \"%s\")\n" % emulator["qemu"],
           "set(KICKOS_QEMU_MACHINE \"%s\")\n" % emulator["machine"],
           "set(KICKOS_QEMU_OPTIONS \"%s\")\n" % ";".join(options)]
    if "gicv3_machine" in emulator:
        out.append("set(KICKOS_QEMU_GICV3_MACHINE \"%s\")\n" % emulator["gicv3_machine"])
    return out


def selector_value(selector):
    """The value a console pin's mux field takes for `selector`: the number it ends in, a
    one-letter selector's place from `a`, or None for a selector of more letters and no number,
    which names no mux value."""
    number = NAME_NUMBER.fullmatch(selector)
    if number is not None:
        return int(number.group(1))
    if len(selector) == 1:
        return ord(selector) - ord("a")
    return None


def instance_base(device, index):
    if index is None:
        return device.window[0]
    return device.window[0] + index * device.stride


def window_of(chip, path):
    """(base, size) of the window a /raw path names, or None where it names none."""
    parts = path.split("/")
    device = chip.devices[parts[2]]
    if len(parts) == 3:
        return device.window
    leaf = parts[3]
    if leaf in device.channel_windows:
        return device.channel_windows[leaf]
    if leaf in device.channels:
        return None
    return instance_base(device, int(leaf)), device.window[1]


def port_bit(chip, pin):
    """(port device, instance or None, bit) of a pin's `gpio` function, which admission requires
    of every pin board_pins.h names."""
    parts = chip.pins[pin]["gpio"].split(".")
    index = None
    if len(parts) == 3:
        index = int(parts[1])
    return chip.devices[parts[0]], index, int(parts[-1])


def first_port(device):
    """The number of a port device's first port: 0 where the device repeats, the one it states, the
    one its name ends in, else None on a chip of one port."""
    if device.count is not None:
        return 0
    if device.first_port is not None:
        return device.first_port
    number = NAME_NUMBER.fullmatch(device.name)
    if number is not None:
        return int(number.group(1))
    return None


def raw_port_number(chip, pin):
    device, index, bit = port_bit(chip, pin)
    if index is not None:
        return index
    return first_port(device)


def port_number(chip, pin):
    """The number of a pin's port: the instance its `gpio` function names where the port device
    repeats, else the number the device's name ends in, else None on a chip of one port. A chip
    whose port devices would share a number is refused."""
    owners = {}
    for other in chip.pins:
        if "gpio" not in chip.pins[other]:
            continue
        number = raw_port_number(chip, other)
        if number is None:
            number = 0
        name = port_bit(chip, other)[0].name
        if owners.setdefault(number, name) != name:
            raise Failure("chip `%s` numbers port devices `%s` and `%s` both %d"
                          % (chip.name, owners[number], name, number))
    return raw_port_number(chip, pin)


def port_pins(chip):
    """The pins of one port, which the chip's port devices state alike, or None with no pin."""
    counts = {}
    for pin, functions in chip.pins.items():
        if "gpio" in functions:
            device = port_bit(chip, pin)[0]
            counts.setdefault(device.pins, device.name)
    if len(counts) > 1:
        raise Failure("chip `%s` port devices %s state different `pins`, and a pin's number is its port's "
                      "times the pins of one port, plus its bit"
                      % (chip.name, " and ".join("`%s`" % name for name in counts.values())))
    for count in counts:
        return count
    return None


def pin_id(chip, pin):
    """The number kos_pinmux_set names a pin by: its port's number times the pins of one port, plus
    its bit, and the bit alone on a chip of one port."""
    number = port_number(chip, pin)
    bit = port_bit(chip, pin)[2]
    if number is None:
        return bit
    return number * port_pins(chip) + bit


def pin_count(chip):
    """One past the highest number a pin of the chip's port devices takes."""
    ports = 1
    for device in chip.devices.values():
        if device.pins is not None:
            ports = max(ports, (first_port(device) or 0) + (device.count or 1))
    return ports * port_pins(chip)


def pin_ids(chip):
    """[(pin, its number)] of the chip file's pins with a `gpio` function, in its order."""
    return [(pin, pin_id(chip, pin)) for pin, functions in chip.pins.items() if "gpio" in functions]


def pin_values(chip, stem, pin):
    """[(macro, value, ref)] of the port a pin's `gpio` function names: its number, where the chip
    has more than one, the instance's base and the pin's bit."""
    device, index, bit = port_bit(chip, pin)
    values = []
    number = port_number(chip, pin)
    if number is not None:
        values.append((stem + "_PORT", number, None))
    values.append((stem + "_PORT_BASE", instance_base(device, index), None))
    values.append((stem + "_BIT", bit, None))
    return values


def board_values(view):
    """[(macro, value, ref)] of board_pins.h: the console device and each of its lines, each
    console pin's port, bit and the value its selector and input select take, and the diagnostic
    LED."""
    board = view.board
    if board is None:
        return []
    chip = view.chip
    values = []
    if board.console is not None:
        window = window_of(chip, board.console)
        device = chip.devices[board.console.split("/")[2]]
        if window is None and len(board.console.split("/")) == 3 and device.ports is not None:
            window = device.ports
        if window is not None:
            values.append(("KICKOS_BOARD_CONSOLE_BASE", window[0], board.console))
            values.append(("KICKOS_BOARD_CONSOLE_SIZE", window[1], None))
        if view.reaches(device):
            first = view.offset
            parts = board.console.split("/")
            k = None
            if device.count is not None and len(parts) == 4:
                k = index_below(parts[3], device.count)
            if k is not None:
                first = first + k
            for line, number in device.sources.items():
                values.append(("KICKOS_BOARD_CONSOLE_LINE_%s" % line.upper(), number + first,
                               device.line_names[line].ref))
            if device.gate_register is not None:
                values.append(("KICKOS_BOARD_CONSOLE_GATE_REGISTER", device.gate_register, None))
    for role, pin, selector in board.console_pins:
        stem = "KICKOS_BOARD_CONSOLE_%s" % role.upper()
        values.extend(pin_values(chip, stem, pin))
        select = selector_value(selector)
        if select is not None:
            values.append((stem + "_SELECT", select, "%s %s: %s" % (pin, selector, chip.pins[pin][selector])))
        detail = chip.pin_details.get((pin, selector))
        if detail is not None and detail[0] is not None:
            values.append((stem + "_INPUT_SELECT", detail[0], detail[1]))
    if board.diag_led is not None:
        pin, active, kind = board.diag_led
        values.extend(pin_values(chip, "KICKOS_BOARD_LED", pin))
        if kind == "addressable":
            values.append(("KICKOS_BOARD_LED_ADDRESSABLE", 1, None))
        else:
            low = 0
            if active == "low":
                low = 1
            values.append(("KICKOS_BOARD_LED_ACTIVE_LOW", low, None))
    return values


def emit_board(view):
    banner = "Generated by kickos_compose chip from platform/%s/chip.yaml" % view.chip.name
    if view.board is not None:
        banner += " and platform/%s/%s.yaml" % (view.chip.name, view.board.name)
    lines = ["/* %s */\n" % banner, "\n#ifndef KICKOS_BOARD_PINS_H\n#define KICKOS_BOARD_PINS_H\n\n"]
    for macro, value, ref in board_values(view):
        shown = "%d" % value
        if macro.endswith("_BASE") or macro.endswith("_SIZE") or macro.endswith("_REGISTER"):
            shown = "0x%X" % value
        lines.append("#define %s %s%s\n" % (macro, shown, comment(ref, "c")))
    if view.board is not None:
        pins = "".join(" PIN(%d)" % number for pin, number in pin_ids(view.chip))
        lines.append("#define KICKOS_CHIP_PINS(PIN)%s\n" % pins)
    lines.append("\n#endif\n")
    return "".join(lines)


def generate(view):
    """{output name: text}"""
    return {
        "chip_mmap.h": emit_mmap(view),
        "chip_limits.h": emit_limits(view),
        "irq.h": emit_irq(view),
        "chip_layout.h": emit_layout(view),
        "chip_tables.h": emit_tables(view),
        "chip.cmake": emit_cmake(view),
        "board_pins.h": emit_board(view),
        "board_devices.h": emit_devices(view),
    }


def write_if_changed(path, text):
    if os.path.isfile(path):
        with open(path, encoding="ascii") as stream:
            if stream.read() == text:
                return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fresh = path + ".new"
    with open(fresh, "w", encoding="ascii", newline="\n") as stream:
        stream.write(text)
    os.replace(fresh, path)


def write(outputs, include_dir, chip_dir):
    for name in INCLUDE_OUTPUTS:
        write_if_changed(os.path.join(include_dir, "kickos", name), outputs[name])
    for name in CHIP_OUTPUTS:
        write_if_changed(os.path.join(chip_dir, name), outputs[name])


PROBE = """
#include <type_traits>
#include <stdint.h>

namespace kickos_compare_absent
{
    struct absent
    {
    };
%s}

namespace kickos_compare
{
    template <typename T>
    constexpr bool constant(T const& v, unsigned long long want)
    {
        if constexpr (std::is_same_v<T, ::kickos_compare_absent::absent>)
        {
            return true;
        }
        else
        {
            return std::is_same_v<T, uintptr_t> and static_cast<unsigned long long>(v) == want;
        }
    }

    template <typename E, typename T>
    constexpr bool enumerator(T const& v, long long want)
    {
        if constexpr (std::is_same_v<T, ::kickos_compare_absent::absent>)
        {
            return true;
        }
        else
        {
            return std::is_same_v<T, E> and static_cast<long long>(v) == want;
        }
    }
}
"""


def compare_source(view, header, kind):
    """A C++ source asserting what `header` declares against the generated values."""
    chip = view.chip
    lines = ["#include \"%s\"\n" % os.path.abspath(header)]
    if kind == "chip_limits.h":
        for macro, value, ref in limit_values(view):
            lines.append("#if !defined(%s)\n#error \"%s is not defined\"\n" % (macro, macro))
            lines.append("#elif %s != %d\n#error \"%s is not %d\"\n#endif\n" % (macro, value, macro, value))
        return "".join(lines)
    if kind == "chip_mmap.h":
        symbols = mmap_symbols(view)
        scope = "%s::mmap" % namespace(chip)
    else:
        symbols = irq_symbols(view)
        scope = "%s::irq" % namespace(chip)
    absent = absent_from(view, header, kind)
    probes = "".join("    inline constexpr absent %s{};\n" % symbol for symbol in absent)
    lines.append(PROBE % probes)
    lines.append("namespace %s\n{\n    using namespace ::kickos_compare_absent;\n}\n" % scope)
    if kind == "chip_mmap.h":
        for symbol, value, ref in symbols:
            lines.append("static_assert(kickos_compare::constant(%s::%s, 0x%Xull), \"%s\");\n"
                         % (scope, symbol, value, symbol))
        return "".join(lines)
    enum = line_enum(chip)
    name = enum.split(" ")[0]
    lines.append("namespace kickos_compare_generated\n{\n    enum %s\n    {\n" % enum)
    for symbol, number, ref in symbols:
        lines.append("        %s = %d,\n" % (symbol, number))
    lines.append("    };\n}\n")
    lines.append("static_assert(std::is_same_v<std::underlying_type_t<%s::%s>, "
                 "std::underlying_type_t<kickos_compare_generated::%s>>, \"the underlying type of %s\");\n"
                 % (scope, name, name, name))
    for symbol, number, ref in symbols:
        lines.append("static_assert(kickos_compare::enumerator<%s::%s>(%s::%s, %d), \"%s\");\n"
                     % (scope, name, scope, symbol, number, symbol))
    return "".join(lines)


def absent_from(view, header, kind):
    """The generated symbols `header` does not spell, which the compare leaves unasserted."""
    with open(header, encoding="utf-8") as stream:
        text = COMMENT.sub(" ", stream.read())
    return [name for name in compare_names(view, kind) if not re.search(r"\b%s\b" % re.escape(name), text)]


def compare_names(view, kind):
    if kind == "chip_limits.h":
        return [macro for macro, value, ref in limit_values(view)]
    if kind == "chip_mmap.h":
        return [symbol for symbol, value, ref in mmap_symbols(view)]
    return [symbol for symbol, value, ref in irq_symbols(view)]


def compared_kind(header):
    kind = os.path.basename(header)
    if kind not in ("chip_mmap.h", "irq.h", "chip_limits.h"):
        raise Failure("--compare takes a chip_mmap.h, irq.h or chip_limits.h, not %s" % kind)
    return kind


def compare(view, header, compiler):
    """None when `header` agrees with the generated values, else the compiler's diagnostics."""
    kind = compared_kind(header)
    with tempfile.TemporaryDirectory(prefix="kickos-compare-") as scratch:
        source = os.path.join(scratch, "compare.cc")
        with open(source, "w", encoding="ascii", newline="\n") as stream:
            stream.write(compare_source(view, header, kind))
        try:
            result = subprocess.run(compiler + ["-std=c++20", "-fsyntax-only", "-x", "c++", source],
                                    capture_output=True, text=True, timeout=300)
        except (OSError, subprocess.TimeoutExpired) as error:
            raise Failure("the compiler %s did not run: %s" % (" ".join(compiler), error))
    if result.returncode != 0:
        return (result.stdout + result.stderr).strip() or "the compiler failed with no output"
    return None


def run(path, arch, include_dir=None, chip_dir=None, header=None, compiler=None):
    """(report, lines to print, exit status)"""
    report = Report()
    chip, board = read(path, report)
    if report.refusals or chip is None:
        return report, [], None
    view = view_of(chip, arch, board)
    outputs = generate(view)
    if header is None:
        write(outputs, include_dir, chip_dir)
        return report, [], 0
    kind = compared_kind(header)
    said = []
    absent = absent_from(view, header, kind)
    if not compare_names(view, kind):
        said.append("kickos_compose: the generated %s declares nothing to compare %s with" % (kind, header))
        return report, said, 1
    if len(absent) == len(compare_names(view, kind)):
        said.append("kickos_compose: %s declares none of the generated %s's symbols" % (header, kind))
        return report, said, 1
    failure = compare(view, header, compiler)
    if absent:
        said.append("kickos_compose: %s does not declare %s, which the generated %s adds"
                    % (header, ", ".join(absent), kind))
    if failure is not None:
        said.append("kickos_compose: %s disagrees with the generated %s:" % (header, kind))
        said.append(failure)
        return report, said, 1
    said.append("kickos_compose: %s agrees with the generated %s" % (header, kind))
    return report, said, 0
