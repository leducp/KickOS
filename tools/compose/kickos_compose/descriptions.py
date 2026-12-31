# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The chip and board description files under platform/: platform/<chip>/chip.yaml and
# platform/<chip>/<board>.yaml.

import os
import re

from ruamel.yaml.nodes import MappingNode, ScalarNode, SequenceNode

from . import pmp
from .subset import (
    ACCESS, C_IDENTIFIER, FILE_NAME, FUNCTION, GPIO_FUNCTION, IDENTIFIER, LINE_ENUM, NAMESPACE, PIN, REGION,
    SELECTOR, File, Report, index_below, line_of, read_utf8,
)

UNITS = ("pmsav7", "pmsav8", "pmsav6", "pmp", "rxmpu", "sysmpu", "mprotect", "mmu", "none")
# The units a region descriptor programs, each stating its `granule`, and those whose region is a
# power of two on its own alignment.
REGION_UNITS = ("pmsav7", "pmsav8", "pmsav6", "pmp", "rxmpu", "sysmpu")
# The units whose device windows a chip's `apertures` bound: every unit that protects memory and
# does not translate.
APERTURE_UNITS = REGION_UNITS + ("mprotect",)
POW2_UNITS = ("pmsav7", "pmsav6", "pmp")
# The smallest region a unit encodes, where it is above the 32 bytes every unit names.
UNIT_FLOOR = {"pmsav6": 256}

CHIP_VERSIONS = (1,)
BOARD_VERSIONS = (1,)
CHIP_FIELDS = (
    "version", "chip", "manual", "arch", "protection", "cores",
    "partition_gate", "data_cache", "interrupts", "timebase", "c", "reserved",
    "devices", "memory", "pins", "esptool_image", "family", "exits_on_fault", "cpu",
    "stack_limit", "apertures", "pad", "pinmux", "gpio",
    "pin_interrupts",
)
FAMILY_FIELDS = ("dir", "sources")
# A path below arch/, one name per level and no level above it.
ARCH_PATH = re.compile(r"[a-z0-9_]+(/[A-Za-z0-9_][A-Za-z0-9_.-]*)*")
PROTECTION_FIELDS = (
    "unit", "covers_devices", "memory_type", "page", "granule", "device_gate", "bus_gate", "privilege", "io_ports",
    "driven",
)
CLUSTER_FIELDS = ("arch", "count", "smp", "protection", "line_offset", "release")
# What starts an armv8a core other than the first where no firmware answers PSCI: nothing, PSCI
# alone starting one (`psci`), or a mechanism of the chip's own (`chip`).
CORE_RELEASES = ("psci", "chip")
DEVICE_FIELDS = (
    "window", "ports", "channels", "blocks", "count", "stride", "lines", "bus_master", "usb_device", "owner", "sysreg",
    "privileged_registers", "cluster", "ref", "symbol", "gate_register", "module_gate", "classes", "select_lines", "pins",
    "pin_names", "group", "drives", "phy_reset", "when", "switched_by",
)
PIN_NAMES_FIELDS = ("format", "ports", "first", "bits", "ref")
MEMORY_FIELDS = ("size", "base", "at", "cluster", "arena", "bank_line", "link", "ref", "symbol")
# How a device raises a line: with a pulse, or by holding it until its driver has served the device.
LINE_TRIGGERS = ("edge", "level")
# What a line's `when` may state: `doorbell`, a line the kernel takes only where a doorbell rings,
# above one core or on a node of a partition.
LINE_CONDITIONS = ("doorbell",)
# What a device's `when` may state: `partition`, one the kernel holds on a node of a partition alone.
DEVICE_CONDITIONS = ("partition",)
INTERRUPT_FIELDS = ("count", "soft_only_from", "free_from", "vectors")
TIMEBASE_FIELDS = ("hz",)
# The kinds of `partition_gate`: a region gate per security mode, a register per peripheral, one the
# tree programs nowhere, and the locked PMP entries of each core, which its own start code seats.
GATE_KINDS = ("apm", "accessctrl", "rdc", "pmp")
GATE_FIELDS = ("regions", "ranges", "memory", "kernel")
# The width of each architecture's addresses, which a window the generated headers name must fit.
ADDRESS_BITS = {
    "armv6m": 32, "armv7m": 32, "rv32imac": 32, "rxv3": 32, "lx6": 32, "armv8a": 64, "rv64imac": 64,
    "x86_64": 64, "sim": 64,
}
# Printable ASCII, and nothing that ends a C comment or continues a C++ one.
TEXT = re.compile(r"[ -~]*")
BOARD_FIELDS = (
    "version", "board", "chip", "console", "leds", "parts", "devices", "reserved_pins", "system_pins", "memory",
    "emulator", "flash", "boot",
)
# The conduit PSCI answers on for a kernel entered at EL1. include/kickos/psci_conduit.h names the
# same three for the kernel.
PSCI_CONDUITS = ("none", "hvc", "smc")
EMULATOR_FIELDS = ("qemu", "machine", "gicv3_machine", "options", "ram_global")
# One word of an emulator's command line, with nothing a shell or a CMake list would split or expand.
WORD = re.compile(r"[A-Za-z0-9_.,=+:/-]+")
BOARD_MEMORY_FIELDS = ("size", "base", "cluster", "link", "ref", "symbol")
# A pin function stated as a mapping: the value its device's input-select register takes to pick
# this pin, where the device has one.
PIN_FUNCTION_FIELDS = ("function", "input_select", "input_bits", "ref")
# A board device's class is its entry name less `/dev/` and its number. Each class lists its pin
# roles in the order board_devices.h states them; a class with no roles lists its pins freely, and so does a
# device that states none of its class's.
DEVICE_CLASSES = {"i2c": ("scl", "sda"), "spi": ("sck", "mosi", "miso"), "uart": ("tx", "rx", "rts", "cts"), "gpio": (),
                  "eth": ()}
# The roles a device may lack. A board may leave any role of such a class unwired.
OPTIONAL_ROLES = {"uart": ("rts", "cts")}
# The classes whose engine cannot run a board device that states no pins.
PINNED_CLASSES = ("i2c",)
# How a board wires an Ethernet device to its PHY, by the name board_devices.h gives each.
PHY_MODES = ("mii", "rmii", "rgmii")
PHY_FIELDS = ("address", "mode")
# The PHYs an engine drives by registers of their own beside those of clause 22, by the name board_devices.h gives each.
PHY_PARTS = ("dp83825",)
# Of an MDIO address, in the frame of IEEE 802.3 clause 22.
PHY_ADDRESS_BITS = 5
DEVICE_NAME = re.compile(r"/dev/([a-z][a-z0-9_]*?)[0-9]+")
PAD_FIELDS = (
    "mask", "select_shift", "arm", "function", "class", "selectors", "input_select", "release", "settings", "default", "limits", "ref",
)
# What a board row may state of a pin's pad, in the order a word is put together from them. A level is the chip's
# own index.
PAD_LEVELS = ("drive", "slew", "speed")
PAD_SETTINGS = ("pull", "open_drain") + PAD_LEVELS
PULL = re.compile(r"none|keeper|(up|down)(_[0-9]+k)?")
PINMUX_FIELDS = ("shift", "mask", "when", "gpio", "matrix", "inputs", "devices", "ref")
# How a word makes a pin a GPIO, in each direction. `without` lists the settings a direction has no use
# for, on a chip where their bits would mean something else there.
GPIO_FIELDS = ("input", "output", "input_only", "ref")
GPIO_DIRECTION_FIELDS = ("word", "without")
# What the word of an output adds to start it at a level, on a chip whose word carries the direction.
GPIO_LEVEL_FIELDS = ("low", "high")
# How a pin interrupts. `channel` says which pins share one of the chip's detectors: `pin`, each has its
# own; `bit`, the pins of one bit number share one; or a mapping of each pin that reaches a detector to
# it, or to [detector, the chip's own selection of the pin there].
# `per_core` says that each core has interrupt registers of its own, so two nodes may each take pins, and
# `cluster` which cluster they reach, where they do not reach every one.
PIN_INTERRUPT_FIELDS = ("triggers", "channel", "per_core", "cluster", "ref")
PIN_CHANNELS = ("pin", "bit")
# Each trigger and its bit of KICKOS_PIN_TRIGGERS, the enum kos_pin_trigger value that names it.
PIN_TRIGGERS = {"rise": 1, "fall": 2, "both": 3, "high": 4, "low": 8}
MATRIX_FIELDS = ("shift", "mask", "when", "gpio", "signals", "lacks", "ref")
# A level LED lights at its `active` level; an addressable one is sent its state as data.
LED_KINDS = ("level", "addressable")


class Window:
    """`count` instances `stride` apart, labelled `<label>/<k>` when there is more than one."""

    def __init__(self, space, label, base, size, reach, node, count=1, stride=0):
        self.space = space
        self.label = label
        self.base = base
        self.size = size
        self.reach = reach
        self.node = node
        self.count = count
        self.stride = stride

    def start(self, k):
        return self.base + k * self.stride

    def name(self, k):
        if self.count == 1:
            return self.label
        return "%s/%d" % (self.label, k)


class Device:
    def __init__(self, name, node):
        self.name = name
        self.node = node
        self.window = None
        self.ports = None
        self.channels = {}
        self.channel_windows = {}
        self.count = None
        self.stride = None
        # The pins of one port, on a device whose bits are pins.
        self.pins = None
        # ([(pin, its `gpio` function)], node) where it names its pins, else None; and the number of
        # its first port where it states one.
        self.pin_names = None
        self.first_port = None
        # The pins one register reaches, where that is fewer than a port's.
        self.group = None
        # The port device whose pins this one's window drives, instance for instance, and its node.
        self.drives = None
        self.drives_node = None
        self.lines = {}
        # {line: {cluster: its source number there}}, the cluster None for every one.
        self.sources = {}
        # {line: its trigger}, for each line that states one.
        self.triggers = {}
        self.owner = None
        # The builds it exists on, one of DEVICE_CONDITIONS, or None for every one.
        self.when = None
        self.sysreg = False
        self.bus_master = False
        self.usb_device = False
        # The kernel drives the reset pin a board names for the PHY of this Ethernet controller.
        self.phy_reset = False
        # Its channels are one gate: a register inside each channel's window reaches them all.
        self.module_gate = False
        self.cluster = None
        # The offset of each privileged register, in the chip file's order.
        self.registers = []
        self.ref = None
        self.symbol = None
        # [Block], in the chip file's order.
        self.blocks = []
        # The offset of the register a per-peripheral partition gate assigns it by, or None.
        self.gate_register = None
        self.gate_register_node = None
        # The kernel's devices, by name, that arch_periph_enable and arch_periph_disable write for it: its
        # clocks and its resets. And where the manual has them, and the node the list is at.
        self.switched_by = []
        self.switched_ref = None
        self.switched_node = None
        # {class: {role: signal}} of the classes it can run, each role in its class's order.
        self.classes = {}
        # An SPI controller's own chip-select lines, by name, line k at place k.
        self.select_lines = []
        # {channel or line: Named}
        self.channel_names = {}
        self.line_names = {}
        # {line: {cluster: the ref of its number there}}, for each number that states its own.
        self.number_refs = {}

    def source(self, line, cluster):
        """The source number of `line` on `cluster`, or None where that cluster has no such line."""
        numbers = self.sources.get(line, {})
        return numbers.get(cluster, numbers.get(None))

    def sources_on(self, cluster):
        """{line: its source number} of the lines `cluster` has, in the chip file's order."""
        return {line: self.source(line, cluster) for line in self.sources if self.source(line, cluster) is not None}


class Gate:
    """One unit of a region `partition_gate`."""

    def __init__(self, name):
        self.name = name
        # The regions it holds, the reset catch-all among them.
        self.regions = None
        # The device windows it fronts, and the memory it fronts for every node but node 0, each a
        # (base, size).
        self.ranges = []
        self.memory = []
        # What every node but node 0 has its kernel hold through it, each a (base, size, access).
        self.kernel = []


class PartitionGate:
    def __init__(self, kind):
        self.kind = kind
        # The device a per-peripheral gate is programmed through, or None.
        self.device = None
        # {name: Gate} of a region gate, in the chip file's order.
        self.gates = {}
        # {register offset: name} of a per-peripheral gate's registers no node is ever assigned.
        self.never_assigned = {}
        # Of a `pmp` gate, the entries a core has, and a Window over each range every node's kernel reaches.
        self.entries = None
        self.every_node = []


class Named:
    """The `ref` and `symbol` an entry states, each None when it states none, and the condition
    a line exists under, None for always."""

    def __init__(self, ref=None, symbol=None):
        self.ref = ref
        self.symbol = symbol
        self.when = None


class Block:
    def __init__(self, name, offset, named):
        self.name = name
        self.offset = offset
        self.ref = named.ref
        self.symbol = named.symbol


class Memory:
    def __init__(self, name, size, bases, named):
        self.name = name
        self.size = size
        self.host_placed = False
        # {cluster or PART: base}
        self.bases = bases
        self.ref = named.ref
        self.symbol = named.symbol
        # (region, access), or None
        self.link = None


class Board:
    def __init__(self, chip, console):
        self.chip = chip
        self.console = console
        # [(role, pin, selector)] of the console's pins, in the board file's order.
        self.console_pins = []
        # (pin, active, kind) of the LED the kernel blinks at its terminal panic, or None; active is
        # None when addressable. Its pin stays a GPIO a task may hold.
        self.diag_led = None
        # {pin: why the running system needs it}, which no task takes.
        self.system = {}
        # [Memory] soldered on the board, in the board file's order.
        self.memory = []
        # {pin: what the board spends it on}
        self.wired = {}
        # [BoardDevice], in the board file's order.
        self.devices = []
        # {field: value} of `emulator`, or None where no emulator runs the board.
        self.emulator = None
        # (size, ref) of the flash a ROM boots the image from, or None where the board states none.
        self.flash = None
        # The `psci_el1` of `boot`, or None where the board states none.
        self.boot = None


class BoardDevice:
    def __init__(self, name, path, function_prefix, pins, chip_selects):
        # The /dev path a class opens it as.
        self.name = name
        # The /raw path of the device it runs on.
        self.path = path
        self.function_prefix = function_prefix
        self.pins = pins
        # In the board file's order, which is a chip select's number: each a pin, or a line of the
        # controller's own, which `select_lines` maps to its number there.
        self.chip_selects = chip_selects
        self.select_lines = {}
        # The class its name states.
        self.device_class = None
        # The class whose roles its pins take, or None for an entry of a class with none.
        self.role_class = None
        # [(role, selector or None)] of each pin, beside `pins`, under such a class: None where a
        # matrix carries the role's signal to the pin.
        self.roles = []
        # {pin: {setting: value}} of the pads the row states something of.
        self.settings = {}
        # (address, mode, part or None, reset pin or None) of the PHY of an Ethernet device, or None for another class.
        self.phy = None

    def select_pins(self):
        return [name for name in self.chip_selects if name not in self.select_lines]


class Pad:
    def __init__(self):
        self.mask = 0
        self.select_shift = 0
        # The bits every word carries, a chip select's included.
        self.arm = 0
        self.function = 0
        self.release = 0
        # {class: bits, or {role: bits}}
        self.classes = {}
        # {selector: bits} beside the selector's own value.
        self.selectors = {}
        # {setting: {value: bits}} of what the chip's pads can be set to.
        self.settings = {}
        # {setting: value} where a row states none.
        self.default = {}
        # [(pins or None, selectors or None, {setting: [value]}, what)]: what fewer values those pins, or
        # any pin at those selectors, take, and what such a pin is there, or None.
        self.limits = []
        # (shift, mask, enable): where the word carries a pin's `input_select`, or None.
        self.input_select = None

    def offered(self, pin, selector, setting):
        """The values `setting` takes on `pin` at `selector`."""
        values = list(self.settings.get(setting, ()))
        for pins, selectors, limited, what in self.limits:
            if setting in limited and (pins is None or pin in pins) and (selectors is None or selector in selectors):
                values = [value for value in values if value in limited[setting]]
        return values

    def cause(self, pin, selector, setting, value):
        """What `pin` is at `selector` that keeps `value` of `setting` from it, or None."""
        for pins, selectors, limited, what in self.limits:
            if what is not None and selector in selectors and value not in limited.get(setting, (value,)):
                if value in self.settings.get(setting, ()):
                    return what
        return None


class PinMux:
    """Where the word kos_pinmux_set takes carries a pin's function."""

    def __init__(self):
        # The selector field, as a selector's value reads once shifted down.
        self.shift = 0
        self.mask = 0
        # (mask, value): the selector routes the pin only in a word reading so under the mask.
        self.when = (0, 0)
        # The selectors that route the pin to no device.
        self.gpio = []
        # A second selector the word carries, the output signal of a matrix that reaches every pin,
        # as a PinMux whose `signals` are {function: selector}, or None.
        self.matrix = None
        # A third, the input signal of the device the pin's level reaches, stated likewise.
        self.inputs = None
        self.signals = {}
        # The pins such a matrix does not reach.
        self.lacks = ()
        # The kernel's devices kos_pinmux_set writes, by name, stated beside a `pmp` partition gate.
        self.devices = []
        self.ref = None


class PinInterrupts:
    """How the pins of this chip interrupt."""

    def __init__(self):
        self.triggers = []
        # `pin`, `bit`, or {pin: [channel, selection]}
        self.channel = None
        self.per_core = False
        self.cluster = None
        self.ref = None


class Gpio:
    """How the GPIO class makes a pin of this chip an input and an output."""

    def __init__(self):
        # {direction: (word, [the settings it leaves out])}
        self.directions = {}
        # (low, high), or None where a register of the port says which way a pin goes.
        self.levels = None
        # The pins with no output.
        self.input_only = ()


class Protection:
    def __init__(self, unit):
        self.unit = unit
        self.covers_devices = None
        self.memory_type = None
        self.page = None
        self.granule = None
        self.privilege = True
        self.io_ports = None
        self.driven = True
        self.silent_gate = False


class Chip:
    def __init__(self, name, path):
        self.name = name
        self.path = path
        self.clusters = []
        self.multi_arch = False
        self.data_cache = True
        self.devices = {}
        # {cluster or PART: Protection} for each view whose unit is known.
        self.protection = {}
        # {cluster or PART: (base, size) of the memory entry its user arena is carved from}
        self.arena = {}
        # {cluster or PART: the bank line in that arena no block may run across, or None}
        self.arena_line = {}
        # {cluster or PART: (kind, size, ranges)} for each view whose unit has a `device_gate`,
        # ranges being a list of (base, size), or None when the gate covers every window.
        self.gates = {}
        # {pin: {selector: function}}, or None when `pins` could not be read.
        self.pins = {}
        # {(pin, selector): (input_select, ref)} of each function stated as a mapping.
        self.pin_details = {}
        # Pad, or None on a chip that states none.
        self.pad = None
        # PinMux, or None on a chip whose pins have no function to select.
        self.pinmux = None
        # Gpio, or None on a chip the GPIO class does not run on.
        self.gpio = None
        # PinInterrupts, or None on a chip whose pins the kernel takes no interrupt from.
        self.pin_interrupts = None
        self.manual = None
        self.arch = None
        # {cluster: arch} for a part whose clusters carry their own
        self.cluster_arch = {}
        # {cluster: line_offset}
        self.line_offsets = {}
        # {field: value} and {field: ref} of `interrupts`
        self.interrupts = {}
        # The rate of the counter the kernel's clock and a user read both count, or None.
        self.timebase_hz = None
        self.refs = {}
        self.namespace = None
        self.line_enum = None
        # The LED kinds the chip's code drives as the diagnostic LED.
        self.led_kinds = ("level",)
        # The device the chip's code drives an addressable diagnostic LED through, and its node.
        self.addressable_led = None
        self.addressable_led_node = None
        # [Memory], in the chip file's order.
        self.memory = []
        # [Window] of every device and memory entry, and {(view, region): node} of each link region.
        self.windows = []
        self.links = {}
        # {cluster or PART: whether its cores share one kernel's memory coherently}
        self.smp = {}
        # {cluster or PART: the most cores its `count` gives}
        self.core_max = {}
        # {cluster or PART: its `release`}, for each armv8a view of several cores.
        self.release = {}
        # The PartitionGate, or None.
        self.partition_gate = None
        # The esptool elf2image options of the image its ROM boots, or None where the ROM boots none.
        self.esptool_image = None
        # (dir, [sources]) below arch/ that this chip's archive compiles against its own headers,
        # or None where the file states `family: none`.
        self.family = None
        # Whether arch_shutdown ends the run with a status the harness reads, so a fault exits.
        self.exits_on_fault = None
        # The core's name on the boot banner, where no compiler flag names it.
        self.cpu = None
        # Whether the core checks each stack pointer against a limit register.
        self.stack_limit = False
        # [(base, size, ref)] of the bus apertures a device window lies in, in the chip file's order,
        # and each as a Window.
        self.apertures = []
        self.aperture_windows = []

    def driving(self, name, rest):
        """The /raw path of the device whose `drives` names device `name`, down to the instance `rest`
        spells, or None where none does."""
        for device in self.devices.values():
            if device.drives == name:
                return "/raw/" + "/".join([device.name] + rest)
        return None

    def gpio_window(self, pin):
        """The /raw path of the window that drives `pin` as a GPIO, or None."""
        function = (self.pins or {}).get(pin, {}).get("gpio")
        if function is None:
            return None
        parts = function.split(".")[:-1]
        return self.driving(parts[0], parts[1:]) or "/raw/" + "/".join(parts)

    def gpio_group(self, pin):
        """(window, group): the registers `pin` is a bit of."""
        parts = self.pins[pin]["gpio"].split(".")
        device = self.devices[parts[0]]
        return (self.gpio_window(pin), int(parts[-1]) // (device.group or device.pins))


# A part with no clusters reaches its windows as one view, named by None.
PART = None
M_PROFILE = ("armv6m", "armv7m")
MAP_REGION = 0x20000000


def check_chip(path, text, report):
    """The chip a board resolves against, or None when its file cannot be read at all."""
    f = File(path, report)
    root = f.load(text)
    if root is None:
        return None
    top = f.fields(root, "the chip file", CHIP_FIELDS,
                   ("version", "chip", "manual", "interrupts", "devices", "family", "exits_on_fault"))
    if top is None or not f.version(top, "the chip file", CHIP_VERSIONS):
        return None
    folder = os.path.basename(os.path.dirname(os.path.abspath(path)))
    if "chip" in top:
        name = f.name(top["chip"], "`chip`", FILE_NAME)
        if name is not None and name != folder:
            f.refuse(top["chip"], "chip.name-mismatch",
                     "`chip: %s` sits in platform/%s/, which names it `%s`" % (name, folder, folder))
    chip = Chip(folder, path)

    if "data_cache" in top:
        chip.data_cache = f.boolean(top["data_cache"], "`data_cache`") is not False
    if "esptool_image" in top:
        chip.esptool_image = words(f, top["esptool_image"], "`esptool_image`")
    if "exits_on_fault" in top:
        chip.exits_on_fault = f.boolean(top["exits_on_fault"], "`exits_on_fault`") is True
    if "cpu" in top:
        chip.cpu = f.name(top["cpu"], "`cpu`", IDENTIFIER)
    if "stack_limit" in top:
        chip.stack_limit = f.boolean(top["stack_limit"], "`stack_limit`") is True
    if "family" in top:
        chip.family = check_family(f, top["family"])
    if "arch" in top:
        chip.arch = f.name(top["arch"], "`arch`", IDENTIFIER)
    if chip.stack_limit and chip.arch is not None and chip.arch != "armv7m":
        f.refuse(top["stack_limit"], "chip.stack-limit-arch",
                 "`stack_limit` names the ARMv8-M Mainline limit registers, which only an armv7m "
                 "chip's core can carry")
    if "manual" in top:
        chip.manual = check_text(f, top["manual"], "`manual`")
    if "c" in top:
        check_c(f, top["c"], chip)
    if "timebase" in top:
        timebase = f.fields(top["timebase"], "`timebase`", TIMEBASE_FIELDS, ("hz",))
        if timebase is not None and "hz" in timebase:
            chip.timebase_hz, chip.refs["timebase_hz"] = check_valued(
                f, timebase["hz"], "`timebase` hz", lambda node, what: f.integer(node, what, 32))

    if chip.arch == "rv64imac" and chip.timebase_hz is None:
        f.refuse(root, "form.missing",
                 "an rv64imac chip needs `timebase`: the user clock reads the time CSR at its rate")
    translates = check_cores(f, top, root, chip)
    devices = {}
    if "devices" in top:
        devices = f.mapping(top["devices"], "`devices`")
    windows = []
    if devices is not None:
        for device_name, (key, value) in devices.items():
            device = check_device(f, chip, key, value, windows)
            if device is not None:
                chip.devices[device_name] = device
    if chip.addressable_led is not None and devices is not None and chip.addressable_led not in devices:
        f.refuse(chip.addressable_led_node, "chip.device-unknown",
                 "`c` addressable_led names `%s`, which is no device of this chip" % chip.addressable_led)

    if "partition_gate" in top:
        chip.partition_gate = check_partition_gate(f, top["partition_gate"], chip, devices)

    check_memory(f, top, root, chip, translates, windows)
    if "pad" in top:
        chip.pad = check_pad(f, top["pad"])
    if "pinmux" in top:
        chip.pinmux = check_pinmux(f, chip, top["pinmux"], "`pinmux`", PINMUX_FIELDS)
        gated = chip.partition_gate is not None and chip.partition_gate.kind == "pmp"
        if gated and chip.pinmux is not None and not chip.pinmux.devices:
            f.refuse(top["pinmux"], "form.missing",
                     "`pinmux` needs `devices`, what kos_pinmux_set writes: the `partition_gate` of kind `pmp` may close "
                     "them to a node")
    if "gpio" in top:
        chip.gpio = check_gpio(f, chip, top["gpio"])
    for device in chip.devices.values():
        if device.switched_node is not None:
            check_switched_by(f, chip, device)
        if device.drives is not None:
            check_drives(f, chip, device)
        if any(device.classes.values()) and "pad" not in top:
            f.refuse(device.node, "chip.pad-word",
                     "device `%s` states the pin roles of a class, and the chip states no `pad` to make its "
                     "pins' words from" % device.name)
    if "pins" in top:
        check_chip_pins(f, top["pins"], chip, devices)
    if chip.pins is not None:
        name_port_pins(f, chip)
        if chip.gpio is not None:
            for pin, node in chip.gpio.input_only:
                if pin is not None and "gpio" not in chip.pins.get(pin, ()):
                    f.refuse(node, "chip.pad-word", "`gpio` input_only names `%s`, which is no GPIO of this chip" % pin)
            chip.gpio.input_only = [pin for pin, node in chip.gpio.input_only]
    if "pin_interrupts" in top:
        chip.pin_interrupts = check_pin_interrupts(f, chip, top["pin_interrupts"])
    check_overlaps(f, chip, windows)
    check_apertures(f, top, root, chip, windows)
    check_gate_edges(f, chip, windows)
    check_shared_ranges(f, chip, windows)
    chip.windows = windows
    if "interrupts" in top:
        check_interrupts(f, top["interrupts"], chip)
    check_symbols(f, chip)
    check_reserved(f, top, root, chip)
    check_address_width(f, chip, windows)
    return chip


def aperture_views(chip):
    """The views whose unit bounds a device window by the chip's `apertures`."""
    return [view for view, protection in chip.protection.items() if protection.unit in APERTURE_UNITS]


def check_apertures(f, top, root, chip, windows):
    """The bus apertures a device window lies in: no memory entry inside one, and every window of a
    device the kernel does not hold inside one."""
    if any(view not in chip.protection for view in cluster_views(chip, None)):
        return
    views = aperture_views(chip)
    if "apertures" not in top:
        if views:
            f.refuse(root, "form.missing",
                     "the chip file needs `apertures`, the bus windows a device window lies in: its unit "
                     "protects memory without translating")
        return
    if not views:
        f.refuse(top["apertures"], "form.inapplicable",
                 "`apertures` bound the device windows of a unit that protects memory without translating, "
                 "and this part has none")
        return
    items = f.sequence(top["apertures"], "`apertures`")
    if items is None:
        return
    if not items:
        f.refuse(top["apertures"], "form.missing", "`apertures` lists none, so no device window would be admitted")
    rows = []
    for item in items:
        values = f.fields(item, "aperture", ("window", "ref"), ("window",))
        if values is None or "window" not in values:
            continue
        window = check_range(f, values["window"], "aperture window", "size")
        if window is None:
            continue
        rows.append(Window("mem", "aperture [0x%X, 0x%X]" % window, window[0], window[1],
                           cluster_views(chip, None), values["window"]))
        chip.apertures.append((window[0], window[1], check_ref(f, values)))
    check_address_width(f, chip, rows)
    for row in rows:
        for w in windows:
            if w.space != "mem" or not w.label.startswith("memory ") or not set(w.reach) & set(row.reach):
                continue
            if overlap(w, row) is not None:
                f.refuse(row.node, "chip.aperture-memory",
                         "%s overlaps %s at 0x%X, and a device window over memory would hand a task what "
                         "lies there" % (row.label, w.label, w.base))
                break
    for w in windows:
        if w.space != "mem" or not w.label.startswith("/raw/") or not set(w.reach) & set(views):
            continue
        device = chip.devices.get(w.label.split("/")[2])
        if device is None or device.owner == "kernel":
            continue
        for k in range(w.count):
            start = w.start(k)
            if not any(base <= start and start + w.size <= base + size for base, size, ref in chip.apertures):
                f.refuse(w.node, "chip.aperture-outside",
                         "the window of %s at 0x%X lies in no `apertures` row, so no task could be granted it"
                         % (w.name(k), start))
                break
    chip.aperture_windows = rows


def check_partition_gate(f, node, chip, devices):
    gate = f.fields(node, "`partition_gate`",
                    ("kind", "device", "gates", "never_assigned", "entries", "every_node"), ("kind",))
    if gate is None or "kind" not in gate:
        return None
    kind = f.enum(gate["kind"], "`partition_gate` kind", GATE_KINDS)
    if kind is None:
        return None
    found = PartitionGate(kind)
    check_gate_shape(f, node, gate, kind)
    if "entries" in gate:
        found.entries, _ = check_valued(f, gate["entries"], "`partition_gate` entries",
                                        lambda item, label: check_size(f, item, label, 8))
        if found.entries is not None and found.entries > pmp.SEATED:
            f.refuse(gate["entries"], "form.range",
                     "`partition_gate` entries is %d, and the start code seats %d" % (found.entries, pmp.SEATED))
    if "every_node" in gate:
        found.every_node = check_every_node(f, gate["every_node"], chip, devices)
    named = []
    if "device" in gate:
        found.device = f.name(gate["device"], "`partition_gate` device", IDENTIFIER)
        named.append((found.device, gate["device"]))
    units = {}
    if "gates" in gate:
        units = f.mapping(gate["gates"], "`partition_gate` gates") or {}
    for name, (key, value) in units.items():
        what = "partition gate `%s`" % name
        named.append((f.name(key, what, IDENTIFIER), key))
        values = f.fields(value, what, GATE_FIELDS, ("regions", "ranges"))
        if values is None:
            continue
        unit = Gate(name)
        if "regions" in values:
            unit.regions, _ = check_valued(f, values["regions"], "%s regions" % what,
                                           lambda item, label: check_size(f, item, label, 8))
        for field in ("ranges", "memory"):
            if field in values:
                setattr(unit, field, check_gate_ranges(f, values[field], "%s %s range" % (what, field)) or [])
        items = []
        if "kernel" in values:
            items = f.sequence(values["kernel"], "%s kernel" % what) or []
        for item in items:
            held = f.fields(item, "%s kernel range" % what, ("window", "access", "ref"), ("window", "access"))
            if held is None or "window" not in held or "access" not in held:
                continue
            window = check_range(f, held["window"], "%s kernel window" % what, "size")
            access = f.name(held["access"], "%s kernel access" % what, ACCESS)
            if "ref" in held:
                check_text(f, held["ref"], "%s kernel ref" % what)
            if window is not None and access is not None:
                unit.kernel.append((window[0], window[1], access))
        found.gates[name] = unit
    for target, at in named:
        if target is not None and devices is not None and target not in devices:
            f.refuse(at, "chip.device-unknown",
                     "`partition_gate` names `%s`, which is no device of this chip" % target)
    never = {}
    if "never_assigned" in gate:
        never = f.mapping(gate["never_assigned"], "`partition_gate` never_assigned") or {}
    for name, (key, value) in never.items():
        f.name(key, "`partition_gate` never_assigned", IDENTIFIER)
        offset = f.integer(value, "`partition_gate` never_assigned `%s`" % name, 16)
        if offset is not None:
            found.never_assigned[offset] = name
    claimed = {}
    for name, device in chip.devices.items():
        register = device.gate_register
        if register is None:
            continue
        if register in found.never_assigned:
            f.refuse(device.gate_register_node, "chip.gate-register",
                     "device `%s` names gate register 0x%X, which is %s's, and `partition_gate` never_assigned "
                     "names it" % (name, register, found.never_assigned[register]))
        elif register in claimed:
            f.refuse(device.gate_register_node, "chip.gate-register",
                     "device `%s` names gate register 0x%X, which device `%s` names too, so one register would "
                     "assign both" % (name, register, claimed[register]))
        else:
            claimed[register] = name
    return found


def check_gate_shape(f, node, gate, kind):
    """A `pmp` gate states its `entries` and what `every_node` reaches, and no other kind does."""
    own = ("entries", "every_node")
    for field in own:
        if kind == "pmp" and field not in gate:
            f.refuse(node, "form.missing", "`partition_gate` of kind `pmp` needs `%s`" % field)
    for field, value in gate.items():
        if field != "kind" and (field in own) != (kind == "pmp"):
            f.refuse(value, "form.inapplicable", "`partition_gate` of kind `%s` has no `%s`" % (kind, field))


def check_every_node(f, node, chip, devices):
    """A Window over each device or window every node's kernel reaches."""
    ranges = []
    for item in f.sequence(node, "`partition_gate` every_node") or ():
        what = "`partition_gate` every_node window"
        if isinstance(item, MappingNode):
            values = f.fields(item, what, ("window", "ref"), ("window",))
            if values is None or "window" not in values:
                continue
            check_ref(f, values)
            window = check_range(f, values["window"], what, "size")
            if window is not None:
                what = "the window at 0x%X" % window[0]
        else:
            name = f.name(item, "`partition_gate` every_node", IDENTIFIER)
            if name is None or devices is None:
                continue
            what = "`/raw/%s`" % name
            window = None
            if name in chip.devices:
                window = chip.devices[name].window
            if window is None:
                f.refuse(item, "chip.device-unknown",
                         "`partition_gate` every_node names `%s`, which is no device of this chip with a `window`"
                         % name)
        if window is not None:
            ranges.append(Window("mem", what, window[0], window[1], cluster_views(chip, None), item))
    return ranges


def check_shared_ranges(f, chip, windows):
    """chip.gate-shared: memory, or a device a task may hold, in what a `pmp` gate opens to every node."""
    if chip.partition_gate is None:
        return
    for shared in chip.partition_gate.every_node:
        for w in windows:
            if w.space != "mem" or overlap(shared, w) is None:
                continue
            if w.label.startswith("/raw/") and chip.devices[w.label.split("/")[2]].owner == "kernel":
                continue
            f.refuse(shared.node, "chip.gate-shared",
                     "`partition_gate` every_node opens %s, 0x%X bytes, to every node, and %s is there, which one node "
                     "holds" % (shared.label, shared.size, w.label))


def check_valued(f, node, what, read):
    """(value, ref): `node` read as a value, or a mapping of its `value` and the `ref` beside it."""
    if isinstance(node, MappingNode):
        values = f.fields(node, what, ("value", "ref"), ("value",))
        if values is None or "value" not in values:
            return None, None
        return read(values["value"], what), check_ref(f, values)
    return read(node, what), None


def host_runs(chip):
    """Whether the host runs the part."""
    return any(protection.unit == "mprotect" for protection in chip.protection.values())


def protecting_views(chip):
    """The views whose unit is a region unit or `mmu`."""
    return [view for view, protection in chip.protection.items() if protection.unit not in (None, "none")]


def check_reserved(f, top, root, chip):
    """A protecting part holds a window for life, or says `reserved: none`."""
    stated_none = False
    if "reserved" in top:
        stated_none = f.enum(top["reserved"], "`reserved`", ("none",)) == "none"
    for view in protecting_views(chip):
        held = [device.name for device in chip.devices.values()
                if device.owner == "kernel" and (device.window is not None or device.channel_windows)
                and view in cluster_views(chip, device.cluster)]
        where = "the part"
        if view is not PART:
            where = "cluster `%s`" % view
        if held and stated_none:
            f.refuse(top["reserved"], "chip.reserved",
                     "`reserved: none`, and %s holds /raw/%s for life" % (where, held[0]))
            return
        if not held and not stated_none:
            f.refuse(root, "chip.reserved",
                     "%s protects memory and the kernel holds no window of it; mark the devices the kernel "
                     "holds `owner: kernel`, or state `reserved: none`" % where)
            return


def check_address_width(f, chip, windows):
    """A window past the addresses its view's architecture reaches."""
    for w in windows:
        if w.space != "mem":
            continue
        for view in w.reach:
            arch = chip.cluster_arch.get(view, chip.arch)
            bits = ADDRESS_BITS.get(arch)
            end = w.start(w.count - 1) + w.size
            if bits is not None and end > 1 << bits:
                f.refuse(w.node, "chip.address-width", "%s ends at 0x%X, past the %d-bit addresses of `%s`"
                         % (w.name(w.count - 1), end, bits, arch))
                break


def check_text(f, node, what):
    """A string the generated headers carry in a comment."""
    text = f.string(node, what)
    if text is None:
        return None
    if not TEXT.fullmatch(text) or "*/" in text or "\\" in text:
        f.refuse(node, "form.text",
                 "%s `%s` is not printable ASCII free of `*/` and backslashes, which a C comment carries"
                 % (what, text.encode("ascii", "backslashreplace").decode("ascii")))
        return None
    return text


def device_symbols(device):
    """[(symbol, value, ref)] of the device's windows, their sizes, blocks and stride, in the chip
    file's order."""
    up = device.name.upper()
    symbols = []
    if device.window is not None and device.count is not None:
        symbols.append((device.symbol or up + "0_BASE", device.window[0], device.ref))
        symbols.append((up + "_STRIDE", device.stride, device.ref))
        symbols.append((up + "_SIZE", device.window[1], device.ref))
    elif device.window is not None or device.ports is not None:
        window = device.window or device.ports
        symbols.append((device.symbol or up + "_BASE", window[0], device.ref))
        symbols.append((up + "_SIZE", window[1], device.ref))
    for channel, window in device.channel_windows.items():
        named = device.channel_names[channel]
        symbol = named.symbol or "%s_%s_BASE" % (up, channel.upper())
        symbols.append((symbol, window[0], named.ref or device.ref))
        symbols.append(("%s_%s_SIZE" % (up, channel.upper()), window[1], named.ref or device.ref))
    for block in device.blocks:
        symbol = block.symbol or "%s_%s_BASE" % (up, block.name.upper())
        symbols.append((symbol, device.window[0] + block.offset, block.ref))
    return symbols


def device_layout(device):
    """[(macro, value, ref)] of the device's chip_layout.h definitions."""
    name = device.name.upper()
    values = []
    if device.window is not None and device.count is not None:
        values.append(("KICKOS_LAYOUT_%s0_BASE" % name, device.window[0], device.ref))
        values.append(("KICKOS_LAYOUT_%s_STRIDE" % name, device.stride, None))
        values.append(("KICKOS_LAYOUT_%s_SIZE" % name, device.window[1], None))
    elif device.window is not None:
        values.append(("KICKOS_LAYOUT_%s_BASE" % name, device.window[0], device.ref))
        values.append(("KICKOS_LAYOUT_%s_SIZE" % name, device.window[1], None))
    for channel, window in device.channel_windows.items():
        values.append(("KICKOS_LAYOUT_%s_%s_BASE" % (name, channel.upper()), window[0],
                       device.channel_names[channel].ref or device.ref))
    return values


def memory_layout(entry, base):
    """[(macro, value, ref)] of the memory entry's chip_layout.h definitions."""
    name = entry.name.upper()
    return [("KICKOS_LAYOUT_%s_BASE" % name, base, entry.ref),
            ("KICKOS_LAYOUT_%s_SIZE" % name, entry.size, None)]


def line_macro(symbol):
    """The chip_layout.h definition of the line whose C name is `symbol`."""
    return "KICKOS_LAYOUT_LINE_" + symbol


def memory_symbol(entry):
    return entry.symbol or entry.name.upper() + "_BASE"


def line_symbols(device, cluster=PART):
    """[(symbol, line, ref)] of the device's lines, in the chip file's order, the ref being that of the
    number `cluster` has where that states one."""
    symbols = []
    for line in device.sources:
        named = device.line_names[line]
        symbols.append((named.symbol or "%s_%s" % (device.name.upper(), line.upper()), line,
                        device.number_refs.get(line, {}).get(cluster, named.ref)))
    return symbols


def check_symbols(f, chip):
    """Two entries whose C names are one name, in the mmap namespace, the line enum or the layout."""
    names = {}
    lines = {}
    layout = {}
    for device in chip.devices.values():
        for symbol, value, ref in device_symbols(device):
            refuse_collision(f, names, symbol, device.node, "/raw/%s" % device.name)
        for symbol, line, ref in line_symbols(device):
            fresh = symbol not in lines
            refuse_collision(f, lines, symbol, device.node, "/raw/%s" % device.name)
            if fresh:
                refuse_collision(f, layout, line_macro(symbol), device.node, "/raw/%s" % device.name)
        for symbol, value, ref in device_layout(device):
            refuse_collision(f, layout, symbol, device.node, "/raw/%s" % device.name)
    for entry in chip.memory:
        refuse_collision(f, names, memory_symbol(entry), entry.node, "memory `%s`" % entry.name)
        for symbol, value, ref in memory_layout(entry, 0):
            refuse_collision(f, layout, symbol, entry.node, "memory `%s`" % entry.name)


def refuse_collision(f, seen, symbol, node, what):
    if symbol in seen:
        f.refuse(node, "chip.symbol-collision",
                 "%s is named `%s` in C, as %s on line %d is"
                 % (what, symbol, seen[symbol][1], line_of(seen[symbol][0])))
        return
    seen[symbol] = (node, what)


def check_ref(f, values):
    """The `ref` among `values`, or None."""
    if "ref" not in values:
        return None
    return check_text(f, values["ref"], "`ref`")


def check_named(f, values, what):
    """The `ref` and `symbol` among `values`."""
    named = Named(check_ref(f, values))
    if "symbol" in values:
        named.symbol = f.name(values["symbol"], "%s symbol" % what, C_IDENTIFIER)
    return named


def check_c(f, node, chip):
    values = f.fields(node, "`c`", ("namespace", "line_enum", "led", "addressable_led"), ())
    if values is None:
        return
    if "namespace" in values:
        chip.namespace = f.name(values["namespace"], "`c` namespace", NAMESPACE)
    if "line_enum" in values:
        chip.line_enum = f.name(values["line_enum"], "`c` line_enum", LINE_ENUM)
    if "led" in values:
        kinds = []
        for item in f.sequence(values["led"], "`c` led") or ():
            kind = f.enum(item, "`c` led", LED_KINDS)
            if kind is not None:
                kinds.append(kind)
        chip.led_kinds = tuple(kinds)
    if "addressable_led" in values:
        chip.addressable_led_node = values["addressable_led"]
        chip.addressable_led = f.name(values["addressable_led"], "`c` addressable_led", IDENTIFIER)
    elif "addressable" in chip.led_kinds:
        f.refuse(node, "form.missing",
                 "`c` led lists `addressable`, so `c` needs addressable_led, the device the chip's code drives "
                 "it through")


def check_interrupts(f, node, chip):
    """`count` lines a controller has, the two thresholds below it, and every device's line under it."""
    values = f.fields(node, "`interrupts`", INTERRUPT_FIELDS, ("count",))
    if values is None:
        return
    for field in INTERRUPT_FIELDS:
        if field in values:
            chip.interrupts[field], chip.refs[field] = check_valued(
                f, values[field], "`interrupts` %s" % field, lambda n, what: f.integer(n, what, 16))
    count = chip.interrupts.get("count")
    if count is None:
        return
    for field in ("soft_only_from", "free_from"):
        value = chip.interrupts.get(field)
        if value is not None and value >= count:
            f.refuse(values[field], "chip.line-range",
                     "`interrupts` %s %d is past the %d lines `count` gives" % (field, value, count))
    for device in chip.devices.values():
        last = 0
        if device.count is not None:
            last = device.count - 1
        for line, numbers in device.sources.items():
            number = max(numbers.values())
            if number + last >= count:
                f.refuse(device.lines[line], "chip.line-range",
                         "line `/raw/%s/%s` %d is past the %d lines `interrupts` count gives"
                         % (device.name, line, number + last, count))


def check_protection(f, node, what, chip, view):
    """True when the unit translates, False when it does not, None when unknown."""
    values = f.fields(node, what, PROTECTION_FIELDS, ("unit",))
    if values is None or "unit" not in values:
        return None
    unit = f.enum(values["unit"], "%s unit" % what, UNITS)
    protection = Protection(unit)
    for field in ("covers_devices", "memory_type"):
        if unit is not None and unit != "none" and field not in values:
            f.refuse(node, "form.missing", "%s needs `%s`" % (what, field))
    for flag in ("covers_devices", "memory_type", "privilege", "io_ports", "driven"):
        if flag in values:
            setattr(protection, flag, f.boolean(values[flag], "%s `%s`" % (what, flag)))
    if "driven" in values and unit in ("mmu", "none"):
        f.refuse(values["driven"], "form.inapplicable",
                 "%s says whether a build drives its unit, which only a region unit leaves to the port" % what)
    if unit == "mmu" and "page" not in values:
        f.refuse(node, "form.missing", "%s needs `page`, the unit translating" % what)
    if "page" in values:
        page = check_size(f, values["page"], "%s `page`" % what, 32)
        if page is not None and page & (page - 1):
            f.refuse(values["page"], "chip.page-size", "%s `page` 0x%X is not a power of two" % (what, page))
            page = None
        if page is not None and unit is not None and unit != "mmu":
            f.refuse(values["page"], "chip.page-unit", "%s has a `page`, which only a translating unit has" % what)
        protection.page = page
    if unit in REGION_UNITS and "granule" not in values:
        f.refuse(node, "form.missing", "%s needs `granule`, the smallest region the unit describes" % what)
    if "granule" in values:
        granule = check_size(f, values["granule"], "%s `granule`" % what, 32)
        if granule is not None and granule & (granule - 1):
            f.refuse(values["granule"], "chip.granule-size", "%s `granule` %d is not a power of two" % (what, granule))
            granule = None
        if granule is not None and granule < UNIT_FLOOR.get(unit, 0):
            f.refuse(values["granule"], "chip.granule-floor",
                     "%s `granule` %d is below the %d bytes `%s` encodes" % (what, granule, UNIT_FLOOR[unit], unit))
            granule = None
        if granule is not None and unit is not None and unit not in REGION_UNITS:
            f.refuse(values["granule"], "form.inapplicable",
                     "%s has a `granule`, which only a region unit has" % what)
            granule = None
        protection.granule = granule
    if unit is not None:
        chip.protection[view] = protection
    if "device_gate" in values:
        gate = f.fields(values["device_gate"], "%s `device_gate`" % what, ("kind", "size", "per_thread", "ranges"),
                        ("kind", "size", "per_thread"))
        if gate is not None:
            kind = None
            size = None
            ranges = None
            if "ranges" in gate:
                ranges = check_gate_ranges(f, gate["ranges"], "%s `device_gate` range" % what)
            if "kind" in gate:
                kind = f.name(gate["kind"], "`device_gate` kind", IDENTIFIER)
            if "size" in gate:
                size = check_size(f, gate["size"], "`device_gate` size", 32)
            if kind is not None and size is not None and (ranges is not None or "ranges" not in gate):
                chip.gates[view] = (kind, size, ranges)
            if "per_thread" in gate:
                f.boolean(gate["per_thread"], "`device_gate` per_thread")
    if "bus_gate" in values:
        gate = f.fields(values["bus_gate"], "%s `bus_gate`" % what, ("kind", "per_thread", "traps"),
                        ("kind", "per_thread", "traps"))
        if gate is not None:
            if "kind" in gate:
                f.name(gate["kind"], "`bus_gate` kind", IDENTIFIER)
            for flag in ("per_thread", "traps"):
                if flag in gate:
                    value = f.boolean(gate[flag], "`bus_gate` %s" % flag)
                    if flag == "traps" and value is False:
                        protection.silent_gate = True
    if unit is None:
        return None
    return unit == "mmu"


def check_gate_ranges(f, node, what):
    """The `[base, size]` ranges, or None when one is refused."""
    items = f.sequence(node, "%ss" % what)
    if items is None:
        return None
    if not items:
        f.refuse(node, "form.missing", "%ss lists none; a gate over every device window leaves `ranges` out" % what)
        return None
    ranges = []
    for item in items:
        pair = check_range(f, item, what, "size")
        if pair is not None:
            ranges.append(pair)
    if len(ranges) != len(items):
        return None
    return ranges


def check_count_range(f, node, what):
    """The most cores of a count range, or None once refused."""
    pair = f.pair(node, what, "lo", "hi", (16, 16))
    if pair is None:
        return None
    lo, hi = pair
    if lo < 1 or hi < lo:
        f.refuse(node, "chip.core-count", "%s `[%d, %d]` is no range of cores" % (what, lo, hi))
        return None
    return hi


def check_release(f, values, what, arch, most):
    """The `release` of a view of `most` cores at most, or None. An armv8a view of several cores
    states one, and no other view does."""
    if "release" in values:
        if arch is not None and arch != "armv8a":
            f.refuse(values["release"], "form.inapplicable",
                     "%s release states what starts an armv8a core, and its cores are %s" % (what, arch))
            return None
        return f.enum(values["release"], "%s release" % what, CORE_RELEASES)
    if arch == "armv8a" and most is not None and most > 1:
        f.refuse(values["count"], "form.missing",
                 "%s has up to %d armv8a cores, so it needs `release`: what starts a core other than the first "
                 "where no firmware answers PSCI, `chip` for a mechanism of the chip's own or `psci` for none"
                 % (what, most))
    return None


def check_cores(f, top, root, chip):
    """Whether each view translates: {cluster or PART: bool}, leaving out what is unknown."""
    translates = {}
    cores = None
    if "cores" in top:
        cores = f.mapping(top["cores"], "`cores`")
    per_cluster = bool(cores) and "count" not in cores and "smp" not in cores
    if cores is not None and not per_cluster:
        values = f.select(cores, top["cores"], "`cores`", ("count", "smp", "release"), ("count",))
        most = None
        if "count" in values:
            most = check_count_range(f, values["count"], "`cores` count")
            chip.core_max[PART] = most
        if "smp" in values:
            chip.smp[PART] = f.boolean(values["smp"], "`cores` smp") is True
        release = check_release(f, values, "`cores`", chip.arch, most)
        if release is not None:
            chip.release[PART] = release
    if not per_cluster:
        if "arch" not in top:
            f.refuse(root, "form.missing", "the chip file needs `arch`, or one per cluster in `cores`")
        if "protection" not in top:
            f.refuse(root, "form.missing", "the chip file needs `protection`, or one per cluster in `cores`")
        else:
            unit = check_protection(f, top["protection"], "`protection`", chip, PART)
            if unit is not None:
                translates[PART] = unit
        return translates

    if "protection" in top:
        f.refuse(top["protection"], "form.exclusive",
                 "`protection` is given per cluster in `cores`, so not for the whole part")
    for cluster_name, (key, value) in cores.items():
        cluster = f.name(key, "cluster", IDENTIFIER)
        what = "cluster `%s`" % cluster_name
        values = f.fields(value, what, CLUSTER_FIELDS, ("protection",))
        if cluster is not None:
            chip.clusters.append(cluster)
        if values is None:
            continue
        if "arch" in values:
            arch = f.name(values["arch"], "%s `arch`" % what, IDENTIFIER)
            if cluster is not None and arch is not None:
                chip.cluster_arch[cluster] = arch
            chip.multi_arch = True
            if "arch" in top:
                f.refuse(values["arch"], "form.exclusive",
                         "%s has an `arch`, and so does the whole part" % what)
            if "line_offset" not in values:
                f.refuse(value, "form.missing",
                         "%s carries its own `arch`, so it needs `line_offset`" % what)
        elif "arch" not in top:
            f.refuse(value, "form.missing", "%s needs `arch`, the part naming none" % what)
        if "line_offset" in values:
            offset = f.integer(values["line_offset"], "%s `line_offset`" % what, 16)
            if cluster is not None and offset is not None:
                chip.line_offsets[cluster] = offset
            if "arch" not in values:
                f.refuse(values["line_offset"], "form.inapplicable",
                         "%s has a `line_offset`, which only a cluster with its own `arch` has" % what)
        most = None
        if "count" in values:
            most = check_count_range(f, values["count"], "%s count" % what)
            chip.core_max[cluster] = most
        if "smp" in values:
            smp = f.boolean(values["smp"], "%s smp" % what)
            if cluster is not None:
                chip.smp[cluster] = smp is True
        release = check_release(f, values, what, chip.cluster_arch.get(cluster, chip.arch), most)
        if release is not None and cluster is not None:
            chip.release[cluster] = release
        if "protection" in values:
            unit = check_protection(f, values["protection"], "%s protection" % what, chip, cluster)
            if unit is not None and cluster is not None:
                translates[cluster] = unit
    return translates


def check_size(f, node, what, bits):
    size = f.integer(node, what, bits)
    if size is not None and size == 0:
        f.refuse(node, "chip.zero-size", "%s is zero" % what)
        return None
    return size


def check_end(f, node, what, end):
    if end > 1 << 64:
        f.refuse(node, "form.range", "%s ends at 0x%X, past the 64-bit address space" % (what, end))
        return False
    return True


def check_range(f, node, what, second):
    """A `[base, size]`, base 64 bits wide and size 32."""
    pair = f.pair(node, what, "base", second, (64, 32))
    if pair is None:
        return None
    if pair[1] == 0:
        f.refuse(node, "chip.zero-size", "%s has a zero %s" % (what, second))
        return None
    if not check_end(f, node, what, pair[0] + pair[1]):
        return None
    return pair


def check_cluster_ref(f, chip, node, what):
    name = f.name(node, what, IDENTIFIER)
    if name is None:
        return None
    if name not in chip.clusters:
        known = "this part has no clusters"
        if chip.clusters:
            known = "its clusters are %s" % ", ".join(chip.clusters)
        f.refuse(node, "chip.cluster-unknown", "%s `%s` names no cluster; %s" % (what, name, known))
        return None
    return name


def cluster_views(chip, cluster):
    """The views a build on `cluster` runs under, every cluster's for None."""
    if cluster is not None:
        return (cluster,)
    if chip.clusters:
        return tuple(chip.clusters)
    return (PART,)


def coherent(chip, views):
    """Whether cores of `views` see one memory coherently: no data cache over it, or one cluster the chip
    states `smp`."""
    if not chip.data_cache:
        return True
    seen = set(views)
    if len(seen) != 1:
        return False
    return chip.smp.get(seen.pop(), False)


def unit_views(chip, cluster):
    """Each view a build on `cluster` runs under, as (view, Protection)."""
    return [(view, chip.protection[view]) for view in cluster_views(chip, cluster) if view in chip.protection]


def node_cluster(chip, cluster, node):
    """The cluster an image runs on. A composition names it as `cluster`, but where the clusters share an
    `arch`: there node n of a partition runs on the nth, and an image outside a partition on the first."""
    if cluster is not None or not chip.clusters:
        return cluster
    return chip.clusters[min(node or 0, len(chip.clusters) - 1)]


def reaches(device, cluster):
    return device.cluster is None or cluster is None or device.cluster == cluster


def check_line_order(f, lines, name):
    """A line's index is its position among its device's lines, so where a device's lines are all
    one prefix and a number, the line numbered k sits at position k."""
    if len(lines) < 2:
        return
    numbered = [re.fullmatch(r"([a-z_]*[a-z_])([0-9]+)", line) for line in lines]
    if any(m is None for m in numbered) or len(set(m.group(1) for m in numbered)) != 1:
        return
    for position, (line, m) in enumerate(zip(lines, numbered)):
        if int(m.group(2)) != position:
            f.refuse(lines[line], "chip.line-order",
                     "line `/raw/%s/%s` is at position %d among its device's lines, and a line's index is its "
                     "position, so `%s%d` must sit at position %d" % (name, line, position, m.group(1),
                                                                      int(m.group(2)), int(m.group(2))))


def check_device(f, chip, key, value, windows):
    name = f.name(key, "device", IDENTIFIER)
    if name is None:
        return None
    what = "device `%s`" % name
    device = Device(name, key)
    values = f.fields(value, what, DEVICE_FIELDS, ())
    if values is None:
        return device

    if "cluster" in values:
        device.cluster = check_cluster_ref(f, chip, values["cluster"], "%s cluster" % what)
    reach = cluster_views(chip, device.cluster)

    shapes = [field for field in ("window", "ports", "channels") if field in values]
    for extra in shapes[1:]:
        f.refuse(values[extra], "form.exclusive",
                 "%s has both `%s` and `%s`; it is one of the three" % (what, shapes[0], extra))
    spans = []
    if "window" in values:
        device.window = check_range(f, values["window"], "%s window" % what, "size")
        if device.window is not None:
            spans.append(("its window", device.window[1]))
    if "ports" in values and len(shapes) == 1:
        device.ports = check_range(f, values["ports"], "%s ports" % what, "count")
        if device.ports is not None:
            spans.append(("its port range", device.ports[1]))
            windows.append(Window("port", "/raw/%s" % name, device.ports[0], device.ports[1], reach,
                                  values["ports"]))
    if "channels" in values and len(shapes) == 1:
        channels = f.mapping(values["channels"], "%s channels" % what)
        if channels is not None:
            for channel_name, (ckey, cvalue) in channels.items():
                channel = f.name(ckey, "%s channel" % what, IDENTIFIER)
                cwhat = "channel `%s/%s`" % (name, channel_name)
                cvalues = f.fields(cvalue, cwhat, ("window", "ref", "symbol"), ("window",))
                if channel is None or cvalues is None or "window" not in cvalues:
                    continue
                window = check_range(f, cvalues["window"], "%s window" % cwhat, "size")
                device.channels[channel] = ckey
                device.channel_names[channel] = check_named(f, cvalues, cwhat)
                if window is not None:
                    device.channel_windows[channel] = window
                    spans.append(("the window of channel `%s`" % channel, window[1]))
                    windows.append(Window("mem", "/raw/%s/%s" % (name, channel), window[0], window[1],
                                          reach, cvalues["window"]))

    if "count" in values or "stride" in values:
        if "count" not in values:
            f.refuse(value, "form.missing", "%s has a `stride`, so it needs `count`" % what)
        elif "stride" not in values:
            f.refuse(value, "form.missing", "%s has a `count`, so it needs `stride`" % what)
        elif "window" not in values:
            f.refuse(value, "form.missing", "%s repeats at a `stride`, so it needs the `window` it repeats" % what)
        else:
            device.count = check_size(f, values["count"], "%s count" % what, 16)
            device.stride = check_size(f, values["stride"], "%s stride" % what, 32)
    if "pins" in values:
        device.pins = check_size(f, values["pins"], "%s pins" % what, 16)
    if "pin_names" in values:
        check_pin_names(f, values["pin_names"], device, what)
    if "group" in values:
        device.group = check_size(f, values["group"], "%s group" % what, 16)
    if "drives" in values:
        device.drives = f.name(values["drives"], "%s drives" % what, IDENTIFIER)
        device.drives_node = values["drives"]
    if device.window is not None and len(shapes) == 1:
        base, size = device.window
        if device.count is not None and device.stride is not None:
            if check_repeat(f, values, what, base, size, device.count, device.stride):
                windows.append(Window("mem", "/raw/%s" % name, base, size, reach, values["window"],
                                      device.count, device.stride))
        elif "count" not in values:
            windows.append(Window("mem", "/raw/%s" % name, base, size, reach, values["window"]))

    if "lines" in values:
        lines = f.mapping(values["lines"], "%s lines" % what)
        if lines is not None:
            for line_name, (lkey, lvalue) in lines.items():
                line = f.name(lkey, "%s line" % what, IDENTIFIER)
                lwhat = "line `%s/%s`" % (name, line_name)
                named = Named()
                if isinstance(lvalue, MappingNode):
                    lvalues = f.fields(lvalue, lwhat, ("number", "trigger", "ref", "symbol", "when"), ("number",))
                    if lvalues is None or "number" not in lvalues:
                        continue
                    named = check_named(f, lvalues, lwhat)
                    if "when" in lvalues:
                        named.when = f.enum(lvalues["when"], "%s `when`" % lwhat, LINE_CONDITIONS)
                    if line is not None and "trigger" in lvalues:
                        device.triggers[line] = f.enum(lvalues["trigger"], "%s `trigger`" % lwhat, LINE_TRIGGERS)
                    lvalue = lvalues["number"]
                numbers, refs = check_line_number(f, chip, device, lvalue, lwhat)
                if line is not None and numbers:
                    device.lines[line] = lkey
                    device.sources[line] = numbers
                    device.number_refs[line] = refs
                    device.line_names[line] = named
    check_line_order(f, device.lines, name)
    for line, lkey in device.lines.items():
        if line in device.channels:
            f.refuse(lkey, "chip.name-collision",
                     "`/raw/%s/%s` names both a channel and a line of %s" % (name, line, what))

    for flag in ("bus_master", "usb_device", "sysreg", "module_gate", "phy_reset"):
        if flag in values:
            if f.boolean(values[flag], "%s `%s`" % (what, flag)):
                setattr(device, flag, True)
    if device.module_gate and "channels" not in values:
        f.refuse(values["module_gate"], "form.inapplicable",
                 "%s is one gate across its channels, so it has `channels`" % what)
    if device.sysreg and shapes:
        f.refuse(values["sysreg"], "form.exclusive",
                 "%s is reached through system registers alone, so it has no `%s`" % (what, shapes[0]))
    if "owner" in values:
        device.owner = f.enum(values["owner"], "%s owner" % what, ("kernel",))
    if "when" in values:
        device.when = f.enum(values["when"], "%s `when`" % what, DEVICE_CONDITIONS)
        if device.owner != "kernel":
            f.refuse(values["when"], "form.inapplicable",
                     "%s has a `when`, the builds the kernel holds it on, and the kernel does not hold it" % what)
    if device.owner == "kernel" and "window" not in values and "ports" not in values and not device.sysreg:
        f.refuse(key, "chip.kernel-window",
                 "%s is kernel-owned, so it states its `window` or `ports`, or `sysreg: true`" % what)
    for line, lkey in device.lines.items():
        if device.owner != "kernel" and line not in device.triggers:
            f.refuse(lkey, "form.missing",
                     "line `%s/%s` needs `trigger`: `edge` where the device sends a pulse, `level` where it holds "
                     "the line until its driver has served it" % (name, line))

    named = check_named(f, values, what)
    device.ref = named.ref
    device.symbol = named.symbol
    if "blocks" in values:
        check_blocks(f, values["blocks"], device, what, shapes, spans)

    if "privileged_registers" in values:
        registers = f.mapping(values["privileged_registers"], "%s privileged_registers" % what)
        register_windows = [shape for shape in shapes if shape != "ports"]
        if registers is not None:
            for register, (rkey, rvalue) in registers.items():
                f.name(rkey, "%s register" % what, IDENTIFIER)
                rwhat = "register `%s` of %s" % (register, what)
                offset = f.integer(rvalue, rwhat, 16)
                if offset is not None:
                    check_register(f, rvalue, rwhat, offset, register_windows, spans)
                    device.registers.append(offset)
    if "gate_register" in values:
        device.gate_register = f.integer(values["gate_register"], "%s gate_register" % what, 16)
        device.gate_register_node = values["gate_register"]
    if "switched_by" in values:
        device.switched_node, device.switched_ref = check_valued(f, values["switched_by"], "%s switched_by" % what,
                                                                 lambda node, name: node)
        if device.owner == "kernel" or "window" not in values:
            f.refuse(values["switched_by"], "form.inapplicable",
                     "%s has a `switched_by`, what the kernel switches it on and off through for the task that holds its "
                     "`window`" % what)
    if "classes" in values:
        check_classes(f, values["classes"], device, what)
    if "select_lines" in values:
        if "spi" not in device.classes:
            f.refuse(values["select_lines"], "form.inapplicable",
                     "%s has `select_lines`, the chip selects a controller of class `spi` drives itself" % what)
        for item in f.sequence(values["select_lines"], "%s select_lines" % what) or ():
            line = f.name(item, "a line in %s select_lines" % what, IDENTIFIER)
            if line in device.select_lines:
                f.refuse(item, "form.duplicate-entry", "%s select_lines lists `%s` twice" % (what, line))
            elif line is not None:
                device.select_lines.append(line)
    return device


def check_line_number(f, chip, device, node, what):
    """({cluster: source number}, {cluster: its own `ref`}) of a line, the cluster None where one number is
    every cluster's. A cluster the mapping leaves out has no such line."""
    if not isinstance(node, MappingNode):
        number = f.integer(node, what, 16)
        if number is None:
            return {}, {}
        return {None: number}, {}
    numbers = {}
    refs = {}
    pairs = f.mapping(node, "%s number" % what)
    if not pairs:
        f.refuse(node, "form.missing", "%s number names no cluster, so the line exists on none" % what)
    for name, (key, value) in pairs.items():
        cluster = check_cluster_ref(f, chip, key, "%s cluster" % what)
        number, ref = check_valued(f, value, "%s on cluster `%s`" % (what, name), lambda n, label: f.integer(n, label, 16))
        if cluster is not None and not reaches(device, cluster):
            f.refuse(key, "form.inapplicable",
                     "%s is numbered on cluster `%s`, and device `%s` is cluster `%s`'s alone"
                     % (what, cluster, device.name, device.cluster))
            continue
        if cluster is not None and number is not None:
            numbers[cluster] = number
            if ref is not None:
                refs[cluster] = ref
    return numbers, refs


def value_pairs(f, node, what):
    pairs = f.mapping(node, what)
    if pairs is None:
        return ()
    return pairs.items()


def role_classes():
    return [name for name, roles in DEVICE_CLASSES.items() if roles]


def check_class(f, key, what, classes):
    device_class = f.string(key, what)
    if device_class is not None and device_class not in classes:
        f.refuse(key, "form.enum", "%s `%s` is not one of %s" % (what, device_class, ", ".join(classes)))
        return None
    return device_class


def check_classes(f, node, device, what):
    """`classes` is, per class, a list of roles (each signal named as its role) or { role: signal };
    an empty list for a class with no roles."""
    for name, (key, value) in value_pairs(f, node, "%s classes" % what):
        device_class = check_class(f, key, "%s class" % what, list(DEVICE_CLASSES))
        if device_class is None:
            continue
        signals = {}
        if isinstance(value, MappingNode):
            for role, (rkey, rvalue) in value_pairs(f, value, "%s `%s` roles" % (what, device_class)):
                signals[role] = f.name(rvalue, "%s `%s` signal" % (what, role), IDENTIFIER)
        else:
            for item in f.sequence(value, "%s `%s` roles" % (what, device_class)) or ():
                role = f.name(item, "%s `%s` role" % (what, device_class), IDENTIFIER)
                if role is not None:
                    signals[role] = role
        optional = OPTIONAL_ROLES.get(device_class, ())
        if tuple(signals) != tuple(r for r in DEVICE_CLASSES[device_class] if r in signals or r not in optional) \
                and (signals or device_class in PINNED_CLASSES):
            reads = "no pin by role"
            if DEVICE_CLASSES[device_class]:
                reads = "%s in that order" % ", then ".join("`%s`" % r for r in DEVICE_CLASSES[device_class])
            f.refuse(value, "chip.class-roles",
                     "%s lists the `%s` roles %s, and the class reads %s"
                     % (what, device_class, ", ".join("`%s`" % r for r in signals) or "of no pin", reads))
        elif None not in signals.values():
            device.classes[device_class] = signals


def check_pad(f, node):
    values = f.fields(node, "`pad`", PAD_FIELDS, ("mask", "release"))
    if values is None or "mask" not in values or "release" not in values:
        return None
    pad = Pad()
    words = []
    for field in ("mask", "arm", "function", "release"):
        if field in values:
            word = f.integer(values[field], "`pad` %s" % field, 32)
            if word is None:
                return None
            setattr(pad, field, word)
            words.append((values[field], "`%s`" % field, word))
    if "select_shift" in values:
        pad.select_shift = f.integer(values["select_shift"], "`pad` select_shift", 5)
        if pad.select_shift is None:
            return None
    classes = ()
    if "class" in values:
        classes = value_pairs(f, values["class"], "`pad` class")
    for name, (key, value) in classes:
        device_class = check_class(f, key, "`pad` class", role_classes())
        if device_class is None:
            continue
        if not isinstance(value, MappingNode):
            word = f.integer(value, "`pad` class `%s`" % name, 32)
            if word is not None:
                pad.classes[device_class] = word
                words.append((value, "class `%s`" % device_class, word))
            continue
        pad.classes[device_class] = {}
        for role, (rkey, rvalue) in value_pairs(f, value, "`pad` class `%s`" % name):
            f.enum(rkey, "`pad` class `%s` role" % name, DEVICE_CLASSES[device_class])
            word = f.integer(rvalue, "`pad` class `%s` role `%s`" % (name, role), 32)
            if word is not None:
                pad.classes[device_class][role] = word
                words.append((rvalue, "class `%s` role `%s`" % (device_class, role), word))
    if "selectors" in values:
        for name, (key, value) in value_pairs(f, values["selectors"], "`pad` selectors"):
            selector = f.name(key, "`pad` selector", SELECTOR)
            word = f.integer(value, "`pad` selector `%s`" % name, 32)
            if selector is not None and word is not None:
                pad.selectors[selector] = word
                words.append((value, "selector `%s`" % selector, word))
    if "settings" in values:
        for name, (key, value) in value_pairs(f, values["settings"], "`pad` settings"):
            if f.enum(key, "`pad` setting", PAD_SETTINGS) is None:
                continue
            bits = {False: 0}
            if name == "open_drain":
                bits[True] = f.integer(value, "`pad` setting `open_drain`", 32)
                words.append((value, "setting `open_drain`", bits[True] or 0))
            else:
                bits = {}
                for text, (vkey, vvalue) in value_pairs(f, value, "`pad` setting `%s`" % name):
                    level = check_setting(f, name, vkey, "`pad` setting `%s`" % name)
                    bits[level] = f.integer(vvalue, "`pad` setting `%s` `%s`" % (name, text), 32)
                    words.append((vvalue, "setting `%s` `%s`" % (name, text), bits[level] or 0))
            if None not in bits and None not in bits.values():
                pad.settings[name] = bits
    if "default" in values:
        pad.default = check_pad_default(f, values["default"], pad)
    if "input_select" in values:
        select = f.fields(values["input_select"], "`pad` input_select", ("shift", "mask", "enable"),
                          ("shift", "mask", "enable")) or {}
        pad.input_select = tuple(f.integer(select[field], "`pad` input_select %s" % field, bits)
                                 for field, bits in (("shift", 5), ("mask", 32), ("enable", 32)) if field in select)
        if len(pad.input_select) != 3 or None in pad.input_select:
            return None
        words.append((values["input_select"], "`input_select`",
                      pad.input_select[1] << pad.input_select[0] | pad.input_select[2]))
    if "limits" in values:
        for item in f.sequence(values["limits"], "`pad` limits") or ():
            limit = check_pad_limit(f, item, pad)
            if limit is not None:
                pad.limits.append(limit)
    check_ref(f, values)
    for word_node, what, word in words:
        check_pad_word(f, pad, word_node, "`pad` %s" % what, word)
    return pad


def check_setting(f, name, node, what):
    """The value `node` states of the pad setting `name`, or None once refused."""
    if name == "pull":
        return f.name(node, what, PULL)
    if name == "open_drain":
        return f.boolean(node, what)
    return f.integer(node, what, 8)


def check_pad_default(f, node, pad):
    """{setting: value} of the pad's `default`, each a value its `settings` state."""
    default = {}
    for name, (key, value) in value_pairs(f, node, "`pad` default"):
        if f.enum(key, "`pad` default setting", PAD_SETTINGS) is None:
            continue
        setting = check_setting(f, name, value, "`pad` default `%s`" % name)
        if setting is None:
            continue
        if setting not in pad.settings.get(name, ()):
            f.refuse(value, "chip.pad-word", "`pad` default `%s: %s` is no value its `settings` state"
                     % (name, setting_text(setting)))
            continue
        default[name] = setting
    return default


def setting_text(value):
    """A setting's value as a description file spells it."""
    if isinstance(value, bool):
        return str(value).lower()
    return str(value)


def check_pad_limit(f, node, pad):
    """(pins, selectors, {setting: [value]}, what) of one entry of the pad's `limits`, or None once refused."""
    values = f.fields(node, "a `pad` limit", ("pins", "selectors", "as", "ref") + PAD_SETTINGS, ())
    if values is None:
        return None
    check_ref(f, values)
    scope = {"pins": None, "selectors": None}
    for field, pattern in (("pins", PIN), ("selectors", SELECTOR)):
        if field in values:
            scope[field] = [f.name(item, "a `pad` limit's %s" % field, pattern)
                            for item in f.sequence(values[field], "a `pad` limit's %s" % field) or ()]
    if scope["pins"] is None and scope["selectors"] is None:
        f.refuse(node, "form.missing", "a `pad` limit needs the `pins` or the `selectors` it holds for")
        return None
    meaning = None
    if "as" in values:
        meaning = f.string(values["as"], "a `pad` limit's `as`")
    if (scope["selectors"] is None) != ("as" not in values):
        f.refuse(node, "form.missing", "a `pad` limit states `as`, what a pin is there, beside `selectors` and with "
                                       "them alone")
        return None
    limited = {}
    for name in PAD_SETTINGS:
        if name in values:
            limited[name] = [check_setting(f, name, item, "a `pad` limit's `%s`" % name)
                             for item in f.sequence(values[name], "a `pad` limit's `%s`" % name) or ()]
            for value in limited[name]:
                if value is not None and value not in pad.settings.get(name, ()):
                    f.refuse(values[name], "chip.pad-word", "a `pad` limit keeps `%s: %s`, which the `settings` do not state"
                             % (name, setting_text(value)))
    return scope["pins"], scope["selectors"], limited, meaning


def kernel_devices(f, chip, node, what):
    """The names of the sequence `node`, each a device of this chip that the kernel owns."""
    names = []
    for item in f.sequence(node, what) or ():
        name = f.name(item, what, IDENTIFIER)
        if name is not None and (name not in chip.devices or chip.devices[name].owner != "kernel"):
            f.refuse(item, "chip.device-unknown", "%s names `%s`, which is no kernel-owned device of this chip"
                     % (what, name))
        elif name in names:
            f.refuse(item, "form.duplicate-entry", "%s names `%s` twice" % (what, name))
        elif name is not None:
            names.append(name)
    return names


def check_switched_by(f, chip, device):
    device.switched_by = kernel_devices(f, chip, device.switched_node, "device `%s` switched_by" % device.name)


def check_pinmux(f, chip, node, what, allowed):
    values = f.fields(node, what, allowed, ("shift", "mask", "gpio"))
    if values is None or "shift" not in values or "mask" not in values or "gpio" not in values:
        return None
    mux = PinMux()
    mux.shift = f.integer(values["shift"], "%s shift" % what, 5)
    mux.mask = f.integer(values["mask"], "%s mask" % what, 8)
    mux.gpio = [f.integer(item, "%s gpio" % what, 8) for item in f.sequence(values["gpio"], "%s gpio" % what) or ()]
    if "when" in values:
        when = f.fields(values["when"], "%s when" % what, ("mask", "value"), ("mask", "value")) or {}
        mux.when = tuple(f.integer(when[field], "%s when %s" % (what, field), 32) for field in ("mask", "value")
                         if field in when)
    if "matrix" in values:
        mux.matrix = check_pinmux(f, chip, values["matrix"], "`pinmux` matrix", MATRIX_FIELDS)
    if "inputs" in values:
        mux.inputs = check_pinmux(f, chip, values["inputs"], "`pinmux` inputs", MATRIX_FIELDS)
    if "signals" in values:
        for function, (key, value) in (f.mapping(values["signals"], "%s signals" % what) or {}).items():
            f.name(key, "%s signal" % what, FUNCTION)
            if function.split(".")[0] not in chip.devices:
                f.refuse(key, "chip.device-unknown", "%s signal `%s` names no device of this chip" % (what, function))
            mux.signals[function] = f.integer(value, "%s signal `%s`" % (what, function), 8)
    if "lacks" in values:
        mux.lacks = [f.name(item, "%s lacks" % what, PIN) for item in f.sequence(values["lacks"], "%s lacks" % what) or ()]
    if "devices" in values:
        mux.devices = kernel_devices(f, chip, values["devices"], "%s devices" % what)
    mux.ref = check_ref(f, values)
    if None in (mux.shift, mux.mask, *mux.signals.values(), *mux.gpio, *mux.when) or len(mux.when) != 2:
        return None
    return mux


def check_gpio(f, chip, node):
    values = f.fields(node, "`gpio`", GPIO_FIELDS, ("input", "output"))
    if values is None or "input" not in values or "output" not in values:
        return None
    gpio = Gpio()
    for direction in ("input", "output"):
        what = "`gpio` %s" % direction
        fields = GPIO_DIRECTION_FIELDS
        if direction == "output":
            fields = fields + GPIO_LEVEL_FIELDS
        stated = f.fields(values[direction], what, fields, ("word",))
        if stated is None or "word" not in stated:
            return None
        word = f.integer(stated["word"], "%s word" % what, 32)
        if word is None:
            return None
        if chip.pad is not None:
            check_pad_word(f, chip.pad, stated["word"], "%s word" % what, word)
        without = []
        if "without" in stated:
            without = [f.enum(item, "%s without" % what, PAD_SETTINGS)
                       for item in f.sequence(stated["without"], "%s without" % what) or ()]
        gpio.directions[direction] = (word, without)
        levels = [name for name in GPIO_LEVEL_FIELDS if name in stated]
        if len(levels) == 1:
            f.refuse(values[direction], "form.missing", "%s states `%s` alone, and an output starts at either level"
                     % (what, levels[0]))
        elif levels:
            gpio.levels = tuple(f.integer(stated[name], "%s %s" % (what, name), 32) for name in levels)
            for name, bits in zip(levels, gpio.levels):
                if bits is not None and chip.pad is not None:
                    check_pad_word(f, chip.pad, stated[name], "%s %s" % (what, name), bits)
    if "input_only" in values:
        gpio.input_only = [(f.name(item, "`gpio` input_only", PIN), item)
                           for item in f.sequence(values["input_only"], "`gpio` input_only") or ()]
    check_ref(f, values)
    return gpio


def check_pin_interrupts(f, chip, node):
    what = "`pin_interrupts`"
    values = f.fields(node, what, PIN_INTERRUPT_FIELDS, ("triggers", "channel"))
    if values is None or "triggers" not in values or "channel" not in values:
        return None
    found = PinInterrupts()
    found.ref = check_ref(f, values)
    if "per_core" in values:
        found.per_core = f.boolean(values["per_core"], "%s per_core" % what)
    if "cluster" in values:
        found.cluster = check_cluster_ref(f, chip, values["cluster"], "%s cluster" % what)
    for item in f.sequence(values["triggers"], "%s triggers" % what) or ():
        trigger = f.enum(item, "%s triggers" % what, tuple(PIN_TRIGGERS))
        if trigger is not None:
            found.triggers.append(trigger)
    if not isinstance(values["channel"], MappingNode):
        found.channel = f.enum(values["channel"], "%s channel" % what, PIN_CHANNELS)
        return found
    found.channel = {}
    for pin, (key, value) in f.mapping(values["channel"], "%s channel" % what).items():
        pwhat = "%s channel of `%s`" % (what, pin)
        if "gpio" not in (chip.pins or {}).get(pin, ()):
            f.refuse(key, "chip.pad-word", "%s: `%s` is no GPIO of this chip" % (what, pin))
            continue
        numbers = [value]
        if isinstance(value, SequenceNode):
            numbers = f.sequence(value, pwhat)
        numbers = [f.integer(number, pwhat, 8) for number in numbers]
        if len(numbers) > 2 or not numbers or None in numbers:
            f.refuse(value, "form.type", "%s is a detector, or [detector, selection]" % pwhat)
            continue
        found.channel[pin] = (numbers + [0])[:2]
    return found


def check_drives(f, chip, device):
    """`drives`: a second window onto a port device's pins, one instance for each of its own."""
    port = chip.devices.get(device.drives)
    if port is None or port.pins is None or port.count != device.count:
        f.refuse(device.drives_node, "chip.device-unknown",
                 "device `%s` drives the pins of `%s`, which is no device of as many ports" % (device.name, device.drives))


def check_pad_word(f, pad, node, what, word):
    if word & ~pad.mask:
        f.refuse(node, "chip.pad-word",
                 "%s is 0x%X, which sets 0x%X outside the `mask` 0x%X of the word kos_pinmux_set takes"
                 % (what, word, word & ~pad.mask, pad.mask))


def check_blocks(f, node, device, what, shapes, spans):
    blocks = f.mapping(node, "%s blocks" % what)
    if blocks is None:
        return
    for block_name, (bkey, bvalue) in blocks.items():
        block = f.name(bkey, "%s block" % what, IDENTIFIER)
        bwhat = "block `%s` of %s" % (block_name, what)
        named = Named()
        if isinstance(bvalue, MappingNode):
            bvalues = f.fields(bvalue, bwhat, ("offset", "ref", "symbol"), ("offset",))
            if bvalues is None or "offset" not in bvalues:
                continue
            named = check_named(f, bvalues, bwhat)
            bvalue = bvalues["offset"]
        offset = f.integer(bvalue, bwhat, 32)
        if block is None or offset is None:
            continue
        if shapes != ["window"]:
            f.refuse(bvalue, "chip.block-outside", "%s at 0x%X lies in no window; a block is part of a "
                     "device's one `window`" % (bwhat, offset))
            continue
        if spans and offset >= spans[0][1]:
            f.refuse(bvalue, "chip.block-outside",
                     "%s at 0x%X lies outside its window, 0x%X long" % (bwhat, offset, spans[0][1]))
            continue
        device.blocks.append(Block(block, offset, named))


def check_repeat(f, values, what, base, size, count, stride):
    """Whether `count` instances of the window `stride` apart neither overlap nor wrap."""
    if count > 1 and stride < size:
        f.refuse(values["stride"], "chip.overlap",
                 "%s repeats every 0x%X, so its window of 0x%X overlaps the next instance" % (what, stride, size))
        return False
    return check_end(f, values["window"], "%s instance %d" % (what, count - 1), base + (count - 1) * stride + size)


def check_register(f, node, what, offset, shapes, spans):
    if not shapes:
        f.refuse(node, "chip.register-outside", "%s at 0x%X lies in no window; the device has none" % (what, offset))
        return
    for label, size in spans:
        if offset >= size:
            f.refuse(node, "chip.register-outside",
                     "%s at 0x%X lies outside %s, 0x%X long" % (what, offset, label, size))
            return


def check_memory(f, top, root, chip, translates, windows):
    carving = []
    if PART in translates and not translates[PART]:
        carving.append(PART)
    for cluster in chip.clusters:
        if cluster in translates and not translates[cluster]:
            carving.append(cluster)
    if "memory" not in top:
        if carving:
            f.refuse(root, "chip.memory-required",
                     "the chip file needs `memory`, %s" % carving_prose(carving))
        return
    entries = f.mapping(top["memory"], "`memory`")
    if entries is None:
        return
    views = [PART]
    if chip.clusters:
        views = chip.clusters
    known = all(view in translates for view in views)
    arenas = {}
    for view in carving:
        arenas[view] = []
    # {(view, region): the node that named it first}
    links = chip.links
    for entry_name, (key, value) in entries.items():
        name = f.name(key, "memory entry", IDENTIFIER)
        what = "memory `%s`" % entry_name
        values = f.fields(value, what, MEMORY_FIELDS, ("size",))
        if name is None or values is None:
            continue
        size = None
        if "size" in values:
            size = check_size(f, values["size"], "%s size" % what, 64)
        if "base" in values and "at" in values:
            f.refuse(values["at"], "form.exclusive", "%s has both `base` and `at`" % what)
            continue
        if "base" not in values and "at" not in values:
            if not host_placed(f, values, chip):
                f.refuse(value, "form.missing", "%s needs `base`, or `at` with one base per cluster, unless it "
                         "is the arena of a part the host runs, which the host places" % what)
                continue
            if "link" in values:
                f.refuse(values["link"], "form.inapplicable",
                         "%s has no `base`, the host placing it, so the link has no region to place there" % what)
            if "bank_line" in values:
                check_bank_line(f, values, what, None, True, chip)
            if size is not None:
                entry = Memory(name, size, {PART: None}, check_named(f, values, what))
                entry.node = key
                entry.host_placed = True
                chip.memory.append(entry)
                if PART in arenas:
                    arenas[PART].append((values["arena"], (None, size), None))
            continue
        if "at" in values and "cluster" in values:
            f.refuse(values["cluster"], "form.exclusive",
                     "%s names its clusters in `at`, so it has no `cluster`" % what)
            continue
        bases = {}
        if "base" in values:
            cluster = None
            if "cluster" in values:
                cluster = check_cluster_ref(f, chip, values["cluster"], "%s cluster" % what)
                if cluster is None:
                    continue
            base = f.integer(values["base"], "%s base" % what, 64)
            for view in cluster_views(chip, cluster):
                bases[view] = (base, values["base"])
        else:
            at = f.mapping(values["at"], "%s at" % what)
            if at is None:
                continue
            if not at:
                f.refuse(values["at"], "form.missing", "%s `at` names no cluster" % what)
                continue
            for cluster_name, (ckey, cvalue) in at.items():
                cluster = check_cluster_ref(f, chip, ckey, "%s at" % what)
                base = f.integer(cvalue, "%s base for `%s`" % (what, cluster_name), 64)
                if cluster is not None:
                    bases[cluster] = (base, cvalue)
        entry = None
        if size is not None and all(base is not None for base, node in bases.values()):
            entry = Memory(name, size, {view: base for view, (base, node) in bases.items()},
                           check_named(f, values, what))
            entry.node = key
            if "link" in values:
                entry.link = check_link(f, values["link"], what, links, bases)
            chip.memory.append(entry)
        arena = False
        if "arena" in values:
            arena = f.boolean(values["arena"], "%s arena" % what)
        line = None
        if "bank_line" in values and entry is not None:
            line = check_bank_line(f, values, what, entry, arena, chip)
        if chip.arch in M_PROFILE and entry is not None:
            check_map_boundary(f, key, what, entry, line)
            if arena and entry.link is not None and entry.link[0] != "RAM":
                f.refuse(values["arena"], "chip.arena",
                         "%s is the arena, which an M-profile link carves from region RAM, but it links as `%s`"
                         % (what, entry.link[0]))
        for view, (base, node) in bases.items():
            if base is not None and size is not None and check_end(f, node, what, base + size):
                windows.append(Window("mem", "memory `%s`" % name, base, size, (view,), node))
        if not arena or not known:
            continue
        carved = False
        for view in bases:
            if view in arenas:
                arenas[view].append((values["arena"], (bases[view][0], size), line))
                carved = True
        if not carved:
            f.refuse(values["arena"], "chip.arena",
                     "%s is marked `arena`, but no core that reaches it carves one" % what)
    if not known:
        return
    for view in carving:
        marks = [mark for mark, span, line in arenas[view]]
        if len(marks) == 1:
            chip.arena[view] = arenas[view][0][1]
            chip.arena_line[view] = arenas[view][0][2]
            continue
        where = "the part"
        if view is not PART:
            where = "cluster `%s`" % view
        if not marks:
            f.refuse(top["memory"], "chip.arena",
                     "no `memory` entry %s reaches is marked `arena: true`" % where)
        for mark in marks[1:]:
            f.refuse(mark, "chip.arena",
                     "a second `arena` for %s, which carves its arena from exactly one" % where)


def check_map_boundary(f, node, what, entry, bank_line):
    """An M-profile entry lies within one 0.5 GB region of the address map, or states the boundary
    as its bank line."""
    for base in entry.bases.values():
        line = (base // MAP_REGION + 1) * MAP_REGION
        if line < 1 << 32 and base + entry.size > line and line != bank_line:
            f.refuse(node, "chip.map-boundary",
                     "%s runs across 0x%X, and an unaligned or multi-word access across a 0.5 GB boundary is "
                     "UNPREDICTABLE on M-profile (ARMv7-M ARM B3.1): state it as the entry's `bank_line`, or "
                     "describe each side as an entry of its own" % (what, line))
            return


def check_bank_line(f, values, what, entry, arena, chip):
    """The bank line of the arena entry `entry`, or None where refused. It lies inside every base's
    span, on a multiple of the entry's size rounded up to a power of two, which every block the
    arena hands out is aligned to, so no free range the allocator keeps runs across it."""
    line = f.integer(values["bank_line"], "%s bank_line" % what, 64)
    if line is None:
        return None
    reason = None
    if entry is None:
        reason = "and the host places it, so no address of it is known"
    elif not arena:
        reason = "and it is not the arena, which alone keeps its blocks off a bank line"
    elif any(chip.cluster_arch.get(view, chip.arch) not in M_PROFILE for view in entry.bases):
        others = sorted({str(chip.cluster_arch.get(view, chip.arch)) for view in entry.bases
                         if chip.cluster_arch.get(view, chip.arch) not in M_PROFILE})
        reason = ("and %s reaches it, where only the M-profile link keeps the kernel's statics, the image "
                  "windows and the main stack off one" % ", ".join("`%s`" % arch for arch in others))
    elif chip.clusters and not chip.cluster_arch:
        reason = "and the part's clusters share its `arch`, so no build looks a bank line up"
    elif any(not base < line < base + entry.size for base in entry.bases.values()):
        reason = "which does not lie inside it"
    elif line % (1 << (entry.size - 1).bit_length()):
        reason = ("which is not on a multiple of 0x%X, its size rounded up to a power of two, so a block "
                  "aligned to it could run across the line" % (1 << (entry.size - 1).bit_length()))
    if reason is not None:
        f.refuse(values["bank_line"], "chip.bank-line", "%s states a bank line at 0x%X, %s" % (what, line, reason))
        return None
    return line


def host_placed(f, values, chip):
    """Whether a memory entry with no base is the arena a host places."""
    if not host_runs(chip) or chip.clusters or "arena" not in values:
        return False
    return getattr(values["arena"], "value", None) == "true"


def check_link(f, node, what, links, bases):
    """The (region, access) a memory entry links as, refused where a view already has the region."""
    values = f.fields(node, "%s link" % what, ("region", "access"), ("region", "access"))
    if values is None or "region" not in values or "access" not in values:
        return None
    region = f.name(values["region"], "%s link region" % what, REGION)
    access = f.name(values["access"], "%s link access" % what, ACCESS)
    if region is None or access is None:
        return None
    for view in bases:
        first = links.get((view, region))
        if first is not None:
            f.refuse(values["region"], "chip.link-duplicate",
                     "%s links as `%s`, which line %d already names" % (what, region, line_of(first)))
            return None
        links[(view, region)] = values["region"]
    return (region, access)


def carving_prose(carving):
    if carving == [PART]:
        return "since the part does not translate"
    names = " and ".join("`%s`" % c for c in carving)
    if len(carving) == 1:
        return "since cluster %s does not translate" % names
    return "since clusters %s do not translate" % names


def check_pin_names(f, node, device, what):
    """`pin_names`: a list, each name its place's bit, or a `format` for ports named alike."""
    if isinstance(node, SequenceNode):
        names = [f.name(item, "%s pin name" % what, PIN) for item in node.value]
        if device.pins is None or device.count is not None or len(names) > device.pins:
            f.refuse(node, "form.range", "%s names %d pins one by one, which needs one port of as many `pins`"
                     % (what, len(names)))
        elif None not in names:
            device.pin_names = ([(name, "%s.%d" % (device.name, bit)) for bit, name in enumerate(names)], node)
        return
    names = f.fields(node, "%s pin_names" % what, PIN_NAMES_FIELDS, ("format",))
    if names is None or "format" not in names:
        return
    form = f.string(names["format"], "%s pin_names format" % what)
    ports = [""] * (device.count or 1)
    if "ports" in names:
        ports = [f.string(item, "%s pin_names port" % what)
                 for item in f.sequence(names["ports"], "%s pin_names ports" % what) or ()]
    bits = None
    if "bits" in names:
        bits = [f.integer(item, "%s pin_names bits" % what, 64)
                for item in f.sequence(names["bits"], "%s pin_names bits" % what) or ()]
    if "first" in names:
        device.first_port = f.integer(names["first"], "%s pin_names first" % what, 8)
        if device.count is not None:
            f.refuse(names["first"], "form.inapplicable",
                     "%s repeats, so its first port is 0, and `first` states another" % what)
    check_ref(f, names)
    if form is None or None in ports or None in (bits or ()):
        return
    if device.pins is None:
        f.refuse(node, "form.missing", "%s states `pin_names` and needs `pins`, the pins of one port" % what)
    elif bits is not None and len(bits) != len(ports):
        f.refuse(names["bits"], "form.range", "%s states the pins of %d ports and names %d" % (what, len(bits), len(ports)))
    elif device.count is not None and len(ports) != device.count:
        f.refuse(node, "form.range", "%s names %d ports and has %d" % (what, len(ports), device.count))
    elif not ports or (device.count is None and device.pins % len(ports) != 0):
        f.refuse(node, "form.range", "%s shares its %d pins among %d ports, unevenly" % (what, device.pins, len(ports)))
    else:
        device.pin_names = (format_pins(f, node, device, form, ports, bits), node)


def format_pins(f, node, device, form, ports, bits):
    """[(pin, its `gpio` function)] of the ports named by `form`."""
    pins = []
    width = device.pins
    if device.count is None:
        width = device.pins // len(ports)
    for index, label in enumerate(ports):
        for bit in range(width):
            if bits is not None and not (bits[index] >> bit) & 1:
                continue
            gpio = "%s.%d" % (device.name, index * width + bit)
            if device.count is not None:
                gpio = "%s.%d.%d" % (device.name, index, bit)
            try:
                pin = form.format(port=label, bit=bit)
            except (AttributeError, IndexError, KeyError, ValueError):
                pin = ""
            if PIN.fullmatch(pin) is None:
                f.refuse(node, "form.text", "device `%s` pin_names format `%s` makes no pin name of port `%s` and "
                         "bit %d" % (device.name, form, label, bit))
                return []
            pins.append((pin, gpio))
    return pins


def name_port_pins(f, chip):
    """Gives every pin a port device names its `gpio` function, beside the functions the chip file
    lists for it."""
    for device in chip.devices.values():
        if device.pin_names is None:
            continue
        pins, node = device.pin_names
        for pin, gpio in pins:
            stated = chip.pins.setdefault(pin, {}).setdefault("gpio", gpio)
            if stated != gpio:
                f.refuse(node, "form.duplicate-entry", "device `%s` names pin `%s` its `%s`, and the chip file "
                         "gives that name to `%s`" % (device.name, pin, gpio, stated))


def check_chip_pins(f, node, chip, devices):
    pins = f.mapping(node, "`pins`")
    if pins is None:
        chip.pins = None
        return
    for pin_name, (key, value) in pins.items():
        pin = f.name(key, "pin", PIN)
        functions = f.mapping(value, "pin `%s`" % pin_name)
        if pin is None or functions is None:
            continue
        chip.pins[pin] = {}
        for selector, (skey, svalue) in functions.items():
            f.name(skey, "pin `%s` selector" % pin_name, SELECTOR)
            pattern = FUNCTION
            if selector == "gpio":
                pattern = GPIO_FUNCTION
            if isinstance(svalue, MappingNode):
                svalue = check_pin_function(f, svalue, chip, pin_name, selector)
                if svalue is None:
                    continue
            function = f.name(svalue, "pin `%s` function" % pin_name, pattern)
            if function is None:
                continue
            device = function.split(".")[0]
            if devices is not None and device not in devices:
                f.refuse(svalue, "chip.device-unknown",
                         "pin `%s` function `%s` names no device of this chip" % (pin_name, function))
                continue
            if selector == "gpio" and not check_gpio_port(f, chip, svalue, pin_name, function):
                continue
            chip.pins[pin][selector] = function


def check_pin_function(f, node, chip, pin_name, selector):
    """The `function` node of a function stated as a mapping, its `input_select` and `ref` kept in
    chip.pin_details, or None when refused."""
    what = "pin `%s` function `%s`" % (pin_name, selector)
    values = f.fields(node, what, PIN_FUNCTION_FIELDS, ("function",))
    if values is None or "function" not in values:
        return None
    if selector == "gpio":
        f.refuse(node, "form.inapplicable", "%s is a port bit, which selects no input" % what)
        return None
    select = None
    bits = 32
    if "input_bits" in values:
        bits = f.integer(values["input_bits"], "%s input_bits" % what, 6)
        if "input_select" not in values:
            f.refuse(values["input_bits"], "form.inapplicable",
                     "%s states `input_bits` and no `input_select` it is the width of" % what)
        elif bits is not None and not 1 <= bits <= 32:
            f.refuse(values["input_bits"], "form.range", "%s input_bits is %d, not 1 to 32" % (what, bits))
            bits = None
    if "input_select" in values and bits is not None:
        select = f.integer(values["input_select"], "%s input_select" % what, bits)
    chip.pin_details[(pin_name, selector)] = (select, check_ref(f, values))
    return values["function"]


def check_gpio_port(f, chip, node, pin_name, function):
    """Whether a `gpio` function names its port as the device's shape has it."""
    parts = function.split(".")
    device = chip.devices.get(parts[0])
    if device is None:
        return False
    if device.count is not None:
        if len(parts) != 3 or index_below(parts[1], device.count) is None:
            f.refuse(node, "chip.device-unknown",
                     "pin `%s` function `%s` names no instance of device `%s`, which has %d, as "
                     "`%s.<instance>.<bit>`" % (pin_name, function, device.name, device.count, device.name))
            return False
    elif len(parts) != 2:
        f.refuse(node, "chip.device-unknown",
                 "pin `%s` function `%s` names an instance of device `%s`, which has none, so it is "
                 "`%s.<bit>`" % (pin_name, function, device.name, device.name))
        return False
    if device.pins is None:
        f.refuse(node, "form.missing",
                 "pin `%s` function `%s` names a bit of device `%s`, which needs `pins`, the pins of one port"
                 % (pin_name, function, device.name))
        return False
    if int(parts[-1]) >= device.pins:
        f.refuse(node, "form.range",
                 "pin `%s` function `%s` is past the %d pins of a port of device `%s`"
                 % (pin_name, function, device.pins, device.name))
        return False
    return True


def check_overlaps(f, chip, windows):
    views = [PART]
    if chip.clusters:
        views = chip.clusters
    reported = set()
    for space in ("mem", "port"):
        for view in views:
            seen = sorted((w for w in windows if w.space == space and view in w.reach),
                          key=lambda w: (w.base, w.size))
            for i, later in enumerate(seen):
                for earlier in seen[:i]:
                    hit = overlap(earlier, later)
                    if hit is None:
                        continue
                    pair = (id(earlier), id(later))
                    if pair in reported:
                        continue
                    reported.add(pair)
                    where = ""
                    if view is not PART:
                        where = " in cluster `%s`" % view
                    kind = "window"
                    if space == "port":
                        kind = "port range"
                    k_earlier, k_later = hit
                    f.refuse(later.node, "chip.overlap",
                             "the %s of %s at 0x%X overlaps %s at 0x%X%s"
                             % (kind, later.name(k_later), later.start(k_later), earlier.name(k_earlier),
                                earlier.start(k_earlier), where))


def check_gate_edges(f, chip, windows):
    """A device window a `device_gate` or `partition_gate` range covers only in part."""
    for w in windows:
        if w.space != "mem" or not w.label.startswith("/raw/"):
            continue
        for view in w.reach:
            gate = chip.gates.get(view)
            if gate is None or gate[2] is None:
                continue
            edge = straddled(gate[2], w)
            if edge is not None:
                k, base, size = edge
                f.refuse(w.node, "chip.gate-straddle",
                         "the window of %s at 0x%X crosses the edge of the `device_gate` range [0x%X, 0x%X]"
                         % (w.name(k), w.start(k), base, size))
                break
        if chip.partition_gate is None:
            continue
        for gate in chip.partition_gate.gates.values():
            edge = straddled(gate.ranges, w)
            if edge is not None:
                k, base, size = edge
                f.refuse(w.node, "chip.gate-straddle",
                         "the window of %s at 0x%X crosses the edge of partition gate `%s`'s range [0x%X, 0x%X]"
                         % (w.name(k), w.start(k), gate.name, base, size))
                break


def straddled(ranges, w):
    """The first instance of `w` a range overlaps without holding it, as (k, base, size), or None."""
    for k in range(w.count):
        start = w.start(k)
        end = start + w.size
        for base, size in ranges:
            if base < end and start < base + size and not (base <= start and end <= base + size):
                return (k, base, size)
    return None


def overlap(a, b):
    """The first instances of `a` and `b` that overlap, as (k of a, k of b), or None."""
    if a.start(a.count - 1) + a.size <= b.base or b.start(b.count - 1) + b.size <= a.base:
        return None
    if a.count > b.count:
        hit = overlap(b, a)
        if hit is None:
            return None
        return (hit[1], hit[0])
    for k in range(a.count):
        j = instance_meeting(b, a.start(k), a.size)
        if j is not None:
            return (k, j)
    return None


def instance_meeting(w, start, size):
    """The first instance of `w` that meets [start, start + size), its instances not overlapping."""
    k = 0
    if w.count > 1 and start > w.base:
        k = min((start - w.base) // w.stride, w.count - 1)
    for j in (k, k + 1):
        if j < w.count and w.start(j) < start + size and start < w.start(j) + w.size:
            return j
    return None


def check_board(path, text, report, chips, boards):
    """The Board, or None when its file cannot be read at all. `chips` maps a chip file's path to
    its Chip once read, so each is read once; `boards` maps each board name read so far to its
    file."""
    f = File(path, report)
    root = f.load(text)
    if root is None:
        return None
    top = f.fields(root, "the board file", BOARD_FIELDS, ("version", "board", "chip", "console"))
    if top is None or not f.version(top, "the board file", BOARD_VERSIONS):
        return None
    stem = os.path.splitext(os.path.basename(path))[0]
    if "board" in top:
        board = f.name(top["board"], "`board`", FILE_NAME)
        if board is not None and board != stem:
            f.refuse(top["board"], "board.name-mismatch",
                     "`board: %s` is in %s, which names it `%s`" % (board, os.path.basename(path), stem))
        if stem in boards:
            f.refuse(top["board"], "board.name-collision",
                     "board `%s` is also %s, and boards/%s/ holds one board" % (stem, boards[stem], stem))
        else:
            boards[stem] = path
    chip = None
    if "chip" in top:
        chip = resolve_chip(f, top["chip"], path, chips)
    used = []
    # {id(node): bus device} of each part's bus pin, which every part on that bus shares.
    bus_lines = {}
    console_path = None
    console_pins = []
    diag_led = None

    if "console" in top:
        console = f.fields(top["console"], "`console`", ("device", "pins", "semihosting"), ())
        if console is not None:
            device = None
            semihosting = False
            if "semihosting" in console:
                semihosting = f.boolean(console["semihosting"], "console `semihosting`") is True
                if "device" in console:
                    f.refuse(console["semihosting"], "form.exclusive",
                             "`console` names both a `device` and `semihosting`; it is one of the two")
                elif "pins" in console:
                    f.refuse(console["pins"], "form.inapplicable",
                             "console `pins` wire a device, and a semihosting console has none")
            if "device" not in console and not semihosting:
                f.refuse(top["console"], "form.missing", "`console` needs `device`, or `semihosting: true`")
            if "device" in console:
                device = resolve_device(f, chip, console["device"], "the console device")
                if device is not None:
                    console_path = console["device"].value
            if "pins" in console and "semihosting" not in console:
                pins = f.mapping(console["pins"], "console pins")
                if pins is not None:
                    for role, (rkey, rvalue) in pins.items():
                        f.name(rkey, "console pin role", IDENTIFIER)
                        what = "console pin `%s`" % role
                        selector = check_board_pin(f, chip, rvalue, what, device, used, role)
                        if selector is not None and has_gpio(f, chip, rvalue, what, rvalue.value):
                            console_pins.append((role, rvalue.value, selector))

    if "leds" in top:
        leds = f.mapping(top["leds"], "`leds`")
        if leds is not None:
            for led_name, (key, value) in leds.items():
                f.name(key, "led", IDENTIFIER)
                what = "led `%s`" % led_name
                values = f.fields(value, what, ("pin", "kind", "active", "diagnostic"), ("pin",))
                if values is None:
                    continue
                pin = None
                if "pin" in values:
                    pin = check_gpio_pin(f, chip, values["pin"], "%s pin" % what, used)
                kind = "level"
                if "kind" in values:
                    kind = f.enum(values["kind"], "%s kind" % what, LED_KINDS)
                active = None
                if kind == "addressable" and "active" in values:
                    f.refuse(values["active"], "form.inapplicable",
                             "%s is addressable, whose state is data and not a level, so it has no `active`" % what)
                elif kind == "level" and "active" not in values:
                    f.refuse(value, "form.missing", "%s needs `active`, the level that lights it" % what)
                elif "active" in values:
                    active = f.enum(values["active"], "%s active level" % what, ("high", "low"))
                diagnostic = False
                if "diagnostic" in values:
                    diagnostic = f.boolean(values["diagnostic"], "%s diagnostic" % what) is True
                if diagnostic and diag_led is not None:
                    f.refuse(values["diagnostic"], "board.led-diagnostic",
                             "%s is the diagnostic LED, and led `%s` on line %d already is: the kernel blinks one LED"
                             % (what, diag_led[2], line_of(diag_led[3])))
                elif diagnostic:
                    diag_led = (pin, active, led_name, values["diagnostic"], kind)
                    if chip is not None and kind is not None and kind not in chip.led_kinds:
                        f.refuse(values.get("kind", value), "board.led-kind",
                                 "%s is the diagnostic LED and `kind: %s`, and chip `%s` drives the diagnostic "
                                 "LED as %s" % (what, kind, chip.name, ", ".join(chip.led_kinds)))

    if "parts" in top:
        parts = f.mapping(top["parts"], "`parts`")
        if parts is not None:
            for part_name, (key, value) in parts.items():
                f.name(key, "part", IDENTIFIER)
                what = "part `%s`" % part_name
                values = f.fields(value, what, ("bus", "chip_select", "pins"), ("bus",))
                if values is None:
                    continue
                bus = None
                if "bus" in values:
                    bus = resolve_device(f, chip, values["bus"], "%s bus" % what)
                if "chip_select" in values:
                    check_gpio_pin(f, chip, values["chip_select"], "%s chip select" % what, used)
                if "pins" in values:
                    first = len(used)
                    check_pin_list(f, chip, values["pins"], "%s pin" % what, bus, used)
                    for pin, node, pin_what in used[first:]:
                        bus_lines[id(node)] = bus

    wired_devices = []
    phy_resets = []
    # A device row spends no pin: the task that holds its device does. So a row may name a pin
    # another row, the console, an LED or a part names, and only one of their holders runs.
    device_pins = {}
    if "devices" in top:
        entries = f.mapping(top["devices"], "`devices`")
        if entries is not None:
            for entry_name, (key, value) in entries.items():
                what = "device `%s`" % entry_name
                device_class = None
                if f.path(key, "device") is not None:
                    device_class = check_device_name(f, key, entry_name, what)
                values = f.fields(value, what, ("device", "pins", "chip_selects", "phy"), ("device",))
                if values is None:
                    continue
                device = None
                if "device" in values:
                    device = resolve_device(f, chip, values["device"], "%s device" % what)
                signals = None
                if device is not None and device_class is not None:
                    signals = check_device_class(f, chip, values["device"], what, device, device_class)
                entry_first = first = len(used)
                roles = []
                settings = {}
                if "pins" not in values and device_class in PINNED_CLASSES and signals:
                    f.refuse(value, "form.missing", "%s needs `pins`: %s" % (what, role_prose(signals)))
                elif device_class == "gpio":
                    if signals is not None and "pins" in values:
                        check_gpio_pins(f, chip, values["pins"], "%s pin" % what, device, used, settings)
                    elif signals is not None:
                        f.refuse(value, "form.missing", "%s needs `pins`, the pins it drives" % what)
                elif signals and "pins" in values:
                    roles = check_role_pins(f, chip, values["pins"], "%s pin" % what, device, device_class, signals,
                                            used, settings)
                elif "pins" in values and (signals is not None or not isinstance(values["pins"], MappingNode)):
                    check_pin_list(f, chip, values["pins"], "%s pin" % what, device, used, settings)
                pins = [pin for pin, node, pin_what in used[first:]]
                chip_selects = []
                select_lines = {}
                if "chip_selects" in values:
                    if device_class is not None and device_class != "spi":
                        f.refuse(values["chip_selects"], "form.inapplicable",
                                 "%s is of class `%s`, which has no chip select" % (what, device_class))
                    items = f.sequence(values["chip_selects"], "%s chip selects" % what)
                    own_lines = []
                    if device is not None and chip is not None:
                        own_lines = chip.devices[values["device"].value.split("/")[2]].select_lines
                    for item in items or ():
                        if isinstance(item, ScalarNode) and item.value in own_lines:
                            if item.value in select_lines:
                                f.refuse(item, "form.duplicate-entry",
                                         "%s chip selects list `%s` twice" % (what, item.value))
                                continue
                            select_lines[item.value] = own_lines.index(item.value)
                            chip_selects.append(item.value)
                            continue
                        pin_node, stated = split_pin(f, item, "%s chip select" % what)
                        if pin_node is not None:
                            first = len(used)
                            pin = check_gpio_pin(f, chip, pin_node, "%s chip select" % what, used)
                            check_pad_settings(f, chip, stated, "%s chip select" % what, pin, "gpio", settings)
                            chip_selects.extend(pin for pin, node, pin_what in used[first:])
                phy = check_phy(f, chip, value, values.get("phy"), what, device, device_class, phy_resets)
                for pin, node, pin_what in used[entry_first:]:
                    device_pins[id(node)] = (device, entry_name)
                if device is not None and device_class is not None:
                    entry = BoardDevice(entry_name, f.path(values["device"], "%s device" % what), device, pins,
                                        chip_selects)
                    entry.device_class = device_class
                    entry.select_lines = select_lines
                    entry.settings = settings
                    entry.phy = phy
                    if signals:
                        entry.role_class = device_class
                        entry.roles = roles
                    wired_devices.append(entry)

    reserved = {}
    system = {}
    for field, kept in (("reserved_pins", reserved), ("system_pins", system)):
        entries = None
        if field in top:
            entries = f.mapping(top[field], "`%s`" % field)
        for pin_name, (key, value) in (entries or {}).items():
            pin = f.name(key, "reserved pin", PIN)
            reason = f.string(value, "the reason pin `%s` is reserved" % pin_name)
            if pin is not None and chip_pin(f, chip, key, "reserved pin", pin) is not None:
                has_gpio(f, chip, key, "reserved pin", pin)
            kept[pin_name] = (key, reason)
    for pin, node, what in phy_resets:
        for kept in (reserved, system):
            if pin in kept:
                f.refuse(node, "board.reserved-pin-used",
                         "%s is `%s`, which the board reserves on line %d" % (what, pin, line_of(kept[pin][0])))
        system.setdefault(pin, (node, what))
    for pin, node, what in used:
        for kept in (reserved, system):
            if pin in kept:
                f.refuse(node, "board.reserved-pin-used",
                         "%s is `%s`, which the board reserves on line %d" % (what, pin, line_of(kept[pin][0])))
    seen = {}
    for pin, node, what in used:
        shared = bus_lines.get(id(node))
        if pin in seen and shared is not None and bus_lines.get(id(seen[pin][0])) == shared:
            continue
        mine = device_pins.get(id(node))
        if pin in seen and mine is not None:
            other = device_pins.get(id(seen[pin][0]))
            if other is None or mine[1] != other[1]:
                continue
        if pin in seen:
            f.refuse(node, "board.pin-reused",
                     "%s is `%s`, which %s on line %d already spends" % (what, pin, seen[pin][1], line_of(seen[pin][0])))
        else:
            seen[pin] = (node, what)
    board = Board(chip, console_path)
    board.console_pins = console_pins
    if diag_led is not None:
        pin, active, led_name, node, kind = diag_led
        if pin is not None and kind is not None and (active is not None or kind == "addressable"):
            board.diag_led = (pin, active, kind)
    board.devices = wired_devices
    if "memory" in top:
        check_board_memory(f, top["memory"], chip, board)
    if "emulator" in top:
        board.emulator = check_emulator(f, top["emulator"])
    if "flash" in top:
        board.flash = check_board_flash(f, top["flash"])
    if "boot" in top:
        board.boot = check_board_boot(f, top["boot"], chip)
    for pin, node, what in used:
        board.wired.setdefault(pin, what)
    for kept in (reserved, system):
        for pin_name, (key, reason) in kept.items():
            board.wired.setdefault(pin_name, "reserved pin")
    board.system = {pin: reason for pin, (key, reason) in system.items()}
    return board


def words(f, node, what):
    """The words of the list at `node`, or None once refused."""
    items = f.sequence(node, what)
    if items is None:
        return None
    found = [f.name(item, "a word of %s" % what, WORD) for item in items]
    if None in found:
        return None
    return found


def check_family(f, node):
    """(dir, [sources]) of a `family`, each a path below arch/, or None for `none` or once refused."""
    if not isinstance(node, MappingNode):
        f.enum(node, "`family`", ("none",))
        return None
    values = f.fields(node, "`family`", FAMILY_FIELDS, FAMILY_FIELDS)
    if values is None or len(values) != len(FAMILY_FIELDS):
        return None
    folder = f.name(values["dir"], "`family` dir", ARCH_PATH)
    items = f.sequence(values["sources"], "`family` sources")
    if folder is None or items is None:
        return None
    sources = [f.name(item, "a `family` source", ARCH_PATH) for item in items]
    if None in sources:
        return None
    if not sources:
        f.refuse(values["sources"], "form.missing", "`family` names no source")
        return None
    return folder, sources


def check_board_flash(f, node):
    """(size, ref) of the board's boot flash, a whole number of 64 KiB, or None once refused."""
    values = f.fields(node, "`flash`", ("size", "ref"), ("size",))
    if values is None or "size" not in values:
        return None
    size = check_size(f, values["size"], "`flash` size", 32)
    if size is None:
        return None
    if size % 0x10000 != 0:
        f.refuse(values["size"], "board.flash-size", "`flash` size 0x%X is not a whole number of 64 KiB" % size)
        return None
    return (size, check_ref(f, values))


def chip_arches(chip):
    """The architectures of `chip`'s clusters, or of the chip where it has none."""
    return (set(chip.cluster_arch.values()) | {chip.arch}) - {None}


def check_boot(f, node):
    """The `psci_el1` a `boot` states, or None once refused."""
    values = f.fields(node, "`boot`", ("psci_el1",), ("psci_el1",))
    if values is None or "psci_el1" not in values:
        return None
    return f.enum(values["psci_el1"], "`boot` psci_el1", PSCI_CONDUITS)


def check_board_boot(f, node, chip):
    """The `psci_el1` of a board's `boot`, or None once refused."""
    if chip is not None and "armv8a" not in chip_arches(chip):
        f.refuse(node, "form.inapplicable",
                 "`boot` states the firmware under an armv8a kernel, and chip `%s` has no such core" % chip.name)
        return None
    return check_boot(f, node)


def check_emulator(f, node):
    """{field: value} of an `emulator`: the QEMU binary and machine, the machine under the GICv3
    posture, the options, and the QOM global set to the RAM link region's length; or None."""
    values = f.fields(node, "`emulator`", EMULATOR_FIELDS, ("qemu", "machine"))
    if values is None:
        return None
    emulator = {"options": []}
    for field in ("qemu", "machine", "gicv3_machine", "ram_global"):
        if field in values:
            emulator[field] = f.name(values[field], "emulator `%s`" % field, WORD)
    if "options" in values:
        emulator["options"] = words(f, values["options"], "emulator `options`")
    if None in emulator.values():
        return None
    return emulator


def check_board_memory(f, node, chip, board):
    """The memory soldered on the board, each entry a window of the chip's map the chip leaves free."""
    entries = f.mapping(node, "`memory`")
    if entries is None:
        return
    names = set()
    layout = set()
    if chip is not None:
        for device in chip.devices.values():
            names.update(symbol for symbol, value, ref in device_symbols(device))
            layout.update(symbol for symbol, value, ref in device_layout(device))
        for entry in chip.memory:
            names.add(memory_symbol(entry))
            layout.update(symbol for symbol, value, ref in memory_layout(entry, 0))
    links = {}
    windows = []
    for entry_name, (key, value) in entries.items():
        name = f.name(key, "memory entry", IDENTIFIER)
        what = "memory `%s`" % entry_name
        values = f.fields(value, what, BOARD_MEMORY_FIELDS, ("size", "base"))
        if name is None or values is None or "size" not in values or "base" not in values:
            continue
        size = check_size(f, values["size"], "%s size" % what, 64)
        base = f.integer(values["base"], "%s base" % what, 64)
        cluster = None
        if "cluster" in values and chip is not None:
            cluster = check_cluster_ref(f, chip, values["cluster"], "%s cluster" % what)
            if cluster is None:
                continue
        if size is None or base is None or not check_end(f, values["base"], what, base + size):
            continue
        entry = Memory(name, size, {}, check_named(f, values, what))
        entry.node = key
        if chip is None:
            continue
        reach = cluster_views(chip, cluster)
        entry.bases = {view: base for view in reach}
        symbol = memory_symbol(entry)
        if symbol in names or any(macro in layout for macro, v, r in memory_layout(entry, 0)):
            f.refuse(key, "board.symbol-collision",
                     "%s is named `%s` in C, which chip `%s` already names" % (what, symbol, chip.name))
            continue
        names.add(symbol)
        layout.update(macro for macro, v, r in memory_layout(entry, 0))
        here = Window("mem", "board %s" % what, base, size, reach, values["base"])
        hits = [(w, overlap(w, here)) for w in chip.windows + chip.aperture_windows + windows
                if w.space == "mem" and set(w.reach) & set(reach)]
        hits = [(w, pair) for w, pair in hits if pair is not None]
        if hits:
            w, pair = hits[0]
            f.refuse(values["base"], "board.memory-overlap",
                     "%s at 0x%X overlaps %s at 0x%X" % (what, base, w.name(pair[0]), w.start(pair[0])))
            continue
        windows.append(here)
        if "link" in values:
            entry.link = check_board_link(f, values["link"], what, chip, links, reach)
        board.memory.append(entry)


def check_board_link(f, node, what, chip, links, reach):
    """The (region, access) a board's memory links as, refused where the chip or the board has the region."""
    values = f.fields(node, "%s link" % what, ("region", "access"), ("region", "access"))
    if values is None or "region" not in values or "access" not in values:
        return None
    region = f.name(values["region"], "%s link region" % what, REGION)
    access = f.name(values["access"], "%s link access" % what, ACCESS)
    if region is None or access is None:
        return None
    for view in reach:
        if (view, region) in chip.links or (view, region) in links:
            f.refuse(values["region"], "board.link-duplicate",
                     "%s links as `%s`, which chip `%s` or this board already links" % (what, region, chip.name))
            return None
    for view in reach:
        links[(view, region)] = values["region"]
    return (region, access)


def resolve_chip(f, node, path, chips):
    name = f.name(node, "`chip`", FILE_NAME)
    if name is None:
        return None
    here = os.path.dirname(os.path.abspath(path))
    chip_path = os.path.join(os.path.dirname(here), name, "chip.yaml")
    if not os.path.isfile(chip_path):
        f.refuse(node, "board.chip-unknown", "`chip: %s` names no file platform/%s/chip.yaml" % (name, name))
        return None
    if os.path.basename(here) != name:
        f.refuse(node, "board.chip-folder",
                 "a board on `%s` sits beside its chip file in platform/%s/" % (name, name))
    if chip_path not in chips:
        try:
            with open(chip_path, encoding="utf-8") as stream:
                text = stream.read()
        except (OSError, UnicodeDecodeError) as error:
            f.refuse(node, "board.chip-unreadable", "`chip: %s` names a file that cannot be read: %s" % (name, error))
            return None
        chips[chip_path] = check_chip(chip_path, text, f.report)
    return chips[chip_path]


def resolve_device(f, chip, node, what):
    """The function prefix a pin wired to this device must carry, as `usic0.ch0`, or None."""
    path = f.path(node, what)
    if path is None or chip is None:
        return None
    parts = path.split("/")
    device = None
    if len(parts) in (3, 4) and parts[1] == "raw":
        device = chip.devices.get(parts[2])
    if device is None:
        f.refuse(node, "board.device-unknown", "%s `%s` is no /raw path of chip `%s`" % (what, path, chip.name))
        return None
    if len(parts) == 3:
        if device.window is not None and device.count is None:
            return device.name
        if device.ports is not None:
            return device.name
        f.refuse(node, "board.device-unknown",
                 "%s `%s` names a device with no window of its own; name one of its %s"
                 % (what, path, instances_prose(device)))
        return None
    leaf = parts[3]
    if leaf in device.channels:
        return "%s.%s" % (device.name, leaf)
    if device.count is not None and index_below(leaf, device.count) is not None:
        return "%s.%s" % (device.name, leaf)
    f.refuse(node, "board.device-unknown", "%s `%s` is no channel or instance of device `%s`" % (what, path, device.name))
    return None


def instances_prose(device):
    if device.channels:
        return "channels"
    return "instances"


def check_pin_list(f, chip, node, what, device, used, settings=None):
    """`settings`, where the list's pins may state their pads, takes each pin's."""
    items = f.sequence(node, "%ss" % what)
    if items is None:
        return
    for item in items:
        stated = {}
        if settings is not None:
            item, stated = split_pin(f, item, what)
        if item is None:
            continue
        check_board_pin(f, chip, item, what, device, used)
        if stated:
            pin = item.value
            carried = [selector for selector, function in ((chip and chip.pins) or {}).get(pin, {}).items()
                       if selector != "gpio" and device is not None and function.startswith(device + ".")]
            if carried:
                check_pad_settings(f, chip, stated, what, pin, carried[0], settings)


def split_pin(f, node, what):
    """(the pin's node, {setting: node}) of a row's pin: its name, or a mapping of `pin` and what the row
    states of its pad. (None, {}) once refused."""
    if not isinstance(node, MappingNode):
        return node, {}
    values = f.fields(node, what, ("pin",) + PAD_SETTINGS, ("pin",))
    if values is None or "pin" not in values:
        return None, {}
    return values.pop("pin"), values


def check_pad_settings(f, chip, stated, what, pin, selector, settings):
    """Keeps in `settings` what a row states of `pin`'s pad, refusing what the pad cannot do."""
    if chip is None or pin is None or not stated:
        return
    pad = chip.pad or Pad()
    settings[pin] = {}
    for name, node in stated.items():
        value = check_setting(f, name, node, "%s `%s` `%s`" % (what, pin, name))
        if value is None:
            continue
        offered = pad.offered(pin, selector, name)
        if name == "open_drain" and not offered:
            offered = [False]
        if value in offered:
            settings[pin][name] = value
            continue
        subject = "that pad"
        cause = pad.cause(pin, selector, name, value)
        if cause is not None:
            subject = "a pin at `%s` is %s and" % (selector, cause)
        can = "has no `%s` to set" % name
        if offered not in ([], [False], ["none"]):
            can = "takes `%s` %s alone" % (name, ", ".join(setting_text(v) for v in offered))
        f.refuse(node, "board.pad-setting",
                 "%s `%s` states `%s: %s`, and on chip `%s` %s %s"
                 % (what, pin, name, setting_text(value), chip.name, subject, can))


def check_device_name(f, node, name, what):
    match = DEVICE_NAME.fullmatch(name)
    device_class = None
    if match is not None:
        device_class = match.group(1)
    if device_class not in DEVICE_CLASSES:
        f.refuse(node, "board.device-class",
                 "%s is named for no class: a board device is `/dev/`, its class, one of %s, then a number"
                 % (what, ", ".join("`%s`" % c for c in DEVICE_CLASSES)))
        return None
    return device_class


def check_device_class(f, chip, node, what, device, device_class):
    offered = chip.devices[device.split(".")[0]].classes
    if device_class == "gpio" and chip.gpio is not None:
        if "/raw/" + device.replace(".", "/") in {chip.gpio_window(pin) for pin in chip.pins or ()}:
            return {}
        parts = device.split(".")
        driving = chip.driving(parts[0], parts[1:])
        if driving is not None:
            f.refuse(node, "board.device-class", "%s is on `/raw/%s`, which the kernel keeps: its pins are driven "
                     "through `%s`" % (what, "/".join(parts), driving))
            return None
    if device_class not in offered:
        can = "whose chip entry lists no class"
        if offered:
            can = "which its chip lists as %s" % " or ".join("`%s`" % c for c in offered)
        f.refuse(node, "board.device-class",
                 "%s is of class `%s` on `/raw/%s`, %s" % (what, device_class, device.replace(".", "/"), can))
        return None
    return offered[device_class]


def check_phy(f, chip, row, node, what, device, device_class, resets):
    """(address, mode, part, reset) of the `phy` an Ethernet row states, or None once refused and for another class.
    Its reset pin joins `resets`."""
    if device_class != "eth":
        if node is not None and device_class is not None:
            f.refuse(node, "form.inapplicable", "%s is of class `%s`, which has no PHY" % (what, device_class))
        return None
    if node is None:
        f.refuse(row, "form.missing", "%s needs `phy`, its MDIO `address` and its `mode`, one of %s"
                 % (what, ", ".join(PHY_MODES)))
        return None
    values = f.fields(node, "%s phy" % what, PHY_FIELDS + ("part", "reset"), PHY_FIELDS)
    if values is None or not all(field in values for field in PHY_FIELDS):
        return None
    address = f.integer(values["address"], "%s phy address" % what, PHY_ADDRESS_BITS)
    mode = f.enum(values["mode"], "%s phy mode" % what, PHY_MODES)
    part = None
    if "part" in values:
        part = f.enum(values["part"], "%s phy part" % what, PHY_PARTS)
    reset = None
    if "reset" in values:
        if device is not None and not chip.devices[device.split(".")[0]].phy_reset:
            f.refuse(values["reset"], "form.inapplicable",
                     "%s states a phy `reset`, and this chip's kernel drives none for `/raw/%s`" % (what, device))
        reset = check_gpio_pin(f, chip, values["reset"], "%s phy reset" % what, resets)
    if address is None or mode is None:
        return None
    return address, mode, part, reset


def check_gpio_pins(f, chip, node, what, device, used, settings):
    """The pins of a `/dev/gpio` row, which one access to its device reaches together. A setting is judged for
    the pad, since the row does not say which way its pins go."""
    group = None
    items = f.sequence(node, "%ss" % what)
    if items is not None and not items:
        f.refuse(node, "form.missing", "%ss list none, and the device is the pins it drives" % what)
    for item in items or ():
        pin_node, stated = split_pin(f, item, what)
        pin = None
        if pin_node is not None:
            pin = check_gpio_pin(f, chip, pin_node, what, used)
        if pin is None:
            continue
        reached = chip.gpio_group(pin)
        if reached[0] != "/raw/" + device.replace(".", "/"):
            f.refuse(pin_node, "board.pin-function", "%s `%s` is a pin of `%s`, not of `/raw/%s`"
                     % (what, pin, reached[0], device.replace(".", "/")))
        elif group is not None and reached != group[0]:
            f.refuse(pin_node, "board.pin-function", "%s `%s` is on another port than `%s`, and one access reaches "
                     "the pins of one port" % (what, pin, group[1]))
        else:
            group = group or (reached, pin)
            check_pad_settings(f, chip, stated, what, pin, None, settings)


def role_prose(signals):
    return ", ".join("`%s`" % role for role in signals)


def check_role_pins(f, chip, node, what, device, device_class, signals, used, settings):
    """[(role, selector or None)] of the pins the mapping `node` gives the class's roles, in the
    class's order, as `used` then lists them."""
    pins = f.mapping(node, "%ss" % what)
    if pins is None:
        return []
    for role, (key, value) in pins.items():
        if role not in signals:
            f.refuse(key, "board.pin-signal", "%ss name `%s`, and the device takes %s" % (what, role, role_prose(signals)))
    missing = [role for role in signals if role not in pins]
    if missing and device_class in PINNED_CLASSES:
        f.refuse(node, "board.pin-signal", "%ss leave out %s, and the device takes %s"
                 % (what, ", ".join("`%s`" % r for r in missing), role_prose(signals)))
    roles = []
    # {signal: the role that carries it already}
    carried = {}
    for role, signal in signals.items():
        if role not in pins:
            continue
        if signal in carried:
            f.refuse(pins[role][0], "board.pin-signal",
                     "%ss wire `%s` and `%s`, which are one signal of the device, `%s.%s`: it is one of the two"
                     % (what, carried[signal], role, device, signal))
            continue
        carried[signal] = role
        item, stated = split_pin(f, pins[role][1], "%s `%s`" % (what, role))
        if item is None:
            continue
        first = len(used)
        selector = check_board_pin(f, chip, item, "%s `%s`" % (what, role), device, used, signal, matrix=True)
        if len(used) != first:
            roles.append((role, selector))
            check_pad_settings(f, chip, stated, "%s `%s`" % (what, role), item.value, selector, settings)
    return roles


def chip_pin(f, chip, node, what, pin):
    """The pin's functions on its chip, or None when unknown or refused."""
    if chip is None or chip.pins is None:
        return None
    if pin not in chip.pins:
        f.refuse(node, "board.pin-unknown", "%s `%s` is no pin chip `%s` lists" % (what, pin, chip.name))
        return None
    return chip.pins[pin]


def matrix_carries(chip, pin, function):
    """Whether a matrix the pin's word selects through takes `function` to `pin`, or from it."""
    mux = chip.pinmux
    return mux is not None and any(side is not None and function in side.signals and pin not in side.lacks
                                   for side in (mux.matrix, mux.inputs))


def check_board_pin(f, chip, node, what, device, used, signal=None, matrix=False):
    """A pin wired to `device`, carrying `signal` of it where the role names one. The selector
    of that signal, or None, as for a signal the chip's matrix carries to it under `matrix`."""
    pin = f.name(node, what, PIN)
    if pin is None:
        return None
    used.append((pin, node, what))
    functions = chip_pin(f, chip, node, what, pin)
    if functions is None or device is None:
        return None
    carried = [function for selector, function in functions.items()
               if selector != "gpio" and function.startswith(device + ".")]
    if matrix and "%s.%s" % (device, signal) not in carried and matrix_carries(chip, pin, "%s.%s" % (device, signal)):
        return None
    if not carried:
        f.refuse(node, "board.pin-function",
                 "%s `%s` has no function of `%s` on chip `%s`" % (what, pin, device.replace(".", "/"), chip.name))
        return None
    if signal is None:
        return None
    for selector, function in functions.items():
        if selector != "gpio" and function == "%s.%s" % (device, signal):
            return selector
    f.refuse(node, "board.pin-signal",
             "%s `%s` carries %s, not `%s.%s`: its role names the signal it carries"
             % (what, pin, ", ".join("`%s`" % c for c in carried), device, signal))
    return None


def check_gpio_pin(f, chip, node, what, used):
    """The pin, or None when it has no `gpio` function on its chip."""
    pin = f.name(node, what, PIN)
    if pin is None:
        return None
    used.append((pin, node, what))
    if chip_pin(f, chip, node, what, pin) is None or not has_gpio(f, chip, node, what, pin):
        return None
    return pin


def has_gpio(f, chip, node, what, pin):
    """Whether `pin`, a pin of its chip, has a `gpio` function, refused where it has none."""
    if "gpio" in chip.pins[pin]:
        return True
    f.refuse(node, "board.pin-not-gpio", "%s `%s` has no `gpio` function on chip `%s`" % (what, pin, chip.name))
    return False


def description_files(paths, report):
    files = []
    for path in paths:
        if os.path.isdir(path):
            for folder, subfolders, names in os.walk(path):
                subfolders.sort()
                for name in sorted(names):
                    files.append(os.path.join(folder, name))
        elif os.path.isfile(path):
            files.append(path)
        else:
            report.refuse(path, 1, "form.layout", "no such file or directory")
    return files


def check_platform(paths):
    report = Report()
    files = description_files(paths, report)
    chips = {}
    boards = []
    for path in files:
        platform = os.path.dirname(os.path.dirname(os.path.abspath(path)))
        if not path.endswith(".yaml") or os.path.basename(platform) != "platform":
            report.refuse(path, 1, "form.layout", "a description file is platform/<chip>/<name>.yaml")
            continue
        text = read_utf8(path, report)
        if text is None:
            continue
        if os.path.basename(path) == "chip.yaml":
            chips[os.path.abspath(path)] = check_chip(path, text, report)
        else:
            boards.append((path, text))
    names = {}
    for path, text in boards:
        check_board(path, text, report, chips, names)
    return report, len(files)
