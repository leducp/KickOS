# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The init walk tests' systems: each golden composition and each board's default composition,
# admitted against its control manifest from tools/compose/tests, and the walk's own fixtures,
# each emitted by the tool, with what the kernel build tells the walk and the figures admission
# counts for the init:
#
#   emit_systems.py <scratch directory> <system>=<table.c>... systems=<systems.cc>

import os
import shutil
import sys

from kickos_compose import emit, supply
from test_arms import (ARM64_AMP, ARM64_OWN_UART, ARM64_PROGRAM_CONSOLE, C6_MANIFEST, CONSOLE_USES_LOG, K64F_MANIFEST, MANIFESTS, PLATFORM, REGION_POOLS, RV64_MANIFEST, SENSOR_ALARM,
                       SYSTEMS, TREE, XMC_PROTECTION, manifest_of, mutate, read, write)

F411_MANIFEST = manifest_of("f411disco", "stm32f411", "armv7m", XMC_PROTECTION, 1, REGION_POOLS,
                            (960, 4096, 512, 4096))
DEFAULTS = {
    "esp32c6-wroom": C6_MANIFEST,
    "f411disco": F411_MANIFEST,
    "frdmk64f": K64F_MANIFEST,
    "qemu-arm64": MANIFESTS["qemu-arm64.yaml"],
    "qemu-riscv64": RV64_MANIFEST,
    "qemu-x86_64": MANIFESTS["qemu-x86_64.yaml"],
    "xmc4800-relax": MANIFESTS["xmc4800-relax.yaml"],
}

# Two servers, a client of one that serves in turn, a client of both, a client of the client and a
# watcher of four, on q35.
CHAIN = """version: 1
board: qemu-x86_64
stdout: kernel
ends: never
heap: 0

tasks:
  - name: sensor
    program: sensor
    stack: 4096
    priority: 9
    serves: /svc/sensor
    restart: { max: 2 }

  - name: slow
    program: slow
    stack: 4096
    priority: 9
    serves: /svc/slow

  - name: mid
    program: mid
    stack: 4096
    priority: 8
    uses: [/svc/sensor]
    serves: /svc/mid
    restart: { max: 1 }

  - name: late
    program: late
    stack: 4096
    priority: 8
    uses: [/svc/sensor, /svc/slow]

  - name: top
    program: top
    stack: 4096
    priority: 7
    uses: [/svc/mid]

  - name: watcher
    program: watcher
    stack: 4096
    priority: 10
    watches: [sensor, mid, top, late]
"""


# A client and a watcher above its server, then two tasks that use and watch each other.
ANY_ORDER = """version: 1
board: qemu-x86_64
stdout: kernel
ends: never
heap: 0

tasks:
  - name: client
    program: client
    stack: 4096
    priority: 8
    uses: [/svc/server]
    watches: [/svc/server]
    restart: { max: 1 }

  - name: server
    program: server
    stack: 4096
    priority: 9
    serves: /svc/server
    restart: { max: 1 }

  - name: ping
    program: ping
    stack: 4096
    priority: 8
    uses: [/svc/pong]
    watches: [pong]
    serves: /svc/ping
    restart: { max: 1 }

  - name: pong
    program: pong
    stack: 4096
    priority: 8
    uses: [/svc/ping]
    watches: [ping]
    serves: /svc/pong
    restart: { max: 1 }
"""


# A log service that may restart, a client that calls it and prints there, and one that only prints there.
OWN_STDOUT = """version: 1
board: qemu-x86_64
stdout: kernel
ends: never
heap: 0

tasks:
  - name: log
    program: log
    stack: 4096
    priority: 9
    serves: /svc/log
    restart: { max: 1 }

  - name: both
    program: both
    stack: 4096
    priority: 8
    uses: [{ path: /svc/log, rights: [read] }]
    stdout: /svc/log
    restart: { max: 1 }

  - name: prints
    program: prints
    stack: 4096
    priority: 8
    stdout: /svc/log
    restart: { max: 1 }
"""

# A driver with a restart, a client of it and a watcher of it, on the Relax Kit.
DRIVER_RESTART = """version: 1
board: xmc4800-relax
stdout: kernel
ends: never
heap: 0

tasks:
  - name: drv
    program: drv
    stack: 2048
    serves: /svc/test
    priority: 11
    pins: [P5.8]
    restart: { max: 1 }

  - name: client
    program: app
    stack: 2048
    priority: 8
    pins: [P5.9]
    uses: [/svc/test]

  - name: watcher
    program: health
    stack: 2048
    priority: 10
    watches: [drv]
"""

# A task watched by one that watches the other node of its partition too, on node 0 of two.
NODE_WATCH = """version: 1
board: qemu-arm64
stdout: kernel
ends: never
heap: 0

tasks:
  - name: worker
    program: worker
    stack: 4096
    priority: 8

  - name: guard
    program: guard
    stack: 4096
    priority: 10
    watches: [worker, /amp/node1]
    restart: { max: 1 }
"""


def golden(name):
    return read(os.path.join(SYSTEMS, name))


def default(board):
    return read(os.path.join(TREE, "boards", board, "composition.yaml"))


# name: (composition text, manifest)
FIXTURES = {
    "golden_arm64": (golden("qemu-arm64.yaml"), MANIFESTS["qemu-arm64.yaml"]),
    "golden_x86": (golden("qemu-x86_64.yaml"), MANIFESTS["qemu-x86_64.yaml"]),
    "golden_xmc": (golden("xmc4800-relax.yaml"), MANIFESTS["xmc4800-relax.yaml"]),
    # The sensor taking the RTC's alarm line on core 1.
    "alarm": (mutate(golden("qemu-arm64.yaml"), [SENSOR_ALARM])[0], MANIFESTS["qemu-arm64.yaml"]),
    "any_order": (ANY_ORDER, MANIFESTS["qemu-x86_64.yaml"]),
    # A service above the console, which the console uses.
    "console_uses_log": (mutate(golden("xmc4800-relax.yaml"),
                                [(a, b.replace("    serves: /svc/log\n", "    serves: /svc/log\n    restart: { max: 2 }\n"))
                                 for a, b in CONSOLE_USES_LOG])[0], MANIFESTS["xmc4800-relax.yaml"]),
    "chain": (CHAIN, MANIFESTS["qemu-x86_64.yaml"]),
    # The sensor watching the UART it drives, and health watching the sensor's endpoint.
    "watched_paths": (mutate(golden("qemu-arm64.yaml"),
                             [ARM64_OWN_UART, ("    watches: [sensor]\n",
                               "    watches: [sensor, /svc/sensor]\n    uses: [/svc/sensor]\n")])[0],
                      MANIFESTS["qemu-arm64.yaml"]),
    # A program holding and serving the console, restarted once.
    "program_console": (mutate(golden("qemu-arm64.yaml"), ARM64_PROGRAM_CONSOLE)[0], MANIFESTS["qemu-arm64.yaml"]),
    # The Relax Kit's sensor taking a service request of the USIC, which is a pulse.
    "pulse": (mutate(golden("xmc4800-relax.yaml"),
                     [("    maps: { /shm/history: rw }\n",
                       "    maps: { /shm/history: rw }\n    lines: { pulse: /raw/usic0/sr2 }\n")])[0],
              MANIFESTS["xmc4800-relax.yaml"]),
    # The arm64 golden stating the init's priority.
    "init_priority": (golden("qemu-arm64.yaml").replace("heap: 65536\n", "heap: 65536\ninit: { priority: 7 }\n"),
                      MANIFESTS["qemu-arm64.yaml"]),
    "driver_restart": (DRIVER_RESTART, MANIFESTS["xmc4800-relax.yaml"]),
    "node_watch": (NODE_WATCH, ARM64_AMP),
    "own_stdout": (OWN_STDOUT, MANIFESTS["qemu-x86_64.yaml"]),
    "chain_ends": (CHAIN.replace("ends: never", "ends: top"), MANIFESTS["qemu-x86_64.yaml"]),
}
for board, manifest in DEFAULTS.items():
    FIXTURES["default_" + board.replace("-", "_")] = (default(board), manifest)


def flag(value):
    if value:
        return "true"
    return "false"


def limits(admitted):
    """The kernel's figures the scripted kernel holds the walk to, 0 for none: the pools the
    composition's budgets size, and the init's own budgets."""
    manifest = admitted.manifest
    pools = admitted.sizing.pools
    init = admitted.sizing.init
    tasks = pools["tasks"] - (manifest.kernel_cores or 1) - 1
    owners = 0
    if manifest.enforced and not admitted.translating:
        owners = pools.get("ram_owners", 0)
    regions = 0
    if not admitted.translating:
        regions = manifest.free_regions or 0
    return (init.get("cap_slots", 0), tasks, pools["threads"] - 1,
            pools["endpoints"], pools["notifies"], pools["irq_bindings"], pools["domains"], regions, owners,
            init.get("endpoints", 0), init.get("notifications", 0), init.get("irq_bindings", 0),
            manifest.min_stack or 0, manifest.kernel_cores or 1)


def describe(name, admitted):
    manifest = admitted.manifest
    figures = dict(supply.init_figures(admitted.tasks, admitted.shared, manifest, admitted.translating))
    return ("    {\"%s\", &kickos_table_%s, {%s, %s}, %d, %d,\n"
            "     {%d, %d, %d, %d, %d, %d, %d, %d, %d},\n"
            "     {%d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d}},"
            % ((name, name, flag(admitted.translating), flag((manifest.kernel_cores or 1) > 1),
               manifest.cap_reserved, manifest.amp_ports,
               figures["cap_slots"], figures["endpoints"], figures["notifications"],
               figures["threads"], figures["tasks"], figures["irq_handles"], figures["domains"],
               figures["reservations"], figures["self_grants"]) + limits(admitted)))


def main(argv):
    if len(argv) < 3:
        print("usage: emit_systems.py <scratch directory> <system>=<table.c>... systems=<systems.cc>", file=sys.stderr)
        return 2
    scratch = argv[1]
    shutil.rmtree(scratch, ignore_errors=True)
    shutil.copytree(PLATFORM, os.path.join(scratch, "platform"))
    requests = dict(request.split("=", 1) for request in argv[2:])
    systems = requests.pop("systems", None)
    if systems is None or sorted(requests) != sorted(FIXTURES):
        print("emit_systems.py: the requests name %s, and the systems are %s and systems"
              % (", ".join(sorted(requests)), ", ".join(sorted(FIXTURES))), file=sys.stderr)
        return 1
    rows = []
    for name in sorted(requests):
        text, manifest_text = FIXTURES[name]
        manifest = os.path.join(scratch, "manifest-%s.yaml" % name)
        write(manifest, manifest_text)
        composition = os.path.join(scratch, "%s.yaml" % name)
        write(composition, text)
        report, admitted = emit.admitted_of(composition, manifest)
        for printed in report.refusals:
            print(printed, file=sys.stderr)
        if admitted is None:
            print("emit_systems.py: %s refused" % name, file=sys.stderr)
            return 1
        report, texts = emit.emit_system(composition, manifest)
        write(requests[name], texts[0])
        rows.append(describe(name, admitted))
    externs = "".join("    extern struct kos_table_header const* const kickos_table_%s;\n" % name
                      for name in sorted(requests))
    write(systems, "// GENERATED by tests/unit/initwalk/emit_systems.py; edits are overwritten by the next "
                   "build.\n\n#include \"systems.h\"\n\nextern \"C\"\n{\n%s}\n\nnamespace systems\n{\n"
                   "    System const ALL[] = {\n%s\n    };\n"
                   "    size_t const COUNT = sizeof(ALL) / sizeof(ALL[0]);\n}\n" % (externs, "\n".join(rows)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
