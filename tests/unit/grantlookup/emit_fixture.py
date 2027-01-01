# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The lookup tests' tables, each a golden composition with its edits, admitted against its
# control manifest from tools/compose/tests and emitted by the tool:
#
#   emit_fixture.py <scratch directory> <fixture>=<output.c>...

import os
import shutil
import sys

from kickos_compose import emit
from test_arms import MANIFESTS, PLATFORM, SENSOR_ALARM, SYSTEMS, mutate, read, write

HISTORY = "  - name: /shm/history\n    size: 64\n"
SENSOR_MAPS = "    maps: { /shm/history: rw }\n    restart"

FIXTURES = {
    # A line by its role, two watched tasks whose table order is not their watch order, one of them by its
    # endpoint too, which two tasks of other rights watch, the first with its standard output there too, and a
    # second region of another size.
    "arm64": ("qemu-arm64.yaml", [SENSOR_ALARM,
                                  ("    uses: [/svc/sensor]\n",
                                   "    stdout: /svc/sensor\n    uses: [{ path: /svc/sensor, rights: [write] }]\n"
                                   "    watches: [/svc/sensor]\n"),
                                  ("    watches: [sensor]\n",
                                   "    watches: [app, sensor, /svc/sensor]\n    uses: [{ path: /svc/sensor, rights: [read] }]\n"),
                                  (HISTORY, "  - name: /shm/log\n    size: 8192\n    cache: cached\n" + HISTORY),
                                  (SENSOR_MAPS, "    maps: { /shm/history: rw, /shm/log: rw }\n    restart")]),
    # A device window and a port range, ahead of the region, and a task that watches the path it prints to.
    "x86": ("qemu-x86_64.yaml", [("devices: [/raw/cmos_rtc]", "devices: [/raw/hpet, /raw/cmos_rtc]"),
                                 ("    uses: [/svc/sensor]\n", "    stdout: /svc/sensor\n    watches: [/svc/sensor]\n")]),
    # Two drivers, a used endpoint ahead of the served one, two lines named from the last, and a path that two
    # tasks use as an I2C bus.
    "xmc": ("xmc4800-relax.yaml", [("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n"
                                    "    lines: { late: /raw/usic1/sr4, early: /raw/usic1/sr2 }\n"
                                    "    uses: [{ path: /svc/sensor, addresses: [0x1E, 0x68], rights: [write] }]\n"),
                                   ("    uses: [/svc/sensor]\n",
                                    "    uses: [{ path: /svc/sensor, addresses: [0x68, 0x268], rights: [read] }]\n")]),
}


def main(argv):
    if len(argv) < 3:
        print("usage: emit_fixture.py <scratch directory> <fixture>=<output.c>...", file=sys.stderr)
        return 2
    scratch = argv[1]
    shutil.rmtree(scratch, ignore_errors=True)
    shutil.copytree(PLATFORM, os.path.join(scratch, "platform"))
    for request in argv[2:]:
        fixture, output = request.split("=", 1)
        golden, edits = FIXTURES[fixture]
        manifest = os.path.join(scratch, "manifest-%s.yaml" % fixture)
        write(manifest, MANIFESTS[golden])
        composition = os.path.join(scratch, "%s.yaml" % fixture)
        write(composition, mutate(read(os.path.join(SYSTEMS, golden)), list(edits))[0])
        report, texts = emit.emit_system(composition, manifest)
        for refusal in report.refusals:
            print(refusal, file=sys.stderr)
        if texts is None:
            print("emit_fixture.py: %s refused" % fixture, file=sys.stderr)
            return 1
        write(output, texts[0])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
