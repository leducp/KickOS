# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

"""The locked PMP entries of an own-image AMP node, read back from the C a system target compiles, over a model of
the check as the RISC-V Privileged ISA states it (20260120, section 3.7): the lowest-numbered entry that matches any
byte of an access decides it and must match every byte; an entry that is not locked leaves machine mode alone; and
where none matches, machine mode passes and supervisor mode does not."""

import os
import re
import shutil
import tempfile
import types
import unittest

from kickos_compose import descriptions, emit, partition
from kickos_compose.composition import device_windows
from kickos_compose.subset import Report
from test_arms import (
    CLOSED, DUO_CONSOLES, DUO_PADS_OPEN, DUO_PAIR, FAR_STDOUT, PLATFORM, RV64_AMP, RV64_CONSOLES, RV64_MANIFEST, RV64_PAIR,
    RV64_SYSTEM, duo_unswitched, mutate, panic_led, read, write,
)

MODES = ("supervisor", "machine")
R, W, X, LOCK = 1, 2, 4, 0x80
TOR, NAPOT = 1, 3
MIB = 1 << 20


def chips():
    """(name, Chip) of every chip file."""
    for name in sorted(os.listdir(PLATFORM)):
        path = os.path.join(PLATFORM, name, "chip.yaml")
        if os.path.isfile(path):
            yield name, descriptions.check_chip(path, read(path), Report())


class Entries:
    """The registers an emitted gate source seats."""

    def __init__(self, source):
        self.cfg = int(re.search(r"\.cfg = (0x[0-9A-F]+)ull", source).group(1), 16)
        self.addr = [int(word, 16) for word in re.findall(r"^        (0x[0-9A-F]+)ull, //", source, re.M)]
        assert len(self.addr) == 8, source

    def what(self, k):
        return self.cfg >> 8 * k & 0xFF

    def used(self):
        return max(k + 1 for k in range(8) if self.what(k))

    def span(self, k):
        how = self.what(k) >> 3 & 3
        if how == TOR:
            low = 0
            if k != 0:
                low = self.addr[k - 1] << 2
            return low, self.addr[k] << 2
        if how == NAPOT:
            ones = 0
            while self.addr[k] >> ones & 1:
                ones += 1
            size = 8 << ones
            return (self.addr[k] << 2) & -size, ((self.addr[k] << 2) & -size) + size
        return 0, 0

    def passes(self, mode, access, at, size=8):
        for k in range(8):
            low, high = self.span(k)
            if at + size <= low or high <= at:
                continue
            if at < low or high < at + size:
                return False
            if mode == "machine" and not self.what(k) & LOCK:
                return True
            return self.what(k) & access == access
        return mode == "machine"

    def rights(self, at):
        """What an access at `at` may do, the same in both modes, as letters."""
        found = ["".join(letter for letter, access in (("r", R), ("w", W), ("x", X)) if self.passes(mode, access, at))
                 for mode in MODES]
        assert found[0] == found[1], "0x%X: %s" % (at, found)
        return found[0]


class Pmp(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.mkdtemp(prefix="kickos-pmp-")
        shutil.copytree(PLATFORM, os.path.join(self.scratch, "platform"))
        self.manifest = os.path.join(self.scratch, "manifest.yaml")

    def tearDown(self):
        shutil.rmtree(self.scratch)

    def emitted(self, texts, manifest, edits=None, node=0, alone=False):
        """The gate source of node `node`'s build, None where it carries none."""
        write(self.manifest, manifest.replace("    node: 0\n", "    node: %d\n" % node))
        paths = []
        for k, text in enumerate(texts):
            paths.append(os.path.join(self.scratch, "systems", "node%d.yaml" % k))
            write(paths[k], mutate(text, (edits or {}).get(k, []))[0])
        if alone:
            report, made = emit.emit_system(paths[node], self.manifest)
        else:
            report, made = emit.emit_system(None, self.manifest, "table.c", paths)
        self.assertEqual([str(r) for r in report.refusals], [])
        self.assertEqual("set(KICKOS_COMPOSE_GATE 1)\n" in made[2], made[3] is not None)
        return made[3]

    def edit_chip(self, edit):
        chip = os.path.join(self.scratch, "platform", edit[0])
        write(chip, mutate(read(chip), edit[1])[0])

    def pair(self, texts, manifest, edits=None):
        return [Entries(self.emitted(texts, manifest, edits, node)) for node in range(2)]

    def expect(self, entries, spans, rights):
        for base, size in spans:
            for at in (base, base + size - 8):
                self.assertEqual(entries.rights(at), rights, "0x%X" % at)

    # Each node's image is built apart, and both sets come from the same two compositions.
    def test_each_node_reaches_every_device_and_its_own_memory_alone(self):
        first, second = self.pair(RV64_PAIR, RV64_CONSOLES, {0: FAR_STDOUT[0], 1: FAR_STDOUT[1]})
        self.assertEqual((first.used(), second.used()), (3, 4))
        self.expect(second, [(0x82000000, 28 * MIB)], "rwx")
        # The finisher and the RTC, the CLINT, the PLIC, node 0's console, and the end of what is below the RAM.
        self.expect(second, [(0x83C00000, 4 * MIB), (0x00100000, 0x2000), (0x02000000, 0x10000), (0x0C000000, 0x4000000),
                             (0x10000000, 0x9000), (0, 0x80000000)], "rw")
        self.expect(second, [(0x80000000, 32 * MIB), (0x84000000, MIB), (0x400000000, 8)], "")
        self.expect(first, [(0x82000000, 28 * MIB)], "")
        self.expect(first, [(0x83C00000, 4 * MIB)], "rw")
        self.expect(first, [(0x80000000, 32 * MIB), (0x84000000, MIB), (0, 0x80000000), (0x400000000, 8)], "rwx")

    # One above it would be closed to node 1, with nothing to say so.
    def test_every_device_of_a_chip_with_these_entries_is_below_its_memory(self):
        found = 0
        for name, chip in chips():
            if not partition.is_pmp(chip):
                continue
            found += 1
            top = partition.lowest_memory(chip)
            for device, path, base, size in device_windows(chip, None):
                self.assertLessEqual(base + size, top, "%s %s" % (name, path))
        self.assertEqual(found, 2)

    def test_the_emulated_pair_holds_a_closed_node_to_its_own(self):
        first, second = self.pair(RV64_PAIR, RV64_CONSOLES, {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [CLOSED]})
        self.expect(second, [(0x82000000, 28 * MIB)], "rwx")
        self.expect(second, [(0x83C00000, 4 * MIB), (0x02000000, 0x10000), (0x0C000000, 0x4000000), (0x00100000, 0x1000)],
                    "rw")
        # Node 0's slice, its console, the RTC and the virtio slots no composition names, and what is nobody's.
        self.expect(second, [(0x80000000, 32 * MIB), (0x10000000, 0x1000), (0x00101000, 0x1000), (0x10001000, 0x8000),
                             (0x84000000, MIB), (0, 8), (0x400000000, 8)], "")
        self.expect(first, [(0x82000000, 28 * MIB)], "")
        self.expect(first, [(0x83C00000, 4 * MIB)], "rw")
        self.expect(first, [(0x80000000, 32 * MIB), (0x84000000, MIB), (0x10000000, 0x9000), (0x00100000, 0x2000),
                            (0x02000000, 0x10000), (0x400000000, 8)], "rwx")

    def test_a_closed_node_has_the_devices_its_composition_names(self):
        held = ("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/rtc]\n")
        # One a task may ask for at run time is the node's too.
        dynamic = ("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/rtc]\n")
        for named in (held, dynamic):
            first, second = self.pair(RV64_PAIR, RV64_CONSOLES, {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [CLOSED, named]})
            self.expect(second, [(0x00101000, 0x1000)], "rw")
            self.expect(second, [(0x10000000, 0x9000), (0x00102000, 0x1000)], "")
            self.expect(first, [(0x00100000, 0x2000)], "rwx")

    def rows(self, edits, texts=RV64_PAIR, manifest=RV64_CONSOLES):
        """The rows each node's kernel reads, as (base, size, access)."""
        rows = []
        for node in range(2):
            source = self.emitted(texts, manifest, edits, node)
            found = re.findall(r"^    \{ \.base = 0x(\w+)ull, \.size = 0x(\w+)ull, .*\.node = (\d), \.access = (.*) \},$",
                               source, re.M)
            self.assertIn("kickos_gate_row_count = %d;" % len(found), source)
            self.assertEqual({row[2] for row in found}, {str(node)})
            rows.append([(int(base, 16), int(size, 16), access) for base, size, _, access in found])
        return rows

    # The kernel asks these of a device window a task gets at run time (arch_window_gate_open): a device the other
    # node's composition names is no task's here, whatever this node's kernel reaches.
    def test_an_image_carries_the_rows_of_its_own_node(self):
        held = ("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/rtc]\n")
        opened = "KICKOS_GATE_R | KICKOS_GATE_W"
        window = (0x83C00000, 4 * MIB, opened)
        slice_1 = (0x82000000, 28 * MIB, opened + " | KICKOS_GATE_X")
        first = [window, (0x82000000, 28 * MIB, "0"), (0x00101000, 0x1000, "0")]
        rows = self.rows({0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [held]})
        self.assertEqual(rows, [first, [window, slice_1, (0x10000000, 0x1000, "0"), (0, 0x80000000, opened)]])
        rows = self.rows({0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [CLOSED, held]})
        self.assertEqual(rows, [first, [window, slice_1, (0x00100000, 0x2000, opened), (0x02000000, 0x10000, opened),
                                        (0x0C000000, 0x4000000, opened)]])

    def test_a_closed_node_has_the_uart_its_kernel_or_task_drives(self):
        uart = [(0x10000000, 0x1000)]
        far = {0: [("stdout: kernel", "stdout: /amp/3")], 1: [CLOSED]}
        first, second = self.pair(RV64_PAIR, RV64_CONSOLES.replace("[/raw/uart0, none]", "[none, /raw/uart0]"), far)
        self.expect(first, uart, "rwx")
        self.expect(second, uart, "rw")
        driver = [("stdout: kernel", "stdout: /svc/console"), ("tasks:\n", "tasks:\n  - name: con\n    program: uart\n"
                   "    stack: 4096\n    priority: 12\n    devices: [/raw/uart0]\n    serves: /svc/console\n")]
        first, second = self.pair(RV64_PAIR, RV64_CONSOLES.replace("[/raw/uart0, none]", "[none, none]"),
                                  {0: far[0], 1: driver + [CLOSED]})
        self.expect(first, uart, "rwx")
        self.expect(second, uart, "rw")

    def test_the_second_core_of_the_cv1800b(self):
        # The clocks, the resets, the pads of both domains, a watchdog, the console, the firewall's page
        # beside the mailbox, and the start address of the core itself.
        others = [(0x03002000, 0x1000), (0x03003000, 0x1000), (0x03001000, 0x1000), (0x05027000, 0x1000),
                  (0x03010000, 0x1000), (0x04140000, 0x10000), (0x01901000, 0x1000), (0x020B0000, 0x1000),
                  (0x04010000, 0x10000), (0x04040000, 0x10000)]
        own = [(0x04020000, 0x20000), (0x03021000, 0x1000), (0x04180000, 0x10000)]
        every = [(0x01900000, 0x1000), (0x70000000, 0x8000000)]
        held = ("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/i2c2, /raw/i2c3, /raw/gpio1, /raw/spi0]\n"
                "    accepts: [coarse_gate]\n")
        edits = {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [held]}
        first, second = self.pair(DUO_PAIR, DUO_CONSOLES, edits)
        self.assertEqual((first.used(), second.used()), (3, 4))
        self.expect(second, own + every + others + [(0x83E00000, 2 * MIB)], "rw")
        self.edit_chip(duo_unswitched("i2c2", "i2c3", "spi0"))
        edits[1].append(CLOSED)
        first, closed = self.pair(DUO_PAIR, DUO_CONSOLES, edits)
        self.assertEqual((first.used(), closed.used()), (3, 8))
        self.expect(closed, own + every + [(0x83E00000, 2 * MIB)], "rw")
        self.expect(closed, others, "")
        for entries in (second, closed):
            self.expect(entries, [(0x82000000, 30 * MIB)], "rwx")
            self.expect(entries, [(0x80000000, 32 * MIB)], "")
        self.expect(first, [(0x82000000, 30 * MIB)], "")
        self.expect(first, others + own + every + [(0x80000000, 32 * MIB)], "rwx")

    def test_a_closed_node_has_the_port_of_a_pin_for_its_interrupt(self):
        pin = ("    serves: /amp/3\n", "    serves: /amp/3\n    pins: [AUX0, SPINOR_SCK]\n"
               "    lines: { a: /pin/AUX0, b: /pin/SPINOR_SCK }\n")
        self.edit_chip(DUO_PADS_OPEN)
        first, second = self.pair(DUO_PAIR, DUO_CONSOLES, {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [CLOSED, pin]})
        self.expect(second, [(0x03020000, 0x1000)], "rw")
        self.expect(first, [(0x03020000, 0x1000)], "rwx")
        self.expect(second, [(0x03021000, 0x1000)], "")

    def test_a_closed_node_has_the_port_of_the_led_it_names(self):
        port = [(0x03022000, 0x1000)]
        held = ("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/gpio2]\n    accepts: [coarse_gate]\n")
        edits = {0: FAR_STDOUT[0], 1: FAR_STDOUT[1] + [CLOSED]}
        self.expect(self.pair(DUO_PAIR, DUO_CONSOLES, edits)[1], port, "")
        edits[1].append(panic_led("blue"))
        first, second = self.pair(DUO_PAIR, DUO_CONSOLES, edits)
        self.assertEqual(second.used(), 6)
        self.expect(second, port, "rw")
        self.expect(second, [(0x03021000, 0x1000), (0x03023000, 0x1000), (0x03001000, 0x1000)], "")
        self.expect(first, port, "rwx")
        # Its own task may hold the port too, in the same entry.
        self.edit_chip(DUO_PADS_OPEN)
        alone = self.pair(DUO_PAIR, DUO_CONSOLES, edits)[1]
        edits[1].append(held)
        self.assertEqual(self.pair(DUO_PAIR, DUO_CONSOLES, edits)[1].addr, alone.addr)
        # Node 0's LED takes the port from no task of node 1.
        rows = self.rows({0: FAR_STDOUT[0], 1: FAR_STDOUT[1]}, DUO_PAIR, DUO_CONSOLES)
        self.assertNotIn(0x03022000, [base for base, size, access in rows[1]])

    # Node 0 started alone, and node 1's image from its composition alone.
    def test_a_node_admitted_alone_is_held_too(self):
        alone = [("shared:\n  - name: /shm/book\n    size: 64\n    partition: true\n", ""), ("    maps: { /shm/book: rw }\n", "")]
        edits = {0: alone + [("    uses: [/amp/3]\n", "")],
                 1: alone + [("    serves: /amp/3\n", "    devices: [/raw/rtc]\n")]}
        first = Entries(self.emitted(RV64_PAIR, RV64_AMP, edits, 0, alone=True))
        second = Entries(self.emitted(RV64_PAIR, RV64_AMP, edits, 1, alone=True))
        self.expect(second, [(0x00101000, 0x1000), (0x10000000, 0x9000)], "rw")
        self.expect(second, [(0x80000000, 32 * MIB)], "")
        edits[1].append(CLOSED)
        second = Entries(self.emitted(RV64_PAIR, RV64_AMP, edits, 1, alone=True))
        self.expect(first, [(0x82000000, 28 * MIB)], "")
        self.expect(first, [(0x00101000, 0x1000), (0x10000000, 0x9000)], "rwx")
        self.expect(second, [(0x00101000, 0x1000)], "rw")
        self.expect(second, [(0x80000000, 32 * MIB), (0x10000000, 0x9000)], "")

    def test_a_build_of_no_partition_carries_no_entry(self):
        self.assertIsNone(self.emitted([RV64_SYSTEM], RV64_MANIFEST, alone=True))

    def geometry(self, slices, window, closed=None):
        """Each node's entries over a chip of one block every node reaches."""
        every = [types.SimpleNamespace(base=0x02000000, size=0x10000, label="the CLINT")]
        gate = types.SimpleNamespace(kind="pmp", entries=8, every_node=every)
        memory = [types.SimpleNamespace(bases={None: 0x80000000})]
        chip = types.SimpleNamespace(name="kit", partition_gate=gate, devices={}, pins={}, memory=memory)
        manifest = types.SimpleNamespace(amp_slices=slices, amp_window=window, amp_consoles=[])
        rows = partition.derive_gate(chip, manifest, [], len(slices), self.fail, closed=closed)
        return [Entries(emit.render_entries(rows, k, "kit.yaml")) for k in range(len(slices))]

    # Three nodes of 20 MiB: no slice is a block, and none but the last has the window beside it.
    def test_a_slice_that_is_no_block_is_held_to_its_own_bytes(self):
        slices = [(0x80000000, 20 * MIB), (0x81400000, 20 * MIB), (0x82800000, 20 * MIB)]
        window = (0x83C00000, 2 * MIB)
        for node, entries in enumerate(self.geometry(slices, window)):
            for at in range(0x80000000, 0x84000000, MIB):
                rights = ""
                if node == 0:
                    rights = "rwx"
                for k, (base, size) in enumerate(slices):
                    if base <= at < base + size:
                        rights = ""
                        if k == node:
                            rights = "rwx"
                if window[0] <= at < window[0] + window[1]:
                    rights = "rw"
                self.expect(entries, [(at, MIB)], rights)

    # One left open could be written again by the machine-mode code in the node's own memory.
    def test_every_entry_that_refuses_or_bounds_is_locked(self):
        for closed in (None, {1: None}):
            for node, entries in enumerate(self.geometry([(0x80000000, 20 * MIB), (0x81400000, 20 * MIB)],
                                                         (0x82800000, 2 * MIB), closed)):
                for k in range(entries.used()):
                    last_of_node_0 = node == 0 and k + 1 == entries.used()
                    self.assertEqual(bool(entries.what(k) & LOCK), not last_of_node_0, "node %d entry %d" % (node, k))


if __name__ == "__main__":
    unittest.main()
