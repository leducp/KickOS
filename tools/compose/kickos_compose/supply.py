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


def check_drivers(f, tasks, manifest, chip, board):
    for task in tasks:
        task.catalogue = None
        if task.driver is None:
            continue
        what = task.label()
        driver = manifest.drivers.get(task.driver)
        if driver is None:
            listed = "lists none"
            if manifest.drivers:
                listed = "lists %s" % ", ".join(sorted(manifest.drivers))
            f.refuse(task.nodes["driver"], "name.driver-unknown",
                     "%s runs driver `%s`, which the kernel build's catalogue does not list; it %s"
                     % (what, task.driver, listed))
            continue
        task.catalogue = driver
        bound = [name for name, key in task.line_names]
        for name, key in task.line_names:
            if name not in driver.lines:
                f.refuse(key, "driver.line-role",
                         "%s binds line `%s`, which is no line role of driver `%s`; its roles are %s"
                         % (what, name, task.driver, roles_prose(driver.lines)))
        for held in task.lines:
            named = held.path.split("/")[-1]
            if held.name in held.device_lines and held.name != named:
                f.refuse(held.node, "driver.line-name",
                         "%s binds line role `%s` of driver `%s` to `%s`, and its device names a line `%s`, the "
                         "line that role is named for" % (what, held.name, task.driver, held.path, held.name))
        for role in driver.lines:
            if role not in bound:
                f.refuse(task.nodes.get("lines", task.node), "driver.line-role",
                         "%s leaves line role `%s` of driver `%s` unbound" % (what, role, task.driver))
        if driver.chip_selects and len(task.grants) == task.device_count >= len(driver.windows):
            check_chip_select_ports(f, task, driver, chip, board)
        elif task.device_count != len(driver.windows):
            f.refuse(task.nodes.get("devices", task.node), "driver.window-role",
                     "%s grants %d device(s), and driver `%s` binds its devices in order to its window "
                     "roles, %s" % (what, task.device_count, task.driver, roles_prose(driver.windows)))
        if driver.device is not None and task.grants and task.grants[0].path != driver.device:
            f.refuse(task.grants[0].node, "driver.device",
                     "%s binds `%s` to window role `%s` of driver `%s`, which drives `%s` and no other device"
                     % (what, task.grants[0].path, driver.windows[0], task.driver, driver.device))
        for held in task.grants:
            if held.space == "port":
                f.refuse(held.node, "driver.port-window",
                         "%s binds port range `%s` to a window role of driver `%s`, and a driver's "
                         "descriptor takes every window role as a device window, no descriptor stating a "
                         "port kind" % (what, held.path, task.driver))
        if "authority" in task.nodes:
            f.refuse(task.nodes["authority"], "driver.authority",
                     "%s runs driver `%s`, whose threads take the authority its descriptor states, so it "
                     "declares no `authority`" % (what, task.driver))
        if task.restart_max and manifest.fault_isolation is False:
            f.refuse(task.nodes["restart"], "restart.no-isolation",
                     "%s runs driver `%s` with a `restart`, and on a kernel build without fault isolation a "
                     "failing driver thread's trap ends the system, so it never dies alone" % (what, task.driver))


def check_chip_select_ports(f, task, driver, chip, board):
    """The devices of a driver that drives the chip selects of its bus: its window roles, then the port of
    each chip select of the first board device over the first of them, in any order."""
    if chip is None or board is None:
        return
    rows = [row for row in board.devices if row.path == task.grants[0].path]
    ports = {}
    for row in rows[:1]:
        for pin in row.select_pins():
            ports.setdefault(chip.gpio_window(pin), pin)
    held = task.grants[len(driver.windows):]
    for path, pin in ports.items():
        if path not in [grant.path for grant in held]:
            f.refuse(task.nodes.get("devices", task.node), "driver.window-role",
                     "%s runs driver `%s`, which drives chip select `%s` of board device `%s`, and lacks `%s`, the "
                     "port that pin is on" % (task.label(), task.driver, pin, rows[0].name, path))
    for grant in held:
        if grant.path not in ports:
            f.refuse(grant.node, "driver.window-role",
                     "%s runs driver `%s` with `%s`, and no chip select of its bus is there"
                     % (task.label(), task.driver, grant.path))


def roles_prose(roles):
    if not roles:
        return "none"
    return ", ".join("`%s`" % role for role in roles)


def threads_of(task, manifest):
    if task.driver is None:
        held = held_by(task)
        return [(task.name, task.priority, task.stack,
                 held.endpoints + held.notifications + held.lines + held.copies)]
    if task.catalogue is None:
        return []
    threads = []
    for (name, offset, stack), caps in zip(task.catalogue.threads, task.catalogue.caps):
        if not threads and caps is not None:
            caps = caps + len(task.watchers)
        priority = None
        if task.priority is not None:
            priority = task.priority + offset
        if stack == "default":
            stack = manifest.user_stack
        threads.append((name, priority, stack, caps))
    return threads


def staged_for(task):
    """The capabilities the init prepares to start a driver: its entry thread's whole layout, its
    lines included, and the signal of each task that watches it, in a task of its own as inside
    another."""
    if task.catalogue is None:
        return 0
    return len(task.catalogue.entry) + len(task.watchers)


def check_priorities(f, tasks, manifest):
    if manifest.priority is None:
        return
    lo, hi = manifest.priority
    for task in tasks:
        for name, priority, stack, caps in threads_of(task, manifest):
            if priority is None:
                continue
            thread = ""
            if task.driver is not None:
                thread = ", its thread `%s` at %d," % (name, priority)
            if not lo <= priority <= hi:
                f.refuse(task.nodes["priority"], "scheduling.priority",
                         "%s runs at priority %d%s outside the kernel build's range [%d, %d]"
                         % (task.label(), task.priority, thread, lo, hi))
                break
        if task.hosted is not None:
            host = task.hosted
            ceiling = host.ceiling
            if ceiling is None:
                ceiling = host.priority
            run = [priority for name, priority, stack, caps in threads_of(task, manifest) if priority is not None]
            if run and ceiling is not None and max(run) > ceiling:
                f.refuse(task.nodes["priority"], "scheduling.hosted",
                         "%s runs a thread at priority %d, and a driver inside a task runs within that task's "
                         "ceiling %d" % (task.label(), max(run), ceiling))
        if task.ceiling is not None and not lo <= task.ceiling <= hi:
            f.refuse(task.nodes["ceiling"], "scheduling.ceiling",
                     "%s ceiling %d, the highest priority its threads may take, is outside the kernel build's "
                     "range [%d, %d]; the usual value is its top, %d" % (task.label(), task.ceiling, lo, hi, hi))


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


def own_tasks(tasks):
    """The tasks of their own, a driver listed under a task's `drivers` being its host's threads."""
    return [task for task in tasks if task.hosted is None]


def copy(held):
    made = Held()
    made.add(held)
    return made


def host_endpoints(driver):
    """The endpoints a task is passed for a driver it runs."""
    if driver.catalogue is None:
        return 1
    return driver.catalogue.endpoints


def held_by(task):
    held = Held()
    held.lines = len(task.lines)
    if task.catalogue is not None:
        held.endpoints = task.catalogue.endpoints
        held.notifications = task.catalogue.notifications
        return held
    if task.driver is not None:
        return held
    if task.serves is not None:
        held.endpoints = 1
    # Its spawn passes it the endpoint of each driver it runs.
    held.endpoints = (held.endpoints + len(task.uses) + len(task.bus_uses)
                      + sum(host_endpoints(other) for other in task.hosts))
    if task.watches:
        held.notifications = 1
    held.copies = len(task.watchers)
    return held


def kept_by_init(tasks, manifest):
    """What the init holds for life: its notification, each AMP port, every endpoint it creates for a path a task it starts serves, a console driver's
    included, each watcher's notification, and the INSTANCE watch each task it starts may wait on its
    last incarnation's death through, all of them at once."""
    kept = Held()
    kept.notifications = 1
    kept.endpoints = manifest.amp_ports
    kept.watches = len([task for task in own_tasks(tasks) if not task.on_request])
    for task in tasks:
        if task.catalogue is not None:
            if not task.on_request:
                kept.endpoints = kept.endpoints + task.catalogue.endpoints
        elif task.driver is None:
            if task.serves is not None and not task.serves[0].startswith("/amp/") and not task.on_request:
                kept.endpoints = kept.endpoints + 1
            if task.watches:
                kept.notifications = kept.notifications + 1
    return kept


def start_of(task):
    """What the init holds past what it keeps while it starts or restarts `task`: the badged copy of
    the init's notification and of each notification of a task that watches it, and for a user task its
    lines, the copy each line it watches is bound through, one at a time, and the badged copy of
    each endpoint a use of it is badged on, two for a bus; for a driver, its lines, its notification with its doorbell
    copy, and the copy each line is bound through, one at a time. The init never starts a driver
    inside a task."""
    held = Held()
    if task.hosted is not None:
        return held
    held.copies = 1 + len(task.watchers)
    held.lines = len(task.lines)
    if task.catalogue is None:
        held.copies = held.copies + len([badge for badge in task.use_badges.values() if badge]) + len(task.bus_uses)
        # Its lines come first, and the copy a watched one is bound through is closed before the next.
        watched = {id(line) for lines in task.watched_lines.values() for line in lines}
        bound = [k + 1 for k, line in enumerate(task.lines) if id(line) in watched]
        if bound:
            held.copies = max(held.copies, 1 + max(bound) + 1 - len(task.lines))
        return held
    if task.catalogue.notifications:
        held.notifications = task.catalogue.notifications
        if "doorbell" in task.catalogue.entry:
            held.copies = held.copies + 1
        if task.lines:
            held.copies = held.copies + 1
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


def thread_count(tasks, manifest):
    return sum(len(threads_of(task, manifest)) for task in tasks)


def notification_count(tasks, manifest):
    """The init's notification, each watcher's and each driver's catalogue notifications."""
    notifications = kept_by_init(tasks, manifest).notifications
    for task in tasks:
        if task.catalogue is not None:
            notifications = notifications + task.catalogue.notifications
    return notifications


def init_reserved_blocks(tasks, shared, manifest):
    """Each block the init reserves at boot as (what, bytes, the figure that sizes it), in the
    order it reserves them: its private block, each watcher's status block, each shared region,
    each ring block and, where the thread pointer is not SP masked, each user task's stack. A
    partition region is the user share's, never reserved."""
    reserved = [("the init's private block", private_block(tasks, shared, manifest),
                 "the task and shared region count")]
    for task in watchers(tasks):
        reserved.append(("%s's status block" % task.label(), status_block(task, manifest), "its `watches`"))
    for path, region in shared.items():
        if region.size is not None and not region.partition:
            reserved.append(("shared region `%s`" % path, region.size, "its `size`"))
    for task in tasks:
        if ring_block(task) is not None:
            reserved.append(("%s's ring block" % task.label(), ring_block(task),
                             "driver `%s`'s BLOCK" % task.driver))
    if manifest.stack_stride is None:
        for task in tasks:
            if task.entry and task.stack is not None and not task.on_request:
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
    """The init's self-grants: its private block, each watcher's status block and each ring block."""
    return 1 + len(watchers(tasks)) + len([task for task in tasks if ring_block(task) is not None])


def line_count(tasks):
    """The IRQ bindings of the composition: one per line a task takes."""
    return sum(len(task.lines) for task in tasks)


def domain_count(tasks, translating):
    """The memory domains of the composition: the two the kernel keeps, and on a translating board
    the init's and one per task, on a region board one per ring block."""
    if translating:
        return 2 + len(own_tasks(tasks)) + 1
    return 2 + len([task for task in tasks if ring_block(task) is not None])


def init_figures(tasks, shared, manifest, translating):
    """What the init spends, as (name, count): the most slots its capability table holds, the
    composition's endpoints, notifications, threads, tasks, IRQ bindings and domains in the kernel's
    pools, and the reservations and self-grants the init makes."""
    largest, peak = init_peak(tasks, manifest, Held.caps)
    return [
        ("cap_slots", (manifest.cap_reserved or 0) + peak.caps()),
        ("endpoints", kept_by_init(tasks, manifest).endpoints),
        ("notifications", notification_count(tasks, manifest)),
        ("threads", thread_count(tasks, manifest)),
        ("tasks", len(own_tasks(tasks))),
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


def takes_console(task, stdout):
    """Whether the console is handed to `task`: the one `stdout` names, or a driver that can take the
    console, started on request."""
    if task.driver is None:
        return task is stdout
    driver = task.catalogue
    return driver is not None and driver.console and (task.on_request or task is stdout)


def has_console(tasks, stdout):
    """Whether the standard output may name an endpoint: the one `stdout` names, on another node
    included, or that of a console driver started on request."""
    if stdout is not None and stdout != "kernel":
        return True
    return any(task.on_request and takes_console(task, stdout) for task in tasks)


def task_needs(task, manifest):
    """What `task` holds by kind as far as the composition states it, the drivers it runs as its
    threads included: the least a budget of each kind may be."""
    held = held_by(task)
    threads = len(threads_of(task, manifest))
    for other in task.hosts:
        driver = held_by(other)
        driver.endpoints = 0
        held.add(driver)
        threads = threads + len(threads_of(other, manifest))
    return {"threads": threads, "endpoints": held.endpoints, "notifications": held.notifications,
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


def default_width(manifest):
    """The width a declaration's threads take where no `caps` states one: a full grant list above the
    reserved indices, in whole chunks."""
    grants = manifest.pools.get("KICKOS_MAX_SPAWN_GRANTS", 0)
    return whole_chunks((manifest.cap_reserved or 0) + grants, manifest)


def check_caps(f, task, tasks, manifest, cap_defaults):
    """`task`'s capability-table width and its CAP_SLOTS budget, the sum of the widths of its live
    threads: each as stated, else the composition's default, else default_width and a table of that
    width for each thread of its THREADS budget, both in whole chunks."""
    width, node = default_width(manifest), task.node
    if "width" in task.caps:
        width, node = task.caps["width"]
    elif "width" in cap_defaults:
        width, node = cap_defaults["width"]
    width = whole_chunks(max(width, 1), manifest)
    if manifest.cap_width_max is not None and width > manifest.cap_width_max:
        f.refuse(node, "supply.cap-width",
                 "%s takes capability tables %d slots wide, past the widest one thread seats, %d"
                 % (task.label(), width, manifest.cap_width_max))
    runs = threads_of(task, manifest)
    for other in task.hosts:
        runs = runs + threads_of(other, manifest)
    for name, priority, stack, caps in runs:
        need = (manifest.cap_reserved or 0) + (caps or 0)
        if need > width:
            f.refuse(node, "supply.cap-width",
                     "%s takes capability tables %d slots wide, and its thread `%s` is passed %d capabilities "
                     "above the %d reserved indices%s"
                     % (task.label(), width, name, caps, manifest.cap_reserved or 0, watched_lines_prose(task)))
    # The entry thread also holds, until the driver's threads have taken theirs, the driver's whole layout.
    staged = staged_for(task)
    for other in task.hosts:
        # Its endpoints are the task's own already, and each line is bound through one more copy.
        staged = max(staged, runs[0][3] + staged_for(other) - host_endpoints(other) + int(bool(other.lines)))
    if (manifest.cap_reserved or 0) + staged > width:
        f.refuse(node, "supply.cap-width",
                 "%s takes capability tables %d slots wide, and its entry thread holds %d capabilities above the "
                 "%d reserved indices while its driver starts" % (task.label(), width, staged, manifest.cap_reserved or 0))
    task.cap_width = width
    least = width * max(1, len(runs))
    if "slots" in task.caps:
        slots, node = task.caps["slots"]
        slots = whole_chunks(slots, manifest)
        if slots < least:
            f.refuse(node, "supply.budget",
                     "%s states %d capability slots, and its %d threads at its width %d take %d"
                     % (task.label(), slots, max(1, len(runs)), width, least))
        return slots
    if "slots" in cap_defaults:
        return max(whole_chunks(cap_defaults["slots"][0], manifest), least)
    return max(width * task.budgets.get("threads", 1), least)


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


def check_budgets(f, root, tasks, shared, manifest, translating, defaults, cap_defaults, reserve, rounded, stdout,
                  dma):
    """Each task's budgets, the init's and the pools they size, every pool past its type ceiling
    refused. `rounded` is the bytes the kernel records a reservation of a want at."""
    sizing = Sizing()
    check_budget_kinds(f, defaults, "the composition's `budgets`", manifest)
    check_budget_kinds(f, reserve, "the composition's `reserve`", manifest)
    own = own_tasks(tasks)
    for stated, what in [(defaults, "the composition's `budgets`")] + [(task.stated, task.label()) for task in own]:
        if "cap_slots" in stated:
            f.refuse(stated["cap_slots"][1], "supply.budget-kind",
                     "%s names budget `cap_slots`, which a task states as `caps: { slots: N }`" % what)
    for task in own:
        check_budget_kinds(f, task.stated, task.label(), manifest)
        needs = task_needs(task, manifest)
        for kind in manifest.budgets:
            if not kind.charged():
                continue
            if kind.key == "cap_slots":
                if manifest.cap_chunk is not None:
                    task.budgets[kind.key] = check_caps(f, task, tasks, manifest, cap_defaults)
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
            if kind.key == "threads" and task.driver is not None:
                figure = need
            elif kind.key in defaults:
                figure = defaults[kind.key][0]
            task.budgets[kind.key] = max(figure, need)
    sizing.init = init_budgets(tasks, shared, manifest, translating, rounded)
    sizing.reserve = {name: figure for name, (figure, node) in reserve.items() if name in charged_keys(manifest)}
    if "cap_slots" in sizing.reserve and manifest.cap_chunk is not None:
        sizing.reserve["cap_slots"] = whole_chunks(sizing.reserve["cap_slots"], manifest)
    for kind in manifest.budgets:
        if not kind.charged() or kind.pool in UNSIZED_POOLS:
            continue
        total = sizing.init.get(kind.key, 0) + sizing.reserve.get(kind.key, 0)
        total = total + sum(task.budgets.get(kind.key, 0) for task in own)
        if kind.pool not in POOL_ORDER:
            f.refuse(root, "supply.pool",
                     "budget `%s` sizes pool `%s`, which no system's pools TU holds" % (kind.key, kind.pool))
            continue
        if kind.key == "endpoints" and has_console(tasks, stdout):
            # The kernel's standard output keeps its endpoint once every task has closed it, and no
            # budget pays for it.
            total = total + 1
        sizing.pools[kind.pool] = sizing.pools.get(kind.pool, 0) + total
    if translating and dma:
        # The kernel's own run per block, which no budget pays for.
        sizing.pools["frame_runs"] = sizing.pools.get("frame_runs", 0) + len(dma)
    kernel = manifest.kernel_cores or 1
    sizing.pools["tasks"] = kernel + 1 + len(own)
    if translating:
        # Two the kernel keeps, root's, and for each task its own and two spaces of tasks already
        # dead that it may still hold: the one it borrows its block from and the one its entry
        # thread's windows map.
        sizing.pools["domains"] = 3 + 3 * len(own)
    else:
        # A task started on request may get a block from its creator. The kernel keeps two for good
        # and takes no pool with none left to hand out.
        shared_blocks = [task for task in own if task.on_request
                         or any(ring_block(run) is not None for run in [task] + task.hosts)]
        sizing.pools["domains"] = 2 + max(1, len(shared_blocks))
    if manifest.cap_chunk is not None:
        widest = max([sizing.init.get("cap_slots", 0)] + [task.budgets.get("cap_slots", 0) for task in own])
        if manifest.cap_width_max is not None:
            widest = min(widest, manifest.cap_width_max)
        sizing.cap_dir = widest // manifest.cap_chunk
    for name in POOL_ORDER:
        ceiling = manifest.ceilings.get(name)
        if ceiling is not None and sizing.pools.get(name, 0) > ceiling:
            f.refuse(stating(root, name, own, defaults, reserve, manifest), "supply.ceiling",
                     "the composition's budgets size the %s to %d, past its type ceiling %d (the %s)"
                     % (name.replace("_", " "), sizing.pools[name], ceiling, CEILING_PROSE[name]))
    return sizing


def stating(root, pool, own, defaults, reserve, manifest):
    """The node of the composition that states a budget sizing `pool`: the reserve's, else the
    composition's defaults', else the first task's that states one; `root` where none does."""
    keys = [kind.key for kind in manifest.budgets if kind.pool == pool]
    for stated in [reserve, defaults] + [task.stated for task in own]:
        for key in keys:
            if key in stated:
                return stated[key][1]
    return root


def check_supply(f, root, tasks, shared, chip, cluster, manifest, translating, region_size, defaults, cap_defaults,
                 reserve, stdout, dma):
    def rounded(want):
        if translating:
            return region_size(want, chip, cluster, manifest)
        return ram_size(want, manifest)

    sizing = check_budgets(f, root, tasks, shared, manifest, translating, defaults, cap_defaults, reserve, rounded,
                           stdout, dma)
    bound = manifest.pools.get("KICKOS_MAX_SPAWN_GRANTS")
    for task in tasks:
        for name, priority, stack, caps in threads_of(task, manifest):
            if bound is not None and caps is not None and caps > bound:
                thread = ""
                if task.driver is not None:
                    thread = " thread `%s`" % name
                f.refuse(task.node, "supply.spawn-grants",
                         "%s%s is spawned with %d capabilities, and one spawn delegates at most %d, so "
                         "KICKOS_MAX_SPAWN_GRANTS would have to grow%s"
                         % (task.label(), thread, caps, bound, watched_lines_prose(task)))
        staged = staged_for(task)
        if bound is not None and staged > bound:
            f.refuse(task.node, "supply.spawn-grants",
                     "%s starts driver `%s` with %d capabilities, and the init stages at most %d, so "
                     "KICKOS_MAX_SPAWN_GRANTS would have to grow" % (task.label(), task.driver, staged, bound))
        check_stack(f, task, manifest)
        check_args(f, task, manifest)
        check_hosted_blocks(f, task, tasks, translating)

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
                 "the init self-grants %d regions, its private block, each watcher's status block and each "
                 "ring block, and root's region set, KICKOS_MPU_MAX_REGIONS less its static regions and its "
                 "stack, holds %d more" % (windows, manifest.free_regions))
    check_arena(f, root, shared, tasks, chip, cluster, manifest, dma)
    return sizing


def pool_blocks(tasks, shared, manifest):
    """The bytes of each block a translating boot is sure to take from the frame pool beside the DMA blocks:
    root's stack, the init's reservations and the default stacks."""
    return [size for what, size, figure in arena_blocks(tasks, shared, manifest)[1:] if size]


def watched_lines_prose(task):
    """What a refusal adds for a task a watch gave several lines, which its `lines` could name fewer of."""
    given = [line for line in task.lines if line.watch is not None]
    if len(given) < 2:
        return ""
    return "; a watched device gives it every line, %d here: name the ones it takes in its `lines`" % len(given)


def check_hosted_blocks(f, task, tasks, translating):
    """The ring block of a driver inside `task` is the task's own shared block, which a translating
    build spends on its stack."""
    held = [other for other in task.hosts if ring_block(other) is not None]
    limit = 1
    if translating:
        limit = 0
    if len(held) > limit:
        f.refuse(held[limit].nodes["driver"], "supply.hosted-block",
                 "%s runs driver `%s`, whose ring block would be the task's shared block, and %s"
                 % (held[limit].label(), held[limit].driver, hosted_block_prose(translating)))


def hosted_block_prose(translating):
    if translating:
        return "on a build that translates that block is the task's stack and data"
    return "the task has one, which another driver it runs takes"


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
                 "block, each watcher's status block, each shared region, each ring block and each stack, "
                 "and a space holds %d, so KICKOS_ASPACE_RANGES would have to grow"
                 % (init, IMAGE_RANGES, seat, ranges))
    for task in own_tasks(tasks):
        held = space_of(task)
        for other in task.hosts:
            if held is not None and space_of(other) is not None:
                held = held + space_of(other) - IMAGE_RANGES
        if held is not None:
            holders = [task] + task.hosts
            held = held + len([block for block in dma for holder in holders for grant in holder.grants
                               if grant.path == block.path])
        if held is not None and held > ranges:
            f.refuse(task.node, "supply.ranges",
                     "%s's address space holds %d ranges, its image's %d, its data, each thread's stack, "
                     "one per window and one per device's DMA block, and a space holds %d, so KICKOS_ASPACE_RANGES would have to grow"
                     % (task.label(), held, IMAGE_RANGES, ranges))


def space_of(task):
    """The range records `task`'s own address space holds, or None for an unknown driver. A user
    task's stack is its data mapping, its one thread running on it."""
    if task.catalogue is not None:
        held = IMAGE_RANGES + len(task.catalogue.threads) + len(task.grants)
        if ring_block(task) is not None:
            held = held + 1
        return held
    if task.driver is not None:
        return None
    # The entry's stack is its data mapping; every other thread of its budget takes a stack.
    threads = task.budgets.get("threads", 1)
    held = IMAGE_RANGES + 1 + max(threads - 1, 0) + len(task.grants) + len(task.maps)
    if task.watches:
        held = held + 1
    return held


def ring_block(task):
    """The bytes of `task`'s ring block, or None."""
    if task.catalogue is not None and isinstance(task.catalogue.block, int):
        return task.catalogue.block
    return None


def check_stack(f, task, manifest):
    if task.driver is not None or task.stack is None:
        return
    floor = manifest.min_stack
    if floor is not None and task.stack < floor:
        f.refuse(task.nodes.get("stack", task.node), "supply.stack",
                 "%s has a %d-byte stack, below the %d bytes, KICKOS_MIN_STACK_SIZE, a thread's exit "
                 "needs" % (task.label(), task.stack, floor))
    stride = manifest.stack_stride
    if stride is not None and task.stack > stride:
        f.refuse(task.nodes.get("stack", task.node), "supply.stack",
                 "%s asks for a %d-byte stack, and where the thread pointer is SP masked every stack is "
                 "one %d-byte stride, KICKOS_USER_STACK_SIZE rounded to a power of two"
                 % (task.label(), task.stack, stride))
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
    boot stacks, the init's reservations in the order it makes them, then the kernel's default
    stacks in start order."""
    blocks = [("idle's boot stack", manifest.idle_stack, "KICKOS_IDLE_STACK_SIZE"),
              ("root's boot stack", manifest.root_stack, "KICKOS_ROOT_STACK_SIZE")]
    blocks.extend(init_reserved_blocks(tasks, shared, manifest))
    for task in tasks:
        if task.on_request or (task.entry and manifest.stack_stride is None):
            continue
        # arch_ram_alloc(KICKOS_USER_STACK_SIZE).
        for name, priority, stack, caps in threads_of(task, manifest):
            what = "%s's default stack" % task.label()
            if task.driver is not None:
                what = "%s's thread `%s`'s default stack" % (task.label(), name)
            blocks.append((what, manifest.user_stack, "KICKOS_USER_STACK_SIZE"))
    return blocks


def task_ranges(tasks, manifest):
    """Each task's range of the arena, its RAM_BYTES budget, as (declaration, task, bytes, alignment) in
    the order the boot carves them, from the top of the arena down (ram_ranges_carve)."""
    ranges = []
    for decl, task in enumerate(own_tasks(tasks)):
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
                     "private block, the watchers' status blocks, shared regions, ring blocks and stacks, and the "
                     "kernel's default stacks, each rounded and aligned as the allocator places them, and the "
                     "arena holds 0x%X%s"
                     % (cursor - base, where, size, beside))
            break


def check_scheduling(f, top, tasks, stdout, manifest):
    kernel = manifest.kernel_cores
    for task in tasks:
        if task.core is not None and kernel is not None and task.core >= kernel:
            f.refuse(task.nodes["core"], "scheduling.core",
                     "%s declares core %d, and the kernel build schedules %d core(s), 0 to %d"
                     % (task.label(), task.core, kernel, kernel - 1))
        if task.hosted is None and task.core is None and kernel is not None and kernel > 1 and any(
                other.hosted is task for other in tasks):
            f.refuse(task.nodes["drivers"], "scheduling.hosted",
                     "%s runs drivers as its threads on a build of %d kernel cores, so it declares the one "
                     "`core` they and its entry run on" % (task.label(), kernel))
        if task.lines and task.core is None and kernel is not None and kernel > 1:
            f.refuse(task.lines[0].node, "scheduling.line-core",
                     "%s takes a line on a build of %d kernel cores, so it declares the one `core` its "
                     "line is claimed and waited on" % (task.label(), kernel))
    console = None
    if stdout is not None and stdout != "kernel" and not isinstance(stdout, FarStdout):
        console = stdout
        if console.driver is not None and (console.catalogue is None or not console.catalogue.console):
            f.refuse(top["stdout"], "scheduling.console-driver",
                     "`stdout` names `%s`, which %s serves with driver `%s`, and that driver cannot take the console"
                     % (console.serves[0], console.label(), console.driver))
            console = None
    for task in tasks:
        if task.hosted is not None and takes_console(task, stdout):
            f.refuse(task.nodes["driver"], "scheduling.console-driver",
                     "%s runs driver `%s`, which `stdout` names, and the kernel closes the standard "
                     "output of every thread of the task serving the console: it runs as a task of its own"
                     % (task.label(), task.driver))
            continue
        if task.catalogue is not None and task.on_request:
            if not task.catalogue.console or task.catalogue.windows or task.catalogue.lines:
                f.refuse(task.nodes["driver"], "scheduling.console-driver",
                         "%s runs driver `%s` on request, and a driver started on request takes the console "
                         "and holds no window and no line: the program that creates it has no public call "
                         "that lays them out, as the init does for a driver it starts"
                         % (task.label(), task.driver))
            continue
        driver = task.catalogue
        if driver is None or not driver.console or stdout is None or task is stdout:
            continue
        # One with no rate to set runs at what the boot gave the console.
        if "config" not in driver.rights:
            f.refuse(task.nodes["driver"], "scheduling.console-driver",
                     "%s runs driver `%s`, which declares no `config` right and so serves the console alone, "
                     "and `stdout` does not name its endpoint" % (task.label(), task.driver))
    requested = [task for task in tasks if task.on_request and task is not stdout and takes_console(task, stdout)]
    if requested and isinstance(stdout, FarStdout):
        f.refuse(requested[0].nodes["driver"], "scheduling.console-driver",
                 "%s runs driver `%s` on request, which takes the console, and `stdout: %s` sends standard "
                 "output to another node" % (requested[0].label(), requested[0].driver, stdout.path))
    elif requested and stdout is not None and stdout != "kernel":
        beside = "the console is %s's from the start" % stdout.label()
        if stdout.on_request:
            beside = "%s, which `stdout` names, takes the console when it starts" % stdout.label()
        f.refuse(requested[0].nodes["driver"], "scheduling.console-driver",
                 "%s runs driver `%s` on request, and %s: one task holds the console at a time"
                 % (requested[0].label(), requested[0].driver, beside))
    for extra in requested[1:]:
        f.refuse(extra.nodes["driver"], "scheduling.console-driver",
                 "%s runs driver `%s` on request, and %s could hold the console beside it: one task holds the "
                 "console at a time" % (extra.label(), extra.driver, requested[0].label()))
    # Before a task started on request takes the console, the kernel prints what is written.
    if console is None or console.on_request:
        return
    first = console
    if console.hosted is not None:
        first = console.hosted
    for task in tasks:
        if task.entry and task.index < first.index:
            f.refuse(task.node, "scheduling.stdout-order",
                     "%s writes standard output and is declared before %s, which serves `stdout`"
                     % (task.label(), console.label()))
