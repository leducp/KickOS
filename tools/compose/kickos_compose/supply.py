# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# docs/design-m10-composition.md, "What one task costs", counted against the manifest.

from .descriptions import ADDRESS_BITS
from .region import ArenaModel, RangeModel, ram_align, ram_size, range_align, range_size

U32 = 0xFFFFFFFF
# The ranges every address space opens with, its image's text and data
# (kernel/include/kickos/vrange.h, VR_IMAGE_SLOTS).
IMAGE_RANGES = 2
# The words of struct kos_task_args ahead of its argv (<kickos/sys/abi.h>).
ARGS_HEAD_WORDS = 3


def check_priorities(f, tasks, manifest):
    if manifest.priority is None:
        return
    lo, hi = manifest.priority
    for task in tasks:
        if task.priority is not None and not lo <= task.priority <= hi:
            f.refuse(task.nodes["priority"], "scheduling.priority",
                     "%s runs at priority %d outside the kernel build's range [%d, %d]"
                     % (task.label(), task.priority, lo, hi))
        if "ceiling" in task.nodes and task.ceiling is not None and not lo <= task.ceiling <= hi:
            f.refuse(task.nodes["ceiling"], "scheduling.ceiling",
                     "%s ceiling %d, the highest priority its threads may take, is outside the kernel build's "
                     "range [%d, %d]" % (task.label(), task.ceiling, lo, hi))


class Held:
    def __init__(self):
        self.endpoints = 0
        self.notifications = 0
        self.lines = 0
        # Capabilities past one per object: a notification's or an endpoint's badged copies.
        self.copies = 0
        # INSTANCE watches, each a capability of the arming table.
        self.watches = 0

    def add(self, other):
        self.endpoints = self.endpoints + other.endpoints
        self.notifications = self.notifications + other.notifications
        self.lines = self.lines + other.lines
        self.copies = self.copies + other.copies
        self.watches = self.watches + other.watches

    def caps(self):
        return (self.endpoints + self.notifications + self.lines + self.copies + self.watches)


def copy(held):
    made = Held()
    made.add(held)
    return made


def held_by(task):
    """What `task` is passed at its spawn."""
    held = Held()
    held.lines = len(task.lines)
    if task.serves is not None:
        held.endpoints = 1 + int(task.serves_hold)
    held.endpoints = held.endpoints + len(task.uses) + len(task.hold_uses)
    if task.watches:
        held.notifications = 1
    held.copies = len(task.watchers)
    return held


def passed_caps(task):
    return held_by(task).caps()


def kept_by_init(tasks, manifest):
    """What the init holds for life: its notification, each AMP port, every endpoint it creates for a path a
    task it starts serves, each watcher's notification, and the INSTANCE watch each task it starts may wait
    on its last incarnation's death through, all of them at once."""
    kept = Held()
    kept.notifications = 1 + len(watchers(tasks))
    kept.endpoints = manifest.amp_ports
    for task in tasks:
        if task.on_request:
            continue
        kept.watches = kept.watches + 1
        if task.serves is not None and not task.serves[0].startswith("/amp/"):
            kept.endpoints = kept.endpoints + 1 + int(task.serves_hold)
    return kept


def start_of(task):
    """What the init holds past what it keeps while it starts or restarts `task`: the badged copy of
    the init's notification and of each notification of a task that watches it, its
    lines, the copy each AMP node and each line it watches is bound through, one at a time, the
    badged copy of each endpoint a use of it is badged on, two for a bus, and that of its own standard output."""
    held = Held()
    held.lines = len(task.lines)
    held.copies = (1 + len(task.watchers) + len([badge for badge in task.use_badges.values() if badge])
                   + len(task.hold_uses) + int(task.stdout is not None))
    # The nodes come ahead of everything but the copy of the init's own.
    if task.watched_nodes:
        held.copies = max(held.copies, 2 - held.lines)
    # Its lines come first, and the copy a watched one is bound through is closed before the next.
    watched = {id(line) for lines in task.watched_lines.values() for line in lines}
    bound = [k + 1 for k, line in enumerate(task.lines) if id(line) in watched]
    if bound:
        held.copies = max(held.copies, 1 + max(bound) + 1 - len(task.lines))
    return held


def init_peak(tasks, manifest, measure):
    """(the task whose start makes `measure` of the init's holding peak, or None, that Held): what
    the init keeps for life plus the most one of its starts holds."""
    kept = kept_by_init(tasks, manifest)
    largest = None
    peak = Held()
    for task in tasks:
        if task.on_request:
            continue
        start = start_of(task)
        if measure(start) > measure(peak):
            largest = task
            peak = start
    held = copy(kept)
    held.add(peak)
    return largest, held


def status_block(task, manifest):
    """The bytes of watcher `task`'s status block, one record per task it watches, in `watches`
    order."""
    return len(task.watches) * (manifest.status_record_size or 0)


def watchers(tasks):
    """The tasks that watch, each holding a status block of its own, in table order."""
    return [task for task in tasks if task.watches]


def reserved_regions(shared):
    """The shared regions the init reserves, each one a size was admitted for."""
    return [region for region in shared.values() if region.size is not None]


def private_block(tasks, shared, manifest):
    """The bytes of the init's private block, one record per task and one per shared region, which
    holds where the region was reserved."""
    return (len(tasks) + len(reserved_regions(shared))) * (manifest.private_record_size or 0)


def init_reserved_blocks(tasks, shared, manifest):
    """Each block the init reserves at boot as (what, bytes, the figure that sizes it), in the
    order it reserves them: its private block, each watcher's status block, each shared region
    and each task's stack. A partition region is the user share's, never reserved."""
    reserved = [("the init's private block", private_block(tasks, shared, manifest),
                 "the task and shared region count")]
    for task in watchers(tasks):
        reserved.append(("%s's status block" % task.label(), status_block(task, manifest), "its `watches`"))
    for path, region in shared.items():
        if region.size is not None and not region.partition:
            reserved.append(("shared region `%s`" % path, region.size, "its `size`"))
    for task in tasks:
        if task.stack is not None and not task.on_request:
            reserved.append(("%s's stack" % task.label(), task.stack, "its `stack`"))
    return reserved


def share_seat(manifest):
    """The reservation the kernel seats in root for the partition's user share before the init runs."""
    if manifest.amp_share:
        return 1
    return 0


def init_reservations(tasks, shared, manifest):
    """The bytes of each block the init reserves at boot, in the order it reserves them."""
    return [size for what, size, figure in init_reserved_blocks(tasks, shared, manifest)]


def init_self_grants(tasks):
    """The init's self-grants: its private block and each watcher's status block."""
    return 1 + len(watchers(tasks))


def line_count(tasks):
    """The IRQ bindings of the composition: one per line a task takes."""
    return sum(len(task.lines) for task in tasks)


def domain_count(tasks, translating):
    """The memory domains of the composition: the two the kernel keeps, and on a translating board
    the init's and one per task."""
    if translating:
        return 2 + len(tasks) + 1
    return 2


def init_figures(tasks, shared, manifest, translating):
    """What the init spends, as (name, count): the most slots its capability table holds, the
    composition's endpoints, notifications, threads, tasks, IRQ bindings and domains in the kernel's
    pools, and the reservations and self-grants the init makes."""
    largest, peak = init_peak(tasks, manifest, Held.caps)
    return [
        ("cap_slots", (manifest.cap_reserved or 0) + peak.caps()),
        ("endpoints", kept_by_init(tasks, manifest).endpoints),
        ("notifications", kept_by_init(tasks, manifest).notifications),
        ("threads", len(tasks)),
        ("tasks", len(tasks)),
        ("irq_handles", line_count(tasks)),
        ("domains", domain_count(tasks, translating)),
        ("reservations", len(init_reservations(tasks, shared, manifest))),
        ("self_grants", init_self_grants(tasks)),
    ]


# Where a declaration's figures size nothing: what the kernel's pools TU takes, in
# KICKOS_SYSTEM_POOLS order (<kickos/pool_storage.h>). `tasks` and `domains` follow the declared
# tasks; every other pool is the sum of the budgets of the kind that names it.
POOL_ORDER = ("threads", "tasks", "domains", "endpoints", "notifies", "irq_bindings", "frame_runs", "ram_owners",
              "cap_slab")
# The kinds of an object a task reaches through a capability.
OBJECT_KINDS = ("endpoints", "notifications", "irq_bindings", "frame_runs")
# The kinds whose pool is no pool of the system's TU.
UNSIZED_POOLS = ("none",)
# What one ceiling bounds, for a refusal that names it.
CEILING_PROSE = {
    "threads": "thread pool, KICKOS_THREAD_SLOT_CEILING",
    "tasks": "task pool, KICKOS_TASK_SLOT_CEILING",
    "domains": "domain pool, KICKOS_SLOT_POOL_CEILING",
    "endpoints": "endpoint pool, KICKOS_SLOT_POOL_CEILING",
    "notifies": "notification pool, KICKOS_SLOT_POOL_CEILING",
    "irq_bindings": "IRQ binding pool, KICKOS_IRQ_BINDING_CEILING",
    "frame_runs": "frame-run pool, KICKOS_SLOT_POOL_CEILING",
    "ram_owners": "RAM owner table, KICKOS_SLOT_POOL_CEILING",
}


class Sizing:
    """The init's budgets and the size of every pool, by kind and by pool name."""

    def __init__(self):
        self.init = {}
        self.reserve = {}
        self.pools = {}
        # The chunks of a capability directory row: those of the widest table the system seats.
        self.cap_dir = 0

    def pool_sizes(self):
        """The pools in KICKOS_SYSTEM_POOLS order."""
        return [self.pools.get(name, 0) for name in POOL_ORDER]


class FarStdout:
    """A `stdout` that is a crossing port another node of the partition serves."""

    def __init__(self, path, port, node):
        self.path = path
        self.port = port
        self.node = node


def has_console(stdout):
    """Whether the standard output names an endpoint, on another node included."""
    return stdout is not None and stdout != "kernel"


def task_needs(task):
    """What `task` holds by kind as far as the composition states it: the least a budget of each kind may be."""
    held = held_by(task)
    endpoints = held.endpoints
    # Its own standard output takes no slot of its table, and one endpoint reached twice is one held.
    if task.stdout is not None and task.stdout[0] not in [path for path, node in task.uses]:
        endpoints = endpoints + 1
    return {"threads": 1, "endpoints": endpoints, "notifications": held.notifications,
            "irq_bindings": held.lines}


def whole_chunks(slots, manifest):
    """`slots` rounded up to the capability slab's chunk."""
    chunk = manifest.cap_chunk
    return (slots + chunk - 1) // chunk * chunk


def init_width(tasks, manifest):
    """The init's capability-table width: the reserved indices and the most it holds at once, in whole
    chunks."""
    task, peak = init_peak(tasks, manifest, Held.caps)
    return whole_chunks((manifest.cap_reserved or 0) + peak.caps(), manifest)


def default_slots(task, manifest):
    """The slots of `task`'s capability table where no `caps` states them: the reserved indices, one for
    each object its budgets allow and one for each capability it is passed, in whole chunks, up to the
    widest table."""
    objects = sum(task.budgets.get(key, 0) for key in OBJECT_KINDS)
    slots = whole_chunks((manifest.cap_reserved or 0) + objects + passed_caps(task), manifest)
    if manifest.cap_width_max is not None:
        slots = min(slots, manifest.cap_width_max)
    return slots


def check_caps(f, task, manifest, stated):
    """The slots of `task`'s capability table, its CAP_SLOTS budget: as it states them, else as the
    composition does (`stated`), else default_slots, in whole chunks. Its other budgets are set."""
    slots, node = default_slots(task, manifest), task.node
    if task.caps is not None:
        slots, node = task.caps
    elif stated is not None:
        slots, node = stated
    slots = whole_chunks(max(slots, 1), manifest)
    if manifest.cap_width_max is not None and slots > manifest.cap_width_max:
        f.refuse(node, "supply.cap-width",
                 "%s takes a capability table of %d slots, past the widest one, %d"
                 % (task.label(), slots, manifest.cap_width_max))
    caps = passed_caps(task)
    if (manifest.cap_reserved or 0) + caps > slots:
        f.refuse(node, "supply.cap-width",
                 "%s takes a capability table of %d slots, and is passed %d capabilities "
                 "above the %d reserved indices%s"
                 % (task.label(), slots, caps, manifest.cap_reserved or 0, watched_lines_prose(task)))
    return slots


def init_budgets(tasks, shared, manifest, translating, rounded):
    """The init's figure of each charged kind: what it holds at its peak, its one thread, every block
    it reserves and the partition's share where the kernel seats it in root's own table; the build's
    default for a kind the composition cannot price."""
    figures = {}
    for kind in manifest.budgets:
        if kind.charged():
            figures[kind.key] = 0
    figures["threads"] = 1
    # A line the init still holds also holds the notification its task binds to it before the
    # init lets the line go.
    for key, measure in (("endpoints", lambda held: held.endpoints),
                         ("notifications", lambda held: held.notifications + held.lines),
                         ("irq_bindings", lambda held: held.lines)):
        task, peak = init_peak(tasks, manifest, measure)
        figures[key] = measure(peak)
    if manifest.cap_chunk is not None:
        figures["cap_slots"] = init_width(tasks, manifest)
    reserved = init_reservations(tasks, shared, manifest)
    blocks = len(reserved)
    sizes = sum(rounded(want) for want in reserved if want)
    if not translating and manifest.amp_share:
        blocks = blocks + share_seat(manifest)
        sizes = sizes + manifest.amp_share
    figures["ram_blocks"] = blocks
    figures["ram_bytes"] = sizes
    for kind in manifest.budgets:
        if kind.key == "pages" and kind.charged():
            figures["pages"] = kind.default
    return {key: value for key, value in figures.items() if key in charged_keys(manifest)}


def charged_keys(manifest):
    return [kind.key for kind in manifest.budgets if kind.charged()]


def check_budget_kinds(f, stated, what, manifest):
    """Each kind `stated` names is one of the kernel build's."""
    known = [kind.key for kind in manifest.budgets]
    for name, (figure, node) in stated.items():
        if name not in known:
            f.refuse(node, "supply.budget-kind",
                     "%s names budget `%s`, and the kernel build's kinds are %s" % (what, name, ", ".join(known)))


def check_budgets(f, root, tasks, shared, manifest, translating, defaults, cap_slots, reserve, rounded, stdout,
                  dma):
    """Each task's budgets, the init's and the pools they size, every pool past its type ceiling
    refused. `rounded` is the bytes the kernel records a reservation of a want at."""
    sizing = Sizing()
    check_budget_kinds(f, defaults, "the composition's `budgets`", manifest)
    check_budget_kinds(f, reserve, "the composition's `reserve`", manifest)
    for stated, what in [(defaults, "the composition's `budgets`")] + [(task.stated, task.label()) for task in tasks]:
        if "cap_slots" in stated:
            f.refuse(stated["cap_slots"][1], "supply.budget-kind",
                     "%s names budget `cap_slots`, which a task states as `caps: N`" % what)
    for task in tasks:
        check_budget_kinds(f, task.stated, task.label(), manifest)
        needs = task_needs(task)
        for kind in manifest.budgets:
            if not kind.charged():
                continue
            if kind.key == "cap_slots":
                continue
            need = needs.get(kind.key, 0)
            if kind.key in task.stated:
                figure, node = task.stated[kind.key]
                if figure < need:
                    f.refuse(node, "supply.budget",
                             "%s states a %s budget of %d, and it holds %d of them by its composition"
                             % (task.label(), kind.key, figure, need))
                task.budgets[kind.key] = figure
                continue
            figure = kind.default
            if kind.key in defaults:
                figure = defaults[kind.key][0]
            task.budgets[kind.key] = max(figure, need)
        if "cap_slots" in charged_keys(manifest) and manifest.cap_chunk is not None:
            task.budgets["cap_slots"] = check_caps(f, task, manifest, cap_slots)
    sizing.init = init_budgets(tasks, shared, manifest, translating, rounded)
    sizing.reserve = {name: figure for name, (figure, node) in reserve.items() if name in charged_keys(manifest)}
    if "cap_slots" in sizing.reserve and manifest.cap_chunk is not None:
        sizing.reserve["cap_slots"] = whole_chunks(sizing.reserve["cap_slots"], manifest)
    for kind in manifest.budgets:
        if not kind.charged() or kind.pool in UNSIZED_POOLS:
            continue
        total = sizing.init.get(kind.key, 0) + sizing.reserve.get(kind.key, 0)
        total = total + sum(task.budgets.get(kind.key, 0) for task in tasks)
        if kind.pool not in POOL_ORDER:
            f.refuse(root, "supply.pool",
                     "budget `%s` sizes pool `%s`, which no system's pools TU holds" % (kind.key, kind.pool))
            continue
        if kind.key == "endpoints" and has_console(stdout):
            # The kernel's standard output keeps its endpoint once every task has closed it, and no
            # budget pays for it.
            total = total + 1
        sizing.pools[kind.pool] = sizing.pools.get(kind.pool, 0) + total
    if translating and dma:
        # The kernel's own run per block, which no budget pays for.
        sizing.pools["frame_runs"] = sizing.pools.get("frame_runs", 0) + len(dma)
    kernel = manifest.kernel_cores or 1
    sizing.pools["tasks"] = kernel + 1 + len(tasks)
    if translating:
        # Two the kernel keeps, root's, and for each task its own and two spaces of tasks already
        # dead that it may still hold: the one it borrows its block from and the one its
        # windows map.
        sizing.pools["domains"] = 3 + 3 * len(tasks)
    else:
        # A task started on request may get a block from its creator. The kernel keeps two for good
        # and takes no pool with none left to hand out.
        sizing.pools["domains"] = 2 + max(1, len([task for task in tasks if task.on_request]))
    if manifest.cap_chunk is not None:
        widest = max([sizing.init.get("cap_slots", 0)] + [task.budgets.get("cap_slots", 0) for task in tasks])
        if manifest.cap_width_max is not None:
            widest = min(widest, manifest.cap_width_max)
        sizing.cap_dir = widest // manifest.cap_chunk
    for name in POOL_ORDER:
        ceiling = manifest.ceilings.get(name)
        if ceiling is not None and sizing.pools.get(name, 0) > ceiling:
            f.refuse(stating(root, name, tasks, defaults, reserve, manifest), "supply.ceiling",
                     "the composition's budgets size the %s to %d, past its type ceiling %d (the %s)"
                     % (name.replace("_", " "), sizing.pools[name], ceiling, CEILING_PROSE[name]))
    return sizing


def stating(root, pool, tasks, defaults, reserve, manifest):
    """The node of the composition that states a budget sizing `pool`: the reserve's, else the
    composition's defaults', else the first task's that states one; `root` where none does."""
    keys = [kind.key for kind in manifest.budgets if kind.pool == pool]
    for stated in [reserve, defaults] + [task.stated for task in tasks]:
        for key in keys:
            if key in stated:
                return stated[key][1]
    return root


def check_supply(f, root, tasks, shared, chip, cluster, manifest, translating, region_size, defaults, cap_slots,
                 reserve, stdout, dma):
    def rounded(want):
        if translating:
            return region_size(want, chip, cluster, manifest)
        return ram_size(want, manifest)

    sizing = check_budgets(f, root, tasks, shared, manifest, translating, defaults, cap_slots, reserve, rounded,
                           stdout, dma)
    bound = manifest.pools.get("KICKOS_MAX_SPAWN_GRANTS")
    for task in tasks:
        caps = passed_caps(task)
        if bound is not None and caps > bound:
            f.refuse(task.node, "supply.spawn-grants",
                     "%s is spawned with %d capabilities, and one spawn delegates at most %d, so "
                     "KICKOS_MAX_SPAWN_GRANTS would have to grow%s"
                     % (task.label(), caps, bound, watched_lines_prose(task)))
        check_stack(f, task, manifest)
        check_args(f, task, manifest)

    for region in shared.values():
        if region.size is None:
            continue
        rounded = region_size(region.size, chip, cluster, manifest)
        if rounded > U32:
            f.refuse(region.size_node, "supply.size",
                     "shared region `%s` rounds up to 0x%X bytes, past the 32 bits the table carries a "
                     "region's size in" % (region.path, rounded))

    reserved = init_reservations(tasks, shared, manifest)
    if translating:
        check_ranges(f, root, tasks, reserved, manifest, dma)
        return sizing
    windows = init_self_grants(tasks)
    if manifest.free_regions is not None and windows > manifest.free_regions:
        f.refuse(root, "supply.init-windows",
                 "the init self-grants %d regions, its private block and each watcher's status block, "
                 "and root's region set, KICKOS_MPU_MAX_REGIONS less its static regions and its "
                 "stack, holds %d more" % (windows, manifest.free_regions))
    check_arena(f, root, shared, tasks, chip, cluster, manifest, dma)
    return sizing


def pool_blocks(tasks, shared, manifest):
    """The bytes of each block a translating boot is sure to take from the frame pool beside the DMA blocks:
    root's stack and the init's reservations."""
    return [size for what, size, figure in arena_blocks(tasks, shared, manifest)[1:] if size]


def watched_lines_prose(task):
    """What a refusal adds for a task a watch gave several lines, which its `lines` could name fewer of."""
    given = [line for line in task.lines if line.watch is not None]
    if len(given) < 2:
        return ""
    return "; a watched device gives it every line, %d here: name the ones it takes in its `lines`" % len(given)


def check_ranges(f, root, tasks, reserved, manifest, dma):
    """Each address space's range records on a translating board: the init's, its image, its stack
    and every reservation, a self-grant taking none of its own, and each task's own."""
    ranges = manifest.pools.get("KICKOS_ASPACE_RANGES")
    if ranges is None:
        return
    seat = share_seat(manifest)
    init = IMAGE_RANGES + 1 + len(reserved) + seat
    if init > ranges:
        f.refuse(root, "supply.ranges",
                 "the init's address space holds %d ranges, its image's %d, its stack's, %d for the "
                 "partition's user share the kernel seats in root, and one per reservation, its private "
                 "block, each watcher's status block, each shared region and each stack, "
                 "and a space holds %d, so KICKOS_ASPACE_RANGES would have to grow"
                 % (init, IMAGE_RANGES, seat, ranges))
    for task in tasks:
        held = space_of(task) + len([block for block in dma for grant in task.grants if grant.path == block.path])
        if held > ranges:
            f.refuse(task.node, "supply.ranges",
                     "%s's address space holds %d ranges, its image's %d, its data, each thread's stack, "
                     "one per window and one per device's DMA block, and a space holds %d, so KICKOS_ASPACE_RANGES would have to grow"
                     % (task.label(), held, IMAGE_RANGES, ranges))


def space_of(task):
    """The range records `task`'s own address space holds."""
    # The entry's stack is its data mapping; every other thread of its budget takes a stack.
    threads = task.budgets.get("threads", 1)
    held = IMAGE_RANGES + 1 + max(threads - 1, 0) + len(task.grants) + len(task.maps)
    if task.watches:
        held = held + 1
    return held


def check_stack(f, task, manifest):
    if task.stack is None:
        return
    floor = manifest.min_stack
    if floor is not None and task.stack < floor:
        f.refuse(task.nodes.get("stack", task.node), "supply.stack",
                 "%s has a %d-byte stack, below the %d bytes, KICKOS_MIN_STACK_SIZE, a thread's exit "
                 "needs" % (task.label(), task.stack, floor))
    align = manifest.stack_align
    if align and task.stack % align:
        f.refuse(task.nodes.get("stack", task.node), "supply.stack",
                 "%s has a %d-byte stack, which a spawn refuses unless it is a multiple of %d, "
                 "KICKOS_STACK_ALIGN" % (task.label(), task.stack, align))


def argv_of(task):
    """The argv a program task's `main` takes: its name, then its `args`."""
    return [task.name or ""] + task.args


def argv_bytes(argv):
    """The bytes of `argv`'s strings, each final NUL included, as the kernel counts them."""
    return sum(len(text.encode("utf-8")) + 1 for text in argv)


def argv_block(task, manifest):
    """The bytes the kernel takes off the top of `task`'s stack for its argv: struct kos_task_args
    (<kickos/sys/abi.h>), its null-terminated vector and its strings, rounded to a stack's alignment."""
    argv = argv_of(task)
    word = ADDRESS_BITS[manifest.arch] // 8
    raw = (ARGS_HEAD_WORDS + len(argv) + 1) * word + argv_bytes(argv)
    align = manifest.stack_align or 1
    return (raw + align - 1) // align * align


def check_args(f, task, manifest):
    if not task.args:
        return
    argv = argv_of(task)
    for held, knob, counted in (
            (len(argv), "KICKOS_MAX_ARGC", "strings, its name the first"),
            (argv_bytes(argv), "KICKOS_ARGV_MAX", "bytes, its name and the NUL of each string counted")):
        bound = manifest.pools.get(knob)
        if bound is not None and held > bound:
            f.refuse(task.nodes["args"], "supply.args",
                     "%s has an argv of %d %s, and the kernel copies at most %d, so %s would have to grow"
                     % (task.label(), held, counted, bound, knob))


def arena_blocks(tasks, shared, manifest):
    """Each block arch_ram_alloc places in the arena as (what, bytes, the figure that sizes it): the
    boot stacks, then the init's reservations in the order it makes them."""
    blocks = [("idle's boot stack", manifest.idle_stack, "KICKOS_IDLE_STACK_SIZE"),
              ("root's boot stack", manifest.root_stack, "KICKOS_ROOT_STACK_SIZE")]
    blocks.extend(init_reserved_blocks(tasks, shared, manifest))
    return blocks


def task_ranges(tasks, manifest):
    """Each task's range of the arena, its RAM_BYTES budget, as (declaration, task, bytes, alignment) in
    the order the boot carves them, from the top of the arena down (ram_ranges_carve)."""
    ranges = []
    for decl, task in enumerate(tasks):
        size = range_size(task.budgets.get("ram_bytes", 0), manifest)
        if size:
            ranges.append((decl, task, size, range_align(size, manifest)))
    return sorted(ranges, key=lambda entry: -entry[3])


class Carve:
    """One piece the boot carves off the top of the arena: a task's range or a device's DMA block."""

    def __init__(self, tag, what, field, size, align, node):
        # What names it in the emitted asserts, whose it is, and the composition's field stating it.
        self.tag = tag
        self.what = what
        self.field = field
        self.size = size
        self.align = align
        self.node = node


def carves(tasks, manifest, dma):
    """Every Carve in the order ram_ranges_carve takes them: the largest alignment first, and on one
    alignment the tasks' ranges ahead of the DMA blocks."""
    pieces = [Carve(str(decl), task.label(), "ram_bytes", size, align, task.stated.get("ram_bytes", (0, task.node))[1])
              for decl, task, size, align in task_ranges(tasks, manifest)]
    pieces.extend(Carve("dma%d" % k, "device `%s`" % block.path, "dma", block.size, block.align, block.node)
                  for k, block in enumerate(dma))
    return sorted(pieces, key=lambda piece: -piece.align)


def check_arena(f, root, shared, tasks, chip, cluster, manifest, dma):
    """Replays arch_ram_carve and arch_ram_alloc over the arena entry."""
    blocks = [size for what, size, figure in arena_blocks(tasks, shared, manifest)]
    ranges = carves(tasks, manifest, dma)
    aside = ", ".join("%s 0x%X" % (piece.what, piece.size) for piece in ranges)
    rules = {"ram_bytes": "supply.ram-bytes", "dma": "supply.dma"}
    for view, (base, size) in sorted(chip.arena.items(), key=lambda item: str(item[0])):
        if cluster is not None and view != cluster:
            continue
        where = "the host-placed arena"
        if base is None:
            base = 0
        else:
            where = "the arena at 0x%X" % base
        line = chip.arena_line.get(view)
        aside_at = RangeModel(base, base + size, line)
        for piece in ranges:
            if aside_at.carve(piece.size, piece.align) is None:
                f.refuse(piece.node, rules[piece.field],
                         "%s sets 0x%X bytes aside with its `%s` on 0x%X, and %s holds 0x%X, "
                         "0x%X of them left below what is set aside before it; in all: %s"
                         % (piece.what, piece.size, piece.field, piece.align, where, size, aside_at.top - base, aside))
                return
        top = aside_at.top
        arena = ArenaModel(base, line)
        for want in blocks:
            if not want:
                continue
            arena.place(ram_size(want, manifest), ram_align(want, manifest))
        cursor = arena.cursor
        if cursor > top:
            beside = ""
            if ranges:
                beside = ", 0x%X of them set aside with `ram_bytes` and `dma`: %s" % (base + size - top, aside)
            f.refuse(root, "supply.arena",
                     "the composition carves 0x%X bytes from %s, its boot stacks, the init's "
                     "private block, the watchers' status blocks, shared regions and stacks, each rounded "
                     "and aligned as the allocator places them, and the arena holds 0x%X%s"
                     % (cursor - base, where, size, beside))
            break


def check_scheduling(f, tasks, served, stdout, manifest):
    kernel = manifest.kernel_cores
    for task in tasks:
        for core, node in task.cores:
            if kernel is not None and core >= kernel:
                f.refuse(node, "scheduling.core",
                         "%s declares core %d, and the kernel build schedules %d core(s), 0 to %d"
                         % (task.label(), core, kernel, kernel - 1))
        if task.lines and len(task.cores) != 1 and kernel is not None and kernel > 1:
            f.refuse(task.lines[0].node, "scheduling.line-core",
                     "%s takes a line on a build of %d kernel cores, so its `cores` names one, on which "
                     "its line is claimed and waited on" % (task.label(), kernel))
    if has_console(stdout) and not isinstance(stdout, FarStdout) and not stdout.on_request:
        check_console_place(f, served, stdout)


def check_console_place(f, served, console):
    """The init starts nothing below the console until it serves (system/init/compose/walk.cc, scan), so each server
    the console may wait for first, through others too, comes before it."""
    reached = [console]
    for task in reached:
        used = list(task.uses)
        if task.stdout is not None:
            used.append(task.stdout)
        for path, node in used:
            server = served.get(path)
            if server is None or server in reached or server.on_request or path.startswith("/amp/"):
                continue
            if server.index > console.index:
                f.refuse(node, "scheduling.stdout-order",
                         "%s uses `%s`, which %s serves below %s: the init starts nothing below the task that serves "
                         "`stdout` until that one receives, which may be waiting for `%s`"
                         % (task.label(), path, server.label(), console.label(), path))
            else:
                reached.append(server)
