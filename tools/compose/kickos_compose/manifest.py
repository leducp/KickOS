# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The export manifest a kernel build writes (tools/manifest/genmanifest.py), and the chip and
# board files it names, relative to its own folder.

import os
import re

from ruamel.yaml.nodes import ScalarNode

from .descriptions import check_platform
from .manifest_fields import DRIVER_FIELDS, DRIVER_OPTIONAL, WINDOWS_KNOB, is_pool
from .subset import C_IDENTIFIER, FILE_NAME, IDENTIFIER, File, Report, line_of, read_utf8

MANIFEST_VERSIONS = (1,)
# Every authority a task or a driver's entry may hold, by name (<kickos/sys/cap_rights.h>).
AUTHORITIES = ("memory", "pstate", "irq", "system", "console", "tasks", "bus_master", "bootloader", "realtime")
MANIFEST_FIELDS = ("version", "abi", "target", "protection", "pools", "budgets", "ceilings", "threads", "init",
                   "descriptions", "default", "drivers")
BUDGET_FIELDS = ("default", "pool")
# The pools a system's pools TU sizes, each a ceiling the manifest states (<kickos/config/pool_abi.h>).
CEILING_POOLS = ("threads", "tasks", "domains", "endpoints", "notifies", "irq_bindings", "frame_runs",
                 "ram_owners")
TARGET_FIELDS = ("board", "chip", "arch", "cores", "kernel_cores", "amp")
PROTECTION_FIELDS = ("enforced", "window_rule", "smallest_window", "thread_windows", "fault_isolation")
ABI_FIELDS = ("table", "cap_reserved", "cap_chunk", "cap_width_max", "symbol_prefix", "slot_bits", "rights")
# What the C ABI puts before a C name in the link: none, or rx-elf's one underscore.
SYMBOL_PREFIX = re.compile(r"_*")
DEVICE_PATH = re.compile(r"/raw(/[a-z0-9][a-z0-9_]*)+")
THREAD_FIELDS = ("priority", "min_stack", "user_stack", "idle_stack", "root_stack", "stack_align", "stack_stride")
INIT_FIELDS = ("status_record_size", "private_record_size", "free_regions")
THREAD_ENTRY_FIELDS = ("name", "priority", "stack", "caps")
# The layouts of the emitted table emit.py writes.
TABLE_LAYOUTS = (10,)


class BudgetKind:
    """One kind of budget, as the manifest exports it from <kickos/sys/budget.h>."""

    def __init__(self, key):
        self.key = key
        # This build's default, and the pool the kind sizes or "none"; both None where the build
        # charges no such kind.
        self.default = None
        self.pool = None

    def charged(self):
        return self.default is not None


class Manifest:
    """What admission reads of a manifest."""

    def __init__(self):
        self.board = None
        self.chip = None
        self.arch = None
        self.cores = None
        self.kernel_cores = None
        self.amp_ports = 0
        # This node's index and the partition's node count, None outside a partition, and its
        # port list as (node, port) pairs.
        self.amp_node = None
        self.amp_nodes = None
        # The node whose kernel may reset the chip.
        self.amp_reset_owner = 0
        # The device each node's kernel drives as its console, `none` for none, in node order.
        self.amp_consoles = []
        self.amp_list = []
        # The partition's node slices as (base, size) in node order, and its shared window as
        # (base, size).
        self.amp_slices = None
        self.amp_window = None
        # Bytes of the partition's user share, the top of the region every node writes.
        self.amp_share = 0
        # Its one memory type, in a region's `cache` vocabulary.
        self.amp_share_cache = "cached"
        # Whether each node runs an image of its own, or every node this one: under a shared
        # image the peers run a service body and no kernel, so this node's composition is the
        # partition's only one.
        self.amp_image = "own"
        self.cap_reserved = None
        # A capability table's chunk, which every width rounds up to, and the widest table.
        self.cap_chunk = None
        self.cap_width_max = None
        self.symbol_prefix = None
        # The badge's slot-mask width, and the badge bit of each right a service checks
        # (<kickos/sys/rights.h>).
        self.slot_bits = None
        self.rights = None
        self.table = None
        self.enforced = None
        # Whether a fault ends its task rather than the system.
        self.fault_isolation = None
        self.window_rule = None
        self.smallest_window = None
        self.thread_windows = None
        self.pools = {}
        # Every budget kind, in the order a declaration's budgets name them.
        self.budgets = []
        # Each pool's type ceiling by pool name.
        self.ceilings = {}
        self.priority = None
        self.min_stack = None
        self.user_stack = None
        self.idle_stack = None
        self.root_stack = None
        self.stack_align = None
        # The block every thread stack is where the thread pointer is masked from SP, or None.
        self.stack_stride = None
        # The bytes of one record in the init's public status block, one per task, and in its
        # private block, one per task and per shared region, and the regions root's set holds past
        # its statics and stack, which a region board's init self-grants into.
        self.status_record_size = None
        self.private_record_size = None
        self.free_regions = None
        # The (chip file, board file) its `descriptions` names, by absolute path, or None.
        self.descriptions = None
        # The board's default composition `default` names, by absolute path, or None.
        self.default = None
        self.drivers = {}


class Driver:
    def __init__(self):
        self.windows = []
        # The raw device its first window role drives and no other, or None for any.
        self.device = None
        self.lines = []
        # Each line's trigger, "edge" or "level", in the order of `lines`.
        self.triggers = []
        # The entry thread's capability layout from its first delegated index: "ep", "notify",
        # "doorbell" or "line:<k>" (<kickos/sys/driver_service.h>, layout_of).
        self.entry = []
        # In thread order: each thread as (name, priority offset, stack or "default"), and the
        # capabilities its spawn delegates.
        self.threads = []
        # The first thread that waits on the readiness latch, or None for a driver with none.
        self.barrier = None
        self.caps = []
        self.endpoints = 0
        self.notifications = 0
        self.block = "none"
        # The ring block's memory type: "cached", or "uncached" for KOS_MEM_NOCACHE.
        self.block_cache = "cached"
        self.console = False
        # A USB device controller serving the console, whose clock tree the chip brings up.
        self.usb_device = False
        self.start = None
        # The libraries a task using the driver links, by target name.
        self.client = []
        # The device slots its service keys on each client's badge, the badge a slot mask; 0 for
        # a service keying nothing on one.
        self.slots = 0
        # It drives the chip selects of its bus, and holds the GPIO port of each after its window roles.
        self.chip_selects = False
        # Its first thread signals the tasks that watch its endpoint.
        self.events = False
        # The authority its entry thread runs START with, by name; its other threads take none.
        self.authority = []
        # The rights its protocol checks on a client's badge, by name; a use naming none holds all.
        self.rights = []


def check_manifests(paths):
    report = Report()
    count = 0
    for path in paths:
        if read_manifest(path, report, False) is not False:
            count = count + 1
    return report, count


def read_manifest(path, report, clean=True):
    """The Manifest, or None once refused, or False when the file cannot be read. With `clean`, a
    manifest any refusal was made in reads as None."""
    text = read_utf8(path, report)
    if text is None:
        return False
    before = len(report.refusals)
    manifest = check_manifest(path, text, report)
    if clean and len(report.refusals) != before:
        return None
    return manifest


def check_manifest(path, text, report):
    f = File(path, report)
    root = f.load(text)
    if root is None:
        return None
    top = f.fields(root, "the manifest", MANIFEST_FIELDS,
                   ("version", "abi", "target", "protection", "pools", "budgets", "ceilings", "threads", "init",
                    "drivers"))
    if top is None or not f.version(top, "the manifest", MANIFEST_VERSIONS):
        return None
    manifest = Manifest()
    if "abi" in top:
        abi = f.fields(top["abi"], "`abi`", ABI_FIELDS, ABI_FIELDS)
        if abi is not None and "table" in abi:
            manifest.table = f.integer(abi["table"], "`abi` table", 16)
        if manifest.table is not None and manifest.table not in TABLE_LAYOUTS:
            f.refuse(abi["table"], "form.version",
                     "`abi` table %d is a table layout this tool does not emit (%s)"
                     % (manifest.table, ", ".join(str(v) for v in TABLE_LAYOUTS)))
        if abi is not None and "cap_reserved" in abi:
            manifest.cap_reserved = f.integer(abi["cap_reserved"], "`abi` cap_reserved", 8)
        if abi is not None and "cap_chunk" in abi:
            manifest.cap_chunk = f.integer(abi["cap_chunk"], "`abi` cap_chunk", 8)
        if abi is not None and "cap_width_max" in abi:
            manifest.cap_width_max = f.integer(abi["cap_width_max"], "`abi` cap_width_max", 16)
        if abi is not None and "symbol_prefix" in abi:
            manifest.symbol_prefix = f.name(abi["symbol_prefix"], "`abi` symbol_prefix", SYMBOL_PREFIX)
        if abi is not None and "slot_bits" in abi:
            manifest.slot_bits = f.integer(abi["slot_bits"], "`abi` slot_bits", 8)
        if abi is not None and "rights" in abi:
            check_rights(f, abi["rights"], manifest)
    if "target" in top:
        check_target(f, top["target"], manifest)
    if "protection" in top:
        check_protection(f, top["protection"], manifest)
    if "pools" in top:
        pools = f.mapping(top["pools"], "`pools`")
        for name, (key, value) in (pools or {}).items():
            if not is_pool(name):
                f.refuse(key, "form.unknown-field",
                         "`pools` has no field `%s`; it holds every KICKOS_MAX_* but %s, and "
                         "KICKOS_ASPACE_RANGES" % (name, WINDOWS_KNOB))
                continue
            manifest.pools[name] = f.integer(value, "pool `%s`" % name, 32)
    if "budgets" in top:
        check_budgets(f, top["budgets"], manifest)
    if "ceilings" in top:
        ceilings = f.fields(top["ceilings"], "`ceilings`", CEILING_POOLS, CEILING_POOLS)
        for name, value in (ceilings or {}).items():
            manifest.ceilings[name] = f.integer(value, "ceiling `%s`" % name, 32)
    if "threads" in top:
        check_threads(f, top["threads"], manifest)
    if "init" in top:
        check_init(f, top["init"], manifest)
    if "descriptions" in top:
        manifest.descriptions = check_descriptions(f, top["descriptions"])
    if "default" in top:
        manifest.default = check_default(f, top["default"])
    if "drivers" in top:
        drivers = f.mapping(top["drivers"], "`drivers`")
        for name, (key, value) in (drivers or {}).items():
            f.name(key, "driver", IDENTIFIER)
            manifest.drivers[name] = check_driver(f, value, "driver `%s`" % name, manifest)
    return manifest


def check_rights(f, node, manifest):
    """The badge bit of each right."""
    rights = f.mapping(node, "`abi` rights")
    manifest.rights = {}
    for name, (key, value) in (rights or {}).items():
        if f.name(key, "right", IDENTIFIER) is None:
            continue
        manifest.rights[name] = f.integer(value, "`abi` right `%s`" % name, 8)


def check_budgets(f, node, manifest):
    """Each kind of the manifest's `budgets`, in its order: its default and pool, or `none`."""
    kinds = f.mapping(node, "`budgets`")
    for name, (key, value) in (kinds or {}).items():
        if f.name(key, "budget kind", IDENTIFIER) is None:
            continue
        kind = BudgetKind(name)
        manifest.budgets.append(kind)
        if isinstance(value, ScalarNode) and value.style is None and value.value == "none":
            continue
        values = f.fields(value, "budget `%s`" % name, BUDGET_FIELDS, BUDGET_FIELDS)
        if values is None or len(values) != len(BUDGET_FIELDS):
            continue
        kind.default = f.integer(values["default"], "budget `%s` default" % name, 32)
        kind.pool = f.name(values["pool"], "budget `%s` pool" % name, IDENTIFIER)


def check_target(f, node, manifest):
    values = f.fields(node, "`target`", TARGET_FIELDS, ("board", "arch", "cores", "kernel_cores"))
    if values is None:
        return
    for field in ("board", "chip"):
        if field in values:
            setattr(manifest, field, f.name(values[field], "`target` %s" % field, FILE_NAME))
    if "arch" in values:
        manifest.arch = f.name(values["arch"], "`target` arch", IDENTIFIER)
    for field in ("cores", "kernel_cores"):
        if field in values:
            setattr(manifest, field, f.integer(values[field], "`target` %s" % field, 16))
    if "amp" in values:
        check_amp(f, values["amp"], manifest)


def check_amp(f, node, manifest):
    values = f.fields(node, "`target` amp",
                      ("node", "nodes", "ports", "share", "share_cache", "slices", "window", "image",
                       "reset_owner", "consoles"),
                      ("node", "nodes", "ports", "share", "share_cache"))
    if values is None:
        return
    if "image" in values:
        manifest.amp_image = f.enum(values["image"], "`target` amp image", ("own", "shared")) or "own"
    if "share" in values:
        manifest.amp_share = f.integer(values["share"], "`target` amp share", 32) or 0
    if "share_cache" in values:
        manifest.amp_share_cache = f.enum(values["share_cache"], "`target` amp share_cache",
                                          ("cached", "uncached")) or "cached"
    if "slices" in values:
        items = f.sequence(values["slices"], "`target` amp slices")
        if items is not None:
            slices = [f.pair(item, "`target` amp slice", "base", "size", (64, 64)) for item in items]
            if None not in slices:
                manifest.amp_slices = slices
    if "window" in values:
        manifest.amp_window = f.pair(values["window"], "`target` amp window", "base", "size", (64, 64))
    if "nodes" in values:
        manifest.amp_nodes = f.integer(values["nodes"], "`target` amp nodes", 8)
    if "node" in values:
        manifest.amp_node = f.integer(values["node"], "`target` amp node", 8)
    if "consoles" in values:
        items = f.sequence(values["consoles"], "`target` amp consoles") or ()
        manifest.amp_consoles = [f.string(item, "`target` amp console") for item in items]
    if "reset_owner" in values:
        manifest.amp_reset_owner = f.integer(values["reset_owner"], "`target` amp reset_owner", 8)
    if "ports" in values:
        ports = f.sequence(values["ports"], "`target` amp ports") or ()
        manifest.amp_ports = len(ports)
        for item in ports:
            pair = f.pair(item, "`target` amp port", "node", "port", (8, 8))
            if pair is not None:
                manifest.amp_list.append(pair)


def check_protection(f, node, manifest):
    values = f.fields(node, "`protection`", PROTECTION_FIELDS,
                      ("enforced", "window_rule", "thread_windows", "fault_isolation"))
    if values is None:
        return
    if "enforced" in values:
        manifest.enforced = f.boolean(values["enforced"], "`protection` enforced")
    if "fault_isolation" in values:
        manifest.fault_isolation = f.boolean(values["fault_isolation"], "`protection` fault_isolation")
    if "thread_windows" in values:
        manifest.thread_windows = f.integer(values["thread_windows"], "`protection` thread_windows", 8)
    if "window_rule" in values:
        manifest.window_rule = f.enum(values["window_rule"], "`protection` window_rule", ("pow2", "granule", "none"))
    if "smallest_window" in values:
        manifest.smallest_window = f.integer(values["smallest_window"], "`protection` smallest_window", 32)


def check_threads(f, node, manifest):
    values = f.fields(node, "`threads`", THREAD_FIELDS, THREAD_FIELDS)
    if values is None:
        return
    if "priority" in values:
        manifest.priority = f.pair(values["priority"], "`threads` priority", "lo", "hi", (8, 8))
    for field, bits in (("min_stack", 32), ("user_stack", 32), ("idle_stack", 32), ("root_stack", 32),
                        ("stack_align", 16)):
        if field in values:
            setattr(manifest, field, f.integer(values[field], "`threads` %s" % field, bits))
    if "stack_stride" in values:
        stride = word_or_integer(f, values["stack_stride"], "`threads` stack_stride", "none", 32)
        if stride != "none":
            manifest.stack_stride = stride


def check_init(f, node, manifest):
    values = f.fields(node, "`init`", INIT_FIELDS, INIT_FIELDS)
    if values is None:
        return
    for field, bits in (("status_record_size", 16), ("private_record_size", 16), ("free_regions", 8)):
        if field in values:
            setattr(manifest, field, f.integer(values[field], "`init` %s" % field, bits))


def check_descriptions(f, node):
    """The (chip file, board file) `descriptions` names, by absolute path, or None."""
    values = f.fields(node, "`descriptions`", ("chip", "board"), ("chip", "board"))
    if values is None or len(values) != 2:
        return None
    files = [beside(f, values[field], "`descriptions` %s" % field, "manifest.description-unknown")
             for field in ("chip", "board")]
    if None in files:
        return None
    report, count = check_platform(files)
    f.report.refusals.extend(report.refusals)
    return tuple(files)


def check_default(f, node):
    """The default composition `default` names, by absolute path, or None."""
    values = f.fields(node, "`default`", ("composition",), ("composition",))
    if values is None or "composition" not in values:
        return None
    return beside(f, values["composition"], "`default` composition", "manifest.default-unknown")


def beside(f, node, what, rule):
    """The absolute path of the file `node` names beside the manifest, or None once refused."""
    text = f.string(node, what)
    if text is None:
        return None
    path = os.path.join(os.path.dirname(os.path.abspath(f.filename)), text)
    if not os.path.isfile(path):
        f.refuse(node, rule, "%s names %s, which does not exist" % (what, path))
        return None
    return path


def word_or_integer(f, node, what, word, bits):
    if isinstance(node, ScalarNode) and node.style is None and node.value == word:
        return word
    return f.integer(node, "%s, or `%s`," % (what, word), bits)


def roles(f, node, what, pattern=IDENTIFIER, kind="a role"):
    items = f.sequence(node, what)
    seen = {}
    for item in items or ():
        name = f.name(item, "%s in %s" % (kind, what), pattern)
        if name is None:
            continue
        if name in seen:
            f.refuse(item, "form.duplicate-entry", "%s lists `%s` twice, first on line %d" % (what, name, seen[name]))
        else:
            seen[name] = line_of(item)
    return list(seen)


def check_driver(f, node, what, manifest):
    driver = Driver()
    values = f.fields(node, what, DRIVER_FIELDS,
                      tuple(field for field in DRIVER_FIELDS if field not in DRIVER_OPTIONAL))
    if values is None:
        return driver
    if "authority" in values:
        items = f.sequence(values["authority"], "%s authority" % what) or ()
        driver.authority = [f.enum(item, "%s authority" % what, AUTHORITIES) for item in items]
    for field in ("windows", "lines"):
        if field in values:
            setattr(driver, field, roles(f, values[field], "%s %s" % (what, field)))
    if "triggers" in values:
        items = f.sequence(values["triggers"], "%s triggers" % what) or ()
        driver.triggers = [f.enum(item, "%s trigger" % what, ("edge", "level")) for item in items]
    if "entry" in values:
        driver.entry = [f.string(item, "%s entry" % what)
                        for item in f.sequence(values["entry"], "%s entry" % what) or ()]
    if "threads" in values:
        threads = f.sequence(values["threads"], "%s threads" % what)
        seen = {}
        for n, item in enumerate(threads or ()):
            twhat = "%s thread %d" % (what, n + 1)
            thread = f.fields(item, twhat, THREAD_ENTRY_FIELDS, THREAD_ENTRY_FIELDS)
            if thread is None:
                continue
            name = None
            offset = None
            stack = None
            if "name" in thread:
                name = f.name(thread["name"], "%s name" % twhat, IDENTIFIER)
                if name in seen:
                    f.refuse(thread["name"], "form.duplicate-entry",
                             "%s threads name `%s` twice, first on line %d" % (what, name, seen[name]))
                elif name is not None:
                    seen[name] = line_of(thread["name"])
            if "priority" in thread:
                # A descriptor carries the offset as a signed byte.
                offset = f.integer(thread["priority"], "%s priority offset" % twhat, 7)
            if "stack" in thread:
                stack = word_or_integer(f, thread["stack"], "%s stack" % twhat, "default", 32)
            driver.threads.append((name, offset, stack))
            if "caps" in thread:
                driver.caps.append(f.integer(thread["caps"], "%s caps" % twhat, 8))
    for field in ("endpoints", "notifications"):
        if field in values:
            setattr(driver, field, f.integer(values[field], "%s %s" % (what, field), 8))
    block = None
    if "block" in values:
        block = word_or_integer(f, values["block"], "%s block" % what, "none", 32)
        if isinstance(block, int) and (block == 0 or block & (block - 1)):
            f.refuse(values["block"], "manifest.bound",
                     "%s has a %d-byte ring block, and the kernel grants a ring block only as one power "
                     "of two" % (what, block))
        driver.block = block
    if "block_cache" in values:
        cache = f.enum(values["block_cache"], "%s block_cache" % what, ("cached", "uncached"))
        if cache == "uncached" and block == "none":
            f.refuse(values["block_cache"], "manifest.block-cache",
                     "%s types its ring block `uncached`, and it has none" % what)
        elif cache is not None:
            driver.block_cache = cache
    posture = None
    if "posture" in values:
        posture = f.enum(values["posture"], "%s posture" % what, ("handover", "retain"))
    if "console" in values:
        driver.console = f.boolean(values["console"], "%s console" % what) is True
    if "usb_device" in values:
        driver.usb_device = f.boolean(values["usb_device"], "%s usb_device" % what) is True
    if "chip_selects" in values:
        driver.chip_selects = f.boolean(values["chip_selects"], "%s chip_selects" % what) is True
    if "events" in values:
        driver.events = f.boolean(values["events"], "%s events" % what) is True
    if "start" in values:
        driver.start = f.name(values["start"], "%s start" % what, C_IDENTIFIER)
    if "device" in values:
        driver.device = f.name(values["device"], "%s device" % what, DEVICE_PATH)
    if "client" in values:
        driver.client = roles(f, values["client"], "%s client" % what, C_IDENTIFIER, "a library")
    if "slots" in values:
        driver.slots = f.integer(values["slots"], "%s slots" % what, 8)
    if "rights" in values:
        for item in f.sequence(values["rights"], "%s rights" % what) or ():
            name = f.name(item, "a right in %s rights" % what, IDENTIFIER)
            if name is None:
                continue
            if manifest.rights is not None and name not in manifest.rights:
                f.refuse(item, "manifest.right",
                         "%s checks right `%s`, which <kickos/sys/rights.h> does not list (%s)"
                         % (what, name, ", ".join(sorted(manifest.rights))))
            elif name in driver.rights:
                f.refuse(item, "form.duplicate-entry", "%s rights lists `%s` twice" % (what, name))
            else:
                driver.rights.append(name)
    if posture is not None and "console" in values and driver.console != (posture == "handover"):
        f.refuse(values["console"], "manifest.console",
                 "%s has posture `%s` and console %s; a console driver hands its endpoint over, any other "
                 "retains it" % (what, posture, str(driver.console).lower()))
    if driver.console and "write" not in driver.rights:
        f.refuse(values["console"], "manifest.console",
                 "%s serves the console and checks no `write`, the one right every stdout seat carries" % what)
    if driver.usb_device and not driver.console:
        f.refuse(values["usb_device"], "manifest.console",
                 "%s serves the console over the board's USB device controller and takes no console" % what)
    if "barrier" in values:
        barrier = word_or_integer(f, values["barrier"], "%s barrier" % what, "none", 8)
        if isinstance(barrier, int):
            driver.barrier = barrier
        if isinstance(barrier, int) and block == "none":
            f.refuse(values["barrier"], "manifest.barrier",
                     "%s polls a readiness latch after %d thread(s), and the latch lives in the ring "
                     "block it has none of" % (what, barrier))
    return driver
