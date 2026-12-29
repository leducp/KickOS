# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The table an admitted composition is emitted as: one C source of designated initializers over
# <kickos/sys/table.h> (docs/design-m10-composition.md, "The emitted table"), and the canonical
# dump of the same model that tools/compose/tests/round_trip.py compares a compiled table with.

import os

from .chip import pin_id
from .composition import Cache, admit_composition, amp_port, read_composition, region_size
from .descriptions import host_runs
from .manifest import AUTHORITIES, read_manifest
from .partition import admit_partition, derive_gate, place_regions
from .subset import File, Report, line_of
from .region import ram_align, ram_size
from .supply import (
    FarStdout, arena_blocks, argv_block, argv_bytes, argv_of, carves, pool_blocks, ring_block, status_block, takes_console,
)

# The most entries of one kind, whose last index is then 0xFFFE.
COUNT_LIMIT = 0xFFFF
# The largest value a 16-bit field that can hold KOS_TABLE_NONE (0xFFFF) carries.
FIELD_LIMIT = 0xFFFE
STRINGS_LIMIT = 0xFFFFFFFF
# The most pins one kos_task_create gives.
PIN_LIMIT = 0xFF
EVENTS = "/init/events"
STATUS = "/init/status"
CAPABILITY_KINDS = ("endpoint_serve", "endpoint_use", "notification", "line", "port", "endpoint_hosted", "watcher",
                    "hold_serve", "hold_use", "hold_hosted")
WINDOW_KINDS = ("window", "ports", "region", "status")
# The window kinds a task's declaration carries, which the kernel seats for a packaged driver.
DECL_WINDOW_KINDS = ("window", "ports")
GRANT_FLAGS = {"ro": "KOS_WINDOW_RO", "uncached": "KOS_WINDOW_UNCACHED", "wait": "KOS_CAP_WAIT",
               "signal": "KOS_CAP_SIGNAL", "level": "KOS_IRQ_LEVEL"}
REGION_FLAGS = {"uncached": "KOS_MEM_NOCACHE", "partition": "KOS_TABLE_REGION_PARTITION"}
AUTHORITY_BITS = {name: "KOS_AUTH_%s" % name.upper() for name in AUTHORITIES}
ACCESS_SPELLED = {"r": "KICKOS_GATE_R", "w": "KICKOS_GATE_W", "x": "KICKOS_GATE_X"}


class Pool:
    """The deduplicated strings, at the offset of their first use."""

    def __init__(self):
        self.offsets = {}
        self.texts = []
        self.size = 0

    def add(self, text):
        # Admission matched every name against an ASCII pattern, which encode() relies on.
        if text not in self.offsets:
            self.offsets[text] = self.size
            self.texts.append(text)
            self.size = self.size + len(text.encode("ascii")) + 1
        return text


class TaskEntry:
    def __init__(self):
        self.name = None
        self.entry = None
        # The CMake target a program task runs, whose `main` is its entry.
        self.program = None
        # The name a creator starts it by: that target, or the packaged driver it runs.
        self.runs = None
        # Its whole argv where its composition states `args`, else none.
        self.argv = []
        self.driver = None
        self.stack = 0
        self.block = 0
        self.priority = 0
        self.ceiling = 0
        self.restart_max = 0
        self.console = False
        # How many tasks watch the endpoint it serves, and which of them, by place, are told of bytes
        # received and of room: those that hold `read` and `write`.
        self.watchers = 0
        self.readers = 0
        self.writers = 0
        self.block_uncached = False
        # A driver's threads past its barrier, each of which takes a launch slot.
        self.launch = 0
        self.on_request = False
        # The table index of the task a driver listed under its `drivers` runs in, or None.
        self.host = None
        self.core_mask = 0
        self.authority = []
        self.first_grant = 0
        self.grant_count = 0
        self.cap_grant_count = 0
        self.first_use = 0
        self.use_count = 0
        self.first_watch = 0
        self.watch_count = 0
        self.first_pin = 0
        self.pin_count = 0
        # Each charged kind's budget, by kind, in the kernel build's kind order.
        self.budgets = {}
        # The capability-table width its threads take where their spawn asks none.
        self.cap_width = None


class GrantEntry:
    def __init__(self, kind, name, path):
        self.kind = kind
        self.flags = []
        self.cap_slot = None
        self.name = name
        self.path = path
        self.target = None
        self.window = None
        self.base = 0
        self.size = 0
        self.line_index = None
        self.line = None
        # The badge of an endpoint use or a hold use, or, plus one, the bit a driver's doorbell, a
        # watcher's signal or a line its holder watches raises; 0 for none.
        self.badge = 0


class RegionEntry:
    def __init__(self, name, size, uncached, offset=None):
        self.name = name
        self.size = size
        self.uncached = uncached
        # A partition region's offset in the partition's user share, or None.
        self.offset = offset


class Table:
    def __init__(self, version):
        self.version = version
        self.ends_task = None
        self.init_priority = 0
        self.tasks = []
        self.grants = []
        self.refs = []
        self.regions = []
        self.pins = []
        self.strings = Pool()
        # Each entry symbol once, as (symbol, "program" or "driver"), in first-use order.
        self.externs = []
        # Each entry symbol's line in the composition, where the task first naming it names it.
        self.extern_lines = {}
        self.usb_device_console = False


def emit_system(path, manifest_path, output="table.c", partition=None, name=None):
    """(the Report, None once refused, or the (C source, asserts script, CMake fragment, gate C source
    or None) a system target is built from); `output` is the name the C source is compiled under,
    and `name`, where given, the name the emitted files cite the composition by. With `partition`,
    the node compositions in node order, the composition is the one at this build's node index,
    admitted with every other."""
    if partition is not None:
        report, found = admit_partition(partition, manifest_path)
        if found is None:
            return report, None
        path = partition[found.manifest.amp_node]
        admitted = found.admitted[found.manifest.amp_node]
        rows = found.rows
    else:
        report, admitted = admitted_of(path, manifest_path)
        if admitted is None:
            return report, None
        rows = single_gate(File(path, report), admitted)
        if report.refusals:
            return report, None
    table = build(admitted)
    if not check_table(File(path, report), admitted.root, table):
        return report, None
    source = os.path.basename(path)
    gate = None
    if emits_gate(admitted.manifest, admitted.chip):
        gate = render_gate(rows, source)
    if name is None:
        name = path
    return report, (render(table, source, name, output), render_asserts(admitted, name),
                    render_fragment(admitted, table, source, gate is not None), gate)


def emits_gate(manifest, chip):
    """Whether this build's system target carries the gate assignment: node 0 of a partition, or
    any build of a chip stating a partition gate, every node of a partition linking the partition's
    rows."""
    return manifest.amp_node == 0 or chip.partition_gate is not None


def single_gate(f, admitted):
    """The gate rows of one composition, the node its manifest states holding its grants."""
    manifest = admitted.manifest
    gate = admitted.chip.partition_gate
    # The ESP32-C6's `apm` stands between user mode and every device, so its kernel programs it on a
    # build of one node too. Another gate only keeps a node from another's devices.
    if manifest.amp_nodes is None and gate is not None and gate.kind != "apm":
        return []
    own = manifest.amp_node or 0
    grants = [(own, grant) for task in admitted.tasks for grant in task.grants if grant.space == "mem"]
    grants = grants + [(own, grant) for grant in admitted.dynamic.grants if grant.space == "mem"]

    def refuse(k, grant, message):
        node = admitted.root
        if grant is not None:
            node = grant.node
        f.refuse(node, "partition.gate-budget", message)

    return derive_gate(admitted.chip, manifest, grants, manifest.amp_nodes or 1, refuse)


def render_gate(rows, source):
    """The gate assignment as C over <kickos/sys/partition_gate.h>, `source` naming what it came from."""
    out = [
        "// SPDX-License-Identifier: CECILL-C",
        "// Copyright (c) 2026 Philippe Leduc",
        "//",
        "// GENERATED by kickos_compose from %s; edits are overwritten by the next emit." % printable(source),
        "",
        "#include <kickos/sys/partition_gate.h>",
        "",
    ]
    if not rows:
        out.append("struct kickos_gate_row const kickos_gate_rows[1] = {{0}};")
    else:
        out.append("struct kickos_gate_row const kickos_gate_rows[%d] = {" % len(rows))
        for row in rows:
            access = [ACCESS_SPELLED[letter] for letter in row.access]
            out.append("    { .base = 0x%Xull, .size = 0x%Xull, .gate = %d, .reg = 0x%Xu, .node = %d, .access = %s },"
                       % (row.base, row.size, row.gate, row.register, row.node, " | ".join(access)))
        out.append("};")
    out.append("uint16_t const kickos_gate_row_count = %d;" % len(rows))
    return "\n".join(out) + "\n"


def admitted_of(path, manifest_path):
    """(the Report, the Admitted composition at `path` or None once refused)."""
    report = Report()
    manifest = read_manifest(manifest_path, report)
    if not manifest:
        return report, None
    text = read_composition(path, report)
    if text is None:
        return report, None
    admitted = admit_composition(path, text, None, report, Cache(), manifest)
    if admitted is None or report.refusals:
        return report, None
    place_regions([File(path, report)], [admitted], manifest)
    if report.refusals:
        return report, None
    return report, admitted


def table_of(path, manifest_path):
    """(the Report, the Table of the composition at `path` or None once refused)."""
    report, admitted = admitted_of(path, manifest_path)
    if admitted is None:
        return report, None
    table = build(admitted)
    if not check_table(File(path, report), admitted.root, table):
        return report, None
    return report, table


def build(admitted):
    manifest = admitted.manifest
    catalogue = list(manifest.drivers)
    table = Table(manifest.table)
    pool = table.strings
    served = {}
    index = {}
    for task in admitted.tasks:
        index[task.name] = task.index
        if task.serves is not None and amp_port(task.serves[0]) is None:
            served[task.serves[0]] = task.index
    regions = list(admitted.shared)
    if admitted.ends.value != "never":
        table.ends_task = index[admitted.ends.value]
    table.init_priority = admitted.init_priority
    if admitted.stdout != "kernel" and not isinstance(admitted.stdout, FarStdout):
        usb = [driver.device for driver in manifest.drivers.values() if driver.usb_device]
        table.usb_device_console = any(grant.path in usb for grant in admitted.stdout.grants)
    tasks = admitted.tasks

    for task in tasks:
        entry = TaskEntry()
        entry.name = pool.add(task.name)
        symbol = (task.entry_name, "program")
        if task.program is not None:
            entry.program = task.program
        if task.args:
            entry.argv = argv_of(task)
        entry.runs = task.program or task.driver
        entry.console = takes_console(task, admitted.stdout)
        pool.add(entry.runs)
        if task.driver is not None:
            entry.driver = catalogue.index(task.driver)
            symbol = (task.catalogue.start, "driver")
            entry.block = ring_block(task) or 0
            entry.block_uncached = task.catalogue.block_cache == "uncached"
            if task.catalogue.barrier is not None:
                entry.launch = len(task.catalogue.threads) - task.catalogue.barrier
        entry.entry = symbol[0]
        if symbol not in table.externs:
            table.externs.append(symbol)
            table.extern_lines[symbol[0]] = line_of(task.nodes.get("program", task.nodes.get("driver")))
        if task.driver is None:
            entry.stack = task.stack
            held = set(task.authority)
            for other in task.hosts:
                held.update(hosted_authority(other))
            entry.authority = [name for name in AUTHORITIES if name in held]
        else:
            entry.authority = [name for name in AUTHORITIES if name in task.catalogue.authority]
        entry.priority = task.priority
        entry.ceiling = task.priority
        if task.ceiling is not None:
            entry.ceiling = task.ceiling
        if task.driver is not None and task.catalogue is not None and task.catalogue.threads:
            entry.ceiling = task.priority + max(offset for _, offset, _ in task.catalogue.threads)
        entry.restart_max = task.restart_max
        entry.on_request = task.on_request
        entry.watchers = len(task.watchers)
        for k, (watcher, bit) in enumerate(task.watchers):
            entry.readers = entry.readers | int(holds_right(watcher, task, "read")) << k
            entry.writers = entry.writers | int(holds_right(watcher, task, "write")) << k
        entry.budgets = dict(task.budgets)
        entry.cap_width = task.cap_width
        if task.hosted is not None:
            entry.host = task.hosted.index
        if task.core is not None:
            entry.core_mask = 1 << task.core
        entry.first_pin = len(table.pins)
        entry.pin_count = len(task.pins)
        table.pins.extend(pin_id(admitted.chip, pin) for pin in task.pins)
        entry.first_grant = len(table.grants)
        windows = []
        bits_of = {id(line): bit + 1 for bit, (watched, node) in enumerate(task.watches)
                   for line in task.watched_lines.get(watched, ())}

        # A packaged driver's descriptor places the capabilities its entry thread receives
        # (driver_caps, and its lines). Its windows are listed in table order.
        def grant(kind, name, path):
            made = GrantEntry(kind, pool.add(name), pool.add(path))
            if kind in CAPABILITY_KINDS and task.driver is None:
                made.cap_slot = entry.cap_grant_count
                entry.cap_grant_count = entry.cap_grant_count + 1
            if kind in WINDOW_KINDS and (task.driver is None or kind in DECL_WINDOW_KINDS):
                made.window = len(windows)
                windows.append(made)
            table.grants.append(made)
            return made

        for field in task.nodes:
            if field == "serves" and amp_port(task.serves[0]) is not None:
                crossing(grant, task.serves[0], "wait", manifest)
            elif field == "serves":
                made = grant("endpoint_serve", task.serves[0], task.serves[0])
                made.target = task.index
                if task.driver is not None:
                    driver_caps(task, entry, grant, made)
            elif field == "uses":
                for used, node in task.uses:
                    if amp_port(used) is not None:
                        crossing(grant, used, "signal", manifest)
                    else:
                        made = grant("endpoint_use", used, used)
                        made.target = served[used]
                        made.badge = task.use_badges.get(used, 0)
                        if used in task.bus_uses:
                            made = grant("hold_use", used, used)
                            made.target = served[used]
                            made.badge = task.use_badges[used]
            elif field == "watches" and task.watches:
                grant("notification", EVENTS, EVENTS)
                made = grant("status", STATUS, STATUS)
                made.flags.append("ro")
                made.size = region_size(status_block(task, manifest), admitted.chip, admitted.cluster, manifest)
                for line in task.lines:
                    if line.watch is not None:
                        line_grant(grant, line, bits_of)
            elif field == "devices":
                for k, held in enumerate(task.grants):
                    name = held.path
                    if task.driver is not None and k < len(task.catalogue.windows):
                        name = task.catalogue.windows[k]
                    kind = "window"
                    if held.space == "port":
                        kind = "ports"
                    made = grant(kind, name, held.path)
                    made.base = held.base
                    made.size = held.size
            elif field == "maps":
                for mapped, node in task.maps:
                    made = grant("region", mapped, mapped)
                    made.target = regions.index(mapped)
                    if task.modes[mapped] == "ro":
                        made.flags.append("ro")
                    if admitted.shared[mapped].cache == "uncached":
                        made.flags.append("uncached")
            elif field == "lines":
                # A packaged driver's lines in the order of its line roles, which its descriptor
                # numbers its lines in.
                lines = [line for line in task.lines if line.watch is None]
                if task.driver is not None:
                    lines = sorted(task.lines, key=lambda held: task.catalogue.lines.index(held.name))
                for line in lines:
                    made = line_grant(grant, line, bits_of)
                    if task.driver is not None:
                        k = task.catalogue.lines.index(line.name)
                        made.cap_slot = entry_place(task, "line:%d" % k)
                        entry.cap_grant_count = entry.cap_grant_count + 1

        # The endpoint each driver listed under `drivers` serves, which its threads take from this
        # task's entry thread.
        for other in task.hosts:
            if other.serves is not None:
                made = grant("endpoint_hosted", other.serves[0], other.serves[0])
                made.target = other.index
                if other.catalogue is not None and other.catalogue.bus:
                    made = grant("hold_hosted", other.serves[0], other.serves[0])
                    made.target = other.index

        # The signal of each task that watches what this one serves. A driver's thread 0 finds them past
        # its own capabilities.
        for k, (watcher, bit) in enumerate(task.watchers):
            made = grant("watcher", task.serves[0], task.serves[0])
            made.target = watcher.index
            made.badge = bit + 1
            if task.driver is not None:
                made.cap_slot = task.catalogue.caps[0] + k
                entry.cap_grant_count = entry.cap_grant_count + 1

        entry.grant_count = len(table.grants) - entry.first_grant
        entry.first_use = len(table.refs)
        # A use of a driver this task runs needs no server started before it.
        local = [used for used, node in task.uses
                 if amp_port(used) is None and tasks[served[used]].hosted is not task]
        table.refs.extend(served[used] for used in local)
        entry.use_count = len(local)
        entry.first_watch = len(table.refs)
        table.refs.extend(task.watched[name].index for name, node in task.watches)
        entry.watch_count = len(task.watches)
        table.tasks.append(entry)

    for path, region in admitted.shared.items():
        size = region_size(region.size, admitted.chip, admitted.cluster, manifest)
        offset = None
        if region.partition:
            if path not in admitted.offsets:
                raise ValueError("partition region `%s` was never placed in the user share" % path)
            offset = admitted.offsets[path]
        table.regions.append(RegionEntry(pool.add(path), size, region.cache == "uncached", offset))
    return table


def line_grant(grant, line, bits_of):
    """The grant of `line`, its badge the bit it raises, plus one, where its holder watches its device."""
    made = grant("line", line.name, line.path)
    made.badge = bits_of.get(id(line), 0)
    made.line_index = line.index
    made.line = line.line
    if line.trigger == "level":
        made.flags.append("level")
    return made


def hosted_authority(task):
    """What the task driver `task` runs in holds to bring it up: memory for its windows and its ring
    block and irq for its lines, beside what its descriptor states."""
    held = set()
    if task.catalogue is None:
        return held
    held.update(task.catalogue.authority)
    if task.grants or ring_block(task) is not None:
        held.add("memory")
    if task.lines:
        held.add("irq")
    return held


def holds_right(client, server, right):
    """Whether `client`'s use of what `server` serves holds `right`."""
    return right in dict(client.use_rights.get(server.serves[0], ()))


def entry_place(task, token):
    """Where driver `task`'s entry thread holds `token`: at its place in the declared layout, the signals
    of its watchers standing between thread 0's own capabilities and the rest."""
    place = task.catalogue.entry.index(token)
    if place >= task.catalogue.caps[0]:
        place = place + len(task.watchers)
    return place


def driver_caps(task, entry, grant, served):
    """A packaged driver's delegated capabilities at the places its entry thread's layout states:
    the endpoint it serves, a bus service's hold endpoint, then the notification and its doorbell copy
    the init makes for each start, the doorbell badged with the first bit above the lines."""
    layout = task.catalogue.entry
    served.cap_slot = entry_place(task, "ep")
    made = [served]
    if "hold" in layout:
        hold = grant("hold_serve", task.serves[0], task.serves[0])
        hold.target = task.index
        hold.cap_slot = entry_place(task, "hold")
        made.append(hold)
    if "notify" in layout:
        note = grant("notification", "notify", "notify")
        note.cap_slot = entry_place(task, "notify")
        made.append(note)
    if "doorbell" in layout:
        bell = grant("notification", "doorbell", "doorbell")
        bell.cap_slot = entry_place(task, "doorbell")
        bell.badge = len(task.catalogue.lines) + 1
        made.append(bell)
    entry.cap_grant_count = entry.cap_grant_count + len(made)


def crossing(grant, path, right, manifest):
    """The port grant of crossing `path`: the port, its server's node and the right the init delegates."""
    port = amp_port(path)
    made = grant("port", path, path)
    made.flags.append(right)
    made.base = port
    made.target = [node for node, listed in manifest.amp_list if listed == port][0]


def check_table(f, root, table):
    """Whether every count and every field that can hold KOS_TABLE_NONE fits the table."""
    drivers = [task.driver for task in table.tasks if task.driver is not None]
    lines = [grant.line_index for grant in table.grants if grant.line_index is not None]
    rows = [
        ("holds %d tasks", len(table.tasks), COUNT_LIMIT),
        ("holds %d grants", len(table.grants), COUNT_LIMIT),
        ("holds %d refs", len(table.refs), COUNT_LIMIT),
        ("holds %d regions", len(table.regions), COUNT_LIMIT),
        ("holds %d pins", len(table.pins), COUNT_LIMIT),
        ("gives one task %d pins", max([task.pin_count for task in table.tasks] + [0]), PIN_LIMIT),
        ("holds %d bytes of strings", table.strings.size, STRINGS_LIMIT),
        ("names catalogue driver %d", max(drivers + [0]), FIELD_LIMIT),
        ("names line %d of a device", max(lines + [0]), FIELD_LIMIT),
    ]
    fits = True
    for what, value, limit in rows:
        if value > limit:
            f.refuse(root, "encoding.table",
                     "the composition's table %s, past the %d it carries" % (what % value, limit))
            fits = False
    return fits


def printable(text):
    """`text` as printable ASCII, every other character escaped."""
    out = []
    for character in text:
        if " " <= character <= "~" and character != "\\":
            out.append(character)
        else:
            out.append(character.encode("unicode_escape").decode("ascii"))
    return "".join(out)


def c_string(text):
    """`text` inside a C string literal."""
    return printable(text).replace("\"", "\\\"")


def c_bytes(text):
    """`text` in UTF-8 inside a C string literal, `?` escaped too, two of which begin a trigraph."""
    out = []
    for byte in text.encode("utf-8"):
        if 0x20 <= byte <= 0x7E and chr(byte) not in "\"\\?":
            out.append(chr(byte))
        else:
            out.append("\\%03o" % byte)
    return "".join(out)


def none_or(value):
    if value is None:
        return "KOS_TABLE_NONE"
    return "%d" % value


def bits(names, spelled):
    if not names:
        return "0"
    return " | ".join(spelled[name] for name in names)


def owners_of(n, task):
    """The preprocessor condition of the images that run task `n`: its own, or its host's."""
    owners = ["KOS_TABLE_ALL", "KOS_TABLE_ONE == %d" % n]
    if task.host is not None:
        owners.append("KOS_TABLE_ONE == %d" % task.host)
    return " or ".join(owners)


def instance_of(table, task):
    """(the window grant or None, the line grants) driver task `task`'s instance names: its first
    window and its lines in the order of its line roles."""
    grants = table.grants[task.first_grant:task.first_grant + task.grant_count]
    windows = [grant for grant in grants if grant.kind == "window"]
    window = None
    if windows:
        window = windows[0]
    return window, [grant for grant in grants if grant.kind == "line"]


def render_instance(table, n, task):
    """Driver task `n`'s instance and its launch slots, in the images that run it."""
    pool = table.strings
    window, lines = instance_of(table, task)
    out = ["#if %s" % owners_of(n, task)]
    if task.launch:
        out.append("static struct kos_driver_launch kickos_driver_launch_%d[%d];" % (n, task.launch))
    out.append("static struct kos_driver_instance const kickos_driver_%d = {" % n)
    out.append("    .start = %s," % task.entry)
    out.append("    .task = &kickos_table_image.task[%d]," % n)
    out.append("    .name = &kickos_table_image.strings[%d]," % pool.offsets[task.name])
    if window is not None:
        out.append("    .device = &kickos_table_image.strings[%d]," % pool.offsets[window.path])
        out.append("    .window = %d," % window.window)
    else:
        out.append("    .window = KOS_TABLE_NONE,")
    if task.launch:
        out.append("    .launch = kickos_driver_launch_%d," % n)
    if lines:
        out.append("    .lines = { %s }," % ", ".join("{ %d, %d }" % (line.line, line.line_index) for line in lines))
    out.append("    .line_count = %d," % len(lines))
    if task.console:
        out.append("    .console = 1,")
    if task.watchers:
        out.append("    .watchers = %d," % task.watchers)
        out.append("    .readers = 0x%X," % task.readers)
        out.append("    .writers = 0x%X," % task.writers)
    out.extend(["};", "#endif", ""])
    return out


def render_args(n, argv):
    """Task `n`'s argv, as KOS_SYS_TASK_CREATE takes one."""
    vector = "%d * sizeof(uintptr_t)" % (len(argv) + 1)
    out = ["    .args_%d = {" % n,
           "        .lens = ((uintptr_t)%d << KOS_TASK_ARGC_SHIFT) | (%s + %d)," % (len(argv), vector, argv_bytes(argv)),
           "        .at = {"]
    for k in range(len(argv)):
        out.append("            %s + %d," % (vector, argv_bytes(argv[:k])))
    out.extend(["        },", "        .text ="])
    for k, text in enumerate(argv):
        nul = "\\0"
        if k == len(argv) - 1:
            nul = ""
        out.append("            \"%s%s\"" % (c_bytes(text), nul))
    out[-1] = out[-1] + ","
    out.append("    },")
    return out


def render(table, source, composition=None, output="table.c"):
    """The table's C source, `source` naming the composition it came from. Given the composition's
    path, each entry's declaration is reported at its line there, and what follows at its own line
    in `output`, the name the source is compiled under."""
    pool = table.strings
    out = [
        "// SPDX-License-Identifier: CECILL-C",
        "// Copyright (c) 2026 Philippe Leduc",
        "//",
        "// GENERATED by kickos_compose emit from %s; edits are overwritten by the next emit."
        % printable(source),
        "",
        "#include <kickos/sys/abi.h>",
        "#include <kickos/sys/image.h>",
        "#include <kickos/sys/table.h>",
        "",
        "#include <iso646.h>",
        "#include <stddef.h>",
        "",
        "_Static_assert(KICKOS_TABLE_VERSION == %d, \"this table is emitted as layout %d, which "
        "<kickos/sys/table.h> is not\");" % (table.version, table.version),
        "",
        "// The init's copy (KOS_TABLE_INIT_IMAGE), in the init's own image, names no entry and",
        "// declares no task. A task image's copy (KOS_TABLE_IMAGE_TASK, its declaration's index)",
        "// names its own task's entry and those of the drivers it hosts, and declares its task alone.",
        "// The one copy of a link holding a single image names and declares every task.",
        "#if defined(KOS_TABLE_INIT_IMAGE)",
        "KOS_IMAGE_INIT_OBJECT()",
        "#define KOS_TABLE_ALL 0",
        "#define KOS_TABLE_ONE (-1)",
        "#elif defined(KOS_TABLE_IMAGE_TASK)",
        "KOS_IMAGE_TASK_OBJECT(KOS_TABLE_IMAGE_TASK)",
        "#define KOS_TABLE_ALL 0",
        "#define KOS_TABLE_ONE KOS_TABLE_IMAGE_TASK",
        "#else",
        "#define KOS_TABLE_ALL 1",
        "#define KOS_TABLE_ONE (-1)",
        "#endif",
        "",
    ]
    for symbol, kind in table.externs:
        if composition is not None:
            out.append("#line %d \"%s\"" % (table.extern_lines[symbol], c_string(composition)))
        if kind == "driver":
            out.append("extern int %s(struct kos_driver_start const* start);" % symbol)
        else:
            out.append("extern int %s(int argc, char** argv);" % symbol)
    if table.externs and composition is not None:
        out.append("#line %d \"%s\"" % (len(out) + 2, c_string(output)))
    if table.externs:
        out.append("")

    for n, task in enumerate(table.tasks):
        if task.driver is not None:
            out.append("#if %s" % owners_of(n, task))
            out.append("static struct kos_driver_instance const kickos_driver_%d;" % n)
            out.append("#endif")
    if any(task.driver is not None for task in table.tasks):
        out.append("")

    arrays = [
        ("task", "struct kos_table_task", len(table.tasks)),
        ("grant", "struct kos_table_grant", len(table.grants)),
        ("ref", "struct kos_table_ref", len(table.refs)),
        ("region", "struct kos_table_region", len(table.regions)),
        ("pin", "uint16_t", len(table.pins)),
        ("strings", "char", pool.size),
    ]
    present = [array for array in arrays if array[2] > 0]
    out.append("struct kickos_table_image")
    out.append("{")
    out.append("    struct kos_table_header header;")
    for member, kind, count in present:
        out.append("    %s %s[%d];" % (kind, member, count))
    for n, task in enumerate(table.tasks):
        if task.argv:
            out.extend(["    // struct kos_table_args", "    struct", "    {", "        uintptr_t lens;",
                        "        uintptr_t at[%d];" % (len(task.argv) + 1),
                        "        char text[%d];" % argv_bytes(task.argv), "    } args_%d;" % n])
    out.append("};")
    out.append("")
    end = "sizeof(struct kos_table_header)"
    for member, kind, count in present:
        out.append("_Static_assert(offsetof(struct kickos_table_image, %s) == %s," % (member, end))
        out.append("               \"the table's arrays follow one another with no gap\");")
        end = "offsetof(struct kickos_table_image, %s) + %d * sizeof(%s)" % (member, count, kind)
    if present:
        out.append("")
    slots = [grant.cap_slot for grant in table.grants if grant.cap_slot is not None]
    if slots:
        out.append("_Static_assert(KOS_SPAWN_DELEGATED_CAP0 + %d < KOS_TABLE_NONE," % max(slots))
        out.append("               \"a capability slot of this table reads as none\");")
        out.append("")

    flags = "0"
    if table.ends_task is not None:
        flags = "KOS_TABLE_ENDS_TASK"
    out.append("static struct kickos_table_image const kickos_table_image = {")
    out.append("    .header = {")
    out.append("        .magic = KOS_TABLE_MAGIC,")
    out.append("        .version = KICKOS_TABLE_VERSION,")
    out.append("        .flags = %s," % flags)
    out.append("        .ends_task = %s," % none_or(table.ends_task))
    out.append("        .task_count = %d," % len(table.tasks))
    out.append("        .grant_count = %d," % len(table.grants))
    out.append("        .ref_count = %d," % len(table.refs))
    out.append("        .region_count = %d," % len(table.regions))
    out.append("        .pin_count = %d," % len(table.pins))
    out.append("        .strings_size = %d," % pool.size)
    out.append("        .init_priority = %d," % table.init_priority)
    out.append("    },")
    if table.tasks:
        out.append("    .task = {")
        for n, task in enumerate(table.tasks):
            entry = ".program = %s" % task.entry
            if task.driver is not None:
                entry = ".driver = &kickos_driver_%d" % n
            out.append("        [%d] = {" % n)
            out.append("            .name = %d," % pool.offsets[task.name])
            out.append("            .block = %d," % task.block)
            out.append("#if %s" % owners_of(n, task))
            out.append("            .entry = { %s }," % entry)
            out.append("#endif")
            out.append("            .driver = %s," % none_or(task.driver))
            out.append("            .stack = %d," % task.stack)
            out.append("            .ceiling = %d," % task.ceiling)
            out.append("            .priority = %d," % task.priority)
            out.append("            .restart_max = %d," % task.restart_max)
            flags = []
            if task.console:
                flags.append("KOS_TABLE_TASK_CONSOLE")
            if task.block_uncached:
                flags.append("KOS_TABLE_TASK_BLOCK_UNCACHED")
            if task.on_request:
                flags.append("KOS_TABLE_TASK_ON_REQUEST")
            if task.host is not None:
                flags.append("KOS_TABLE_TASK_HOSTED")
            if task.program is not None:
                flags.append("KOS_TABLE_TASK_PROGRAM")
            if flags:
                out.append("            .flags = %s," % " | ".join(flags))
            out.append("            .program = %d," % pool.offsets[task.runs])
            out.append("            .core_mask = 0x%Xu," % task.core_mask)
            out.append("            .authority = %s," % bits(task.authority, AUTHORITY_BITS))
            out.append("            .first_grant = %d," % task.first_grant)
            out.append("            .grant_count = %d," % task.grant_count)
            out.append("            .cap_grant_count = %d," % task.cap_grant_count)
            if task.cap_width is not None:
                out.append("            .cap_width = %d," % task.cap_width)
            out.append("            .first_use = %d," % task.first_use)
            out.append("            .use_count = %d," % task.use_count)
            out.append("            .first_watch = %d," % task.first_watch)
            out.append("            .watch_count = %d," % task.watch_count)
            out.append("            .host = %s," % none_or(task.host))
            out.append("            .first_pin = %d," % task.first_pin)
            out.append("            .pin_count = %d," % task.pin_count)
            if task.argv:
                out.append("            .args = offsetof(struct kickos_table_image, args_%d)," % n)
            out.append("        },")
        out.append("    },")
    if table.grants:
        out.append("    .grant = {")
        for n, grant in enumerate(table.grants):
            slot = "KOS_TABLE_NONE"
            if grant.cap_slot is not None:
                slot = "KOS_SPAWN_DELEGATED_CAP0 + %d" % grant.cap_slot
            out.append("        [%d] = {" % n)
            out.append("            .kind = KOS_GRANT_%s," % grant.kind.upper())
            out.append("            .flags = %s," % bits(grant.flags, GRANT_FLAGS))
            out.append("            .cap_slot = %s," % slot)
            out.append("            .name = %d," % pool.offsets[grant.name])
            out.append("            .path = %d," % pool.offsets[grant.path])
            out.append("            .target = %s," % none_or(grant.target))
            out.append("            .window = %s," % none_or(grant.window))
            out.append("            .base = 0x%Xu," % grant.base)
            out.append("            .size = 0x%Xu," % grant.size)
            out.append("            .line_index = %s," % none_or(grant.line_index))
            out.append("            .line = %s," % none_or(grant.line))
            out.append("            .badge = 0x%Xu," % grant.badge)
            out.append("        },")
        out.append("    },")
    if table.refs:
        out.append("    .ref = {")
        for n, task in enumerate(table.refs):
            out.append("        [%d] = { .task = %d }," % (n, task))
        out.append("    },")
    if table.regions:
        out.append("    .region = {")
        for n, region in enumerate(table.regions):
            flags = []
            if region.uncached:
                flags.append("uncached")
            offset = 0
            if region.offset is not None:
                flags.append("partition")
                offset = region.offset
            out.append("        [%d] = { .name = %d, .size = 0x%Xu, .offset = 0x%Xu, .flags = %s },"
                       % (n, pool.offsets[region.name], region.size, offset, bits(flags, REGION_FLAGS)))
        out.append("    },")
    if table.pins:
        out.append("    .pin = { %s }," % ", ".join("%d" % pin for pin in table.pins))
    if pool.texts:
        # The literal's own terminator is the last string's, so the array holds the pool exactly.
        out.append("    .strings =")
        for n, text in enumerate(pool.texts):
            nul = "\\0"
            if n == len(pool.texts) - 1:
                nul = ""
            out.append("        \"%s%s\"" % (text.replace("\\", "\\\\").replace("\"", "\\\""), nul))
        out[-1] = out[-1] + ","
    for n, task in enumerate(table.tasks):
        if task.argv:
            out.extend(render_args(n, task.argv))
    out.append("};")
    out.append("")
    for n, task in enumerate(table.tasks):
        if task.driver is not None:
            out.extend(render_instance(table, n, task))
    out.append("struct kos_table_header const* const kickos_table = &kickos_table_image.header;")
    out.append("char const kickos_link_one_system_target = 1;")
    declared = declared_tasks(table)
    restarted = [n for n, task in enumerate(declared) if task.restart_max > 0 or task.on_request]
    if restarted:
        out.append("")
        out.append("// The task images restarted or created on request, whose .data each start copies from a template.")
        for n in restarted:
            out.append("#if KOS_TABLE_ONE == %d" % n)
            out.append("KOS_IMAGE_RESTARTS_OBJECT()")
            out.append("#endif")
    if declared:
        out.append("")
        out.append("#if KOS_TABLE_ALL")
        out.extend(render_decls(table, declared)[1:])
        for n, task in enumerate(declared):
            out.append("#elif KOS_TABLE_ONE == %d" % n)
            out.extend(render_decls(table, [task])[1:])
        out.append("#endif")
    return "\n".join(out) + "\n"


DECL_KINDS = {"window": "KOS_DECL_DEVICE", "ports": "KOS_DECL_PORTS", "line": "KOS_DECL_LINE"}


def declared_tasks(table):
    """The table's tasks the image declares, every one but the drivers listed under `drivers`."""
    return [task for task in table.tasks if task.host is None]


def decl_grants(table, task):
    """The static grants of `task`'s declaration, in its table order."""
    held = table.grants[task.first_grant:task.first_grant + task.grant_count]
    return [grant for grant in held if grant.kind in DECL_KINDS]


def render_decls(table, declared):
    """An image's declarations (<kickos/sys/image.h>) of the tasks `declared`, in table order, so
    that over the whole table declaration i is the table's task i. They, their grants and their
    names are one object, each reached by its offset from the first declaration. A driver listed
    under a task's `drivers` has none, and the table places it after every task."""
    if not declared:
        return []
    grants = [grant for task in declared for grant in decl_grants(table, task)]
    names = Pool()
    for task in declared:
        names.add(task.name)
    out = ["", "struct kickos_image_decls", "{",
           "    struct kos_task_decl decl[%d];" % len(declared)]
    if grants:
        out.append("    struct kos_decl_grant grant[%d];" % len(grants))
    out.append("    char names[%d];" % names.size)
    out.append("};")
    out.append("")
    out.append("struct kickos_image_decls const kickos_image_decls = {")
    out.append("    .decl = {")
    first = 0
    for n, task in enumerate(declared):
        held = decl_grants(table, task)
        flags = []
        if task.console:
            flags.append("KOS_DECL_CONSOLE")
        if task.on_request:
            flags.append("KOS_DECL_ON_REQUEST")
        if task.restart_max > 0:
            flags.append("KOS_DECL_RESTARTS")
        own = table.grants[task.first_grant:task.first_grant + task.grant_count]
        # A delegated capability's position in the create's list is its slot.
        served = [grant for grant in own if grant.kind == "endpoint_serve" and grant.cap_slot is not None]
        out.append("        [%d] = {" % n)
        out.append("            .name = offsetof(struct kickos_image_decls, names) + %d," % names.offsets[task.name])
        if held:
            out.append("            .grants = offsetof(struct kickos_image_decls, grant) + %d * sizeof(struct kos_decl_grant),"
                       % first)
        out.append("            .core_mask = 0x%Xu," % task.core_mask)
        out.append("            .authority = %s," % bits(task.authority, AUTHORITY_BITS))
        out.append("            .stack = %d," % task.stack)
        out.append("            .grant_count = %d," % len(held))
        out.append("            .flags = %s," % " | ".join(flags or ["0"]))
        out.append("            .priority = %d," % task.priority)
        out.append("            .ceiling = %d," % task.ceiling)
        if served:
            out.append("            .ready = %d," % (served[0].cap_slot + 1))
        if task.cap_width is not None:
            out.append("            .cap_width = %d," % task.cap_width)
        if task.budgets:
            out.append("            .budgets = {")
            for kind, figure in task.budgets.items():
                out.append("                [KOS_BUDGET_%s] = %du," % (kind.upper(), figure))
            out.append("            },")
        out.append("        },")
        first = first + len(held)
    out.append("    },")
    if grants:
        out.append("    .grant = {")
        for n, grant in enumerate(grants):
            fields = [".kind = %s" % DECL_KINDS[grant.kind]]
            if grant.kind == "line":
                fields.append(".line = %d" % grant.line)
                fields.append(".line_index = %d" % grant.line_index)
            else:
                fields.append(".size = 0x%Xu" % grant.size)
                fields.append(".base = 0x%Xu" % grant.base)
            out.append("        [%d] = { %s }," % (n, ", ".join(fields)))
        out.append("    },")
    # The literal's own terminator is the last name's, so the array holds the pool exactly.
    out.append("    .names =")
    for n, text in enumerate(names.texts):
        nul = "\\0"
        if n == len(names.texts) - 1:
            nul = ""
        out.append("        \"%s%s\"" % (text.replace("\\", "\\\\").replace("\"", "\\\""), nul))
    out.append("};")
    return out


def ld_text(text):
    """`text` inside a linker script's double-quoted string."""
    return printable(text).replace("\"", "'")


def render_asserts(admitted, composition):
    """The link-time asserts, an implicit script over the
    chip script's symbols, each spelled as the build's C ABI spells it, citing the composition by
    its path."""
    name = ld_text(composition)
    out = [
        "/* SPDX-License-Identifier: CECILL-C",
        " * Copyright (c) 2026 Philippe Leduc",
        " *",
        " * GENERATED by kickos_compose emit from %s; edits are overwritten by the next emit." % name,
        " */",
        "",
    ]
    hosted = host_runs(admitted.chip)
    if not hosted:
        out.extend(stack_asserts(admitted, name))
        out.extend(arena_asserts(admitted))
    out.extend(heap_asserts(admitted, name, hosted))
    return "\n".join(out) + "\n"


def c_symbol(manifest, symbol):
    return (manifest.symbol_prefix or "") + symbol


def stack_asserts(admitted, name):
    """Each task's stack holds its argv and its image's thread-local carve,
    __kickos_image<k + 1>_tls_carve for declaration k, above KICKOS_MIN_STACK_SIZE. A link holding one
    image defines none of those, and its tasks pay __kickos_tls_carve. Where SP is masked the stack is
    the kernel's own and the chip script checks it but for its argv, so only a task with `args` is
    checked here."""
    manifest = admitted.manifest
    out = []
    if manifest.min_stack is None:
        return out
    declared = [task for task in admitted.tasks if task.hosted is None]
    provided = set()
    for task in admitted.tasks:
        if not task.entry or task.stack is None:
            continue
        stack = task.stack
        grows = "its `stack` in %s" % name
        if manifest.stack_stride is not None:
            stack = manifest.user_stack
            grows = "KICKOS_USER_STACK_SIZE"
            if not task.args:
                continue
        # The creator of a task started on request chooses its argv.
        argv = 0
        if not task.on_request:
            argv = argv_block(task, manifest)
        owner = task
        if task.hosted is not None:
            owner = task.hosted
        carve = c_symbol(manifest, "__kickos_image%d_tls_carve" % (declared.index(owner) + 1))
        if carve not in provided:
            provided.add(carve)
            out.append("PROVIDE(%s = %s);" % (carve, c_symbol(manifest, "__kickos_tls_carve")))
        out.append("ASSERT(%d >= %d + %d + %s," % (stack, manifest.min_stack, argv, carve))
        out.append("       \"KickOS: %s's %d-byte stack cannot hold its image's thread-local block, "
                   "%s, and the %d bytes of its argv above the %d bytes of KICKOS_MIN_STACK_SIZE, so %s "
                   "would have to grow\")" % (ld_text(task.label()), stack, carve, argv, manifest.min_stack, grows))
    return out


def arena_step(tag, prev, size, align, line=None):
    """The ld statements of one allocation of `size` on `align` through the allocator's rule
    (arch/common/ram_arena.h, region.py ArenaModel), the state after tag `tag` from the state
    after `prev`: the bump cursor and the kept free range [gs, ge), a bumped block that would run
    across the bank `line` starting at it. A comparison is ld's 0 or 1, so a choice is a
    product."""
    def sym(kind, name):
        return "__kickos_system_arena_%s_%s" % (kind, name)

    def state(name):
        if name == "start":
            return sym("c", name), sym("gs", name), sym("ge", name)
        return "__kickos_system_arena_%s" % name, sym("gs", name), sym("ge", name)

    c0, gs0, ge0 = state(prev)
    c1, gs1, ge1 = state(tag)
    fit, at, bump = sym("f", tag), sym("a", tag), sym("b", tag)
    keep_after, keep_before, replace = sym("ak", tag), sym("kb", tag), sym("rp", tag)
    bumped = ["%s = ALIGN(%s, 0x%X);" % (bump, c0, align)]
    if line is not None:
        aligned = sym("h", tag)
        bumped = ["%s = ALIGN(%s, 0x%X);" % (aligned, c0, align),
                  "%s = %s + (%s < 0x%X) * ((%s + 0x%X) > 0x%X) * (ALIGN(0x%X, 0x%X) - %s);" % (
                      bump, aligned, aligned, line, aligned, size, line, line, align, aligned)]
    return [
        "%s = (ALIGN(%s, 0x%X) + 0x%X) <= %s;" % (fit, gs0, align, size, ge0),
        "%s = ALIGN(%s, 0x%X);" % (at, gs0, align),
    ] + bumped + [
        "%s = %s * ((%s - %s - 0x%X) >= (%s - %s));" % (keep_after, fit, ge0, at, size, at, gs0),
        "%s = %s - %s;" % (keep_before, fit, keep_after),
        "%s = (1 - %s) * ((%s - %s) > (%s - %s));" % (replace, fit, bump, c0, ge0, gs0),
        "%s = %s * %s + (1 - %s) * (%s + 0x%X);" % (c1, fit, c0, fit, bump, size),
        "%s = %s * %s + %s * (%s + 0x%X) + (1 - %s - %s) * %s;" % (
            gs1, replace, c0, keep_after, at, size, replace, keep_after, gs0),
        "%s = %s * %s + %s * %s + (1 - %s - %s) * %s;" % (
            ge1, replace, bump, keep_before, at, replace, keep_before, ge0),
    ]


def range_step(tag, prev, size, align, line=None):
    """The ld statements that carve a range of `size` on `align` through the allocator's rule
    (arch/common/ram_arena.h ram_arena_carve, region.py RangeModel), the state after tag `tag` from
    the state after `prev`: where the ranges start (t) and the kept piece [ss, se). The range is
    __kickos_system_range_<tag>. A comparison is ld's 0 or 1, so a choice is a product."""
    def sym(kind, name):
        return "__kickos_system_range_%s_%s" % (kind, name)

    at = "__kickos_system_range_%s" % tag
    top, ss, se = sym("t", prev), sym("ss", prev), sym("se", prev)
    fit, inner, below, skip = sym("f", tag), sym("i", tag), sym("b", tag), sym("sk", tag)
    upper, replace = sym("u", tag), sym("rp", tag)
    out = [
        "%s = (%s - 0x%X) / 0x%X * 0x%X;" % (inner, se, size, align, align),
        "%s = ((%s - %s) >= 0x%X) * (%s >= %s);" % (fit, se, ss, size, inner, ss),
        "%s = (%s - 0x%X) / 0x%X * 0x%X;" % (below, top, size, align, align),
        "%s = %s + 0x%X;" % (skip, below, size),
    ]
    if line is not None:
        crosses = sym("x", tag)
        out.extend([
            "%s = (%s < 0x%X) * (%s > 0x%X);" % (crosses, below, line, skip, line),
            "%s = %s * ((0x%X - 0x%X) / 0x%X * 0x%X) + (1 - %s) * %s;" % (
                below, crosses, line, size, align, align, crosses, below),
            "%s = %s * 0x%X + (1 - %s) * %s;" % (skip, crosses, line, crosses, skip),
        ])
    return out + [
        "%s = %s * %s + (1 - %s) * %s;" % (at, fit, inner, fit, below),
        "%s = %s * ((%s - %s - 0x%X) > (%s - %s));" % (upper, fit, se, inner, size, inner, ss),
        "%s = (1 - %s) * ((%s - %s) > (%s - %s));" % (replace, fit, top, skip, se, ss),
        "%s = %s * %s + (1 - %s) * %s;" % (sym("t", tag), fit, top, fit, below),
        "%s = %s * %s + %s * (%s + 0x%X) + (1 - %s - %s) * %s;" % (
            sym("ss", tag), replace, skip, upper, inner, size, replace, upper, ss),
        "%s = %s * %s + (%s - %s) * %s + (1 - %s - %s + %s) * %s;" % (
            sym("se", tag), replace, top, fit, upper, inner, replace, fit, upper, se),
    ]


def range_asserts(admitted, start, end, line):
    """The ld statements that carve each task's range and each device's DMA block from the linked
    arena's end down, as ram_ranges_carve does: __kickos_system_range_<declaration> and
    __kickos_system_range_dma<row> are where one starts, and __kickos_system_ranges where the
    lowest does."""
    out = ["__kickos_system_range_%s_start = %s;" % (kind, end) for kind in ("t", "ss", "se")]
    prev = "start"
    for piece in carves(admitted.tasks, admitted.manifest, admitted.dma):
        why = ("       \"KickOS: the arena cannot hold the %d bytes %s sets aside with its `%s`, "
               "below what is set aside before it and above __kickos_ram_start; the figure would have to shrink, or "
               "the image's static footprint\")" % (piece.size, ld_text(piece.what), piece.field))
        out.extend(range_step(piece.tag, prev, piece.size, piece.align, line))
        out.extend(["ASSERT(__kickos_system_range_f_%s + (__kickos_system_range_t_%s - %s >= 0x%X) > 0,"
                    % (piece.tag, prev, start, piece.size), why])
        out.extend(["ASSERT(__kickos_system_range_%s >= %s," % (piece.tag, start), why])
        prev = piece.tag
    out.append("__kickos_system_ranges = __kickos_system_range_t_%s;" % prev)
    if prev != "start":
        out.append("ASSERT(__kickos_boot_top <= __kickos_system_ranges,")
        out.append("       \"KickOS: past every `ram_bytes` and `dma`, the arena cannot back a default stack for every "
                   "thread slot the THREADS budgets size; a `ram_bytes`, a `dma` or a `threads` would have to "
                   "shrink, or the image's static footprint\")")
    return out


def arena_asserts(admitted):
    """On a region board, each block arch_ram_alloc places, from the linked arena's start, ends at or
    below the tasks' ranges; the cursor and the kept free range are symbols of this script."""
    manifest = admitted.manifest
    out = []
    if admitted.translating:
        return out
    start = c_symbol(manifest, "__kickos_ram_start")
    end = c_symbol(manifest, "__kickos_ram_end")
    line = admitted.chip.arena_line.get(admitted.cluster)
    out.extend(range_asserts(admitted, start, end, line))
    out.append("__kickos_system_arena_c_start = %s;" % start)
    out.append("__kickos_system_arena_gs_start = %s;" % start)
    out.append("__kickos_system_arena_ge_start = %s;" % start)
    prev = "start"
    for n, (what, want, figure) in enumerate(arena_blocks(admitted.tasks, admitted.shared, manifest)):
        if not want:
            continue
        placed = "__kickos_system_arena_%d" % n
        out.extend(arena_step(str(n), prev, ram_size(want, manifest), ram_align(want, manifest), line))
        out.append("ASSERT(%s <= __kickos_system_ranges," % placed)
        out.append("       \"KickOS: the arena cannot hold %s, placed as arch_ram_alloc places it after every "
                   "block before it, from __kickos_ram_start to __kickos_system_ranges, below every "
                   "`ram_bytes` and `dma`; %s, or a block before it, would have to shrink, or the image's static "
                   "footprint\")" % (ld_text(what), ld_text(figure)))
        prev = str(n)
    return out


def heap_asserts(admitted, name, hosted):
    """KICKOS_USER_HEAP_SIZE is this system's heap, and the image carves at least that much where
    its link carves one."""
    manifest = admitted.manifest
    out = ["ASSERT(KICKOS_USER_HEAP_SIZE == %d," % admitted.heap,
           "       \"KickOS: KICKOS_USER_HEAP_SIZE is not the %d-byte heap of %s, which its system target "
           "defines at the link: link exactly one system target, and define no KICKOS_USER_HEAP_SIZE of the "
           "app's own\")" % (admitted.heap, name)]
    if admitted.heap and not hosted:
        out.append("ASSERT(%s - %s >= %d," % (c_symbol(manifest, "_kickos_heap_limit"),
                                              c_symbol(manifest, "_kickos_heap_start"), admitted.heap))
        out.append("       \"KickOS: the %d-byte heap of %s, its `heap`, is more than the image carves from "
                   "_kickos_heap_start to _kickos_heap_limit, which the kernel package's linker script carves "
                   "at KICKOS_USER_HEAP_SIZE: link a kernel package whose script carves the heap at "
                   "KICKOS_USER_HEAP_SIZE\")" % (admitted.heap, name))
    return out


def pool_sizes(admitted):
    """The sizes the system's pools TU takes, in KICKOS_SYSTEM_POOLS order
    (kernel/include/kickos/pool_storage.h): every pool the budgets size, the capability slab's
    included, then a directory row's chunks and the init's table width."""
    sizing = admitted.sizing
    return sizing.pool_sizes() + [sizing.cap_dir, sizing.init.get("cap_slots", 0)]


def dma_rows(admitted):
    """The rows KICKOS_SYSTEM_DMA takes (kernel/include/kickos/dma.h): each device window, its size and its
    block's bytes, largest block first, or nothing."""
    return ", ".join("{0x%Xu, 0x%Xu, 0x%Xu}" % (block.base, block.window, block.size) for block in admitted.dma)


def pool_frames(admitted):
    """The bytes the frame pool must hold where a device has DMA memory on a translating board, which the
    kernel's link asserts (arch/common/frame_pool.ld.h): its blocks, and every block the boot is sure to take."""
    if not admitted.translating or not admitted.dma:
        return 0
    manifest = admitted.manifest
    held = sum(region_size(size, admitted.chip, admitted.cluster, manifest)
               for size in pool_blocks(admitted.tasks, admitted.shared, manifest))
    return held + sum(block.size for block in admitted.dma)


def init_budget_list(admitted):
    """The init's budget of every kind, in the order <kickos/sys/budget.h> lists them."""
    return [admitted.sizing.init.get(kind.key, 0) for kind in admitted.manifest.budgets]


def render_fragment(admitted, table, source, gate=False):
    """The CMake fragment kickos_compose reads: the packaged drivers the composition names, the
    driver or program serving stdout or `kernel`, its heap, the conduit PSCI answers on for an armv8a kernel entered
    at EL1, and the sizes of the kernel's pools."""
    drivers = []
    stdout = "kernel"
    stdout_port = 255
    if isinstance(admitted.stdout, FarStdout):
        stdout_port = admitted.stdout.port
    elif admitted.stdout != "kernel":
        stdout = admitted.stdout.driver or admitted.stdout.program
    for task in admitted.tasks:
        if task.driver is not None and task.driver not in drivers:
            drivers.append(task.driver)
    # Each declaration running a program: its index, its task's name and the program's.
    programs = ["%d|%s|%s" % (k, task.name, task.program)
                for k, task in enumerate(declared_tasks(table)) if task.program is not None]
    out = [
        "# SPDX-License-Identifier: CECILL-C",
        "# Copyright (c) 2026 Philippe Leduc",
        "#",
        "# GENERATED by kickos_compose emit from %s; edits are overwritten by the next emit." % printable(source),
        "",
        "set(KICKOS_COMPOSE_DRIVERS \"%s\")" % ";".join(drivers),
        "set(KICKOS_COMPOSE_STDOUT \"%s\")" % stdout,
        "set(KICKOS_COMPOSE_STDOUT_PORT %d)" % stdout_port,
        "set(KICKOS_COMPOSE_PSCI_EL1 \"%s\")" % (admitted.psci_el1 or ""),
        "set(KICKOS_COMPOSE_HEAP %d)" % admitted.heap,
        "set(KICKOS_COMPOSE_GATE %d)" % int(gate),
        "set(KICKOS_COMPOSE_USB_DEVICE_CONSOLE %d)" % int(table.usb_device_console),
        "set(KICKOS_COMPOSE_DECLS %d)" % len(declared_tasks(table)),
        "set(KICKOS_COMPOSE_PROGRAMS \"%s\")" % ";".join(programs),
        "set(KICKOS_COMPOSE_POOLS \"%s\")" % ";".join(str(n) for n in pool_sizes(admitted)),
        "set(KICKOS_COMPOSE_DMA \"%s\")" % dma_rows(admitted),
        "set(KICKOS_COMPOSE_POOL_FRAMES %d)" % pool_frames(admitted),
        "set(KICKOS_COMPOSE_INIT_BUDGETS \"%s\")" % ";".join(str(n) for n in init_budget_list(admitted)),
    ]
    return "\n".join(out) + "\n"


def names_or_dash(names):
    if not names:
        return "-"
    return ",".join(names)


def none_text(value, form="%d"):
    if value is None:
        return "none"
    return form % value


def dump(table):
    """The canonical dump of the model, as tests/table_walker.c prints a compiled table."""
    pool = table.strings
    flags = []
    if table.ends_task is not None:
        flags.append("ends_task")
    out = ["header magic=ok version=%d flags=%s ends_task=%s tasks=%d grants=%d refs=%d regions=%d "
           "pins=%d strings=%d init_priority=%d"
           % (table.version, names_or_dash(flags), none_text(table.ends_task), len(table.tasks), len(table.grants),
              len(table.refs), len(table.regions), len(table.pins), pool.size,
              table.init_priority)]
    for n, task in enumerate(table.tasks):
        names = []
        if task.console:
            names.append("console")
        if task.block_uncached:
            names.append("block_uncached")
        if task.on_request:
            names.append("on_request")
        if task.host is not None:
            names.append("hosted")
        if task.program is not None:
            names.append("program")
        flags = names_or_dash(names)
        out.append("task %d name=%s entry=%s driver=%s stack=%d block=%d priority=%d ceiling=%d restart_max=%d flags=%s "
                   "core_mask=0x%X authority=%s grants=%d+%d cap_grants=%d uses=%d+%d watches=%d+%d host=%s "
                   "pins=%d+%d program=%s"
                   % (n, task.name, task.entry, none_text(task.driver), task.stack, task.block, task.priority,
                      task.ceiling, task.restart_max, flags, task.core_mask, names_or_dash(task.authority), task.first_grant, task.grant_count,
                      task.cap_grant_count, task.first_use, task.use_count, task.first_watch, task.watch_count,
                      none_text(task.host), task.first_pin, task.pin_count, task.runs))
    for n, task in enumerate(table.tasks):
        for k, text in enumerate(task.argv):
            out.append("arg %d %d %s" % (n, k, text))
    for n, task in enumerate(table.tasks):
        if task.driver is None:
            continue
        window, lines = instance_of(table, task)
        device, place = "-", None
        if window is not None:
            device, place = window.path, window.window
        launch = "none"
        if task.launch:
            launch = "slots"
        out.append("instance %d task=%d name=%s device=%s window=%s lines=%s launch=%s watchers=%d readers=0x%X writers=0x%X"
                   % (n, n, task.name, device, none_text(place),
                      names_or_dash(["%d:%d" % (line.line, line.line_index) for line in lines]), launch, task.watchers,
                      task.readers, task.writers))
    for n, grant in enumerate(table.grants):
        out.append("grant %d kind=%s flags=%s cap_slot=%s name=%s path=%s target=%s window=%s base=0x%X size=0x%X "
                   "line_index=%s line=%s badge=0x%X"
                   % (n, grant.kind, names_or_dash(grant.flags), none_text(grant.cap_slot, "cap0+%d"), grant.name,
                      grant.path, none_text(grant.target), none_text(grant.window), grant.base, grant.size,
                      none_text(grant.line_index), none_text(grant.line), grant.badge))
    for n, task in enumerate(table.refs):
        out.append("ref %d task=%d" % (n, task))
    for n, region in enumerate(table.regions):
        names = []
        if region.uncached:
            names.append("uncached")
        offset = 0
        if region.offset is not None:
            names.append("partition")
            offset = region.offset
        out.append("region %d name=%s size=0x%X offset=0x%X flags=%s"
                   % (n, region.name, region.size, offset, names_or_dash(names)))
    for n, pin in enumerate(table.pins):
        out.append("pin %d id=%d" % (n, pin))
    for text in pool.texts:
        out.append("string %d %s" % (pool.offsets[text], text))
    return "\n".join(out) + "\n"
