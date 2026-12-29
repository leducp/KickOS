# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Each golden composition's table, emitted twice by the command line under two hash seeds and
# compiled on the host with <kickos/sys/table.h> and table_walker.c. The two emits are
# byte-identical, and the walker's dump of the compiled table is the tool's dump of its model, so
# the compiler checks the layout and the emitter together. tests/static/check_platform.sh runs it:
#
#   round_trip.py <host C compiler> <the build's generated include directory>

import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

from kickos_compose import emit, partition
from test_arms import (ARM64_AMP, ARM64_UNPINNED, MANIFESTS, PLATFORM, PONG, RIGHT_BITS, SELECT_BITS, SYSTEMS, TREE,
                       XMC_HOSTED, mutate, read, write)

# The xmc golden's sensor: the board's first chip select, client 1 of the bus and the right it names.
SPI0_BADGE = 1 | (1 << SELECT_BITS) | (1 << RIGHT_BITS["transfer"])

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..")

# A golden system granting what none of the three does: an instance's window and line, an
# uncached region, authority, a task whose return ends the system, and the init's priority; and
# one on a node of a partition, using a crossing and mapping a partition region. Each is
# (golden, its name, edits, its manifest or None for the golden's).
PARTITION_REGION = ("    cache: cached # shared by tasks of this image only, on coherent memory\n",
                    "    cache: cached # shared by tasks of this image only, on coherent memory\n"
                    "  - name: /shm/book\n    size: 64\n    cache: uncached\n    partition: true\n")
# The node 1 composition each partitioned variant is emitted with.
PARTNERS = {"qemu-arm64-node.yaml": PONG % ("qemu-arm64", "", "uncached", 8192)}
VARIANTS = [
    ("xmc4800-relax.yaml", "xmc4800-hosted.yaml", XMC_HOSTED, None),
    # One task running packsvc twice, on two channels.
    ("xmc4800-relax.yaml", "xmc4800-twice.yaml", XMC_HOSTED + [
        ("    uses: [{ path: /dev/spi0, rights: [transfer] }]\n", ""),
        ("        accepts: [coarse_gate]\n", "        accepts: [coarse_gate]\n      - name: spi1\n        driver: packsvc\n"
         "        devices: [/raw/usic1/ch0]\n        lines: { irq: /raw/usic1/sr0 }\n        serves: /dev/spi1\n"
         "        priority: 10\n")], None),
    ("qemu-x86_64.yaml", "qemu-x86_64-programs.yaml",
     [("program: main", "program: app-prog"), ("program: health", "program: main")], None),
    ("qemu-arm64.yaml", "qemu-arm64-variant.yaml", [
        ("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/gpio]\n    lines: { irq: /raw/virtio/3/irq }"),
        ("cache: cached", "cache: uncached"),
        ("ends: never", "ends: health"),
        ("heap: 65536\n", "heap: 65536\ninit: { priority: 5 }\n"),
        ("    watches: [sensor]\n", "    watches: [sensor]\n    authority: [system, memory]\n"),
        ("    program: sensor\n", "    program: sensor\n    args: [/dev/uart1, \"\", 'two \"words\" \\ ??/7', \"\\u00e97\"]\n"),
        ("    program: main\n", "    program: main\n    args: [-v]\n"),
    ], None),
    # Node 0 of a partition, emitted with the node 1 composition PARTNERS names.
    ("qemu-arm64.yaml", "qemu-arm64-node.yaml", ARM64_UNPINNED + [
        PARTITION_REGION,
        ("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor, /amp/3]\n    maps: { /shm/book: rw }\n"),
    ], ARM64_AMP),
]

# Hand-written from the chip files and the compositions, never from the tool: each is (record,
# what picks one record out, what that record shows), the walker's dump of the compiled table
# being what they are read from.
EXPECTED = {
    "xmc4800-relax.yaml": [
        ("grant", {"path": "/raw/usic0/ch0"}, {"kind": "window", "base": "0x40030000", "size": "0x200",
                                              "window": "0"}),
        ("grant", {"path": "/raw/usic0/ch1"}, {"kind": "window", "base": "0x40030200", "size": "0x200",
                                              "window": "0"}),
        ("grant", {"kind": "endpoint_use", "path": "/dev/spi0"},
         {"target": "1", "cap_slot": "cap0+0", "badge": "0x%X" % SPI0_BADGE}),
        ("grant", {"kind": "hold_use", "path": "/dev/spi0"},
         {"target": "1", "cap_slot": "cap0+1", "badge": "0x%X" % SPI0_BADGE}),
        ("grant", {"kind": "endpoint_use", "path": "/svc/sensor"}, {"target": "2", "badge": "0x0"}),
        ("grant", {"kind": "hold_serve"}, {"path": "/dev/spi0", "target": "1", "cap_slot": "cap0+3"}),
        ("task", {"name": "health"}, {"watches": "3+2", "authority": "-"}),
        ("ref", {"#": "3"}, {"task": "1"}),
        ("ref", {"#": "4"}, {"task": "2"}),
        ("task", {"name": "console"}, {"driver": "1", "entry": "packcon_start", "stack": "0",
                                       "block": "1024", "flags": "console"}),
        ("task", {"name": "spi0"}, {"driver": "none", "restart_max": "3", "block": "0", "flags": "program"}),
        ("task", {"name": "sensor"}, {"block": "0", "flags": "program"}),
        ("task", {"#": "0"}, {"name": "console"}),
        ("string", {"offset": "0"}, {"text": "console"}),
        ("string", {"offset": "16"}, {"text": "regs"}),
        ("string", {"offset": "21"}, {"text": "/raw/usic0/ch0"}),
        ("region", {"name": "/shm/history"}, {"size": "0x40", "flags": "-"}),
        ("grant", {"kind": "region", "flags": "-"}, {"window": "0", "target": "0"}),
        ("grant", {"kind": "status", "window": "0"}, {"path": "/init/status", "flags": "ro", "cap_slot": "none",
                                                      "size": "0x20"}),
        ("grant", {"kind": "status", "window": "1"}, {"size": "0x20"}),
        ("grant", {"kind": "region", "flags": "ro"}, {"window": "1"}),
    ],
    "xmc4800-hosted.yaml": [
        ("task", {"#": "4"}, {"name": "packsvc", "driver": "0", "flags": "hosted", "host": "1", "restart_max": "0"}),
        ("task", {"name": "sensor"}, {"authority": "memory,irq", "uses": "0+0", "host": "none"}),
        ("grant", {"kind": "endpoint_hosted"}, {"path": "/dev/spi0", "target": "4", "cap_slot": "cap0+2"}),
        ("grant", {"kind": "line", "path": "/raw/usic0/sr1"}, {"cap_slot": "cap0+2", "flags": "-"}),
        ("grant", {"kind": "line", "path": "/raw/usic0/sr0"}, {"cap_slot": "cap0+1"}),
    ],
    "xmc4800-twice.yaml": [
        ("task", {"name": "packsvc"}, {"entry": "packsvc_start", "flags": "hosted", "host": "1"}),
        ("task", {"name": "spi1"}, {"entry": "packsvc_start", "flags": "hosted", "host": "1"}),
        ("instance", {"name": "packsvc"}, {"task": "4", "device": "/raw/usic0/ch1", "window": "0", "lines": "85:1",
                                          "launch": "none"}),
        ("instance", {"name": "spi1"}, {"task": "5", "device": "/raw/usic1/ch0", "window": "0", "lines": "90:0",
                                        "launch": "none"}),
        ("instance", {"name": "console"}, {"task": "0", "device": "/raw/usic0/ch0", "window": "0", "lines": "84:0",
                                           "launch": "slots"}),
    ],
    "qemu-arm64.yaml": [
        ("task", {"name": "app"}, {"core_mask": "0x4"}),
        ("task", {"name": "sensor"}, {"core_mask": "0x2"}),
        ("task", {"name": "health"}, {"core_mask": "0x0"}),
        ("grant", {"path": "/raw/rtc"}, {"base": "0x9010000", "size": "0x1000", "window": "0"}),
        ("region", {"name": "/shm/history"}, {"size": "0x1000"}),
        ("grant", {"kind": "region", "flags": "-"}, {"window": "1"}),
        ("grant", {"kind": "status"}, {"window": "0", "size": "0x1000"}),
        ("grant", {"kind": "region", "flags": "ro"}, {"window": "1"}),
    ],
    "qemu-x86_64.yaml": [
        ("header", {}, {"init_priority": "2"}),
        ("grant", {"path": "/raw/cmos_rtc"}, {"kind": "ports", "base": "0x70", "size": "0x2",
                                             "window": "0"}),
    ],
    "qemu-x86_64-programs.yaml": [
        ("task", {"name": "app"}, {"entry": "main", "flags": "program", "program": "app-prog"}),
        ("task", {"name": "health"}, {"entry": "main", "flags": "program", "program": "main"}),
        ("task", {"name": "sensor"}, {"entry": "main", "flags": "program", "program": "sensor"}),
    ],
    "qemu-arm64-variant.yaml": [
        ("task", {"name": "health"}, {"authority": "memory,system"}),
        ("arg", {"task": "0", "#": "0"}, {"text": "sensor"}),
        ("arg", {"task": "0", "#": "1"}, {"text": "/dev/uart1"}),
        ("arg", {"task": "0", "#": "2"}, {"text": ""}),
        ("arg", {"task": "0", "#": "3"}, {"text": "two \"words\" \\ ??/7"}),
        ("arg", {"task": "0", "#": "4"}, {"text": "\u00e97"}),
        ("arg", {"task": "1", "#": "1"}, {"text": "-v"}),
        ("grant", {"path": "/raw/gpio"}, {"base": "0x9030000", "size": "0x1000", "window": "1"}),
        ("grant", {"kind": "line"}, {"window": "none", "cap_slot": "cap0+0"}),
        ("grant", {"kind": "line"}, {"path": "/raw/virtio/3/irq", "line": "51", "line_index": "0"}),
        ("header", {}, {"flags": "ends_task", "ends_task": "2", "init_priority": "5"}),
        ("region", {"#": "0"}, {"flags": "uncached"}),
    ],
    "qemu-arm64-node.yaml": [
        ("grant", {"kind": "port"}, {"path": "/amp/3", "flags": "signal", "base": "0x3", "target": "1",
                                     "cap_slot": "cap0+1", "window": "none"}),
        ("grant", {"kind": "endpoint_use"}, {"cap_slot": "cap0+0"}),
        ("task", {"name": "app"}, {"uses": "0+1", "grants": "3+3"}),
        ("region", {"name": "/shm/book"}, {"size": "0x1000", "offset": "0x0", "flags": "uncached,partition"}),
        ("region", {"name": "/shm/history"}, {"offset": "0x0", "flags": "-"}),
        ("grant", {"kind": "region", "flags": "uncached"}, {"target": "1", "window": "0"}),
    ],
}

COMPILER = None
INCLUDE = None


def records(dump):
    """Each line of a dump as (record, {field: value}), its index as `#`."""
    found = []
    for line in dump.splitlines():
        words = line.split(" ")
        if words[0] == "string":
            found.append(("string", {"offset": words[1], "text": " ".join(words[2:])}))
            continue
        if words[0] == "arg":
            found.append(("arg", {"task": words[1], "#": words[2], "text": " ".join(words[3:])}))
            continue
        fields = {}
        for word in words[1:]:
            if "=" in word:
                key, value = word.split("=", 1)
                fields[key] = value
            else:
                fields["#"] = word
        found.append((words[0], fields))
    return found


def stub_source(table):
    """Each entry the table names, defined, and the walker's map from its address to its name."""
    out = ["#include <kickos/sys/table.h>", "", "#include <stddef.h>", "#include <stdint.h>", "",
           "struct entry_symbol", "{", "    char const* name;", "    uintptr_t address;", "};", ""]
    # A distinct body each, so no two entries fold to one address.
    out.extend(["static volatile int entry_sink;", ""])
    for n, (symbol, kind) in enumerate(table.externs):
        if kind == "driver":
            out.append("int %s(struct kos_driver_start const* start)" % symbol)
            out.extend(["{", "    (void)start;", "    return %d;" % (n + 1), "}", ""])
        else:
            # A program's entry is main, the walker's own.
            out.extend(["int %s(int argc, char** argv);" % symbol, ""])
    out.append("struct entry_symbol const entry_symbols[] = {")
    for symbol, kind in table.externs:
        out.append("    {\"%s\", (uintptr_t)&%s}," % (symbol, symbol))
    out.append("    {NULL, 0}};")
    return "\n".join(out) + "\n"


def emit_with_seed(paths, manifest, output, seed):
    env = dict(os.environ)
    env["PYTHONHASHSEED"] = seed
    env["PYTHONPATH"] = TOOL
    named = paths
    if len(paths) > 1:
        named = ["--partition"] + paths
    return subprocess.run([sys.executable, "-m", "kickos_compose", "emit"] + named + ["--manifest", manifest,
                           "-o", output], env=env, capture_output=True, text=True)


def table_of(paths, manifest):
    """(the Report, the Table of paths[0], admitted with the rest as node 0 of their partition)."""
    if len(paths) == 1:
        return emit.table_of(paths[0], manifest)
    report, found = partition.admit_partition(paths, manifest)
    if found is None:
        return report, None
    return report, emit.build(found.admitted[0])


class RoundTrip(unittest.TestCase):
    def test_every_golden_has_a_control_manifest(self):
        goldens = sorted(name for name in os.listdir(SYSTEMS) if name.endswith(".yaml"))
        self.assertNotEqual(goldens, [])
        self.assertEqual(goldens, sorted(MANIFESTS))

    def test_round_trip(self):
        scratch = tempfile.mkdtemp(prefix="kickos-table-")
        try:
            root = os.path.join(scratch, "platform")
            shutil.copytree(PLATFORM, root)
            systems = os.path.join(scratch, "systems")
            shutil.copytree(SYSTEMS, systems)
            cases = [(name, MANIFESTS[name]) for name in sorted(MANIFESTS)]
            for base, name, edits, manifest in VARIANTS:
                write(os.path.join(systems, name), mutate(read(os.path.join(SYSTEMS, base)), edits)[0])
                if manifest is None:
                    manifest = MANIFESTS[base]
                cases.append((name, manifest))
            for name, manifest in cases:
                with self.subTest(composition=name):
                    self.round_trip(scratch, os.path.join(systems, name), manifest)
        finally:
            shutil.rmtree(scratch)

    def round_trip(self, scratch, path, manifest_text):
        work = os.path.join(scratch, os.path.basename(path)[:-len(".yaml")])
        os.makedirs(work)
        manifest = os.path.join(scratch, "manifest.yaml")
        write(manifest, manifest_text)

        paths = [path]
        if os.path.basename(path) in PARTNERS:
            partner = os.path.join(work, "partner.yaml")
            write(partner, PARTNERS[os.path.basename(path)])
            paths.append(partner)
        outputs = []
        for seed in ("0", "1"):
            os.makedirs(os.path.join(work, "seed-" + seed))
            output = os.path.join(work, "seed-" + seed, "table.c")
            run = emit_with_seed(paths, manifest, output, seed)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            outputs.append(read(output))
        self.assertEqual(outputs[0], outputs[1], "two emits of one composition differ")

        report, table = table_of(paths, manifest)
        self.assertEqual([str(r) for r in report.refusals], [])
        self.assertEqual(emit.render(table, os.path.basename(path), path), outputs[0])

        stubs = os.path.join(work, "stubs.c")
        write(stubs, stub_source(table))
        walker = os.path.join(work, "walker")
        compile_run = subprocess.run(
            [COMPILER, "-std=c11", "-pedantic-errors", "-Wall", "-Wextra", "-Werror",
             "-I", os.path.join(TREE, "user", "include"), "-I", os.path.join(TREE, "system", "include"),
             "-I", INCLUDE, os.path.join(work, "seed-0", "table.c"), stubs, os.path.join(HERE, "table_walker.c"),
             "-o", walker], capture_output=True, text=True)
        self.assertEqual(compile_run.returncode, 0, compile_run.stdout + compile_run.stderr)
        walk = subprocess.run([walker], capture_output=True, text=True, check=True)
        self.assertEqual(walk.stdout, emit.dump(table))
        name = os.path.basename(path)
        self.assertIn(name, EXPECTED)
        dumped = records(walk.stdout)
        for record, pick, want in EXPECTED[name]:
            picked = [fields for kind, fields in dumped
                      if kind == record and all(fields.get(k) == v for k, v in pick.items())]
            self.assertEqual(len(picked), 1, "%s %r picks %d records" % (record, pick, len(picked)))
            self.assertEqual({k: picked[0].get(k) for k in want}, want, "%s %r" % (record, pick))

    def test_a_slot_reading_as_none_does_not_compile(self):
        scratch = tempfile.mkdtemp(prefix="kickos-table-")
        try:
            root = os.path.join(scratch, "platform")
            shutil.copytree(PLATFORM, root)
            manifest = os.path.join(scratch, "manifest.yaml")
            write(manifest, MANIFESTS["qemu-arm64.yaml"])
            report, table = emit.table_of(os.path.join(SYSTEMS, "qemu-arm64.yaml"), manifest)
            granted = [grant for grant in table.grants if grant.cap_slot is not None][0]
            # The first slot a grant ordinal lands on is the build's first dynamic index.
            width = read(os.path.join(INCLUDE, "kickos", "config", "cap_width.h"))
            first = int(re.search(r"#define KICKOS_CAP_FIRST_DYNAMIC (\d+)", width).group(1))
            results = []
            for ordinal in (0xFFFF - first - 1, 0xFFFF - first):
                granted.cap_slot = ordinal
                source = os.path.join(scratch, "table-%d.c" % ordinal)
                write(source, emit.render(table, "qemu-arm64.yaml"))
                results.append(subprocess.run(
                    [COMPILER, "-std=c11", "-pedantic-errors", "-Wall", "-Wextra", "-Werror",
                     "-I", os.path.join(TREE, "user", "include"), "-I", os.path.join(TREE, "system", "include"),
                     "-I", INCLUDE, "-c", source, "-o", source + ".o"], capture_output=True, text=True))
            self.assertEqual(results[0].returncode, 0, results[0].stderr)
            self.assertNotEqual(results[1].returncode, 0)
            self.assertIn("reads as none", results[1].stderr)
        finally:
            shutil.rmtree(scratch)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("usage: round_trip.py <host C compiler> <generated include directory>", file=sys.stderr)
        sys.exit(2)
    COMPILER = sys.argv[1]
    INCLUDE = sys.argv[2]
    if not os.path.isdir(INCLUDE):
        print("round_trip.py: no include directory %s" % INCLUDE, file=sys.stderr)
        sys.exit(2)
    unittest.main(argv=sys.argv[:1], verbosity=2)
