# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The partition build: every node's composition admitted
# together against one kernel build's manifest, the node index set to each composition's own, the
# partition's rules over all of them, the partition regions placed in the user share, and the gate
# assignment derived from the grants.

import copy

from . import pmp
from .chip import function_window
from .composition import (
    Cache, admit_composition, amp_port, device_windows, gate_unit, psci_released, read_composition, region_size,
)
from .descriptions import cluster_views, coherent, node_cluster, unit_views
from .manifest import read_manifest
from .subset import File, Report, line_of
from .supply import FarStdout

# The node whose kernel drives the board's diagnostic LED at its terminal panic.
LED_NODE = 0


class Row:
    """One row of the gate assignment: a region of a region gate, a register of a per-peripheral gate,
    given to a node, or a range of one node's own `pmp` gate, no access closing it."""

    def __init__(self, gate, node, base, size, access, register=0, grant=None, what=None):
        self.gate = gate
        self.node = node
        self.base = base
        self.size = size
        self.access = access
        self.register = register
        # The grant or the Line that made the row, or None for the kernel's own.
        self.grant = grant
        # What it covers, in a refusal's words.
        self.what = what
        # False for a row of a `pmp` gate that no PMP entry carries: the kernel reads it, and gives its tasks no
        # window there.
        self.seated = True

    def end(self):
        return self.base + self.size


class Partition:
    """The node compositions of one partition, each Admitted or None."""

    def __init__(self, paths, admitted, manifest):
        self.paths = paths
        self.admitted = admitted
        self.manifest = manifest
        self.rows = []


def node_manifest(manifest, node):
    """The manifest as node `node`'s build reads it: this build's, its node index set."""
    made = copy.copy(manifest)
    made.amp_node = node
    # The arch is this build's node's alone: a peer may run another cluster.
    if node != manifest.amp_node:
        made.arch = None
    return made


def admit_partition(paths, manifest_path):
    """(the Report, the Partition or None once refused)."""
    report = Report()
    manifest = read_manifest(manifest_path, report)
    if not manifest:
        return report, None
    if manifest.amp_nodes != len(paths):
        report.refuse(paths[0], 1, "manifest.amp",
                      "the partition names %d node composition(s), where the kernel build's manifest states %s "
                      "node(s)" % (len(paths), manifest.amp_nodes or 1))
        return report, None
    cache = Cache()
    admitted = []
    for k, path in enumerate(paths):
        text = read_composition(path, report)
        made = None
        if text is not None:
            made = admit_composition(path, text, None, report, cache, node_manifest(manifest, k), partition=True)
        admitted.append(made)
    files = [File(path, report) for path in paths]
    if report.refusals or None in admitted:
        return report, None
    partition = Partition(paths, admitted, manifest)
    check_cores(files, admitted)
    check_devices(files, admitted)
    check_pins(files, admitted)
    check_lines(files, admitted)
    check_pin_lines(files, admitted)
    check_peer_start(files, admitted)
    check_reset_owner(files, admitted, manifest)
    check_led(files, admitted)
    check_unserved(files, admitted, manifest)
    check_stdout(files, admitted, manifest)
    place_regions(files, admitted, manifest)
    check_window_type(report, manifest_path, admitted, manifest)
    check_cached(files, admitted)
    check_bus_masters(files, admitted)
    partition.rows = partition_gate(files, admitted, manifest)
    if report.refusals:
        return report, None
    return report, partition


def check_cores(files, admitted):
    """partition.core: a node for which the chip has no core left, each node's kernel driving one of its own."""
    taken = {}
    for k, made in enumerate(admitted):
        cluster = node_cluster(made.chip, made.cluster, k)
        cores = made.chip.core_max.get(cluster)
        if cluster is not None:
            cores = cores or 1
        taken.setdefault(cluster, []).append(k)
        if cores is None or len(taken[cluster]) <= cores:
            continue
        where = "chip `%s`" % made.chip.name
        if cluster is not None:
            where = "cluster `%s` of chip `%s`" % (cluster, made.chip.name)
        files[k].refuse(made.root, "partition.core",
                        "node %d has no core of its own: %s has %d, and node(s) %s run there"
                        % (k, where, cores, ", ".join(str(j) for j in taken[cluster][:-1])))


def check_peer_start(files, admitted):
    """manifest.psci: node 0 starts through PSCI each peer whose chip says so, which its firmware
    must answer, on the one conduit every such node states."""
    first = admitted[0]
    if first.psci_el1 is None:
        return
    for k, node in enumerate(admitted):
        if k == 0 or node.psci_el1 is None or not psci_released(node.chip, node.cluster):
            continue
        if first.psci_el1 == "none":
            files[0].refuse(first.psci_node, "manifest.psci",
                            "node 0's `psci_el1` is `none` (from %s), so nothing starts node %d, which chip `%s` "
                            "starts through PSCI: state `boot: { psci_el1: smc }`, or `hvc`, where the firmware "
                            "answers PSCI" % (first.psci_from, k, node.chip.name))
        elif node.psci_el1 != first.psci_el1:
            files[0].refuse(first.psci_node, "manifest.psci",
                            "node 0's `psci_el1` is `%s` (from %s) and node %d's is `%s` (from %s), and one "
                            "firmware answers both" % (first.psci_el1, first.psci_from, k, node.psci_el1,
                                                       node.psci_from))


def mem_grants(admitted):
    return [grant for task in admitted.tasks for grant in task.grants] + admitted.dynamic.grants


def check_devices(files, admitted):
    """partition.device: a device, or a device gate's unit around it, two nodes grant."""
    for k, later in enumerate(admitted):
        for j in range(k):
            earlier = admitted[j]
            task_views = cluster_views(later.chip, later.cluster) + cluster_views(earlier.chip, earlier.cluster)
            for grant in mem_grants(later):
                for held in mem_grants(earlier):
                    if grant.space != held.space:
                        continue
                    shared = None
                    if grant.base < held.end() and held.base < grant.end():
                        shared = "`%s`" % held.path
                    elif grant.space == "mem":
                        unit = gate_unit(later.chip, task_views, (held.base, held.end()), (grant.base, grant.end()))
                        if unit is not None:
                            shared = "the 0x%X-byte %s at 0x%X that opens `%s`" % (unit[1], unit[0], unit[2], held.path)
                    if shared is None:
                        continue
                    files[k].refuse(grant.node, "partition.device",
                                    "%s holds `%s` on node %d, and %s is held by %s on node %d (%s:%d)"
                                    % (grant.task.label(), grant.path, k, shared, held.task.label(), j,
                                       files[j].filename, line_of(held.node)))
                    break


def check_pins(files, admitted):
    """partition.pin: a pin tasks of two nodes hold, or a task of one node and the kernel of another."""
    held = {}
    for k, made in enumerate(admitted):
        for pin in made.kernel_pins:
            held.setdefault(pin, (k, "its kernel", made.root))
    for k, made in enumerate(admitted):
        for task in made.tasks:
            for pin, node in task.pins.items():
                j, other, at = held.setdefault(pin, (k, task.label(), node))
                if j != k:
                    files[k].refuse(node, "partition.pin",
                                    "%s holds pin `%s` on node %d, and %s holds it on node %d (%s:%d)"
                                    % (task.label(), pin, k, other, j, files[j].filename, line_of(at)))


def check_pin_lines(files, admitted):
    """partition.line: pins that interrupt on two nodes, where the chip has one set of registers for them,
    which two kernels would each read and write."""
    first = None
    for k, made in enumerate(admitted):
        lines = [line for task in made.tasks for line in task.lines if line.pin is not None]
        if not lines or made.chip.pin_interrupts.per_core:
            continue
        if first is None:
            first = (k, lines[0])
            continue
        files[k].refuse(lines[0].node, "partition.line",
                        "`%s` of %s on node %d: the interrupts of the chip's pins are one node's, and node %d has them, "
                        "by `%s` of %s (%s:%d)"
                        % (lines[0].path, lines[0].task.label(), k, first[0], first[1].path, first[1].task.label(),
                           files[first[0]].filename, line_of(first[1].node)))


def one_line(chip, a, b):
    """Whether two Lines are one line of the chip: one source number on some cluster. The numbers two
    clusters give are never compared, for one number may be two devices' there."""
    for cluster in chip.clusters or (None,):
        source = a.sources.get(cluster, a.sources.get(None))
        if source is not None and source == b.sources.get(cluster, b.sources.get(None)):
            return True
    return False


def check_lines(files, admitted):
    """partition.line: a line of the chip two nodes take."""
    lines = [[line for task in made.tasks for line in task.lines] for made in admitted]
    for k, later in enumerate(lines):
        for j in range(k):
            for line in later:
                taken = [held for held in lines[j] if one_line(admitted[k].chip, line, held)]
                if not taken:
                    continue
                files[k].refuse(line.node, "partition.line",
                                "`%s` of %s on node %d is a line of the chip that %s takes as `%s` on node %d (%s:%d)"
                                % (line.path, line.task.label(), k, taken[-1].task.label(), taken[-1].path, j,
                                   files[j].filename, line_of(taken[-1].node)))


def check_reset_owner(files, admitted, manifest):
    """partition.bootloader: `bootloader` held on a node that does not own the chip's reset, whose
    kernel refuses every reset."""
    owner = manifest.amp_reset_owner
    for k, made in enumerate(admitted):
        if k == owner:
            continue
        for task in made.tasks:
            node = task.authority_nodes.get("bootloader")
            if node is not None:
                files[k].refuse(node, "partition.bootloader",
                                "%s holds `bootloader` on node %d, and node %d owns the chip's reset"
                                % (task.label(), k, owner))


def led_window(made):
    """(device name, base, end) that LED_NODE's kernel drives the board's diagnostic LED through and no other
    node may have, or None: the device of an addressable LED, and the port of a level one where the gate is
    `pmp`, whose chips have no register for one pin: two kernels would each read and write the port's. No chip
    grants a pin alone, only its whole bank."""
    board = made.board
    if board is None or board.diag_led is None:
        return None
    chip = made.chip
    pin, active, kind = board.diag_led
    if kind == "addressable" and chip.addressable_led in chip.devices:
        device = chip.devices[chip.addressable_led]
        return (device.name, device.window[0], device.window[0] + device.window[1])
    if kind != "addressable" and is_pmp(chip):
        name, base, size = port_window(chip, pin)
        return (name, base, base + size)
    return None


def check_led(files, admitted):
    """partition.led: a node other than LED_NODE that has the device the board's diagnostic LED is driven
    through, granted or for the interrupt of a pin. LED_NODE's kernel drives it at its terminal panic."""
    for k, made in enumerate(admitted):
        window = led_window(made)
        if k == LED_NODE or window is None:
            continue
        name, base, end = window
        held = [(grant, "holds", grant.base, grant.end()) for grant in mem_grants(made) if grant.space == "mem"]
        if is_pmp(made.chip):
            held.extend((line, "takes", port, port + size)
                        for _, line, port, size in pin_ports(made.chip, [(k, line) for task in made.tasks
                                                                         for line in task.lines]))
        for item, verb, start, stop in held:
            if start < end and base < stop:
                files[k].refuse(item.node, "partition.led",
                                "%s %s `%s` on node %d, and node %d's kernel drives the board's diagnostic LED through "
                                "`%s` at its terminal panic" % (item.task.label(), verb, item.path, k, LED_NODE, name))


def check_unserved(files, admitted, manifest):
    """partition.unserved: a crossing a node uses that no task of its server serves."""
    servers = {}
    for node, port in manifest.amp_list:
        servers.setdefault(port, []).append(node)
    served = []
    for made in admitted:
        served.append(set(task.serves[0] for task in made.tasks if task.serves is not None))
    for k, made in enumerate(admitted):
        if isinstance(made.stdout, FarStdout) and len(servers.get(made.stdout.port, [])) == 1:
            server = servers[made.stdout.port][0]
            if made.stdout.path not in served[server]:
                files[k].refuse(made.stdout.node, "partition.unserved",
                                "`stdout: %s` names a port node %d serves in the partition list, and no task of "
                                "node %d's composition, %s, serves it"
                                % (made.stdout.path, server, server, files[server].filename))
        for task in made.tasks:
            for path, node in task.uses:
                port = amp_port(path)
                if port is None or len(servers.get(port, [])) != 1:
                    continue
                server = servers[port][0]
                if path not in served[server]:
                    files[k].refuse(node, "partition.unserved",
                                    "%s uses `%s`, which node %d serves in the partition list, and no task of "
                                    "node %d's composition, %s, serves it"
                                    % (task.label(), path, server, server, files[server].filename))


def stdout_node(made):
    """The node of a composition's `stdout`."""
    for key, value in made.root.value:
        if key.value == "stdout":
            return value
    return made.root


def check_stdout(files, admitted, manifest):
    """partition.stdout: a node's standard output that reaches no console. Each `stdout: /amp/N` is
    followed to the node serving N, whose own standard output its relay writes, until a node whose
    stdout is its kernel console or a console driver; that kernel console is none where the
    partition's `consoles` says so, and a chain that comes back to a node it passed is a loop."""
    servers = {}
    for node, port in manifest.amp_list:
        servers.setdefault(port, []).append(node)
    consoles = manifest.amp_consoles
    for k, made in enumerate(admitted):
        chain = [k]
        while isinstance(admitted[chain[-1]].stdout, FarStdout):
            owners = servers.get(admitted[chain[-1]].stdout.port, [])
            if len(owners) != 1 or owners[0] in chain:
                break
            chain.append(owners[0])
        end = chain[-1]
        if isinstance(admitted[end].stdout, FarStdout):
            owners = servers.get(admitted[end].stdout.port, [])
            if len(owners) == 1:
                files[k].refuse(stdout_node(made), "partition.stdout",
                                "`stdout: %s` goes through node(s) %s and back to node %d, so it reaches no console"
                                % (made.stdout.path, ", ".join(str(n) for n in chain[1:]), owners[0]))
            continue
        if admitted[end].stdout != "kernel" or end >= len(consoles) or consoles[end] != "none":
            continue
        if end == k:
            files[k].refuse(stdout_node(made), "partition.stdout",
                            "`stdout: kernel` on node %d, whose kernel the partition's `consoles` gives none"
                            % k)
            continue
        files[k].refuse(stdout_node(made), "partition.stdout",
                        "`stdout: %s` ends at node %d's `stdout: kernel` through node(s) %s, and the partition's "
                        "`consoles` gives node %d's kernel none" % (made.stdout.path, end,
                                                                    ", ".join(str(n) for n in chain[1:]), end))


def is_partition_region(made, path):
    return path in made.shared and made.shared[path].partition


def partition_regions(made):
    return [(path, region) for path, region in made.shared.items() if is_partition_region(made, path)]


def region_align(size, made, manifest):
    """The alignment a partition region's base needs on node `made`: its rounded size under a
    pow2 rule, the granule otherwise, and each translating view's page."""
    align = 1
    if manifest.window_rule == "pow2":
        align = size
    elif manifest.window_rule == "granule" and manifest.smallest_window:
        align = manifest.smallest_window
    for view in cluster_views(made.chip, made.cluster):
        unit = made.chip.protection.get(view)
        if unit is not None and unit.page is not None:
            align = max(align, unit.page)
    return align


def share_base(manifest):
    if manifest.amp_window is None:
        return 0
    base, size = manifest.amp_window
    return base + size - manifest.amp_share


def place_regions(files, admitted, manifest):
    """partition.region: a partition region two nodes declare with different sizes, one another node
    declares without `partition: true`, or one placed past the user share; a `cache` other than the
    share's is each node's own refusal. Each is placed in node 0's declaration order, then in node
    order, at the alignment every node mapping it needs."""
    declared = {}
    order = []
    for k, made in enumerate(admitted):
        for path, region in partition_regions(made):
            if path not in declared:
                declared[path] = (k, region)
                order.append(path)
                continue
            j, first = declared[path]
            if region.size != first.size:
                files[k].refuse(region.size_node, "partition.region",
                                "partition region `%s` has size %s on node %d, and %s on node %d (%s:%d)"
                                % (path, region.size, k, first.size, j, files[j].filename,
                                   line_of(first.size_node)))
    for k, made in enumerate(admitted):
        for path, region in made.shared.items():
            if region.partition or path not in declared:
                continue
            j, first = declared[path]
            files[k].refuse(region.node, "partition.region",
                            "shared region `%s` is not a partition region on node %d, and is one on node %d (%s:%d)"
                            % (path, k, j, files[j].filename, line_of(first.node)))
    base = share_base(manifest)
    cursor = 0
    for path in order:
        k, region = declared[path]
        size = 0
        align = 1
        for made in admitted:
            if is_partition_region(made, path):
                size = max(size, region_size(region.size, made.chip, made.cluster, made.manifest))
                align = max(align, region_align(size, made, made.manifest))
        offset = -(-(base + cursor) // align) * align - base
        cursor = offset + size
        for n, made in enumerate(admitted):
            if not is_partition_region(made, path):
                continue
            made.offsets[path] = offset
            if cursor > manifest.amp_share:
                files[n].refuse(made.shared[path].node, "partition.region",
                                "partition region `%s` is placed at 0x%X in the partition's 0x%X-byte user share, "
                                "0x%X bytes at 0x%X aligned to 0x%X, after every region node 0 declares before it, "
                                "and ends past it" % (path, offset, manifest.amp_share, size, offset, align))


def check_window_type(report, manifest_path, admitted, manifest):
    """partition.window-cached: a window the kernel build maps cached, over nodes whose cores do not see one
    memory coherently. Nothing in a composition can accept it: the kernels' own objects are in it."""
    views = [view for made in admitted for view in cluster_views(made.chip, made.cluster)]
    if manifest.amp_window_cache != "cached" or coherent(admitted[0].chip, views):
        return
    report.refuse(manifest_path, 1, "partition.window-cached",
                  "the kernel build maps the partition's window cached, and chip `%s` does not state that the cores of "
                  "its %d nodes see one memory coherently, so a node would read what its own cache kept"
                  % (admitted[0].chip.name, len(admitted)))


def check_cached(files, admitted):
    """partition.cached-incoherent: a `cached` partition region over a data cache while a task of any
    node holds a bus master, unless every node mapping it accepts `cached_incoherent`."""
    master = None
    for k, made in enumerate(admitted):
        for grant in mem_grants(made):
            if grant.device.bus_master and master is None:
                master = (k, grant)
    regions = {}
    for k, made in enumerate(admitted):
        for path, region in partition_regions(made):
            if region.cache != "cached":
                continue
            mapping = [task for task in made.tasks if any(mapped == path for mapped, node in task.maps)]
            if mapping:
                regions.setdefault(path, []).append(k)
    for path, nodes in regions.items():
        listed = ", ".join(str(n) for n in nodes)
        if master is None or not admitted[nodes[0]].chip.data_cache:
            continue
        reason = ("%s holds `%s` on node %d, a bus master that reaches memory past the data cache of node(s) %s "
                  "mapping it" % (master[1].task.label(), master[1].path, master[0], listed))
        for k in nodes:
            made = admitted[k]
            if "cached_incoherent" in [name for name, node in made.accepts]:
                continue
            files[k].refuse(made.shared[path].cache_node, "partition.cached-incoherent",
                            "partition region `%s` is `cached`, and %s, so every one of them needs "
                            "`cached_incoherent` in its `accepts` and does its own cache maintenance" % (path, reason))


def check_bus_masters(files, admitted):
    """partition.bus-master: a device that writes memory by physical address, held on one node of a
    partition or within reach of a task's authority there, unless every other node accepts
    `peer_bus_master`. One the partition gate can give to no node is refused by it."""
    for k, made in enumerate(admitted):
        exposed = [j for j, peer in enumerate(admitted)
                   if j != k and "peer_bus_master" not in [name for name, node in peer.accepts]]
        for grant in mem_grants(made):
            if not exposed or not grant.device.bus_master or not assignable(made.chip.partition_gate, grant):
                continue
            refuse_bus_master(files, k, exposed, grant.node, "%s holds `%s` on node %d" % (grant.task.label(), grant.path, k))
        master = run_time_master(made)
        if not exposed or master is None:
            continue
        for task in made.tasks:
            if "bus_master" in task.authority and "memory" in task.authority:
                refuse_bus_master(files, k, exposed, task.authority_nodes["bus_master"],
                                  "%s holds the authorities `memory` and `bus_master` on node %d, so it may take `%s` at "
                                  "run time" % (task.label(), k, master))


def refuse_bus_master(files, k, exposed, node, holding):
    files[k].refuse(node, "partition.bus-master",
                    "%s, a bus master, which writes memory by physical address past every protection unit, so it can "
                    "write to the memory of node(s) %s: each needs `peer_bus_master` in the `accepts` of its own "
                    "composition, %s" % (holding, ", ".join(str(j) for j in exposed),
                                         ", ".join(files[j].filename for j in exposed)))


def run_time_master(made):
    """The path of a bus master that a task of this node may take at run time by its authority alone, no
    composition naming it, or None."""
    chip = made.chip
    # The kernel refuses every window over one where the bus gate is silent (encoding.bus-master).
    if any(unit.silent_gate for view, unit in unit_views(chip, made.cluster)):
        return None
    if made.closed:
        return None
    for device, path, base, size in device_windows(chip, made.cluster):
        # One an `accessctrl` gate gives to no node takes nothing from a task (platform/rp2350/chip.yaml, dma).
        unassigned = (chip.partition_gate is not None and chip.partition_gate.kind == "accessctrl"
                      and device.gate_register is None)
        if device.bus_master and device.owner != "kernel" and not unassigned:
            return path
    return None


def assignable(gate, grant):
    """Whether the partition gate can give the device of `grant` to one node."""
    if gate is None or gate.kind == "pmp":
        return True
    if gate.kind == "accessctrl":
        return grant.device.gate_register is not None
    return any(fronted(unit, grant) for unit in gate.gates.values())


def fronted(gate, grant):
    return any(base <= grant.base and grant.end() <= base + size for base, size in gate.ranges)


def coalesce(rows):
    """Rows of one gate, each pair of one node and one access that touch merged."""
    merged = []
    for row in sorted(rows, key=lambda r: (r.node, r.access, r.base)):
        if merged and touches(merged[-1], row):
            last = merged[-1]
            last.size = row.end() - last.base
            if row.what is not None:
                last.what = "%s with %s" % (last.what, row.what)
            if last.grant is None:
                last.grant = row.grant
            continue
        merged.append(Row(row.gate, row.node, row.base, row.size, row.access, row.register, row.grant, row.what))
    return merged


def touches(row, after):
    return row.node == after.node and row.access == after.access and row.end() == after.base


def console_of(chip, manifest, k):
    """(device, base, size) of the console the kernel of node `k` drives, or None."""
    if k >= len(manifest.amp_consoles) or manifest.amp_consoles[k] == "none":
        return None
    device = chip.devices.get(manifest.amp_consoles[k][len("/raw/"):])
    if device is None or device.window is None:
        return None
    return (device,) + device.window


def pin_ports(chip, lines):
    """[(node, Line, base, size)]: the registers of the port through which each pin of `lines`, (node, Line)
    pairs, interrupts, and which that node's kernel drives for it."""
    return [(k, line) + port_window(chip, line.pin)[1:] for k, line in lines if line.pin is not None]


def port_window(chip, pin):
    """(device name, base, size) of the port `pin` is in."""
    function = chip.pins[pin]["gpio"]
    device = chip.devices[function.split(".")[0]]
    return device.name, function_window(chip, function), device.window[1]


def is_pmp(chip):
    return chip.partition_gate is not None and chip.partition_gate.kind == "pmp"


def pmp_rows(chip, manifest, grants, lines, nodes, refuse, closed):
    """What each node's locked PMP entries say, node by node, in the order a core checks them. Node 0's close
    each peer's slice to it, and the rest is open. Any other node's list what it may touch, its slice and every
    device, and the rest is closed: a node of `closed` has its own devices alone. A device has one node all the
    same, so each kernel's rows close the others' to the windows its tasks ask for."""
    if manifest.amp_slices is None or manifest.amp_window is None:
        return []
    held = [(k, grant.base, grant.size, grant, "`%s`" % grant.path) for k, grant in grants]
    for k in range(nodes):
        console = console_of(chip, manifest, k)
        if console is not None:
            held.append((k, console[1], console[2], None, "its console"))
    for k, line, base, size in pin_ports(chip, lines):
        for j, other, other_size, grant, what in held:
            if j != k and other < base + size and base < other + other_size:
                refuse(k, line, "%s takes `%s` on node %d, whose kernel drives the registers of the pin's port for it, "
                                "and node %d has them, for %s" % (line.task.label(), line.path, k, j, what))
        held.append((k, base, size, line, "the port of `%s`" % line.path))
    # A console its driver holds, and a port two pins share, are one range each.
    devices = {}
    for k, base, size, grant, what in held:
        devices.setdefault((k, base, size), (grant, what))
    rows = []
    for k in range(nodes):
        rows.append(Row(0, k, manifest.amp_window[0], manifest.amp_window[1], "rw", what="the partition's window"))
        if k == 0:
            rows.extend(Row(0, 0, base, size, "", what="node %d's slice" % (j + 1))
                        for j, (base, size) in enumerate(manifest.amp_slices[1:nodes]))
        else:
            rows.append(Row(0, k, manifest.amp_slices[k][0], manifest.amp_slices[k][1], "rwx", what="its slice"))
        if k in closed:
            shared = [Row(0, k, w.base, w.size, "rw", what=w.label) for w in chip.partition_gate.every_node]
            rows.extend(coalesce(shared + [Row(0, k, base, size, "rw", 0, grant, what)
                                           for (j, base, size), (grant, what) in devices.items() if j == k]))
            continue
        others = coalesce([Row(0, k, base, size, "", 0, grant, what)
                           for (j, base, size), (grant, what) in devices.items() if j != k])
        for row in others:
            row.seated = False
        rows.extend(others)
        if k != 0:
            rows.append(Row(0, k, 0, lowest_memory(chip), "rw", what="every device"))
    for k in range(nodes):
        check_entries(chip, k, node_entries(rows, k), refuse)
    return rows


def lowest_memory(chip):
    """Where the first memory of a chip with a `pmp` gate starts, every device being below it."""
    return min(base for entry in chip.memory for base in entry.bases.values())


def node_entries(rows, k):
    """The PMP entries of node `k` (pmp.entries_of), from the rows of a `pmp` gate."""
    return pmp.entries_of([row for row in rows if row.node == k and row.seated], k == 0)


def check_entries(chip, k, entries, refuse):
    """partition.gate-budget, where the last device of the node's entries is granted."""
    if len(entries) <= chip.partition_gate.entries:
        return
    grants = [row.grant for cfg, address, row in entries if row is not None and row.grant is not None]
    grant = None
    if grants:
        grant = grants[-1]
    taken = {}
    for cfg, address, row in entries:
        name = "everything else"
        if row is not None:
            name = row.what
        taken[name] = taken.get(name, 0) + 1
    refuse(k, grant, "node %d needs %d locked PMP entries, and a core of chip `%s` has %d: %s. A range takes one where it "
                     "is a power of two on its own alignment, else two, and devices that touch are one range"
           % (k, len(entries), chip.name, chip.partition_gate.entries,
              ", ".join("%s %d" % item for item in taken.items())))


def derive_gate(chip, manifest, grants, nodes, refuse, lines=(), closed=()):
    """The gate assignment, each row a Row. `grants` holds each memory-window grant as (node, Grant), `lines`
    each interrupt line as (node, Line), `nodes` is the partition's node count, `closed` the nodes whose
    composition states `own_devices_only`, and `refuse(node, Grant or
    Line or None, message)` reports partition.gate-budget: a gate whose rows outnumber its regions less its
    catch-all, or a core's PMP entries, a grant no register or region gate fronts, or a register or a range
    two nodes would each be assigned."""
    gate = chip.partition_gate
    if gate is None:
        return []
    if gate.kind == "pmp":
        return pmp_rows(chip, manifest, grants, lines, nodes, refuse, closed)
    rows = []
    if gate.kind == "accessctrl":
        # A node's kernel console is that node's alone, held by a task or not.
        for k in range(nodes):
            console = console_of(chip, manifest, k)
            if console is not None and console[0].gate_register is not None:
                rows.append(Row(0, k, console[1], console[2], "rw", console[0].gate_register))
        for k, grant in grants:
            register = grant.device.gate_register
            if not assignable(gate, grant):
                refuse(k, grant, "%s holds `%s` on node %d, which no register of partition gate `%s` assigns, so "
                                 "no node's kernel can keep it from the others"
                       % (grant.task.label(), grant.path, k, gate.device))
                continue
            owner = [row for row in rows if row.register == register]
            if owner and owner[0].node != k:
                # A kernel console's row has no grant: an instance of a repeated device shares its register.
                held = "its kernel's console"
                if owner[0].grant is not None:
                    held = "`%s`" % owner[0].grant.path
                refuse(k, grant, "%s holds `%s` on node %d, and register 0x%X of partition gate `%s` already "
                                 "assigns %s to node %d, so one register would be both nodes'"
                       % (grant.task.label(), grant.path, k, register, gate.device, held, owner[0].node))
                continue
            if not owner:
                rows.append(Row(0, k, grant.base, grant.size, "rw", register, grant))
        return rows
    for k, grant in grants:
        if not assignable(gate, grant):
            refuse(k, grant, "%s holds `%s` on node %d, which the ranges of no gate of the partition front, so no "
                             "node's kernel can keep it from the others" % (grant.task.label(), grant.path, k))
    for index, (name, unit) in enumerate(gate.gates.items()):
        gate_rows = []
        mine = [(k, grant) for k, grant in grants if fronted(unit, grant)]
        for k in range(1, nodes):
            if manifest.amp_slices is not None and manifest.amp_window is not None:
                slice_base, slice_size = manifest.amp_slices[k]
                for base, size, access in ((slice_base, slice_size, "rwx"),
                                           (manifest.amp_window[0], manifest.amp_window[1], "rw")):
                    if any(m_base <= base and base + size <= m_base + m_size for m_base, m_size in unit.memory):
                        gate_rows.append(Row(index, k, base, size, access))
            for base, size, access in unit.kernel:
                gate_rows.append(Row(index, k, base, size, access))
        for k, grant in mine:
            gate_rows.append(Row(index, k, grant.base, grant.size, "rw", 0, grant))
        gate_rows = coalesce(gate_rows)
        budget = (unit.regions or 1) - 1
        if len(gate_rows) > budget:
            over = [row for row in gate_rows if row.grant is not None]
            for row in over:
                k = [n for n, grant in grants if grant is row.grant][0]
                refuse(k, row.grant, "%s holds `%s` on node %d, which coalesces with none of partition gate `%s`'s "
                                     "other rows, and the gate needs %d where its regions past its catch-all hold %d"
                       % (row.grant.task.label(), row.grant.path, k, name, len(gate_rows), budget))
            if not over:
                refuse(0, None, "partition gate `%s` needs %d region(s) for the kernel's own ranges, "
                                "and holds %d past its catch-all" % (name, len(gate_rows), budget))
        rows.extend(gate_rows)
    return rows


def partition_gate(files, admitted, manifest):
    """The partition's gate rows, each grant attributed to its node's composition."""
    grants = [(k, grant) for k, made in enumerate(admitted) for grant in mem_grants(made) if grant.space == "mem"]
    lines = [(k, line) for k, made in enumerate(admitted) for task in made.tasks for line in task.lines]

    def refuse(k, grant, message):
        node = admitted[k].root
        if grant is not None:
            node = grant.node
        files[k].refuse(node, "partition.gate-budget", message)

    closed = [k for k, made in enumerate(admitted) if made.closed]
    return derive_gate(admitted[0].chip, manifest, grants, manifest.amp_nodes or len(admitted), refuse, lines, closed)
