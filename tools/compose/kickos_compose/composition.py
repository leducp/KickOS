# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

import os
import re

from ruamel.yaml.nodes import MappingNode, ScalarNode

from .chip import pin_channel, pin_id
from .descriptions import (
    NO_LED, PART, check_board, check_boot, chip_pin, cluster_views, has_gpio, node_cluster, reaches, unit_views,
)
from .manifest import AUTHORITIES, read_manifest
from .region import dma_align, ram_size
from .supply import FarStdout, check_priorities, check_scheduling, check_supply
from .subset import (
    FILE_NAME, IDENTIFIER, NULLS, PIN, PROGRAM_NAME, File, Report, index_below, kind_name, line_of, read_utf8,
)

COMPOSITION_VERSIONS = (1,)
COMPOSITION_FIELDS = ("version", "board", "cluster", "stdout", "ends", "accepts", "heap", "init", "budgets", "caps",
                      "reserve", "shared", "tasks", "dynamic_devices", "dma", "boot", "own_devices_only",
                      "panic_led")
INIT_FIELDS = ("priority",)
TASK_FIELDS = (
    "name", "program", "args", "stack", "priority", "ceiling", "cores", "devices", "lines", "serves", "uses",
    "maps", "watches", "authority", "accepts", "restart", "start", "budgets", "caps", "pins", "stdout", "heap",
)
# The widest figure a budget states: a declaration carries each in 32 bits.
BUDGET_BITS = 32
# The cores a task's 32-bit core mask names.
CORES = 32
# KOS_RESTART_ALWAYS (<kickos/sys/table.h>).
RESTART_ALWAYS = 255
# What YAML reads a plain scalar as.
YAML_STRING = "tag:yaml.org,2002:str"
YAML_KINDS = {
    "tag:yaml.org,2002:int": "a number", "tag:yaml.org,2002:float": "a number",
    "tag:yaml.org,2002:bool": "a boolean", "tag:yaml.org,2002:timestamp": "a date",
}
SURROGATE = re.compile("[\ud800-\udfff]")
USE_FIELDS = ("path", "chip_selects", "addresses", "rights")
# The chip select of a device nothing selects.
NO_SELECT = "none"
SHARED_FIELDS = ("name", "size", "cache", "partition")
SHARED_REQUIRED = ("name", "size")
NOCACHE_REFUSED = "refused"
NOCACHE_PROGRAMMED = "programmed"
NOCACHE_ALREADY = "already"
LIMITATIONS = (
    "no_protection", "no_privilege_split", "device_not_isolated", "coarse_gate", "bus_master",
    "cached_incoherent", "peer_bus_master",
)
COMPOSITION_LIMITATIONS = ("no_protection", "no_privilege_split", "cached_incoherent", "peer_bus_master")
TASK_LIMITATIONS = ("device_not_isolated", "coarse_gate", "bus_master")
# The bits of a watcher's notification, the i-th task it watches raising bit i.
WATCH_BITS = 32
# The ports an /amp crossing names: the window layer carries one in a byte.
AMP_PORTS = 256
# A node of the partition, as `watches` names it, and how many a partition may have, KICKOS_AMP_NODES.
AMP_NODE_STEM = "/amp/node"
AMP_NODES = 32
# The port the window layer keeps for replies, which no crossing names.
AMP_PORT_REPLY = 1
# KOS_TABLE_NONE, which no line of the table may be.
LINE_NONE = 0xFFFF
class Grant:
    def __init__(self, task, device, space, base, size, path, node):
        self.task = task
        self.device = device
        self.space = space
        self.base = base
        self.size = size
        self.path = path
        self.node = node

    def end(self):
        return self.base + self.size


class Seat:
    """Where a composition's image runs: its node of the partition, or None outside one, the cluster whose
    interrupt lines it takes, or None on a part of one, the device its kernel drives as the console, and
    whether its composition closes that kernel to every device but its own."""

    def __init__(self, chip, cluster, board, manifest, closed):
        self.closed = closed
        self.node = None
        if manifest is not None:
            self.node = manifest.amp_node
        self.cluster = cluster
        if chip is not None:
            self.cluster = node_cluster(chip, cluster, self.node)
        self.console = console_device(board, manifest)


class Line:
    def __init__(self, task, line, index, path, node):
        self.task = task
        # As the cluster numbers it: the chip file's source plus the cluster's line_offset.
        self.line = line
        # {cluster: the chip file's source number there}, the cluster None for every one.
        self.sources = {}
        # The line's position among its device's lines, and their names in that order.
        self.index = index
        self.device_lines = []
        # "edge" or "level", how the init claims it. A pin's is `edge`, what raises it being the program's
        # own choice (kos_pin_trigger_set).
        self.trigger = "edge"
        self.path = path
        self.node = node
        # What the task looks it up by: its name in `lines`, or its path where a watch gave it.
        self.name = None
        # The watched path that gave the task every line of its device, None for a line it names in `lines`.
        self.watch = None
        # The pin whose edges or levels raise it, None for a line of a device.
        self.pin = None


class Task:
    def __init__(self, index, node):
        self.index = index
        self.node = node
        self.name = None
        self.name_node = None
        self.serves = None
        self.uses = []
        # Each used path whose use names chip selects, mapped to (their names, their node).
        self.use_selects = {}
        # Each used path whose use names I2C addresses, mapped to (those, their node).
        self.use_addresses = {}
        # Each used path whose use names rights, mapped to them as (right, its node).
        self.use_rights = {}
        # Each used path's badge, once a manifest names the bits, and the used paths that have a second
        # endpoint for a client's transaction.
        self.use_badges = {}
        self.hold_uses = []
        # The path of its own standard output as (path, node), None for the system's, and its badge there.
        self.stdout = None
        self.stdout_badge = 0
        # Whether what it serves has that endpoint: a use of it names chip selects.
        self.serves_hold = False
        # The different I2C addresses the uses of what it serves name, each at its bit of a client's badge.
        self.addresses = []
        self.watches = []
        # Each watched name or path to the Task its bit reports, and each path of a device it drives
        # itself to its own lines of that device, which raise the bit too.
        self.watched = {}
        # Each watched path of an AMP node to that node's index.
        self.watched_nodes = {}
        self.watched_lines = {}
        # The tasks that watch the endpoint it serves, as (task, bit).
        self.watchers = []
        self.maps = []
        self.grants = []
        self.lines = []
        # The pins it names, as (pin, node), and every pin it holds once admitted, each with the node
        # that gives it.
        self.named_pins = []
        self.pins = {}
        self.accepts = []
        self.unresolved = False
        # The CMake target it runs, whose `main` is its entry.
        self.program = None
        # The strings its `main` takes after its name.
        self.args = []
        self.nodes = {}
        self.stack = None
        # The bytes of libc heap its image carves, the composition's `heap` where it states none.
        self.heap = None
        self.priority = None
        self.ceiling = None
        # Empty for a task the kernel places on any of its cores.
        self.cores = []
        self.modes = {}
        self.authority = []
        # Each held authority's node, for a refusal that names its line.
        self.authority_nodes = {}
        self.restart_max = 0
        self.on_request = False
        # Its `budgets`, by kind: (figure, node). The figure each kind takes once admitted, the
        # composition's defaults and the build's applied.
        self.stated = {}
        self.budgets = {}
        # Its `caps`, the slots of its capability table: (figure, node), or None.
        self.caps = None

    def label(self):
        if self.name is None:
            return "task %d" % (self.index + 1)
        return "task `%s`" % self.name


class DynamicDevices:
    """The composition's `dynamic_devices`: windows no task holds at boot, which a task may be granted
    at run time."""

    def __init__(self, node):
        self.node = node
        self.grants = []

    def label(self):
        return "the composition's `dynamic_devices`"


class DmaBlock:
    """The DMA memory of one device window, which the boot sets aside."""

    def __init__(self, grant, node):
        self.path = grant.path
        self.base = grant.base
        self.window = grant.size
        self.node = node
        # Its bytes as the kernel hands them out, whole regions or whole pages, and its alignment.
        self.size = 0
        self.align = 0


class Region:
    def __init__(self, path, node):
        self.path = path
        self.node = node
        self.size = None
        self.size_node = None
        self.cache = None
        # What a refusal of its type names: its `cache`, or a partition region's name.
        self.cache_node = None
        # Whether it lives in the partition's user share.
        self.partition = False


class Cache:
    def __init__(self):
        self.chips = {}
        self.boards = {}


class Admitted:
    """What a composition checked against a manifest leaves for the emitter."""

    def __init__(self, root, tasks, shared, stdout, ends, heap, init_priority, chip, board, cluster, manifest,
                 translating, accepts, sizing, dynamic, dma):
        self.root = root
        self.tasks = tasks
        # The DynamicDevices, whose grants the gate opens beside the tasks'.
        self.dynamic = dynamic
        # Each DmaBlock, in the order the kernel lists them.
        self.dma = dma
        self.shared = shared
        # `stdout`: "kernel", the task serving it, or a FarStdout.
        self.stdout = stdout
        # The node of `ends`, read only once the composition is admitted.
        self.ends = ends
        # The bytes of libc heap of each task that states none, its `heap`.
        self.heap = heap
        # The priority the init lowers itself to.
        self.init_priority = init_priority
        self.chip = chip
        self.board = board
        self.cluster = cluster
        self.manifest = manifest
        # Whether each task runs in an address space of its own.
        self.translating = translating
        # The composition's `accepts`, as (name, node).
        self.accepts = accepts
        # Each partition region's offset in the user share, which the partition build places.
        self.offsets = {}
        # The init's budgets and every pool's size (supply.Sizing).
        self.sizing = sizing
        # {pin: why} of the pins this node's kernel holds.
        self.kernel_pins = {}
        # The conduit PSCI answers on for its kernel entered at EL1, None off armv8a, the node
        # stating it and where it comes from.
        self.psci_el1 = None
        self.psci_node = None
        self.psci_from = None
        # Whether its kernel reaches its own devices alone, its `own_devices_only`.
        self.closed = False
        # (pin, active, kind) of the LED its kernel blinks at its terminal panic, or None.
        self.panic_led = None


def admit(paths, platform, manifest_path=None):
    """Admits each composition: against the chip and board files the manifest at `manifest_path`
    names, with the rules a kernel build decides, or without one against the files under the
    `platform` directory."""
    report = Report()
    cache = Cache()
    count = 0
    manifest = None
    if manifest_path is not None:
        manifest = read_manifest(manifest_path, report)
        if not manifest:
            return report, count
    for path in paths:
        text = read_composition(path, report)
        if text is None:
            continue
        count = count + 1
        admit_composition(path, text, platform, report, cache, manifest)
    return report, count


def read_composition(path, report):
    """The file's text, or None once refused."""
    if not os.path.isfile(path):
        report.refuse(path, 1, "form.layout", "no such file")
        return None
    return read_utf8(path, report)


def admit_composition(path, text, platform, report, cache, manifest, partition=False):
    """The Admitted composition once every rule was checked against `manifest`, or None. `partition`
    is whether it is admitted as one node of a partition."""
    f = File(path, report)
    root = f.load(text)
    if root is None:
        return
    top = f.fields(root, "the composition", COMPOSITION_FIELDS, ("version", "stdout", "ends", "tasks"))
    if top is None or not f.version(top, "the composition", COMPOSITION_VERSIONS):
        return
    board = None
    base = None
    if "board" in top:
        board, clean = find_board(f, top["board"], platform, cache, manifest)
        if not clean:
            return
    elif manifest is not None:
        board, clean = built_board(f, root, cache, manifest)
        if not clean:
            return
        base = board_default(f.report, manifest)
    # Whether the figures it leaves out are its build board default's, or unknown to an admission
    # without a manifest.
    board_less = "board" not in top and (manifest is None or base is not None)
    chip = None
    if board is not None:
        chip = board.chip
    cluster = check_cluster(f, top, root, chip, base, manifest)
    psci = check_psci_el1(f, top, root, chip, cluster, board)
    seat = Seat(chip, cluster, board, manifest, check_own_devices_only(f, top, chip, manifest))
    panic_led = check_panic_led(f, top, board, seat)
    accepts = []
    if "accepts" in top:
        accepts = check_accepts(f, top["accepts"], "the composition's `accepts`", composition_scope(top))
    elif base is not None:
        accepts = [(name, root) for name in base.accepts]
    heap = None
    if "heap" in top:
        heap = f.integer(top["heap"], "`heap`", 32)
    elif base is not None:
        heap = base.heap
    elif not board_less:
        f.refuse(root, "form.missing", "the composition needs `heap`, the bytes of libc heap of each task that "
                 "states none (0 for none); a composition naming no `board` inherits its build board's")
    stack = None
    if base is not None:
        stack = base.stack
    init_priority, init_node = read_init(f, top)
    defaults = read_budgets(f, top.get("budgets"), "the composition's `budgets`")
    cap_slots = read_caps(f, top.get("caps"), "the composition's `caps`")
    reserve = read_budgets(f, top.get("reserve"), "the composition's `reserve`")
    shared = check_shared(f, top, manifest)
    tasks = []
    if "tasks" in top:
        items = f.sequence(top["tasks"], "`tasks`")
        for index, item in enumerate(items or ()):
            tasks.append(check_task(f, item, index, chip, cluster, board_less, stack, seat))
            if "heap" not in tasks[-1].nodes:
                tasks[-1].heap = heap
    dynamic = check_dynamic_devices(f, top, root, chip, cluster, seat)
    named = name_tasks(f, tasks)
    served = serve_endpoints(f, tasks)
    stdout = check_order(f, top, tasks, named, served, shared, manifest)
    check_watched_paths(f, tasks, served, chip, board, manifest, seat)
    check_ends(f, top, named)
    if chip is not None:
        check_ownership(f, tasks, dynamic, chip, cluster, board, stdout, manifest)
        check_kernel_console_line(f, tasks, chip, board)
        kernel_pins = check_pins(f, tasks, board, seat.console)
        check_pads(f, chip, tasks, seat)
        check_switched(f, chip, tasks, dynamic, seat)
        check_pin_lines(f, chip, tasks, manifest, seat)
    if chip is not None and manifest is not None:
        check_encoding(f, tasks, dynamic, chip, cluster, manifest)
        check_enforcement(f, root, tasks, dynamic, chip, cluster, board, manifest, accepts)
        check_memory_type(f, tasks, dynamic, shared, chip, cluster, manifest, accepts)
        dma = check_dma(f, top, tasks, dynamic, chip, cluster, seat.console, manifest)
        check_uses(f, tasks, served, manifest, chip, board)
        check_priorities(f, tasks, manifest)
        check_scheduling(f, tasks, served, stdout, manifest)
        init_priority = check_init_priority(f, root, init_priority, init_node, manifest)
        translating = any(unit.page is not None for view, unit in unit_views(chip, cluster))
        sizing = check_supply(f, root, tasks, shared, chip, cluster, manifest, translating, region_size, defaults,
                              cap_slots, reserve, stdout, dma)
        check_ports(f, tasks, manifest)
        check_partitioned(f, tasks, shared, manifest, partition)
        admitted = Admitted(root, tasks, shared, stdout, top.get("ends"), heap, init_priority, chip, board, cluster,
                            manifest, translating, accepts, sizing, dynamic, dma)
        admitted.psci_el1, admitted.psci_node, admitted.psci_from = psci
        admitted.kernel_pins = kernel_pins
        admitted.closed = seat.closed
        admitted.panic_led = panic_led
        check_psci(f, admitted)
        return admitted
    return None


def check_own_devices_only(f, top, chip, manifest):
    """Whether `own_devices_only` closes the kernel of this node to every device but its own. Refused where
    nothing would close them."""
    node = top.get("own_devices_only")
    if node is None or f.boolean(node, "`own_devices_only`") is not True:
        return False
    reason = None
    if chip is not None and (chip.partition_gate is None or chip.partition_gate.kind != "pmp"):
        reason = "no core of chip `%s` has entries that could close them to its kernel" % chip.name
    elif manifest is not None and manifest.amp_node is None:
        reason = "this composition is no node of an AMP partition"
    elif manifest is not None and manifest.amp_node == 0:
        reason = "node 0 starts the others and reaches every device"
    if reason is None:
        return True
    f.refuse(node, "form.inapplicable",
             "`own_devices_only` closes every device but its own to the kernel of a node, and %s" % reason)
    return False


def check_panic_led(f, top, board, seat):
    """(pin, active, kind) of the LED this node's kernel blinks at its terminal panic, or None: the one
    `panic_led` names, and without it the board's diagnostic one, outside a partition and on its node 0."""
    node = top.get("panic_led")
    name = None
    if node is not None:
        name = f.name(node, "`panic_led`", IDENTIFIER)
    elif board is not None and not seat.node:
        name = board.diag_led
    if name is None or name == NO_LED or board is None:
        return None
    if name not in board.leds:
        if node is not None:
            f.refuse(node, "name.device-unknown", "`panic_led: %s` names no LED of the board, whose LEDs are %s"
                     % (name, ", ".join(board.leds) or "none"))
        return None
    chip = board.chip
    reason = None
    if board.leds[name][2] not in chip.led_kinds:
        reason = "chip `%s` has no code for a LED of `kind: %s`" % (chip.name, board.leds[name][2])
    elif chip.led_cluster not in (None, seat.cluster):
        reason = "chip `%s` has the code for it on cluster `%s` alone" % (chip.name, chip.led_cluster)
    if reason is None:
        return board.leds[name]
    if node is not None:
        f.refuse(node, "form.inapplicable", "`panic_led: %s` is a LED this kernel cannot drive: %s" % (name, reason))
    return None


def read_budgets(f, node, what):
    """`node`'s budgets by kind as {kind: (figure, node)}, {} for none. Which kinds exist is the
    kernel build's, checked against its manifest once the tasks are read (supply.check_budgets)."""
    if node is None:
        return {}
    pairs = f.mapping(node, what)
    budgets = {}
    for name, (key, value) in (pairs or {}).items():
        if f.name(key, "a kind in %s" % what, IDENTIFIER) is None:
            continue
        figure = f.integer(value, "%s `%s`" % (what, name), BUDGET_BITS)
        if figure is not None:
            budgets[name] = (figure, key)
    return budgets


def read_caps(f, node, what):
    """The slots of a capability table `node` states as (figure, node), or None."""
    if node is None:
        return None
    figure = f.integer(node, what, BUDGET_BITS)
    if figure is None:
        return None
    return (figure, node)


def read_init(f, top):
    """(the priority `init` states or None, the node stating it or None)."""
    if "init" not in top:
        return None, None
    values = f.fields(top["init"], "`init`", INIT_FIELDS, ())
    if values is None or "priority" not in values:
        return None, None
    return f.integer(values["priority"], "`init` priority", 8), values["priority"]


def check_init_priority(f, root, priority, node, manifest):
    """The priority the init lowers itself to: the one `init` states, else one above the kernel
    build's lowest. Either is refused outside the build's range."""
    if manifest.priority is None:
        return priority
    lo, hi = manifest.priority
    if node is None:
        priority = lo + 1
        node = root
        what = "the init's default priority %d, one above the lowest," % priority
    elif priority is None:
        return None
    else:
        what = "`init` priority %d" % priority
    if not lo <= priority <= hi:
        f.refuse(node, "scheduling.init-priority-range",
                 "%s is outside the kernel build's range [%d, %d]" % (what, lo, hi))
    return priority


def find_board(f, node, platform, cache, manifest):
    """(the Board `board:` names, or None; whether its board and chip files were admitted). Against
    a manifest the board is the one its `descriptions` names, and otherwise the one under `platform`.
    A composition over a refused description is not checked, its refusals following from that one."""
    name = f.name(node, "`board`", FILE_NAME)
    if name is None:
        return None, True
    if manifest is not None:
        path = described_board(f, node, name, manifest)
        if path is None:
            return None, True
    else:
        path = platform_board(f, node, name, platform)
        if path is None:
            return None, True
    return load_board(f, path, cache)


def built_board(f, node, cache, manifest):
    """(the Board of the build a composition naming no board is admitted against, or None; whether
    its board and chip files were admitted)."""
    if manifest.descriptions is None:
        f.refuse(node, "manifest.target",
                 "the composition names no board and is admitted against a manifest of board `%s`, which "
                 "names no chip and board files to admit it against" % manifest.board)
        return None, True
    return load_board(f, manifest.descriptions[1], cache)


class BoardDefault:
    """What a composition naming no board takes from its build board's default composition when it
    states none of it: the `heap`, the `accepts`, the `cluster`, and the stack of its entry task."""

    def __init__(self):
        self.heap = None
        self.accepts = []
        self.cluster = None
        self.stack = None


def board_default(report, manifest):
    """The BoardDefault of the default composition `manifest` names, or None where it names none or
    the file is refused."""
    if manifest.default is None:
        return None
    text = read_composition(manifest.default, report)
    if text is None:
        return None
    g = File(manifest.default, report)
    root = g.load(text)
    if root is None:
        return None
    top = g.fields(root, "the composition", COMPOSITION_FIELDS, ("heap", "tasks"))
    if top is None or "tasks" not in top:
        return None
    base = BoardDefault()
    if "heap" in top:
        base.heap = g.integer(top["heap"], "`heap`", 32)
    if "accepts" in top:
        listed = check_accepts(g, top["accepts"], "the composition's `accepts`", composition_scope(top))
        base.accepts = [name for name, _ in listed if name in COMPOSITION_LIMITATIONS]
    if "cluster" in top:
        base.cluster = g.name(top["cluster"], "`cluster`", IDENTIFIER)
    for item in g.sequence(top["tasks"], "`tasks`") or ():
        values = g.mapping(item, "a task")
        if values is not None and "program" in values and "stack" in values:
            base.stack = g.integer(values["stack"][1], "the program task's stack", 32)
            break
    return base


def load_board(f, path, cache):
    """(the Board the file at `path` describes, or None; whether it and its chip file were admitted)."""
    if path not in cache.boards:
        text = read_utf8(path, f.report)
        if text is None:
            cache.boards[path] = None
            return None, False
        cache.boards[path] = check_board(path, text, f.report, cache.chips, {})
    board = cache.boards[path]
    refused = set(r.path for r in f.report.refusals)
    if board is None or path in refused or board.chip is None or board.chip.path in refused:
        return None, False
    return board, True


def described_board(f, node, name, manifest):
    """The board file the manifest's `descriptions` names for `board: name`, or None once refused."""
    built = "board `%s`" % manifest.board
    if manifest.chip is not None:
        built = "board `%s` on chip `%s`" % (manifest.board, manifest.chip)
    if manifest.board != name:
        f.refuse(node, "manifest.target",
                 "`board: %s` is admitted against a manifest of %s, another kernel build's" % (name, built))
        return None
    if manifest.descriptions is None:
        f.refuse(node, "manifest.target",
                 "`board: %s` is admitted against a manifest of %s, which names no chip and board files "
                 "to admit it against" % (name, built))
        return None
    return manifest.descriptions[1]


def platform_board(f, node, name, platform):
    """The file platform/<chip>/<name>.yaml, or None once refused."""
    found = []
    for folder in sorted(os.listdir(platform)):
        candidate = os.path.join(platform, folder, name + ".yaml")
        if name != "chip" and os.path.isfile(candidate):
            found.append(candidate)
    if not found:
        f.refuse(node, "name.board-unknown",
                 "`board: %s` names no file %s/<chip>/%s.yaml" % (name, platform, name))
        return None
    if len(found) > 1:
        f.refuse(node, "name.board-ambiguous", "`board: %s` names both %s" % (name, " and ".join(found)))
        return None
    return found[0]


def check_cluster(f, top, root, chip, base, manifest):
    """The cluster this image runs on, or None on a part that has no choice of one. A composition
    naming no board and no cluster runs on its build board default's."""
    if chip is None:
        if "cluster" in top:
            f.name(top["cluster"], "`cluster`", IDENTIFIER)
        return None
    if not chip.multi_arch:
        if "cluster" in top:
            f.refuse(top["cluster"], "form.inapplicable",
                     "`cluster` is for a part whose clusters each carry their own `arch`, which chip "
                     "`%s` is not" % chip.name)
        return None
    if "cluster" not in top and base is not None and base.cluster in chip.clusters:
        return built_cluster(f, root, chip, base.cluster, manifest)
    if "cluster" not in top:
        f.refuse(root, "form.missing",
                 "the composition needs `cluster`, one of chip `%s`'s %s" % (chip.name, ", ".join(chip.clusters)))
        return None
    name = f.name(top["cluster"], "`cluster`", IDENTIFIER)
    if name is not None and name not in chip.clusters:
        f.refuse(top["cluster"], "name.cluster-unknown",
                 "`cluster: %s` names no cluster of chip `%s`, whose clusters are %s"
                 % (name, chip.name, ", ".join(chip.clusters)))
        return None
    if name is None:
        return None
    return built_cluster(f, top["cluster"], chip, name, manifest)


def built_cluster(f, node, chip, name, manifest):
    """`name`, or None once refused as a cluster of another arch than the kernel build's."""
    if manifest is None or manifest.arch is None or chip.cluster_arch.get(name) == manifest.arch:
        return name
    f.refuse(node, "manifest.target",
             "cluster `%s` of chip `%s` is `%s`, and the composition is admitted against a manifest of a `%s` "
             "kernel build" % (name, chip.name, chip.cluster_arch.get(name), manifest.arch))
    return None


def unique(f, values, what):
    """Refuses a value `values`, a list of (value, node), holds twice."""
    seen = {}
    for value, node in values:
        if value in seen:
            f.refuse(node, "form.duplicate-entry", "%s lists `%s` twice, first on line %d" % (what, value, seen[value]))
        else:
            seen[value] = line_of(node)


def composition_scope(top):
    """The names the top of a composition may accept: the grant-level ones too where its
    `dynamic_devices` may need them."""
    if "dynamic_devices" in top:
        return COMPOSITION_LIMITATIONS + TASK_LIMITATIONS
    return COMPOSITION_LIMITATIONS


def check_accepts(f, node, what, scope):
    """The (name, node) of each limitation listed at its scope."""
    items = f.sequence(node, what)
    values = []
    for item in items or ():
        name = f.enum(item, "a name in %s" % what, LIMITATIONS)
        if name is None:
            continue
        if name not in scope:
            where = "is platform-wide, so it is accepted once, at the top of the composition"
            if name in TASK_LIMITATIONS:
                where = ("belongs to a grant, so it is accepted on the task holding it, or at the top of a "
                         "composition whose `dynamic_devices` needs it")
            f.refuse(item, "form.scope", "%s lists `%s`, which %s" % (what, name, where))
            continue
        if name not in dict(values):
            values.append((name, item))
    return values


def under(path, root):
    return path == root or path.startswith(root + "/")


def path_outside_init(f, node, what):
    """A path outside /self, or None once refused."""
    path = f.path(node, what)
    if path is not None and under(path, "/self"):
        f.refuse(node, "name.reserved", "%s `%s` is under /self, which the init alone fills, for each task" % (what, path))
        return None
    return path


def shared_path(f, node, what):
    """The path `/shm/<name>`, or None once refused."""
    path = path_outside_init(f, node, what)
    if path is None:
        return None
    parts = path.split("/")
    if len(parts) != 3 or parts[1] != "shm" or not IDENTIFIER.fullmatch(parts[2]):
        f.refuse(node, "name.namespace",
                 "%s `%s` is not a path /shm/<name>, its name of the form %s" % (what, path, IDENTIFIER.pattern))
        return None
    return path


ENDPOINT_PATH = re.compile(r"(/[A-Za-z0-9_][A-Za-z0-9_.-]*)+")


def endpoint_path(f, node, what):
    """The path an endpoint is served or used as, or None once refused."""
    path = path_outside_init(f, node, what)
    if path is None:
        return None
    if under(path, "/raw"):
        f.refuse(node, "name.reserved",
                 "%s `%s` is under /raw, which names the chip's device windows: a window is granted in a task's "
                 "`devices`, and an endpoint is a path a task serves" % (what, path))
        return None
    if ENDPOINT_PATH.fullmatch(path) is None:
        f.refuse(node, "name.namespace",
                 "%s `%s` is not a path of segments each of the form [A-Za-z0-9_][A-Za-z0-9_.-]*" % (what, path))
        return None
    if under(path, "/amp") and amp_port(path) is None:
        f.refuse(node, "name.namespace",
                 "%s `%s` is under /amp and no crossing /amp/<port>, its port a decimal below %d; a node, "
                 "/amp/node<index>, is named in `watches` alone" % (what, path, AMP_PORTS))
        return None
    return path


def amp_node(path):
    """The index of a node path /amp/node<index>, or None for any other path."""
    if not path.startswith(AMP_NODE_STEM):
        return None
    return index_below(path[len(AMP_NODE_STEM):], AMP_NODES)


def amp_port(path):
    """The port of a crossing path /amp/<port>, or None for any other path."""
    parts = path.split("/")
    if len(parts) != 3 or parts[0] != "" or parts[1] != "amp":
        return None
    return index_below(parts[2], AMP_PORTS)


def check_shared(f, top, manifest):
    """Each declared region's path, mapped to its Region. A partition region has the memory type of the
    window it lives in, which the kernel build states."""
    shared = {}
    if "shared" not in top:
        return shared
    items = f.sequence(top["shared"], "`shared`")
    for n, item in enumerate(items or ()):
        what = "shared region %d" % (n + 1)
        values = f.fields(item, what, SHARED_FIELDS, SHARED_REQUIRED)
        if values is None:
            continue
        name = None
        if "name" in values:
            name = shared_path(f, values["name"], "%s name" % what)
        if name is not None:
            what = "shared region `%s`" % name
        size = None
        if "size" in values:
            size = f.integer(values["size"], "%s size" % what, 32)
        if size == 0:
            f.refuse(values["size"], "form.range", "%s has size 0, and a region holds at least one byte" % what)
            size = None
        cache = None
        if "cache" in values:
            cache = f.enum(values["cache"], "%s cache" % what, ("cached", "uncached"))
        partition = False
        if "partition" in values:
            partition = f.boolean(values["partition"], "%s partition" % what) is True
        cache_node = values.get("cache")
        if partition:
            if "cache" in values:
                f.refuse(values["cache"], "form.inapplicable",
                         "%s is a partition region, so it takes no `cache`: it has the memory type of the window it "
                         "lives in, which the kernel build derives from the chip file" % what)
            cache = None
            cache_node = values.get("name")
            if manifest is not None:
                cache = manifest.amp_window_cache
        elif "cache" not in values:
            f.refuse(item, "form.missing", "%s needs `cache`" % what)
        if name is None:
            continue
        region = Region(name, values["name"])
        region.size = size
        region.cache = cache
        region.cache_node = cache_node
        region.size_node = values.get("size")
        region.partition = partition
        if name in shared:
            f.refuse(values["name"], "name.duplicate",
                     "shared region `%s` is declared twice, first on line %d" % (name, line_of(shared[name].node)))
        else:
            shared[name] = region
    return shared


def check_task(f, item, index, chip, cluster, board_less, base_stack, seat):
    """The Task `item` declares; where `board_less`, one stating no `stack` takes `base_stack`."""
    task = Task(index, item)
    values = f.fields(item, "task %d" % (index + 1), TASK_FIELDS, ("name", "program", "priority"))
    if values is None:
        return task
    if "name" in values:
        task.name = f.name(values["name"], "task %d name" % (index + 1), IDENTIFIER)
        task.name_node = values["name"]
    what = task.label()
    task.nodes = values

    if "program" in values:
        task.program = f.name(values["program"], "%s program" % what, PROGRAM_NAME)
    if "stack" not in values and not board_less:
        f.refuse(item, "form.missing", "%s needs `stack`" % what)
    elif "stack" not in values:
        task.stack = base_stack
    if "args" in values:
        task.args = read_args(f, values["args"], what)
    if "stack" in values:
        task.stack = f.integer(values["stack"], "%s stack" % what, 32)
    if "heap" in values:
        task.heap = f.integer(values["heap"], "%s `heap`" % what, 32)
    if "priority" in values:
        task.priority = f.integer(values["priority"], "%s priority" % what, 8)
    task.ceiling = task.priority
    if "ceiling" in values:
        task.ceiling = f.integer(values["ceiling"], "%s ceiling" % what, 8)
        if task.ceiling is not None and task.priority is not None and task.ceiling < task.priority:
            f.refuse(values["ceiling"], "scheduling.ceiling",
                     "%s ceiling %d, the highest priority its threads may take, is below its priority %d, which "
                     "its entry thread runs at; absent, it is the priority"
                     % (what, task.ceiling, task.priority))
    if "cores" in values:
        task.cores = read_cores(f, values["cores"], "%s cores" % what)

    if "devices" in values:
        items = f.sequence(values["devices"], "%s devices" % what)
        for node in items or ():
            grant = resolve_grant(f, chip, cluster, task, node, "%s device" % what, seat)
            if grant is None:
                task.unresolved = True
            if grant is not None:
                task.grants.append(grant)
        unique(f, [(g.path, g.node) for g in task.grants], "%s devices" % what)
    if "lines" in values:
        lines = f.mapping(values["lines"], "%s lines" % what)
        for name, (key, value) in (lines or {}).items():
            f.name(key, "%s line name" % what, IDENTIFIER)
            line = resolve_line(f, chip, task, value, "%s line `%s`" % (what, name), seat)
            if line is not None:
                line.name = name
                task.lines.append(line)
    if "serves" in values:
        path = endpoint_path(f, values["serves"], "%s served endpoint" % what)
        if path is not None:
            task.serves = (path, values["serves"])
    if "uses" in values:
        items = f.sequence(values["uses"], "%s uses" % what)
        for node in items or ():
            check_use(f, node, task, what)
        unique(f, task.uses, "%s uses" % what)
    if "stdout" in values:
        path = endpoint_path(f, values["stdout"], "%s standard output" % what)
        if path is not None and amp_port(path) is not None:
            f.refuse(values["stdout"], "form.inapplicable",
                     "%s has crossing `%s` as its standard output, and a task's own is a path a task of this "
                     "composition serves" % (what, path))
        elif path is not None:
            task.stdout = (path, values["stdout"])
    if "maps" in values:
        maps = f.mapping(values["maps"], "%s maps" % what)
        for name, (key, value) in (maps or {}).items():
            path = shared_path(f, key, "%s mapped region" % what)
            mode = f.enum(value, "%s mapping of `%s`" % (what, name), ("ro", "rw"))
            if path is not None:
                task.maps.append((path, key))
                task.modes[path] = mode
    if "watches" in values:
        items = f.sequence(values["watches"], "%s watches" % what)
        for node in items or ():
            if isinstance(node, ScalarNode) and node.value.startswith("/raw/"):
                name = f.path(node, "%s watched path" % what)
            elif isinstance(node, ScalarNode) and amp_node(node.value) is not None:
                name = f.path(node, "%s watched node" % what)
            elif isinstance(node, ScalarNode) and node.value.startswith("/"):
                name = endpoint_path(f, node, "%s watched path" % what)
            else:
                name = f.name(node, "%s watches" % what, IDENTIFIER)
            if name is not None:
                task.watches.append((name, node))
        unique(f, task.watches, "%s watches" % what)
        if len(items or ()) > WATCH_BITS:
            f.refuse(values["watches"], "encoding.watches",
                     "%s watches %d tasks and paths, and the i-th raises bit i of its %d-bit notification"
                     % (what, len(items), WATCH_BITS))
    if "pins" in values:
        for node in f.sequence(values["pins"], "%s pins" % what) or ():
            pin = f.name(node, "%s pin" % what, PIN)
            if pin is None or chip_pin(f, chip, node, "%s pin" % what, pin) is None:
                continue
            if has_gpio(f, chip, node, "%s pin" % what, pin):
                task.named_pins.append((pin, node))
        unique(f, task.named_pins, "%s pins" % what)
    if "authority" in values:
        items = f.sequence(values["authority"], "%s authority" % what)
        held = []
        for node in items or ():
            name = f.enum(node, "%s authority" % what, AUTHORITIES)
            if name is not None:
                held.append((name, node))
        unique(f, held, "%s authority" % what)
        task.authority = [name for name, node in held]
        task.authority_nodes = dict(held)
    if "accepts" in values:
        task.accepts = check_accepts(f, values["accepts"], "%s accepts" % what, TASK_LIMITATIONS)
    if "restart" in values:
        task.restart_max = read_restart(f, values["restart"], "%s restart" % what)
    if "start" in values:
        task.on_request = f.enum(values["start"], "%s start" % what, ("init", "on_request")) == "on_request"
    if "budgets" in values:
        task.stated = read_budgets(f, values["budgets"], "%s `budgets`" % what)
    if "caps" in values:
        task.caps = read_caps(f, values["caps"], "%s `caps`" % what)
    if task.on_request:
        # It serves the endpoint its creator passes it.
        for field in ("uses", "maps", "devices", "lines", "watches", "restart", "pins", "args", "stdout"):
            if field in values:
                f.refuse(values[field], "form.inapplicable",
                         "%s starts on request, from a creator that passes it what it holds, so the init "
                         "grants it nothing and it has no `%s`" % (what, field))
    return task


def read_cores(f, node, what):
    """The cores the task may run on, as (core, its node)."""
    items = f.sequence(node, what)
    if items is not None and not items:
        f.refuse(node, "form.range", "%s names no core; a task that may run on any core states no `cores`" % what)
    cores = []
    for item in items or ():
        core = f.integer(item, "a core in %s" % what, 16)
        if core is not None and core >= CORES:
            f.refuse(item, "form.range", "%s names core %d, past the %d cores a task's core mask carries"
                     % (what, core, CORES))
        elif core is not None:
            cores.append((core, item))
    unique(f, cores, what)
    return cores


def read_restart(f, node, what):
    """How many times the task is started again, RESTART_ALWAYS for `always`."""
    if isinstance(node, ScalarNode):
        if f.enum(node, what, ("always",)) is None:
            return 0
        return RESTART_ALWAYS
    values = f.fields(node, what, ("max",), ("max",))
    if values is None or "max" not in values:
        return 0
    most = f.integer(values["max"], "%s max" % what, 8)
    if most == RESTART_ALWAYS:
        f.refuse(values["max"], "form.range",
                 "%s max is %d, and a count goes to %d; `restart: always` has no count"
                 % (what, most, RESTART_ALWAYS - 1))
    return most


def read_args(f, node, what):
    """The strings of an `args` list. Only what `main` could not be handed is refused."""
    args = []
    for item in f.sequence(node, "%s args" % what) or ():
        where = "%s argv[%d]" % (what, len(args) + 1)
        args.append("")
        if not isinstance(item, ScalarNode):
            f.refuse(item, "form.type", "%s must be a string, not %s" % (where, kind_name(item)))
        elif item.style is None and item.value in NULLS:
            f.refuse(item, "form.type",
                     "%s must be a string, not %s; an empty string is written \"\"" % (where, kind_name(item)))
        elif item.tag != YAML_STRING:
            f.refuse(item, "form.type",
                     "%s is `%s`, which YAML reads as %s; an argument is a string, so quote it: \"%s\""
                     % (where, item.value, YAML_KINDS.get(item.tag, "no string"), item.value))
        elif "\0" in item.value:
            f.refuse(item, "form.text", "%s holds a NUL, which ends the string `main` reads" % where)
        elif SURROGATE.search(item.value):
            f.refuse(item, "form.text", "%s holds half of a surrogate pair, which UTF-8 does not carry" % where)
        else:
            args[-1] = item.value
    return args


def check_use(f, node, task, what):
    """One item of `uses`: a path, or `{ path, chip_selects, addresses, rights }` naming the chip selects or the
    I2C addresses of a bus it reaches, the rights it holds over the service, or none of them."""
    path_node = node
    selects = None
    selects_node = None
    addresses = None
    addresses_node = None
    rights = None
    rights_node = None
    if isinstance(node, MappingNode):
        use = f.fields(node, "%s use" % what, USE_FIELDS, ("path",))
        if use is None or "path" not in use:
            return
        path_node = use["path"]
        if "chip_selects" in use:
            selects_node = use["chip_selects"]
            selects = read_selects(f, selects_node, "%s chip selects" % what)
        if "addresses" in use:
            addresses_node = use["addresses"]
            addresses = read_addresses(f, addresses_node, "%s addresses" % what)
        if "rights" in use:
            rights_node = use["rights"]
            rights = read_rights(f, rights_node, "%s rights" % what)
    path = endpoint_path(f, path_node, "%s used endpoint" % what)
    if path is None:
        return
    for named, kind in ((selects_node, "chip selects"), (addresses_node, "addresses"), (rights_node, "rights")):
        if named is not None and amp_port(path) is not None:
            f.refuse(named, "form.inapplicable",
                     "%s names %s of crossing `%s`, whose server runs on another node and is handed no "
                     "client's badge" % (what, kind, path))
    if amp_port(path) is None:
        if selects_node is not None:
            task.use_selects[path] = (selects, selects_node)
        if addresses_node is not None:
            task.use_addresses[path] = (addresses, addresses_node)
        if rights_node is not None:
            task.use_rights[path] = rights
    task.uses.append((path, path_node))


def read_rights(f, node, what):
    """The rights a `rights` list names, as (right, its node)."""
    rights = []
    seen = {}
    for item in f.sequence(node, what) or ():
        name = f.name(item, "a right in %s" % what, IDENTIFIER)
        if name is None:
            continue
        if name in seen:
            f.refuse(item, "form.duplicate-entry",
                     "%s lists right `%s` twice, first on line %d" % (what, name, seen[name]))
        else:
            seen[name] = line_of(item)
            rights.append((name, item))
    return rights


def read_selects(f, node, what):
    """The names a `chip_selects` list has."""
    selects = []
    seen = {}
    for item in f.sequence(node, what) or ():
        name = f.string(item, "one of %s" % what)
        if name is None:
            continue
        if name in seen:
            f.refuse(item, "form.duplicate-entry", "%s list `%s` twice, first on line %d" % (what, name, seen[name]))
        else:
            seen[name] = line_of(item)
            selects.append(name)
    return selects


# The I2C class takes no general call, and no address past 10 bits.
ADDRESS_MAX = 0x3FF


def read_addresses(f, node, what):
    """The numbers an `addresses` list has: up to 0x7F a 7-bit address, and past it a 10-bit one."""
    addresses = []
    seen = {}
    for item in f.sequence(node, what) or ():
        address = f.integer(item, "one of %s" % what, 32)
        if address is None:
            continue
        if address == 0 or address > ADDRESS_MAX:
            f.refuse(item, "form.range", "%s name 0x%X, and a device's is 0x1 to 0x7F, or to 0x%X with 10 bits"
                     % (what, address, ADDRESS_MAX))
        elif address in seen:
            f.refuse(item, "form.duplicate-entry",
                     "%s list 0x%X twice, first on line %d" % (what, address, seen[address]))
        else:
            seen[address] = line_of(item)
            addresses.append(address)
    return addresses


def bus_rows(server, board):
    """The board devices `server` may serve the bus of: the SPI ones over its `devices` that its `args` name, or where
    they name none the first over each. None for a bus of the program's own making."""
    held = [grant.path for grant in server.grants]
    rows = []
    if board is not None:
        rows = [row for row in board.devices if row.device_class == "spi" and row.path in held]
    named = [row for row in rows if row.name in server.args]
    if named:
        return named
    first = {}
    for row in rows:
        first.setdefault(row.path, row)
    return list(first.values())


def bus_row(server, board):
    """The board device of the bus `server` serves, or None: check_served_bus refuses several."""
    rows = bus_rows(server, board)
    if len(rows) != 1:
        return None
    return rows[0]


def check_served_bus(f, server, board):
    """Which bus `server` serves is known, a chip select being a number on one bus."""
    rows = bus_rows(server, board)
    if len(rows) > 1:
        f.refuse(server.nodes.get("devices", server.node), "driver.chip-select",
                 "%s serves `%s`, whose uses name chip selects, and holds the buses of board devices %s: name the one "
                 "it serves in its `args`, and no other"
                 % (server.label(), server.serves, ", ".join("`%s`" % row.name for row in rows)))


def check_chip_select_ports(f, server, chip, board):
    """The GPIO port of each chip select of the bus `server` serves is among its `devices`."""
    row = bus_row(server, board)
    if row is None or server.unresolved:
        return
    held = [grant.path for grant in server.grants]
    for pin in row.select_pins():
        port = chip.gpio_window(pin)
        if port not in held:
            f.refuse(server.nodes.get("devices", server.node), "driver.chip-select",
                     "%s serves the bus of board device `%s`, whose chip select `%s` is on `%s`, and its `devices` "
                     "lack that port" % (server.label(), row.name, pin, port))
            held.append(port)


def select_mask(f, task, path, server, manifest, board):
    """The badge bits of the chip selects `task` names on the bus `server` serves: bit d for the d-th of its
    board device, the last bit of the mask for none."""
    names, node = task.use_selects[path]
    if server.unresolved or len(bus_rows(server, board)) > 1:
        return 0
    row = bus_row(server, board)
    wired = []
    if row is not None:
        wired = row.chip_selects
    mask = 0
    for name in names:
        if name == NO_SELECT:
            mask = mask | 1 << (manifest.select_bits - 1)
        elif name not in wired:
            f.refuse(node, "driver.chip-select",
                     "%s names chip select `%s` of `%s`, and the board wires %s to that bus"
                     % (task.label(), name, path, ", ".join("`%s`" % pin for pin in wired) or "none"))
        elif wired.index(name) >= manifest.select_bits - 1:
            f.refuse(node, "form.range",
                     "%s names chip select `%s` of `%s`, the board's number %d on that bus, and a client's badge "
                     "has %d" % (task.label(), name, path, wired.index(name) + 1, manifest.select_bits - 1))
        else:
            mask = mask | 1 << wired.index(name)
    return mask


# The programs KickOS ships, a folder each under system/service.
SHIPPED_PROGRAMS = ("amprelay", "i2c", "spi", "uart", "usbcon")
# Those of them that serve a path a standard output may name.
CONSOLE_PROGRAMS = ("uart", "usbcon")
# What the badge of an I2C client may hold: the service checks no other right.
I2C_RIGHTS = ("read", "write")


def serves_i2c(server):
    """Whether `server` serves an I2C bus, or None for a program KickOS does not ship: it serves what it likes, its own
    protocol over an I2C device included, and only the uses of its path tell."""
    if server.program not in SHIPPED_PROGRAMS:
        return None
    return server.program == "i2c"


def check_i2c_rights(f, task, path, node):
    """A use of the `i2c` program's bus states its rights, and they are ones it checks."""
    if path not in task.use_rights:
        f.refuse(node, "form.missing", "%s uses `%s`, an I2C bus, and names no `rights`: %s"
                 % (task.label(), path, ", ".join("`%s`" % right for right in I2C_RIGHTS)))
    for right, right_node in task.use_rights.get(path, ()):
        if right not in I2C_RIGHTS:
            f.refuse(right_node, "form.inapplicable", "%s names right `%s` of `%s`, an I2C bus, whose rights are %s"
                     % (task.label(), right, path, ", ".join("`%s`" % known for known in I2C_RIGHTS)))


def address_mask(f, task, path, server, manifest):
    """The badge bits of the I2C addresses `task` names on the bus `server` serves: bit d for the d-th different
    one the uses of that bus name."""
    addresses, node = task.use_addresses[path]
    mask = 0
    for address in addresses:
        if address not in server.addresses:
            if len(server.addresses) == manifest.select_bits:
                f.refuse(node, "form.range", "%s names address 0x%X of `%s`, whose uses name %d others already, and a "
                         "client's badge has %d" % (task.label(), address, path, manifest.select_bits,
                                                    manifest.select_bits))
                return mask
            server.addresses.append(address)
        mask = mask | 1 << server.addresses.index(address)
    return mask


def find_buses(f, tasks, served):
    """Each served path that is a bus, as (the field its uses name what they reach in, what makes it one). Its server
    tells where it can (serves_i2c), and its uses otherwise."""
    buses = {}
    for path, server in served.items():
        if serves_i2c(server):
            buses[path] = ("addresses", "%s runs the program `i2c`, which serves an I2C bus" % server.label())
    for task in tasks:
        for path, (names, node) in task.use_selects.items():
            if path not in served:
                continue
            field, why = buses.setdefault(path, ("chip_selects", "%s names chip selects of it" % task.label()))
            if field == "chip_selects":
                served[path].serves_hold = True
            else:
                f.refuse(node, "form.inapplicable", "%s names chip selects of `%s`, and %s: a bus has chip selects or "
                         "addresses" % (task.label(), path, why))
    for task in tasks:
        for path, (addresses, node) in task.use_addresses.items():
            if path not in served:
                continue
            if serves_i2c(served[path]) is False:
                f.refuse(node, "form.inapplicable", "%s names addresses of `%s`, and %s runs the program `%s`, which "
                         "serves no I2C bus" % (task.label(), path, served[path].label(), served[path].program))
                continue
            field, why = buses.setdefault(path, ("addresses", "%s names addresses of it" % task.label()))
            if field != "addresses":
                f.refuse(node, "form.inapplicable", "%s names addresses of `%s`, and %s: a bus has chip selects or "
                         "addresses" % (task.label(), path, why))
    return buses


def check_task_stdout(f, task, served, buses):
    """The server of `task`'s own standard output takes plain sends, as far as the tool can tell. Returns whether it
    does."""
    path, node = task.stdout
    server = served.get(path)
    if server is None:
        return False
    why = None
    if server.program in SHIPPED_PROGRAMS and server.program not in CONSOLE_PROGRAMS:
        why = "%s runs the program `%s`, which is no console service" % (server.label(), server.program)
    elif path in buses:
        why = buses[path][1] + ": a bus takes no plain send"
    if why is not None:
        f.refuse(node, "form.inapplicable", "%s has `%s` as its standard output, and %s" % (task.label(), path, why))
    return why is None


def client_number(f, task, path, node, clients, manifest):
    """The number of one more client of `path`, `task`, at its place in a badge."""
    clients[path] = clients.get(path, 0) + 1
    if clients[path] >= 1 << manifest.client_bits:
        f.refuse(node, "form.range",
                 "%s is client %d of `%s`, and a badge numbers %d" % (task.label(), clients[path], path,
                                                                    (1 << manifest.client_bits) - 1))
    return clients[path] << manifest.select_bits


def check_uses(f, tasks, served, manifest, chip, board):
    """Each use of a bus (find_buses) names chip selects or I2C addresses of it, as the bus has. Chip selects are ones
    the board wires to it, and its server holds their ports. A use's badge is its chip selects or addresses, its
    number among the uses of that path and the rights it names. One that writes none of the three has no badge. A
    task's own standard output is one more client of its path, with the right `write`."""
    buses = find_buses(f, tasks, served)
    for server in tasks:
        if server.serves_hold:
            check_served_bus(f, server, board)
            check_chip_select_ports(f, server, chip, board)
    clients = {}
    for task in tasks:
        for path, node in task.uses:
            server = served.get(path)
            if server is None or amp_port(path) is not None:
                continue
            badge = 0
            for right, right_node in task.use_rights.get(path, ()):
                if right in manifest.rights:
                    badge = badge | 1 << manifest.rights[right]
                else:
                    f.refuse(right_node, "name.right-unknown",
                             "%s names right `%s` of `%s`; the rights are %s (<kickos/sys/rights.h>)"
                             % (task.label(), right, path, ", ".join("`%s`" % known for known in manifest.rights)))
            field, why = buses.get(path, (None, None))
            named = {"chip_selects": task.use_selects, "addresses": task.use_addresses}.get(field, {})
            if field is not None and path not in named:
                # A use that names the other kind is refused already.
                if path not in task.use_addresses and path not in task.use_selects:
                    f.refuse(node, "form.missing",
                             "%s uses `%s`, a bus: %s. So the use names the %s it reaches, `{ path: %s, %s: [...] }`"
                             % (task.label(), path, why, field.replace("_", " "), path, field))
            elif field is not None or path in task.use_rights:
                badge = badge | client_number(f, task, path, node, clients, manifest)
                if field == "addresses":
                    if serves_i2c(server):
                        check_i2c_rights(f, task, path, node)
                    badge = badge | address_mask(f, task, path, server, manifest)
                elif field == "chip_selects":
                    badge = badge | select_mask(f, task, path, server, manifest, board)
                    task.hold_uses.append(path)
            task.use_badges[path] = badge
        if task.stdout is not None and check_task_stdout(f, task, served, buses):
            number = client_number(f, task, task.stdout[0], task.stdout[1], clients, manifest)
            task.stdout_badge = number | 1 << manifest.rights["write"]


def from_cluster(cluster):
    if cluster is None:
        return ""
    return " reached from cluster `%s`" % cluster


def chip_device(chip, parts, lengths):
    if len(parts) in lengths and parts[1] == "raw" and parts[0] == "":
        return chip.devices.get(parts[2])
    return None


CONSOLE_ALIAS = "/raw/console"


def console_path(chip, path, console):
    """`path` with a leading `/raw/console` replaced by the device path of the console the kernel
    drives here; a chip naming a device `console` keeps the path for that device."""
    if chip is None or "console" in chip.devices or console is None or console == "none":
        return path
    if path != CONSOLE_ALIAS and not path.startswith(CONSOLE_ALIAS + "/"):
        return path
    return console + path[len(CONSOLE_ALIAS):]


def console_line_path(chip, path, console):
    """`path` with a leading `/raw/console` replaced as console_path does, a channel's lines being
    its module's."""
    resolved = console_path(chip, path, console)
    if resolved == path:
        return path
    parts = console.split("/")
    device = None
    if len(parts) == 4:
        device = chip.devices.get(parts[2])
    if device is not None and parts[3] in device.channel_windows:
        return "/".join(parts[:3]) + path[len(CONSOLE_ALIAS):]
    return resolved


def check_dynamic_devices(f, top, root, chip, cluster, seat):
    dynamic = DynamicDevices(top.get("dynamic_devices", root))
    if "dynamic_devices" not in top:
        return dynamic
    items = f.sequence(top["dynamic_devices"], "`dynamic_devices`")
    for node in items or ():
        grant = resolve_grant(f, chip, cluster, dynamic, node, "dynamic device", seat)
        if grant is not None:
            dynamic.grants.append(grant)
    unique(f, [(g.path, g.node) for g in dynamic.grants], "`dynamic_devices`")
    return dynamic


def check_dma(f, top, tasks, dynamic, chip, cluster, console, manifest):
    """Each DmaBlock, one per line of `dma`, the largest first."""
    grants = [grant for task in tasks for grant in task.grants] + dynamic.grants
    pairs = {}
    if "dma" in top:
        pairs = f.mapping(top["dma"], "`dma`") or {}
    wants = {}
    for name, (key, value) in pairs.items():
        path = f.path(key, "a device in `dma`")
        size = f.integer(value, "`dma` of `%s`" % name, 32)
        if path is None or size is None:
            continue
        path = console_path(chip, path, console)
        if path in wants:
            f.refuse(key, "form.duplicate-entry", "`dma` names `%s` twice" % path)
            continue
        wants[path] = (size, key)
        if size == 0:
            f.refuse(value, "supply.dma", "`dma` gives `%s` 0 bytes; a device with no DMA memory has no line" % path)
    blocks = []
    for path, (size, node) in wants.items():
        held = [grant for grant in grants if grant.path == path]
        if not held:
            f.refuse(node, "memory.dma-device",
                     "`dma` names `%s`, a device window that neither a task's `devices` nor `dynamic_devices` names"
                     % path)
            continue
        if held[0].space != "mem" or not held[0].device.bus_master:
            f.refuse(node, "memory.dma-device",
                     "`%s` is given DMA memory, and its device is no `bus_master` in the chip file: it never "
                     "reads or writes memory" % path)
            continue
        for view, unit in unit_views(chip, cluster):
            # Asked uncached only where a data cache sits over the RAM (kernel/syscall/syscall_dma.cc).
            if chip.data_cache and nocache_support(chip, unit, manifest) == NOCACHE_REFUSED:
                f.refuse(node, "memory.uncached",
                         "`%s` is given DMA memory, which is uncached, and the unit of %s cannot program that over "
                         "the part's data cache, its descriptor carrying no memory type"
                         % (path, view_name(chip, view)))
                break
        block = DmaBlock(held[0], node)
        block.size = region_size(size, chip, cluster, manifest)
        block.align = dma_align(block.size, manifest)
        blocks.append(block)
    return sorted(blocks, key=lambda block: -block.size)


def raw_hint(path):
    """What a refusal adds for a grant written as a /dev path."""
    if under(path, "/dev"):
        return ": a grant names a device window under /raw"
    return ""


def resolve_grant(f, chip, cluster, task, node, what, seat):
    path = f.path(node, what)
    if path is None or chip is None:
        return None
    path = console_path(chip, path, seat.console)
    parts = path.split("/")
    device = chip_device(chip, parts, (3, 4))
    if device is None or not reaches(device, cluster):
        f.refuse(node, "name.device-unknown",
                 "%s `%s` is no device path of chip `%s`%s%s"
                 % (what, path, chip.name, from_cluster(cluster), raw_hint(path)))
        return None
    if device.owner == "kernel":
        kernel_owned(f, node, "%s `%s`" % (what, path), device, chip.driving(device.name, parts[3:]))
        return None
    window = device_window(device, parts)
    if window is None:
        f.refuse(node, "name.device-unknown",
                 "%s `%s` is no window or port range of device `%s`; %s" % (what, path, device.name, grantable(device)))
        return None
    space, base, size = window
    return Grant(task, device, space, base, size, path, node)


def device_window(device, parts):
    """The (space, base, size) a device path grants, or None."""
    if len(parts) == 3:
        if device.ports is not None:
            return ("port", device.ports[0], device.ports[1])
        if device.window is not None and device.count is None:
            return ("mem", device.window[0], device.window[1])
        return None
    leaf = parts[3]
    if leaf in device.channel_windows:
        base, size = device.channel_windows[leaf]
        return ("mem", base, size)
    k = None
    if device.count is not None and device.window is not None:
        k = index_below(leaf, device.count)
    if k is not None:
        return ("mem", device.window[0] + k * device.stride, device.window[1])
    return None


def grantable(device):
    if device.channel_windows:
        return "grant one of its channels, %s" % ", ".join(sorted(device.channel_windows))
    if device.count is not None:
        return "grant one of its instances, /raw/%s/0 to /raw/%s/%d" % (device.name, device.name, device.count - 1)
    if device.window is not None or device.ports is not None:
        return "grant /raw/%s itself" % device.name
    return "it has none to grant"


def resolve_line(f, chip, task, node, what, seat):
    path = f.path(node, what)
    if path is None or chip is None:
        return None
    path = console_line_path(chip, path, seat.console)
    if path.split("/")[1] == "pin":
        return resolve_pin_line(f, chip, task, node, what, path, seat)
    return device_line(f, chip, task, node, what, path, seat)


def device_line(f, chip, task, node, what, path, seat):
    """The Line of a device's line `path`, or None once refused at `node`."""
    parts = path.split("/")
    device = chip_device(chip, parts, (4, 5))
    instance = None
    if device is not None and reaches(device, seat.cluster):
        instance = line_instance(device, parts)
    if instance is None:
        f.refuse(node, "name.line-unknown",
                 "%s, `%s`, is no line path of chip `%s`%s%s" % (what, path, chip.name, from_cluster(seat.cluster),
                                                                line_hint(device)))
        return None
    if device.owner == "kernel":
        kernel_owned(f, node, "%s, `%s`," % (what, path), device)
        return None
    name = parts[-1]
    source = device.source(name, seat.cluster)
    if source is None:
        f.refuse(node, "name.line-unknown",
                 "%s, `%s`, does not exist on cluster `%s` of chip `%s`, where this composition runs: the line reaches %s "
                 "alone, so nothing would raise it here"
                 % (what, path, seat.cluster, chip.name, ", ".join("`%s`" % one for one in device.sources[name])))
        return None
    number = source + instance + chip.line_offsets.get(seat.cluster, 0)
    raiser = kernel_line(chip, seat.cluster, number)
    if raiser is not None:
        f.refuse(node, "ownership.kernel",
                 "%s, `%s`, is interrupt line %d, which kernel-owned device `%s` raises too"
                 % (what, path, number, raiser.name))
        return None
    if number >= LINE_NONE:
        f.refuse(node, "form.range",
                 "%s, `%s`, is interrupt line %d, past the %d the table carries a line as, %d meaning none"
                 % (what, path, number, LINE_NONE - 1, LINE_NONE))
        return None
    line = Line(task, number, list(device.sources).index(name), path, node)
    line.sources = {one: first + instance for one, first in device.sources[name].items()}
    line.device_lines = list(device.sources)
    line.trigger = device.triggers.get(name)
    return line


def resolve_pin_line(f, chip, task, node, what, path, seat):
    """The Line of `/pin/<pin>`, numbered past the lines of the interrupt controller by the pin's number."""
    pin = path[len("/pin/"):]
    if "gpio" not in (chip.pins or {}).get(pin, ()):
        f.refuse(node, "name.line-unknown", "%s, `%s`, names no pin of chip `%s`" % (what, path, chip.name))
        return None
    if chip.pin_interrupts is None:
        f.refuse(node, "name.line-unknown", "%s, `%s`: the pins of chip `%s` raise no interrupt here"
                 % (what, path, chip.name))
        return None
    if pin_channel(chip, pin) is None:
        f.refuse(node, "name.line-unknown", "%s, `%s`: chip `%s` takes interrupts from %s, not from this pin"
                 % (what, path, chip.name, ", ".join("`%s`" % one for one in chip.pin_interrupts.channel)))
        return None
    port = chip.devices[chip.pins[pin]["gpio"].split(".")[0]]
    if port.sources and not port.sources_on(seat.cluster):
        f.refuse(node, "name.line-unknown",
                 "%s, `%s`: the pin interrupts through its port `%s`, which has no line on cluster `%s` of chip `%s`, "
                 "where this composition runs" % (what, path, port.name, seat.cluster, chip.name))
        return None
    source = chip.interrupts["count"] + pin_id(chip, pin)
    line = Line(task, source + chip.line_offsets.get(seat.cluster, 0), 0, path, node)
    line.sources = {None: source}
    line.device_lines = [pin]
    line.pin = pin
    return line


def check_pin_lines(f, chip, tasks, manifest, seat):
    """Refuses a line of a pin on a node no pin interrupts, one of a pin its task does not hold, two
    pins on one of the chip's detectors, and a pin of a GPIO device whose every line is taken."""
    taken = {}
    # The lines taken of each device, by name.
    ports = {}
    for line in (line for task in tasks for line in task.lines if line.pin is None):
        stem, name = line.path.rsplit("/", 1)
        ports.setdefault(stem, {})[name] = line
    here = None
    if manifest is not None:
        here = seat.cluster
    for task in tasks:
        for line in task.lines:
            if line.pin is None:
                continue
            reached = chip.pin_interrupts.cluster
            if None not in (here, reached) and here != reached:
                f.refuse(line.node, "name.line-unknown",
                         "`%s` of %s: the pins of chip `%s` interrupt its `%s` cluster alone, and this node runs on `%s`, "
                         "so the line would never fire" % (line.path, task.label(), chip.name, reached, here))
                continue
            if line.pin not in task.pins:
                f.refuse(line.node, "ownership.pin",
                         "`%s` of %s is the line of a pin it does not hold: name it in its `pins`, or grant it "
                         "the device whose pin it is" % (line.path, task.label()))
            first = taken.setdefault(pin_channel(chip, line.pin), line)
            if first.pin != line.pin:
                f.refuse(line.node, "ownership.line",
                         "`%s` of %s shares its interrupt channel %d with `%s`, which %s takes on line %d"
                         % (line.path, task.label(), pin_channel(chip, line.pin), first.path, first.task.label(),
                            line_of(first.node)))
            port = ports.get("/raw/" + chip.pins[line.pin]["gpio"].rsplit(".", 1)[0].replace(".", "/"), {})
            if port and not set(next(iter(port.values())).device_lines) - set(port):
                first = next(iter(port.values()))
                taking = "which %s takes on line %d" % (first.task.label(), line_of(first.node))
                if first.watch is not None:
                    taking = "and %s watches `%s` on line %d, which gives it that line" % (
                        first.task.label(), first.watch, line_of(first.node))
                f.refuse(line.node, "ownership.line",
                         "`%s` of %s interrupts through the line of its port, `%s`, %s: take the port or its pins"
                         % (line.path, task.label(), first.path, taking))


def kernel_line(chip, cluster, line):
    """The kernel-owned device raising `line`, as the cluster numbers it, or None."""
    offset = chip.line_offsets.get(cluster, 0)
    for device in chip.devices.values():
        if device.owner != "kernel" or not reaches(device, cluster):
            continue
        count = 1
        if device.count is not None:
            count = device.count
        for number in device.sources_on(cluster).values():
            if number + offset <= line < number + offset + count:
                return device
    return None


def kernel_windows(chip, cluster):
    """Each kernel-owned register window, as (device, base, size)."""
    return [(device, base, size) for device, path, base, size in device_windows(chip, cluster)
            if device.owner == "kernel"]


def device_windows(chip, cluster):
    """Each register window of the chip, as (device, path, base, size)."""
    windows = []
    for device in chip.devices.values():
        if not reaches(device, cluster):
            continue
        if device.window is not None and device.count is None:
            windows.append((device, "/raw/%s" % device.name, device.window[0], device.window[1]))
        if device.window is not None and device.count is not None:
            for k in range(device.count):
                windows.append((device, "/raw/%s/%d" % (device.name, k), device.window[0] + k * device.stride,
                                device.window[1]))
        for channel, (base, size) in device.channel_windows.items():
            windows.append((device, "/raw/%s/%s" % (device.name, channel), base, size))
    return windows


def line_instance(device, parts):
    """The k a line path adds to its device's source number, an instance's place and 0 on a device of
    one, or None where the path names no line of the device."""
    if parts[-1] not in device.sources:
        return None
    if device.count is None:
        if len(parts) == 4:
            return 0
        return None
    if len(parts) == 4:
        return None
    return index_below(parts[3], device.count)


def line_hint(device):
    if device is None or not device.sources:
        return ""
    names = ", ".join(device.sources)
    if device.count is not None:
        return "; device `%s` has lines %s, each instance's as /raw/%s/<k>/<line>" % (device.name, names, device.name)
    return "; device `%s` has lines %s" % (device.name, names)


def kernel_owned(f, node, subject, device, driving=None):
    """`driving` is the window a task drives the device's pins through, where it has one."""
    instead = ""
    if driving is not None:
        instead = ": its pins are driven through `%s`" % driving
    f.refuse(node, "ownership.kernel",
             "%s is of device `%s`, which the kernel holds for life%s" % (subject, device.name, instead))


def closed_to(chip, device, seat):
    """Whether this node's composition closes the kernel's own `device` to its kernel."""
    if not seat.closed or device.window is None:
        return False
    base, size = device.window
    return not any(w.base <= base and base + size <= w.base + w.size for w in chip.partition_gate.every_node)


def out_of_reach(chip, names, seat):
    """Those of the kernel's devices `names` that the kernel of this node cannot reach, quoted for a refusal."""
    return " and ".join("`%s`" % name for name in names if closed_to(chip, chip.devices[name], seat))


def closing(names):
    """What closes the devices `names` to the kernel of a node, in a refusal's words."""
    return "the composition's `own_devices_only` closes %s to it" % names


def check_switched(f, chip, tasks, dynamic, seat):
    """Refuses a device to a node whose kernel cannot reach what switches it on for its holder and off once the
    holder is dead."""
    for grant in [grant for task in tasks for grant in task.grants] + dynamic.grants:
        closed = out_of_reach(chip, grant.device.switched_by, seat)
        if closed:
            f.refuse(grant.node, "ownership.kernel",
                     "%s holds `%s`, and this node's kernel can switch that device neither on nor off, so it would run on once "
                     "its holder is dead: %s" % (grant.task.label(), grant.path, closing(closed)))


def name_tasks(f, tasks):
    named = {}
    for task in tasks:
        if task.name is None:
            continue
        if task.name == "never":
            f.refuse(task.name_node, "name.reserved", "no task is named `never`, which `ends` spells for no task")
        if task.name in named:
            f.refuse(task.name_node, "name.duplicate",
                     "task `%s` is declared twice, first on line %d" % (task.name, line_of(named[task.name].node)))
        else:
            named[task.name] = task
    return named


def check_watched_node(f, task, path, node, manifest):
    """The AMP node a task watches: another one of this build's partition."""
    index = amp_node(path)
    task.watched_nodes[path] = index
    if manifest is None:
        return
    if manifest.amp_nodes is None:
        f.refuse(node, "order.undeclared",
                 "%s watches `%s`, and this composition is no node of an AMP partition" % (task.label(), path))
    elif index >= manifest.amp_nodes:
        f.refuse(node, "order.undeclared",
                 "%s watches `%s`, and the partition has %d nodes, the last of them `%s%d`"
                 % (task.label(), path, manifest.amp_nodes, AMP_NODE_STEM, manifest.amp_nodes - 1))
    elif index == manifest.amp_node:
        f.refuse(node, "form.inapplicable",
                 "%s watches `%s`, which is this composition's own node: once it stops, no task of it runs"
                 % (task.label(), path))
    elif manifest.amp_image == "shared":
        f.refuse(node, "form.inapplicable",
                 "%s watches `%s`, and the nodes of this partition share one image: that node runs no kernel, and "
                 "nothing tells when it stops" % (task.label(), path))


def is_client(task, path):
    """Whether `task` uses `path`, or has it as its own standard output."""
    if task.stdout is not None and task.stdout[0] == path:
        return True
    return any(used == path for used, node in task.uses)


def check_watched_paths(f, tasks, served, chip, board, manifest, seat):
    """Each path a task watches: another AMP node, a device it drives itself, whose lines raise the bit, or
    the endpoint of a server that signals its watchers."""
    rows = {}
    if board is not None:
        rows = {row.name: row.path for row in board.devices}
    for task in tasks:
        for bit, (path, node) in enumerate(task.watches):
            if not path.startswith("/"):
                continue
            if amp_node(path) is not None:
                check_watched_node(f, task, path, node, manifest)
                continue
            raw = rows.get(path)
            if path.startswith("/raw/"):
                raw = console_path(chip, path, seat.console)
            held = [grant for grant in task.grants if grant.path == raw]
            if held:
                task.watched[path] = task
                watch_device(f, task, path, node, held[0], chip, board, tasks, seat)
                continue
            # A device it holds and the tool refused is refused on its own.
            if raw is not None and task.unresolved:
                continue
            if path.startswith("/raw/"):
                if chip is not None:
                    f.refuse(node, "order.undeclared",
                             "%s watches `%s`, which its `devices` do not name: a task watches the lines of a device "
                             "it drives itself" % (task.label(), path))
                continue
            server = served.get(path)
            if server is None or amp_port(path) is not None:
                own = ""
                if raw is not None:
                    own = ", and its `devices` do not name `%s`, which that is" % raw
                f.refuse(node, "order.undeclared",
                         "%s watches `%s`, which no task of this composition serves%s" % (task.label(), path, own))
                continue
            task.watched[path] = server
            if server is task:
                f.refuse(node, "form.inapplicable",
                         "%s watches `%s`, which it serves itself: what a task of its own raises is a device's lines"
                         % (task.label(), path))
            elif not is_client(task, path):
                f.refuse(node, "form.inapplicable",
                         "%s watches `%s` and does not use it: what its server tells is a client's to know. The end "
                         "of %s is watched under its name" % (task.label(), path, server.label()))
            else:
                # A use of a server started on request is refused on its own.
                server.watchers.append((task, bit))


def watch_device(f, task, path, node, grant, chip, board, tasks, seat):
    """The lines that raise the bit of watched device `grant`: those of it the task's `lines` name, else every
    line the chip file states for it, which the watch gives the task."""
    stem = "/raw/%s" % grant.device.name
    if grant.device.count is not None:
        stem = grant.path
    lines = [line for line in task.lines if line.path.startswith(stem + "/")]
    task.watched_lines[path] = lines
    given = not lines
    if given:
        lines = every_line(f, task, path, node, grant, stem, chip, board, tasks, seat)
        task.watched_lines[path] = lines
    for other, held in task.watched_lines.items():
        if other != path and any(line.line == mine.line for line in held for mine in lines):
            f.refuse(node, "form.inapplicable",
                     "%s watches `%s` and `%s`, whose lines are the same ones, and a line raises one bit: "
                     "watch one of them" % (task.label(), other, path))
            return
    if given:
        task.lines.extend(lines)


def every_line(f, task, path, node, grant, stem, chip, board, tasks, seat):
    """Every line of the device `grant` holds, given by the watch of `path`, or [] once refused."""
    what = "%s watches `%s`" % (task.label(), path)
    names = grant.device.sources_on(seat.cluster)
    if not names:
        f.refuse(node, "form.inapplicable",
                 "%s, which it drives itself, and chip `%s` states no line for `%s`%s, so nothing would raise the bit"
                 % (what, chip.name, grant.path, from_cluster(seat.cluster)))
        return []
    kernel = kernel_console_channel(chip, board, tasks)
    if kernel is not None and kernel[0] == grant.device.name:
        f.refuse(node, "ownership.kernel",
                 "%s, which gives it every line of `%s`, and the kernel holds `%s/%s` for its console `%s`: name the "
                 "others it takes in its `lines`" % (what, stem, stem, next(iter(grant.device.sources)), kernel[1]))
        return []
    lines = []
    for name in names:
        line = device_line(f, chip, task, node, "a line %s takes by its watch of `%s`" % (task.label(), path),
                           "%s/%s" % (stem, name), seat)
        if line is not None:
            line.name = line.path
            line.watch = path
            lines.append(line)
    return lines


def serve_endpoints(f, tasks):
    """Each endpoint and crossing a task serves, mapped to that task."""
    served = {}
    for task in tasks:
        if task.serves is None:
            continue
        path, node = task.serves
        if path in served and amp_port(path) is not None:
            first = served[path]
            f.refuse(node, "partition.port",
                     "crossing `%s` is served by %s and by %s on line %d, and the init hands its one port "
                     "to one server" % (path, task.label(), first.label(), line_of(first.serves[1])))
        elif path in served:
            first = served[path]
            f.refuse(node, "name.duplicate",
                     "`%s` is served by %s and by %s on line %d"
                     % (path, task.label(), first.label(), line_of(first.serves[1])))
        else:
            served[path] = task
    return served


def check_order(f, top, tasks, named, served, shared, manifest):
    """Each name a task writes stands for something, wherever it is declared. Returns `stdout`: "kernel", its server, a
    FarStdout, or None when unknown."""
    for task in tasks:
        needed = [(path, node, "uses `%s`" % path) for path, node in task.uses]
        if task.stdout is not None:
            needed.append(task.stdout + ("has `%s` as its standard output" % task.stdout[0],))
        for path, node, need in needed:
            if amp_port(path) is not None:
                continue
            server = served.get(path)
            if server is None:
                f.refuse(node, "order.undeclared", "%s %s, which no task serves" % (task.label(), need))
            elif server.on_request:
                f.refuse(node, "form.inapplicable",
                         "%s %s, and %s, which serves it, starts on request: its creator makes that endpoint, so the "
                         "init has none to give %s" % (task.label(), need, server.label(), task.label()))
        for name, node in task.watches:
            if name.startswith("/"):
                continue
            watched = named.get(name)
            if watched is not None:
                task.watched[name] = watched
            if watched is None:
                f.refuse(node, "order.undeclared", "%s watches `%s`, which no task is named" % (task.label(), name))
            elif watched is task:
                f.refuse(node, "form.inapplicable",
                         "%s watches itself: once it has ended nothing of it is left to be told" % task.label())
            elif watched.on_request:
                f.refuse(node, "form.inapplicable",
                         "%s watches %s, which starts on request: the init never starts it, so it would never "
                         "report its end" % (task.label(), watched.label()))
        for path, node in task.maps:
            if path not in shared:
                f.refuse(node, "order.undeclared", "%s maps `%s`, which `shared` does not declare" % (task.label(), path))

    if "ends" in top and f.string(top["ends"], "`ends`") not in (None, "never"):
        name = f.name(top["ends"], "`ends`", IDENTIFIER)
        if name is not None and name not in named:
            f.refuse(top["ends"], "order.undeclared", "`ends: %s` names no task" % name)

    if "stdout" not in top:
        return None
    text = f.string(top["stdout"], "`stdout`")
    if text is None or text == "kernel":
        return text
    path = endpoint_path(f, top["stdout"], "`stdout`")
    if path is None:
        return None
    port = amp_port(path)
    if port is not None:
        return far_stdout(f, top["stdout"], path, port, manifest)
    if path not in served:
        f.refuse(top["stdout"], "order.undeclared", "`stdout: %s` names an endpoint no task serves" % path)
        return None
    return served[path]


def far_stdout(f, node, path, port, manifest):
    """The FarStdout of `stdout: /amp/<port>`, or None once refused: a port another node serves."""
    if manifest is None:
        return FarStdout(path, port, node)
    nodes = [n for n, p in manifest.amp_list if p == port]
    reason = None
    if not manifest.amp_list:
        reason = "and this composition is no node of an AMP partition"
    elif port == AMP_PORT_REPLY:
        reason = "port %d, which the window layer keeps for replies" % AMP_PORT_REPLY
    elif not nodes:
        reason = "a port the kernel build's partition list does not name; it names %s" % port_ranges(
            dict.fromkeys(p for n, p in manifest.amp_list))
    elif len(nodes) > 1:
        reason = "a port the partition list names for nodes %s, so no one node serves it" % (
            ", ".join(str(n) for n in nodes))
    elif nodes[0] == manifest.amp_node:
        reason = "which this composition's own node %s serves, and a node's stdout is a port another node serves" % (
            manifest.amp_node)
    if reason is not None:
        f.refuse(node, "partition.port", "`stdout: %s` is %s" % (path, reason))
        return None
    return FarStdout(path, port, node)


def check_ports(f, tasks, manifest):
    """Each crossing a task serves or uses, against the partition's port list and this node's index."""
    servers = {}
    for node, port in manifest.amp_list:
        servers.setdefault(port, []).append(node)
    for task in tasks:
        crossings = [(path, node, "uses") for path, node in task.uses]
        if task.serves is not None:
            crossings.insert(0, (task.serves[0], task.serves[1], "serves"))
            if amp_port(task.serves[0]) is not None:
                for path, node in task.uses:
                    if path == task.serves[0]:
                        f.refuse(node, "partition.port",
                                 "%s uses `%s`, which it serves, so its calls would wait on its own receive"
                                 % (task.label(), path))
        for path, node, verb in crossings:
            port = amp_port(path)
            if port is None:
                continue
            nodes = servers.get(port, [])
            reason = None
            if port == AMP_PORT_REPLY:
                reason = "port %d, which the window layer keeps for replies" % AMP_PORT_REPLY
            elif not nodes:
                reason = "a port the kernel build's partition list does not name; it names %s" % port_ranges(servers)
            elif len(nodes) > 1:
                reason = "a port the partition list names for nodes %s, so no one node serves it" % (
                    ", ".join(str(n) for n in nodes))
            elif verb == "serves" and nodes[0] != manifest.amp_node:
                reason = "which the partition list names for node %d, and this composition is node %s's" % (
                    nodes[0], manifest.amp_node)
            if reason is not None:
                f.refuse(node, "partition.port", "%s %s `%s`, %s" % (task.label(), verb, path, reason))


def port_ranges(servers):
    """The ports of `servers` as `a..b` runs, or `no port`."""
    ports = sorted(servers)
    if not ports:
        return "no port"
    runs = []
    first = ports[0]
    last = ports[0]
    for port in ports[1:] + [None]:
        if port is not None and port == last + 1:
            last = port
            continue
        if first == last:
            runs.append("%d" % first)
        else:
            runs.append("%d..%d" % (first, last))
        if port is not None:
            first = port
            last = port
    return "port " + ", ".join(runs)


def check_partitioned(f, tasks, shared, manifest, partition):
    """A partition region where the kernel build states no shared window, and on an AMP build a
    crossing or a partition region in a composition admitted apart from its partition, which gets a
    note of what only the partition build checks."""
    for region in shared.values():
        if region.partition and manifest.amp_window is None:
            f.refuse(region.node, "partition.region",
                     "partition region `%s` lives in the partition's user share, and the kernel build states no "
                     "AMP shared window to carve one from" % region.path)
        elif region.partition and manifest.amp_nodes is not None and not partition:
            f.refuse(region.node, "partition.lone",
                     "partition region `%s` is placed by the partition build, and this composition is admitted "
                     "apart from its partition: admit every node's with `kickos_compose partition`, or "
                     "kickos_compose(... PARTITION ...) in CMake" % region.path)
    if manifest.amp_nodes is None or partition or manifest.amp_image == "shared":
        return
    for task in tasks:
        crossings = list(task.uses)
        if task.serves is not None:
            crossings.insert(0, task.serves)
        for path, node in crossings:
            if amp_port(path) is not None:
                f.refuse(node, "partition.lone",
                         "%s names crossing `%s`, which the partition build delegates, and this composition is "
                         "admitted apart from its partition: admit every node's with `kickos_compose partition`, or "
                         "kickos_compose(... PARTITION ...) in CMake" % (task.label(), path))
    f.note("node %s of %d is admitted apart from its partition: its devices, interrupt lines, pins, `bootloader` "
           "authority, bus masters, `boot` and far `stdout` were not checked against the other nodes"
           % (manifest.amp_node, manifest.amp_nodes))


def check_psci_el1(f, top, root, chip, cluster, board):
    """(the conduit PSCI answers on for this image's kernel entered at EL1, the node stating it, where
    it comes from): the composition's `boot` over the board's, and `smc` where neither states one.
    The conduit is None for an image of another architecture."""
    arch = None
    if chip is not None:
        arch = chip.cluster_arch.get(cluster, chip.arch)
    armv8a = arch == "armv8a"
    stated = None
    if "boot" in top:
        if arch is not None and not armv8a:
            f.refuse(top["boot"], "form.inapplicable",
                     "`boot` states the firmware under an armv8a kernel, and this image runs on %s" % arch)
        else:
            stated = check_boot(f, top["boot"])
    if not armv8a:
        return None, root, None
    if stated is not None:
        return stated, top["boot"], "the composition"
    if board is not None and board.boot is not None:
        return board.boot, top.get("board", root), "the board file"
    return "smc", top.get("board", root), "the default"


def psci_released(chip, cluster):
    """Whether PSCI alone starts the cores of this image's cluster other than the first."""
    return chip.release.get(cluster or PART) == "psci"


def check_psci(f, admitted):
    """A kernel driving several cores PSCI alone starts has firmware answering PSCI."""
    cores = admitted.manifest.cores
    if (admitted.psci_el1 == "none" and cores is not None and cores > 1
            and psci_released(admitted.chip, admitted.cluster)):
        f.refuse(admitted.psci_node, "manifest.psci",
                 "this image's `psci_el1` is `none` (from %s), so nothing starts a second core, and the build "
                 "drives %d cores that chip `%s` starts through PSCI alone: state `boot: { psci_el1: smc }`, or `hvc`, "
                 "where the firmware answers PSCI" % (admitted.psci_from, cores, admitted.chip.name))


def check_ends(f, top, named):
    """The task that ends the system is one the init starts."""
    ending = None
    if "ends" in top and isinstance(top["ends"], ScalarNode):
        ending = named.get(top["ends"].value)
    if ending is not None and ending.on_request:
        f.refuse(top["ends"], "form.inapplicable",
                 "%s starts on request, and `ends` names a task the init starts" % ending.label())


def check_ownership(f, tasks, dynamic, chip, cluster, board, stdout, manifest):
    task_views = cluster_views(chip, cluster)
    grants = [grant for task in tasks for grant in task.grants] + dynamic.grants
    for i, later in enumerate(grants):
        for earlier in grants[:i]:
            if earlier.space != later.space:
                continue
            if earlier.task is later.task and (earlier.task is not dynamic or earlier.path == later.path):
                continue
            if earlier.base < later.end() and later.base < earlier.end():
                held = "which %s holds" % earlier.task.label()
                if earlier.path != later.path:
                    held = "which overlaps `%s`, held by %s" % (earlier.path, earlier.task.label())
                f.refuse(later.node, "ownership.device",
                         "%s holds `%s`, %s on line %d" % (later.task.label(), later.path, held, line_of(earlier.node)))
            elif later.space == "mem" and earlier.task is not later.task:
                unit = gate_unit(chip, task_views, (earlier.base, earlier.end()), (later.base, later.end()))
                if unit is not None:
                    f.refuse(later.node, "ownership.gate",
                             "%s holds `%s`, in the 0x%X-byte %s at 0x%X that %s opens for `%s` on line %d"
                             % (later.task.label(), later.path, unit[1], unit[0], unit[2], earlier.task.label(),
                                earlier.path, line_of(earlier.node)))

    kernel = kernel_windows(chip, cluster)
    for grant in grants:
        if grant.space != "mem":
            continue
        for device, base, size in kernel:
            unit = gate_unit(chip, task_views, (base, base + size), (grant.base, grant.end()))
            if unit is not None:
                f.refuse(grant.node, "ownership.gate",
                         "%s holds `%s`, in the 0x%X-byte %s at 0x%X that also opens kernel-owned device `%s`"
                         % (grant.task.label(), grant.path, unit[1], unit[0], unit[2], device.name))
                break

    lines = [line for task in tasks for line in task.lines]
    told = set()
    for i, later in enumerate(lines):
        for earlier in lines[:i]:
            if earlier.line == later.line:
                # A watch gives every line of its device, and one of them says it for all.
                told_as = (id(later.node), id(earlier.task))
                if told_as not in told:
                    f.refuse(later.node, "ownership.line",
                             "`%s` of %s is interrupt line %d, which %s takes as `%s` on line %d%s"
                             % (later.path, later.task.label(), later.line, earlier.task.label(), earlier.path,
                                line_of(earlier.node), choose_lines(earlier, later)))
                if later.watch is not None:
                    told.add(told_as)
                break

    console = None
    whose = "the board's"
    if board is not None:
        console = board.console
    consoles = []
    own = None
    if manifest is not None:
        consoles = manifest.amp_consoles
        own = manifest.amp_node
    for grant in grants:
        for node, device in enumerate(consoles):
            if grant.path == device and node != own:
                f.refuse(grant.node, "ownership.console",
                         "%s holds `%s`, which the partition gives node %d's kernel as its console"
                         % (grant.task.label(), grant.path, node))
    if consoles:
        console = None
        whose = "this node's"
        if own is not None and own < len(consoles) and consoles[own] != "none":
            console = consoles[own]
    if console is None or stdout is None:
        return
    for grant in grants:
        if grant.path != console or grant.task is stdout:
            continue
        holder = "`stdout: kernel` leaves it to the kernel"
        if isinstance(stdout, FarStdout):
            holder = "`stdout: %s` leaves it to no local task" % stdout.path
        elif stdout != "kernel":
            holder = "it belongs to %s, which serves `stdout`" % stdout.label()
        f.refuse(grant.node, "ownership.console",
                 "%s holds `%s`, %s console device, and %s" % (grant.task.label(), grant.path, whose, holder))


def choose_lines(*lines):
    """What a refusal adds where a watch gave one of `lines` with the rest of its device's."""
    for line in lines:
        if line.watch is not None and len(line.device_lines) > 1:
            return ("; %s watches `%s`, which gives it every line of that device: name the ones it takes in its `lines`"
                    % (line.task.label(), line.watch))
    return ""


def check_pins(f, tasks, board, console):
    """Gives each task its pins: those of every board device over a raw device it holds, and those it names. A pin has one holder, the kernel being one: `console` is the
    device it drives here. Returns the pins the kernel holds, each with why."""
    kernel = {}
    if console == board.console and not any(grant.path == console for task in tasks for grant in task.grants):
        for role, pin, selector in board.console_pins:
            kernel[pin] = "the kernel's console drives"
    for pin, reason in board.system.items():
        kernel[pin] = "the board keeps for the system (%s)" % reason
    held = {}
    for task in tasks:
        found = [(pin, node, "") for pin, node in task.named_pins]
        for grant in task.grants:
            for row in board.devices:
                if row.path == grant.path:
                    found.extend((pin, grant.node, " of board device `%s`" % row.name)
                                 for pin in row.pins + row.select_pins())
        for pin, node, row in found:
            if pin in kernel:
                f.refuse(node, "ownership.pin",
                         "%s holds pin `%s`%s, which %s" % (task.label(), pin, row, kernel[pin]))
            elif held.setdefault(pin, (task, node))[0] is not task:
                f.refuse(node, "ownership.pin", "%s holds pin `%s`%s, which %s holds on line %d"
                         % (task.label(), pin, row, held[pin][0].label(), line_of(held[pin][1])))
            else:
                task.pins.setdefault(pin, node)
    return kernel


def check_pads(f, chip, tasks, seat):
    """Refuses the pins of a task on a node whose kernel cannot reach the registers that set a pad."""
    if chip.pinmux is None:
        return
    closed = out_of_reach(chip, chip.pinmux.devices, seat)
    if not closed:
        return
    for task in tasks:
        named = {}
        for pin, node in task.pins.items():
            named.setdefault(id(node), (node, []))[1].append("`%s`" % pin)
        for node, pins in named.values():
            f.refuse(node, "ownership.pin",
                     "%s holds pin %s, and this node's kernel cannot set a pad: %s"
                     % (task.label(), ", ".join(pins), closing(closed)))


def console_device(board, manifest):
    """The device the kernel drives as the console here: the board's, or this AMP node's, or None."""
    console = None
    if board is not None:
        console = board.console
    if manifest is not None and manifest.amp_consoles:
        console = None
        own = manifest.amp_node
        if own is not None and own < len(manifest.amp_consoles) and manifest.amp_consoles[own] != "none":
            console = manifest.amp_consoles[own]
    return console


def gate_unit(chip, task_views, a, b):
    """The `device_gate` unit opening both (base, end) spans, as (kind, size, base), or None."""
    for view in task_views:
        if view in chip.gates:
            kind, size, ranges = chip.gates[view]
        elif view in chip.protection and chip.protection[view].page is not None:
            kind, size, ranges = ("page", chip.protection[view].page, None)
        else:
            continue
        if ranges is not None and not (covered(ranges, a) and covered(ranges, b)):
            continue
        first = max(a[0] // size, b[0] // size)
        last = min((a[1] - 1) // size, (b[1] - 1) // size)
        if first <= last:
            return (kind, size, first * size)
    return None


def covered(ranges, span):
    for base, size in ranges:
        if base <= span[0] and span[1] <= base + size:
            return True
    return False



def view_name(chip, view):
    if view is PART:
        return "chip `%s`" % chip.name
    return "cluster `%s` of chip `%s`" % (view, chip.name)


def encodable(manifest, base, size):
    smallest = manifest.smallest_window
    if manifest.window_rule == "pow2":
        # A region of 256 bytes or more can leave out any of its eighths, so a smaller window is a run of them.
        eighth = smallest // 8
        if smallest >= 256 and size < smallest:
            return (size != 0 and size % eighth == 0 and base % eighth == 0
                    and base // smallest == (base + size - 1) // smallest)
        return size >= smallest and size & (size - 1) == 0 and base % size == 0
    if manifest.window_rule == "granule":
        return size % smallest == 0 and base % smallest == 0
    return True


def window_prose(manifest):
    if manifest.window_rule == "pow2":
        words = "a power of two of at least 0x%X, aligned to its size" % manifest.smallest_window
        if manifest.smallest_window >= 256:
            words += ", or whole eighths of one such smallest window"
        return words
    return "a multiple of 0x%X in size and base" % manifest.smallest_window


def region_size(size, chip, cluster, manifest):
    """The bytes a shared region of `size` occupies once encodable: up to the window rule's granule
    or power of two, then to the page of each translating view."""
    # A granule multiple of 0 is 0, where ram_size answers its smallest region.
    if manifest.window_rule == "pow2" or (manifest.window_rule == "granule" and size != 0):
        size = ram_size(size, manifest)
    for view, unit in unit_views(chip, cluster):
        if unit.page is not None:
            size = -(-size // unit.page) * unit.page
    return size


def whole_pages(page, grant):
    return grant.base % page == 0 and grant.size % page == 0


def check_encoding(f, tasks, dynamic, chip, cluster, manifest):
    # The create checks a window's encoding and count whether or not the build enforces.
    silent = [view for view, unit in unit_views(chip, cluster) if unit.silent_gate]
    for grant in dynamic.grants:
        check_window_encoding(f, dynamic, grant, chip, cluster, manifest, silent)
    for task in tasks:
        for grant in task.grants:
            check_window_encoding(f, task, grant, chip, cluster, manifest, silent)
        count = len(task.grants) + len(task.maps)
        if task.watches:
            count = count + 1
        if count > manifest.thread_windows:
            f.refuse(task.node, "encoding.budget",
                     "%s holds %d windows, its devices, the regions it maps and a watcher's /self/status, and "
                     "a task holds at most %d, KICKOS_MAX_THREAD_WINDOWS" % (task.label(), count,
                                                                                manifest.thread_windows))


def check_window_encoding(f, holder, grant, chip, cluster, manifest, silent):
    if grant.space != "mem":
        return
    if grant.device.bus_master and silent:
        f.refuse(grant.node, "encoding.bus-master",
                 "%s holds `%s`, a bus master, and the bus gate of %s refuses an access without a fault, "
                 "so a transfer it refused would go unseen; the kernel refuses every window over a bus master "
                 "where the bus gate is silent" % (holder.label(), grant.path, view_name(chip, silent[0])))
        return
    if not encodable(manifest, grant.base, grant.size):
        f.refuse(grant.node, "encoding.window",
                 "%s holds `%s`, the 0x%X-byte window at 0x%X, and the protection unit encodes a "
                 "window only as %s" % (holder.label(), grant.path, grant.size, grant.base, window_prose(manifest)))
    for view, unit in unit_views(chip, cluster):
        if unit.page is None or whole_pages(unit.page, grant):
            continue
        f.refuse(grant.node, "encoding.page",
                 "%s holds `%s`, the 0x%X-byte window at 0x%X, which is not whole 0x%X-byte pages of "
                 "%s; a device window is mapped as whole pages, never rounded, and a device alone in its page "
                 "is described at page size in the chip file"
                 % (holder.label(), grant.path, grant.size, grant.base, unit.page, view_name(chip, view)))
        break


def foreign_pins(chip, board, tasks, grant):
    """[what] of each pin the window of `grant` drives, its holder does not hold, and the board or another
    task uses."""
    held = {pin: task for task in tasks for pin in task.pins}
    foreign = []
    for pin in sorted(chip.pins or {}):
        if chip.gpio_window(pin) != grant.path or held.get(pin) is grant.task:
            continue
        if pin in held:
            foreign.append("`%s`, %s's" % (pin, held[pin].label()))
        elif pin in board.wired:
            foreign.append("`%s`, the board's %s" % (pin, board.wired[pin]))
    return foreign


def grant_limits(chip, cluster, board, tasks, grant, modules):
    """Each limitation that makes `grant` unenforceable, as {name: [(rule, reason)]}, every cause
    listed. `modules` maps a `module_gate` device's name to each (task, path) holding one of its
    channels, the kernel's console channel as (None, path)."""
    limits = {}
    if grant.device.bus_master:
        limits["bus_master"] = [("enforcement.bus-master",
                                 "a bus master that reaches memory by physical address past every unit")]
    if grant.space != "mem":
        return limits
    coarse = []
    foreign = foreign_pins(chip, board, tasks, grant)
    if foreign:
        coarse.append(("enforcement.port-bank",
                       "whose registers drive pins it does not hold: %s" % "; ".join(foreign)))
    for task, path in modules.get(grant.device.name, []):
        # Each entry of `dynamic_devices` may go to a different task.
        if task is not grant.task or (isinstance(task, DynamicDevices) and path != grant.path):
            holder = "the kernel's console"
            if task is not None:
                holder = task.label()
            coarse.append(("enforcement.coarse-gate",
                           "a channel of module `%s`, which is one gate, and %s holds `%s`"
                           % (grant.device.name, holder, path)))
            break
    # One view's gate cause stands for every view.
    viewed = False
    for view, unit in unit_views(chip, cluster):
        if unit.covers_devices is False and "device_not_isolated" not in limits:
            limits["device_not_isolated"] = [("enforcement.device-not-isolated",
                                              "a device window the unit of %s does not see" % view_name(chip, view))]
        if viewed:
            continue
        gate = chip.gates.get(view)
        if gate is not None and (gate[2] is None or covered(gate[2], (grant.base, grant.end()))):
            kind, size, ranges = gate
            if grant.base % size or grant.end() % size:
                coarse.append(("enforcement.coarse-gate",
                               "which the 0x%X-byte %s of %s opens with what sits beside it"
                               % (size, kind, view_name(chip, view))))
                viewed = True
    if coarse:
        limits["coarse_gate"] = coarse
    return limits


def kernel_console_channel(chip, board, tasks):
    """(module, path) of the board's console channel when it is a `module_gate` module's and no task
    holds it, the kernel then holding it, and with it the module's first line, which a channel out of
    reset raises and the kernel keeps; else None."""
    if board is None or board.console is None:
        return None
    parts = board.console.split("/")
    device = chip_device(chip, parts, (4,))
    if device is None or not device.module_gate:
        return None
    for task in tasks:
        for grant in task.grants:
            if grant.path == board.console:
                return None
    return (device.name, board.console)


def check_kernel_console_line(f, tasks, chip, board):
    """Refuses the line the kernel holds for its console to a task that names it in its `lines`."""
    kernel = kernel_console_channel(chip, board, tasks)
    if kernel is None or not chip.devices[kernel[0]].sources:
        return
    held = "/raw/%s/%s" % (kernel[0], next(iter(chip.devices[kernel[0]].sources)))
    for task in tasks:
        for line in task.lines:
            if line.path == held:
                f.refuse(line.node, "ownership.kernel",
                         "%s takes `%s`, which the kernel holds for its console `%s`"
                         % (task.label(), held, kernel[1]))


def check_enforcement(f, root, tasks, dynamic, chip, cluster, board, manifest, accepts):
    """Refuses each grant the platform cannot enforce unless its limitation is accepted at its scope,
    the top of the composition for a window of `dynamic_devices`."""
    units = unit_views(chip, cluster)
    union = ""
    if cluster is None and len(units) > 1:
        union = ", and a composition naming no cluster takes every cluster's limitations"
    needed = {}
    if not manifest.enforced:
        needed["no_protection"] = ("enforcement.no-protection", "the kernel build enforces no protection unit")
    no_build_protects = False
    for view, unit in units:
        if unit.unit == "none":
            no_build_protects = True
        if unit.unit == "none" and "no_protection" not in needed:
            needed["no_protection"] = ("enforcement.no-protection",
                                       "%s has no protection unit%s" % (view_name(chip, view), union))
        if unit.privilege is False and "no_privilege_split" not in needed:
            needed["no_privilege_split"] = ("enforcement.no-privilege-split",
                                            "%s has no privilege split%s" % (view_name(chip, view), union))
    accepted = [name for name, node in accepts]
    for name, (rule, reason) in needed.items():
        if name not in accepted:
            f.refuse(root, rule, "no task here is held as it is declared: %s, so the composition needs `%s` "
                     "in its `accepts`" % (reason, name))

    modules = {}
    for task in tasks:
        if task.unresolved:
            continue
        for grant in task.grants:
            if grant.device.module_gate:
                modules.setdefault(grant.device.name, []).append((grant.task, grant.path))
    for grant in dynamic.grants:
        if grant.device.module_gate:
            modules.setdefault(grant.device.name, []).append((grant.task, grant.path))
    console = kernel_console_channel(chip, board, tasks)
    if console is not None:
        modules.setdefault(console[0], []).append((None, console[1]))
    for task in tasks:
        accepted = [name for name, node in task.accepts]
        for grant in task.grants:
            if no_build_protects:
                break
            for name, causes in grant_limits(chip, cluster, board, tasks, grant, modules).items():
                if name in accepted or "no_protection" in needed:
                    continue
                for rule, reason in causes:
                    f.refuse(grant.node, rule, "%s holds `%s`, %s, so it needs `%s` in its `accepts`"
                             % (task.label(), grant.path, reason, name))

    accepted = [name for name, node in accepts]
    for grant in dynamic.grants:
        if no_build_protects:
            break
        for name, causes in grant_limits(chip, cluster, board, tasks, grant, modules).items():
            if name in accepted or "no_protection" in needed:
                continue
            for rule, reason in causes:
                f.refuse(grant.node, rule, "%s holds `%s`, %s, so the composition needs `%s` in its `accepts`"
                         % (dynamic.label(), grant.path, reason, name))


def nocache_support(chip, unit, manifest):
    """What a mapping of RAM asked uncached gets, as the chip file and the kernel build state it:
    arch_mpu_nocache_support(), and grant_memtype_at() where the unit translates, which refuses the type
    where a page entry carries none, data cache or not."""
    if not manifest.enforced or unit.unit == "none":
        return NOCACHE_ALREADY
    if unit.memory_type:
        return NOCACHE_PROGRAMMED
    if unit.page is not None:
        return NOCACHE_REFUSED
    if not chip.data_cache:
        return NOCACHE_ALREADY
    return NOCACHE_REFUSED


def check_memory_type(f, tasks, dynamic, shared, chip, cluster, manifest, accepts):
    master = None
    for grant in [grant for task in tasks for grant in task.grants] + dynamic.grants:
        if grant.device.bus_master and master is None:
            master = grant
    accepted = [name for name, node in accepts]
    for region in shared.values():
        if region.cache == "uncached":
            for view, unit in unit_views(chip, cluster):
                if nocache_support(chip, unit, manifest) == NOCACHE_REFUSED:
                    f.refuse(region.cache_node, "memory.uncached",
                             "shared region `%s` is `uncached`, which the unit of %s cannot program over the "
                             "part's data cache, its descriptor carrying no memory type"
                             % (region.path, view_name(chip, view)))
                    break
        if region.cache != "cached" or not chip.data_cache or master is None:
            continue
        if "cached_incoherent" not in accepted:
            f.refuse(region.cache_node, "memory.cached-incoherent",
                     "shared region `%s` is `cached` over the part's data cache, and %s holds `%s`, a bus master "
                     "that reaches memory past it, so the composition needs `cached_incoherent` in its `accepts` "
                     "and the region's users do their own cache maintenance"
                     % (region.path, master.task.label(), master.path))
