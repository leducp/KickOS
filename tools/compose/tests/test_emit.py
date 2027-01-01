# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

from kickos_compose import composition, descriptions, emit, manifest_fields, partition, region, supply
from kickos_compose.composition import Cache, admit_composition
from kickos_compose.manifest import read_manifest

from kickos_compose.subset import File, Report
from kickos_compose.__main__ import REFUSED
from test_arms import (
    ARM64_AMP, ARM64_OWN_UART, ARM64_PAIR, ARM64_PROGRAM_CONSOLE, C6_AMP, C6_MANIFEST, C6_PAIR, DUO_CONSOLES, DUO_PAIR, FAR_STDOUT, IMX_MANIFEST, IMX_SYSTEM,
    K64F_MANIFEST, LOCAL, LONE,
    MANIFESTS, ON_REQUEST, ON_REQUEST_SERVING, PIN_SYNC, PLATFORM, PORTS, REGION_POOLS, RIGHTS_HEADER, RIGHT_BITS, RP_AMP,
    RP_CONSOLES, RP_MANIFEST, RP_OWN_CONSOLE, RP_PAIR, RP_WATCHER, CLIENT_BITS, SELECT_BITS, SYSTEMS, TREE, XMC_KERNEL_CONSOLE, XMC_PROTECTION, XMC_TWO_I2C,
    amp_of,
    defaulted, manifest_of, mutate, panic_led, read, write,
)

sys.path.insert(0, os.path.join(TREE, "tools", "manifest"))
import genmanifest  # noqa: E402

RX_UART_SYSTEM = """version: 1
board: rx72m
stdout: /svc/console
ends: never
heap: 0
tasks:
  - name: console
    program: uart
    args: [/dev/uart0, /svc/console]
    stack: 2048
    priority: 12
    devices: [/raw/console]
    watches: [/dev/uart0]
    serves: /svc/console
"""


class Emitted(unittest.TestCase):
    """What the model of each golden composition holds, against the chip files' own figures."""

    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.mkdtemp(prefix="kickos-emit-")
        cls.root = os.path.join(cls.scratch, "platform")
        shutil.copytree(PLATFORM, cls.root)
        cls.systems = os.path.join(cls.scratch, "systems")
        shutil.copytree(SYSTEMS, cls.systems)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.scratch)

    def table(self, name, edits=(), manifest_edits=()):
        path = os.path.join(self.systems, "emitted-" + name)
        write(path, mutate(read(os.path.join(SYSTEMS, name)), edits)[0])
        manifest = os.path.join(self.scratch, "manifest.yaml")
        write(manifest, mutate(MANIFESTS[name], manifest_edits)[0])
        report, table = emit.table_of(path, manifest)
        return [str(r) for r in report.refusals], table, path, manifest

    def grants_of(self, table, task):
        entry = [t for t in table.tasks if t.name == task][0]
        return table.grants[entry.first_grant:entry.first_grant + entry.grant_count]

    def test_a_task_s_pins_are_those_of_its_device_s_board_rows_and_those_it_names(self):
        local = read(os.path.join(TREE, "user", "apps", "frdmk64f", "k64dspi", "systems", "local.yaml"))
        path = os.path.join(self.systems, "pins.yaml")
        write(path, mutate(local, [("stdout: kernel\n", "board: frdmk64f\nstdout: kernel\nheap: 0\n"),
                                   ("    program: main\n", "    program: main\n    stack: 4096\n"),
                                   ("    devices: [/raw/dspi0, /raw/gpio/2]\n",
                                    "    devices: [/raw/dspi0]\n    pins: [PTB21, PTD1]\n")])[0])
        manifest = os.path.join(self.scratch, "manifest.yaml")
        write(manifest, K64F_MANIFEST)
        report, table = emit.table_of(path, manifest)
        self.assertEqual([str(r) for r in report.refusals], [])
        # PTB21 and PTD1 by name, then /dev/spi0's PTD2, PTD3 and its chip select PTC4.
        self.assertEqual(table.pins, [53, 97, 98, 99, 68])
        self.assertEqual((table.tasks[0].first_pin, table.tasks[0].pin_count), (0, 5))
        self.assertIn("    .pin = { 53, 97, 98, 99, 68 },\n", emit.render(table, path))
        with mock.patch.object(emit, "PIN_LIMIT", 4):
            report, table = emit.table_of(path, manifest)
        self.assertIn("gives one task 5 pins, past the 4 it carries", " ".join(str(r) for r in report.refusals))

    def test_a_window_under_the_smallest_region_is_whole_eighths_of_one(self):
        coarse = types.SimpleNamespace(smallest_window=0x100, window_rule="pow2")
        fine = types.SimpleNamespace(smallest_window=0x20, window_rule="pow2")
        base = 0xD0000000
        for at, size, answer in ((0, 0x40, True), (0x40, 0x60, True), (0xE0, 0x20, True), (0, 0x100, True),
                                 (0xE0, 0x40, False), (0x10, 0x40, False), (0, 0x30, False), (0, 0, False)):
            with self.subTest(at=at, size=size):
                self.assertEqual(composition.encodable(coarse, base + at, size), answer)
        self.assertFalse(composition.encodable(fine, base, 0x60))

    def test_a_program_that_serves_a_bus_holds_its_two_endpoints(self):
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml")
        self.assertEqual(refusals, [])
        held = [(g.kind, g.name, g.cap_slot, g.target) for g in self.grants_of(table, "spi0") if g.cap_slot is not None]
        self.assertEqual(sorted(held, key=lambda grant: grant[2]),
                         [("notification", "/self/events", 0, None), ("line", "irq", 1, None),
                          ("endpoint_serve", "/dev/spi0", 2, 1), ("hold_serve", "/dev/spi0", 3, 1)])
        # The path of a server no use of which names a chip select is no bus.
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml", [("chip_selects: [selo0], rights", "rights")])
        self.assertEqual(refusals, [])
        for task in ("spi0", "sensor"):
            self.assertNotIn("hold", " ".join(g.kind for g in self.grants_of(table, task)))

    def test_a_program_stdout_names_takes_the_console(self):
        for edits, console in ((ARM64_PROGRAM_CONSOLE, True), ([ARM64_PROGRAM_CONSOLE[1], ("/raw/console]", "/raw/uart1]"),
                                                                ("[/dev/uart0]", "[/dev/uart1]")], False)):
            with self.subTest(console=console):
                refusals, table, path, manifest = self.table("qemu-arm64.yaml", edits)
                self.assertEqual(refusals, [])
                self.assertEqual([task.console for task in table.tasks], [console, False, False, False])
                source = emit.render(table, "qemu-arm64.yaml")
                self.assertEqual(source.count("KOS_TABLE_TASK_CONSOLE"), int(console))
                # In the declarations of the whole table and in those of the console's own image.
                self.assertEqual(source.count("KOS_DECL_CONSOLE"), 2 * int(console))
                report, (source, asserts, fragment, gate) = emit.emit_system(path, manifest)
                self.assertIn("set(KICKOS_COMPOSE_STDOUT \"%s\")\n" % ("kernel", "uart")[console], fragment)

    def test_the_fragment_says_whether_a_task_may_hold_the_usb_device_controller(self):
        chip_file = os.path.join(self.root, "virt_arm64", "chip.yaml")
        text = read(chip_file)
        rtc = ("  rtc: { window", "  rtc: { usb_device: true, window")
        console = ("  uart0: { window", "  uart0: { usb_device: true, window")
        spare = ("ends: never\n", "ends: never\ndynamic_devices: [/raw/uart1]\n")
        for chip_edits, edits, held in (([], ARM64_PROGRAM_CONSOLE, 0), ([rtc], [], 1), ([console], [], 0),
                                        ([console], ARM64_PROGRAM_CONSOLE, 1),
                                        ([("  uart1: { window", "  uart1: { usb_device: true, window")], [spare], 1)):
            with self.subTest(chip=chip_edits, edits=edits):
                write(chip_file, mutate(text, chip_edits)[0])
                try:
                    source, asserts, fragment, gate = self.system("qemu-arm64.yaml", edits)
                finally:
                    write(chip_file, text)
                self.assertIn("set(KICKOS_COMPOSE_USB_DEVICE %d)\n" % held, fragment)

    def test_a_use_of_a_program_s_path_carries_the_rights_it_names(self):
        first = 1 << SELECT_BITS
        for use, badge in (("/svc/sensor", 0), ("{ path: /svc/sensor }", 0),
                           ("{ path: /svc/sensor, rights: [read] }", first | 1 << RIGHT_BITS["read"]),
                           ("{ path: /svc/sensor, rights: [transfer, write] }",
                            first | 1 << RIGHT_BITS["transfer"] | 1 << RIGHT_BITS["write"])):
            with self.subTest(use=use):
                refusals, table, path, manifest = self.table("qemu-arm64.yaml",
                                                             [("uses: [/svc/sensor]", "uses: [%s]" % use)])
                self.assertEqual(refusals, [])
                self.assertEqual([g.badge for g in self.grants_of(table, "app") if g.kind == "endpoint_use"], [badge])

    def test_two_clients_of_a_program_with_the_same_rights_hold_two_badges(self):
        config = 1 << RIGHT_BITS["config"]
        use = "    uses: [{ path: /svc/sensor, rights: [config] }]\n"
        refusals, table, path, manifest = self.table(
            "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", use),
                                   ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n" + use)])
        self.assertEqual(refusals, [])
        self.assertEqual([[g.badge for g in self.grants_of(table, task) if g.path == "/svc/sensor"]
                          for task in ("app", "health")],
                         [[1 << SELECT_BITS | config], [2 << SELECT_BITS | config]])

    def test_a_line_is_claimed_by_the_trigger_its_chip_file_states(self):
        sensor = ("    maps: { /shm/history: rw }\n", "    maps: { /shm/history: rw }\n    lines: { a: /raw/usic0/sr2 }\n")
        for system, edits, task, flags in (("xmc4800-relax.yaml", [sensor], "sensor", []),
                                           ("qemu-arm64.yaml", ARM64_PROGRAM_CONSOLE, "console", ["level"]),
                                           ("qemu-arm64.yaml", [PIN_SYNC], "app", [])):
            with self.subTest(system=system, task=task):
                refusals, table, path, manifest = self.table(system, edits)
                self.assertEqual(refusals, [])
                self.assertEqual([g.flags for g in self.grants_of(table, task) if g.kind == "line"], [flags])

    def test_a_region_past_32_bits_emits_nothing(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", [("    size: 64\n", "    size: 0xFFFFF001\n")])
        self.assertEqual(table, None)
        self.assertEqual([r.split(": ")[1] for r in refusals], ["supply.size"])

    def test_user_grants_number_their_capabilities_in_declaration_order(self):
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml")
        sensor = self.grants_of(table, "sensor")
        self.assertEqual([(g.kind, g.cap_slot, g.target) for g in sensor],
                         [("endpoint_use", 0, 1), ("hold_use", 1, 1), ("endpoint_serve", 2, 2), ("region", None, 0)])
        health = self.grants_of(table, "health")
        self.assertEqual([(g.kind, g.name, g.cap_slot, g.window, g.flags) for g in health],
                         [("notification", "/self/events", 0, None, []), ("status", "/self/status", None, 0, ["ro"]),
                          ("region", "/shm/history", None, 1, ["ro"])])
        # Its own two records, rounded as a region is.
        self.assertEqual(health[1].size, 32)
        entry = table.tasks[4]
        self.assertEqual(self.watches_of(table, entry), [("spi0", 1), ("sensor", 2)])
        self.assertEqual(entry.cap_grant_count, 1)
        self.assertEqual([(r.name, r.size, r.uncached) for r in table.regions], [("/shm/history", 64, False)])
        self.assertEqual(table.ends_task, None)

    def watches_of(self, table, entry):
        return [(ref.name, ref.task) for ref in table.refs[entry.first_watch:entry.first_watch + entry.watch_count]]

    def test_two_tasks_that_use_and_watch_each_other_are_given_each_other_s_endpoint_and_signal(self):
        refusals, table, path, manifest = self.table(
            "qemu-arm64.yaml", [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    uses: [/svc/app]\n"
                                 "    watches: [/svc/app, app]\n"),
                                ("    uses: [/svc/sensor]\n", "    uses: [/svc/sensor]\n    serves: /svc/app\n"
                                 "    watches: [/svc/sensor]\n")])
        self.assertEqual(refusals, [])
        held = {task: [(g.kind, g.target, g.badge) for g in self.grants_of(table, task)
                       if g.kind in ("endpoint_use", "endpoint_serve", "watcher")] for task in ("sensor", "app")}
        self.assertEqual(held["sensor"], [("endpoint_serve", 0, 0), ("endpoint_use", 1, 0), ("watcher", 1, 1)])
        self.assertEqual(held["app"], [("endpoint_use", 0, 0), ("endpoint_serve", 1, 0), ("watcher", 0, 1)])
        self.assertEqual(self.watches_of(table, table.tasks[0]), [("/svc/app", 1), ("app", 1)])

    def test_an_empty_list_of_a_use_is_a_badge_that_names_none(self):
        client = 1 << SELECT_BITS
        for use, badge in (("{ path: /svc/sensor, rights: [] }", client),
                           ("{ path: /svc/sensor, addresses: [], rights: [] }", client),
                           ("{ path: /svc/sensor, chip_selects: [], rights: [read] }", client | 1 << RIGHT_BITS["read"]),
                           ("{ path: /svc/sensor }", 0)):
            with self.subTest(use=use):
                refusals, table, path, manifest = self.table(
                    "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n", "    uses: [%s]\n" % use)])
                self.assertEqual(refusals, [])
                self.assertEqual([g.badge for g in self.grants_of(table, "app") if g.kind == "endpoint_use"], [badge])

    def test_a_watched_path_gives_its_server_a_signal(self):
        refusals, table, path, manifest = self.table(
            "qemu-arm64.yaml", [("    watches: [sensor]\n", "    watches: [sensor, /svc/sensor]\n    uses: [/svc/sensor]\n")])
        self.assertEqual(refusals, [])
        self.assertEqual([(g.kind, g.name, g.cap_slot, g.target, g.badge) for g in self.grants_of(table, "sensor")
                          if g.cap_slot is not None],
                         [("endpoint_serve", "/svc/sensor", 0, 0, 0), ("watcher", "/svc/sensor", 1, 2, 2)])
        self.assertEqual(table.tasks[0].cap_grant_count, 2)
        entry = table.tasks[2]
        self.assertEqual(self.watches_of(table, entry), [("sensor", 0), ("/svc/sensor", 0)])

    def test_a_line_of_a_watched_device_carries_its_bit(self):
        refusals, table, path, manifest = self.table(
            "qemu-arm64.yaml", [("    devices: [/raw/rtc]\n", "    devices: [/raw/rtc, /raw/uart1]\n"
                                 "    watches: [/dev/uart1]\n"
                                 "    lines: { alarm: /raw/rtc/alarm, irq: /raw/uart1/global }\n")])
        self.assertEqual(refusals, [])
        self.assertEqual([(g.name, g.badge) for g in self.grants_of(table, "sensor") if g.kind == "line"],
                         [("alarm", 0), ("irq", 1)])
        entry = table.tasks[0]
        self.assertEqual(self.watches_of(table, entry), [("/dev/uart1", 0)])

    def lines_of(self, table, task):
        return [(g.name, g.line, g.line_index, g.flags, g.badge) for g in self.grants_of(table, task) if g.kind == "line"]

    def test_a_watched_device_gives_every_line_its_chip_file_states(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", [ARM64_OWN_UART])
        self.assertEqual(refusals, [])
        self.assertEqual(self.lines_of(table, "sensor"), [("/raw/uart1/global", 40, 0, ["level"], 1)])
        grants = [("  KICKOS_MAX_SPAWN_GRANTS: 6\n", "  KICKOS_MAX_SPAWN_GRANTS: 9\n")]
        held = ("    watches: [spi0, sensor]\n", "    devices: [/raw/usic1/ch1]\n    watches: [sensor, /raw/usic1/ch1]\n")
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml", [held], grants)
        self.assertEqual(refusals, [])
        self.assertEqual(self.lines_of(table, "health"),
                         [("/raw/usic1/sr%d" % k, 90 + k, k, [], 2) for k in range(6)])
        self.assertEqual(table.tasks[4].cap_grant_count, 7)

    def test_the_lines_a_task_names_of_a_watched_device_are_all_it_gets(self):
        held = ("    watches: [spi0, sensor]\n", "    devices: [/raw/usic1/ch1]\n    watches: [sensor, /raw/usic1/ch1]\n"
                "    lines: { rx: /raw/usic1/sr2, tx: /raw/usic1/sr4 }\n")
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml", [held])
        self.assertEqual(refusals, [])
        self.assertEqual(self.lines_of(table, "health"), [("rx", 92, 2, [], 2), ("tx", 94, 4, [], 2)])
        # A line of another device leaves the watched one's alone.
        refusals, table, path, manifest = self.table(
            "qemu-arm64.yaml", [ARM64_OWN_UART, ("    watches: [/dev/uart1]\n", "    watches: [/dev/uart1]\n    lines: { irq: /raw/rtc/alarm }\n")])
        self.assertEqual(refusals, [])
        self.assertEqual(self.lines_of(table, "sensor"),
                         [("/raw/uart1/global", 40, 0, ["level"], 1), ("irq", 34, 0, ["level"], 0)])

    def test_the_lines_of_an_instance_are_its_own(self):
        # Eight instances share a page there, so the window is refused, and the lines are given all the same.
        edits = [("    devices: [/raw/rtc]\n", "    devices: [/raw/virtio/3]\n    watches: [/raw/virtio/3]\n"
                  "    lines: { other: /raw/virtio/4/irq }\n    accepts: [bus_master]\n")]
        with mock.patch.object(composition, "check_encoding"), mock.patch.object(composition, "check_enforcement"), \
             mock.patch.object(composition, "check_memory_type"):
            refusals, table, path, manifest = self.table("qemu-arm64.yaml", edits)
        self.assertEqual(refusals, [])
        self.assertEqual(self.lines_of(table, "sensor"),
                         [("/raw/virtio/3/irq", 51, 0, [], 1), ("other", 52, 0, [], 0)])

    def test_the_uart_program_of_the_rx72m_is_given_its_three_lines(self):
        path = os.path.join(self.systems, "rx72m.yaml")
        write(path, RX_UART_SYSTEM)
        manifest = os.path.join(self.scratch, "manifest.yaml")
        write(manifest, manifest_of("rx72m", "rx72m", "rxv3", XMC_PROTECTION.replace("pow2", "granule").replace("32", "16"), 1,
                                    REGION_POOLS, (960, 4096, 512, 4096)))
        report, table = emit.table_of(path, manifest)
        self.assertEqual([str(r) for r in report.refusals], [])
        self.assertEqual(self.lines_of(table, "console"),
                         [("/raw/sci6/rxi", 86, 0, [], 1), ("/raw/sci6/txi", 87, 1, [], 1), ("/raw/sci6/eri", 269, 2, ["level"], 1)])

    def test_a_program_started_on_request_takes_the_console_stdout_names(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", [ON_REQUEST_SERVING, ("stdout: kernel", "stdout: /svc/spare")])
        self.assertEqual(refusals, [])
        self.assertEqual([(t.name, t.console, t.on_request) for t in table.tasks if t.console], [("spare", True, True)])
        self.assertIn(".flags = KOS_DECL_CONSOLE | KOS_DECL_ON_REQUEST,", emit.render(table, path))

    def test_a_port_range(self):
        refusals, table, path, manifest = self.table("qemu-x86_64.yaml")
        self.assertEqual(refusals, [])
        ports = self.grants_of(table, "sensor")[0]
        self.assertEqual((ports.kind, ports.base, ports.size),
                         ("ports", 0x70, 2))
        self.assertEqual(table.tasks[0].core_mask, 1 << 1)

    def test_an_instance_window_and_line_count_from_their_device(self):
        edits = [("devices: [/raw/rtc]",
                  "devices: [/raw/rtc, /raw/gpio]\n    lines: { irq: /raw/virtio/3/irq }"),
                 ("cache: cached", "cache: uncached"), ("ends: never", "ends: health"),
                 ("    watches: [sensor]\n", "    watches: [sensor]\n    authority: [system, memory]\n")]
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", edits)
        self.assertEqual(refusals, [])
        sensor = self.grants_of(table, "sensor")
        line = [g for g in sensor if g.kind == "line"][0]
        self.assertEqual((line.name, line.line, line.line_index, line.cap_slot), ("irq", 48 + 3, 0, 0))
        self.assertEqual([g.kind for g in sensor if g.cap_slot == 1], ["endpoint_serve"])
        self.assertEqual([(r.size, r.uncached) for r in table.regions], [(0x1000, True)])
        region = [g for g in sensor if g.kind == "region"][0]
        self.assertEqual(region.flags, ["uncached"])
        self.assertEqual((table.ends_task, table.tasks[2].authority), (2, ["memory", "system"]))
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml", [PORTS])
        self.assertEqual(refusals, [])
        port = [g for g in self.grants_of(table, "sensor") if g.path == "/raw/port/6"][0]
        self.assertEqual((port.base, port.size), (0x48028000 + 6 * 0x100, 0x100))

    def test_a_use_s_badge_carries_its_chip_selects_its_client_and_its_rights(self):
        transfer, write, read, control = (1 << RIGHT_BITS[name] for name in ("transfer", "write", "read", "control"))
        refusals, table, path, manifest = self.table(
            "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n",
                                    "    uses: [/svc/sensor, { path: /svc/console, rights: [read] }]\n")])
        self.assertEqual(refusals, [])
        uses = [(g.path, g.badge) for task in ("sensor", "app") for g in self.grants_of(table, task)
                if g.kind == "endpoint_use"]
        self.assertEqual(uses, [("/dev/spi0", 1 | 1 << SELECT_BITS | transfer), ("/svc/sensor", 0),
                                ("/svc/console", 1 << SELECT_BITS | read)])
        refusals, table, path, manifest = self.table(
            "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n",
                                    "    uses: [/svc/sensor, { path: /svc/console, rights: [write, read, control] }]\n")])
        self.assertEqual([g.badge for g in self.grants_of(table, "app") if g.path == "/svc/console"],
                         [1 << SELECT_BITS | write | read | control])

    def test_two_clients_of_one_chip_select_hold_two_badges_each_on_both_endpoints(self):
        transfer, none = 1 << RIGHT_BITS["transfer"], 1 << (SELECT_BITS - 1)
        refusals, table, path, manifest = self.table(
            "xmc4800-relax.yaml", [("    uses: [/svc/sensor]\n",
                                    "    uses: [/svc/sensor, { path: /dev/spi0, chip_selects: [none, selo0], "
                                    "rights: [transfer] }]\n")])
        self.assertEqual(refusals, [])
        held = {task: [(g.kind, g.cap_slot, g.badge) for g in self.grants_of(table, task) if g.path == "/dev/spi0"]
                for task in ("sensor", "app")}
        first, second = 1 | 1 << SELECT_BITS | transfer, none | 1 | 2 << SELECT_BITS | transfer
        self.assertEqual(held, {"sensor": [("endpoint_use", 0, first), ("hold_use", 1, first)],
                                "app": [("endpoint_use", 1, second), ("hold_use", 2, second)]})

    def test_a_task_s_own_standard_output_is_a_grant_of_no_slot(self):
        write, read = 1 << RIGHT_BITS["write"], 1 << RIGHT_BITS["read"]
        refusals, table, path, manifest = self.table(
            "xmc4800-relax.yaml",
            [("    uses: [/svc/sensor]\n", "    stdout: /svc/sensor\n    uses: [{ path: /svc/sensor, rights: [read] }]\n"),
             ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n    stdout: /svc/sensor\n")])
        self.assertEqual(refusals, [])
        held = {task: [(g.kind, g.cap_slot, g.badge) for g in self.grants_of(table, task) if g.path == "/svc/sensor"]
                for task in ("app", "health")}
        self.assertEqual(held["app"], [("stdout", None, 2 << SELECT_BITS | write), ("endpoint_use", 0, 1 << SELECT_BITS | read)])
        self.assertEqual(held["health"], [("stdout", None, 3 << SELECT_BITS | write)])

    def test_the_uses_of_an_i2c_bus_are_badged_by_address_and_its_server_gets_the_list(self):
        write, read = 1 << RIGHT_BITS["write"], 1 << RIGHT_BITS["read"]
        refusals, table, path, manifest = self.table(
            "xmc4800-relax.yaml",
            [("    uses: [/svc/sensor]\n", "    uses: [{ path: /svc/sensor, addresses: [0x68, 0x268], rights: [read] }]\n"),
             ("    watches: [spi0, sensor]\n", "    watches: [spi0, sensor]\n    uses: "
              "[{ path: /svc/sensor, addresses: [0x1E, 0x68], rights: [write] }]\n")])
        self.assertEqual(refusals, [])
        held = {task: [(g.kind, g.badge) for g in self.grants_of(table, task) if g.path == "/svc/sensor"]
                for task in ("sensor", "app", "health")}
        self.assertEqual(held["app"], [("endpoint_use", 0b011 | 1 << SELECT_BITS | read)])
        self.assertEqual(held["health"], [("endpoint_use", 0b101 | 2 << SELECT_BITS | write)])
        self.assertIn(("endpoint_serve", 0), held["sensor"])
        self.assertNotIn("hold_serve", [kind for kind, badge in held["sensor"]], "no transaction to hold")
        text = emit.render(table, path)
        self.assertRegex(text, r"\.addresses_\d+ = \{ 0x68, 0x268, 0x1E \},")
        self.assertRegex(text, r"\.base = offsetof\(struct kickos_table_image, addresses_\d+\),\n +\.size = 3,")

    def test_two_i2c_buses_number_their_addresses_and_clients_apart(self):
        write, read = 1 << RIGHT_BITS["write"], 1 << RIGHT_BITS["read"]
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml", XMC_TWO_I2C)
        self.assertEqual(refusals, [])
        self.assertEqual([(g.path, g.addresses) for g in table.grants if g.addresses],
                         [("/svc/sensor", [0x68, 0x268, 0x1E]), ("/svc/second", [0x2A, 0x68])])
        uses = [(task, g.path, g.badge) for task in ("app", "health") for g in self.grants_of(table, task)
                if g.kind == "endpoint_use"]
        self.assertEqual(uses, [("app", "/svc/sensor", 0b011 | 1 << SELECT_BITS | read),
                                ("health", "/svc/second", 0b011 | 1 << SELECT_BITS | write),
                                ("health", "/svc/sensor", 0b101 | 2 << SELECT_BITS | read | write)])

    def test_the_shipped_programs_are_the_folders_of_system_service(self):
        folder = os.path.join(TREE, "system", "service")
        self.assertEqual(sorted(composition.SHIPPED_PROGRAMS),
                         sorted(name for name in os.listdir(folder) if os.path.isdir(os.path.join(folder, name))))

    def test_a_chip_select_s_bit_is_its_place_in_the_board_s_row(self):
        def row(name, path, chip_selects, device_class="spi"):
            return types.SimpleNamespace(name=name, path=path, chip_selects=chip_selects, device_class=device_class)

        board = types.SimpleNamespace(devices=[
            row("/dev/spi0", "/raw/spi0", ["GPIO7"]), row("/dev/uart0", "/raw/uart0", [], "uart"),
            row("/dev/spi1", "/raw/spi1", ["GPIO8", "GPIO7"]), row("/dev/spi2", "/raw/spi1", ["GPIO1"])])
        manifest = types.SimpleNamespace(select_bits=SELECT_BITS)

        def mask(names, devices, args):
            server = types.SimpleNamespace(unresolved=False, args=args,
                                           grants=[types.SimpleNamespace(path=path) for path in devices])
            task = types.SimpleNamespace(use_selects={"/svc/bus": (names, None)})
            return composition.select_mask(None, task, "/svc/bus", server, manifest, board)

        # Its bus is the one its `args` name, whatever comes first in its `devices`.
        both = ("/raw/uart0", "/raw/spi0", "/raw/spi1")
        for names, bits in ((["GPIO8"], 1), (["GPIO7"], 2), (["GPIO7", "GPIO8"], 3), (["none"], 1 << (SELECT_BITS - 1))):
            self.assertEqual(mask(names, both, ["/dev/spi1", "/svc/bus"]), bits)
        self.assertEqual(mask(["GPIO1"], both, ["/dev/spi2", "/svc/bus"]), 1)
        # Named in no `args`: the first board device over the one bus it holds.
        self.assertEqual(mask(["GPIO7"], ("/raw/spi1",), []), 2)

    def test_a_line_grant_is_emitted_as_its_cluster_numbers_it(self):
        m7 = manifest_of("imx8mp-evk", "imx8mp", "armv7m", XMC_PROTECTION, 1, REGION_POOLS,
                         (960, 4096, 512, 4096))
        emitted = []
        for cluster, manifest_text in (("a53", IMX_MANIFEST), ("m7", m7)):
            path = os.path.join(self.systems, "emitted-imx8mp-%s.yaml" % cluster)
            write(path, mutate(IMX_SYSTEM, [("cluster: a53\n", "cluster: %s\n" % cluster)])[0])
            manifest = os.path.join(self.scratch, "manifest.yaml")
            write(manifest, manifest_text)
            report, table = emit.table_of(path, manifest)
            self.assertEqual([str(r) for r in report.refusals], [])
            emitted.append([g.line for g in self.grants_of(table, "audio") if g.kind == "line"])
        self.assertEqual(emitted, [[90 + 32], [90]])

    def test_the_init_lowers_itself_above_the_lowest_unless_the_composition_states_its_priority(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml")
        self.assertEqual(refusals, [])
        self.assertEqual(table.init_priority, 2)
        source, asserts, fragment, gate = self.system("qemu-arm64.yaml")
        self.assertIn("\n        .init_priority = 2,\n", source)
        narrowed = [("  priority: [1, 31]\n", "  priority: [4, 31]\n")]
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", manifest_edits=narrowed)
        self.assertEqual(refusals, [])
        self.assertEqual(table.init_priority, 5)
        edits = [("heap: 65536\n", "heap: 65536\ninit: { priority: 7 }\n")]
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", edits)
        self.assertEqual(refusals, [])
        self.assertEqual(table.init_priority, 7)
        source, asserts, fragment, gate = self.system("qemu-arm64.yaml", edits)
        self.assertIn("\n        .init_priority = 7,\n", source)

    def test_a_refused_composition_emits_nothing(self):
        edits = [("devices: [/raw/rtc]", "devices: [/raw/rtc9]")]
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", edits)
        self.assertNotEqual(refusals, [])
        self.assertEqual(table, None)
        report, texts = emit.emit_system(path, manifest)
        self.assertEqual(texts, None)

    def test_a_table_layout_the_tool_does_not_emit_is_refused(self):
        edits = [("  table: 18\n", "  table: 9\n")]
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", manifest_edits=edits)
        self.assertEqual(table, None)
        self.assertEqual([r.split(": ")[1] for r in refusals], ["form.version"])

    def test_a_file_name_past_ascii_is_escaped(self):
        path = os.path.join(self.systems, "syst\u00e8me.yaml")
        write(path, read(os.path.join(SYSTEMS, "qemu-arm64.yaml")))
        manifest = os.path.join(self.scratch, "manifest.yaml")
        write(manifest, MANIFESTS["qemu-arm64.yaml"])
        output = os.path.join(self.scratch, "table.c")
        env = dict(os.environ)
        env["PYTHONPATH"] = os.path.join(TREE, "tools", "compose")
        run = subprocess.run([sys.executable, "-m", "kickos_compose", "emit", path, "--manifest", manifest,
                              "-o", output], env=env, capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("// GENERATED by kickos_compose emit from syst\\xe8me.yaml;", read(output))

    def system(self, name, edits=()):
        refusals, table, path, manifest = self.table(name, edits)
        self.assertEqual(refusals, [])
        report, texts = emit.emit_system(path, manifest)
        self.assertEqual([str(r) for r in report.refusals], [])
        return texts

    def test_the_table_defines_the_symbol_kickos_kernel_requires(self):
        source, asserts, fragment, gate = self.system("qemu-arm64.yaml")
        self.assertIn("\nchar const kickos_link_one_system_target = 1;\n", source)

    def test_the_fragment_carries_the_board_s_psci_conduit_unless_the_composition_states_one(self):
        self.assertIn("\nset(KICKOS_COMPOSE_PSCI_EL1 \"hvc\")\n", self.system("qemu-arm64.yaml")[2])
        stated = self.system("qemu-arm64.yaml", [("version: 1\n", "version: 1\nboot: { psci_el1: smc }\n")])
        self.assertIn("\nset(KICKOS_COMPOSE_PSCI_EL1 \"smc\")\n", stated[2])
        self.assertIn("\nset(KICKOS_COMPOSE_PSCI_EL1 \"\")\n", self.system("xmc4800-relax.yaml")[2])

    def test_a_board_stating_no_conduit_leaves_an_armv8a_kernel_on_smc(self):
        board = os.path.join(self.root, "virt_arm64", "qemu-arm64.yaml")
        stated = read(board)
        write(board, mutate(stated, [("boot: { psci_el1: hvc }\n", "")])[0])
        try:
            fragment = self.system("qemu-arm64.yaml")[2]
        finally:
            write(board, stated)
        self.assertIn("\nset(KICKOS_COMPOSE_PSCI_EL1 \"smc\")\n", fragment)

    def test_each_reserved_stack_pays_its_own_image_s_thread_local_carve(self):
        source, asserts, fragment, gate = self.system("qemu-arm64.yaml")
        stacks = [line for line in asserts.splitlines() if line.endswith("_tls_carve,")]
        # Three words, a vector of the name and its null, and the name, in 16-byte steps.
        self.assertEqual(stacks, ["ASSERT(4096 >= 2816 + 48 + __kickos_image1_tls_carve,",
                                  "ASSERT(8192 >= 2816 + 48 + __kickos_image2_tls_carve,",
                                  "ASSERT(4096 >= 2816 + 48 + __kickos_image3_tls_carve,"])
        self.assertIn("task `app`'s 8192-byte stack cannot hold its image's thread-local block", asserts)
        self.assertIn("PROVIDE(__kickos_image2_tls_carve = __kickos_tls_carve);", asserts)
        # A translating board places no task's stack in a region arena.
        self.assertNotIn("__kickos_ram_end", asserts)

    def test_a_stack_holds_its_task_s_args(self):
        args = ("    program: sensor\n", "    program: sensor\n    args: [/dev/uart1, /svc/gps]\n")
        # 3 + 4 words and 27 bytes, on 64 bits then on 32.
        asserts = self.system("qemu-arm64.yaml", [args])[1]
        self.assertIn("ASSERT(4096 >= 2816 + 96 + __kickos_image1_tls_carve,", asserts)
        asserts = self.system("xmc4800-relax.yaml", [args])[1]
        self.assertIn("ASSERT(4096 >= 960 + 64 + __kickos_image3_tls_carve,", asserts)
        self.assertIn("the 64 bytes of its argv above the 960 bytes of KICKOS_MIN_STACK_SIZE, so "
                      "its `stack` in ", asserts)
        # Every task's stack is checked, one without `args` too.
        self.assertEqual(asserts.count("_tls_carve,\n"), 5)

    def test_args_follow_the_name_in_argv(self):
        def edits(text):
            return [("    program: sensor\n", "    program: sensor\n    args: %s\n" % text)]

        refusals, table, path, manifest = self.table("qemu-arm64.yaml", edits("[/dev/uart1, yes, \"115200\", \"\"]"))
        self.assertEqual(refusals, [])
        self.assertEqual([task.argv for task in table.tasks], [["sensor", "/dev/uart1", "yes", "115200", ""], [], []])
        source = self.system("qemu-arm64.yaml", edits("[\"\\u00e9\\t\\\"??/\"]"))[0]
        self.assertIn("\"\\303\\251\\011\\042\\077\\077/\"", source)
        # Nothing of it where no task states one.
        plain = self.system("qemu-arm64.yaml")[0]
        self.assertNotIn("args", plain)
        self.assertEqual(self.system("qemu-arm64.yaml", edits("[]"))[0], plain)

    def test_args_that_cannot_reach_main_are_refused_in_plain_words(self):
        bounds = [("  KICKOS_MAX_SPAWN_GRANTS: 6\n",
                   "  KICKOS_MAX_SPAWN_GRANTS: 6\n  KICKOS_MAX_ARGC: 3\n  KICKOS_ARGV_MAX: 27\n")]
        rows = [
            ("/dev/uart1", "form.type: task `sensor` args must be a list, not `/dev/uart1`"),
            ("[a, { b: c }]", "form.type: task `sensor` argv[2] must be a string, not a mapping"),
            ("[a, 115200]", "form.type: task `sensor` argv[2] is `115200`, which YAML reads as a number; an argument "
             "is a string, so quote it: \"115200\""),
            ("[false]", "form.type: task `sensor` argv[1] is `false`, which YAML reads as a boolean; an argument is a "
             "string, so quote it: \"false\""),
            ("[null]", "form.type: task `sensor` argv[1] must be a string, not an empty value; an empty string is "
             "written \"\""),
            ("[\"a\\0b\"]", "form.text: task `sensor` argv[1] holds a NUL, which ends the string `main` reads"),
            ("[a, b, c]", "supply.args: task `sensor` has an argv of 4 strings, its name the first, and the kernel "
             "copies at most 3, so KICKOS_MAX_ARGC would have to grow"),
            ("[/dev/uart10, /svc/gps]", "supply.args: task `sensor` has an argv of 28 bytes, its name and the NUL of "
             "each string counted, and the kernel copies at most 27, so KICKOS_ARGV_MAX would have to grow"),
        ]
        for text, message in rows:
            with self.subTest(args=text):
                refusals = self.table("qemu-arm64.yaml", [("    program: sensor\n", "    program: sensor\n    args: %s\n" % text)],
                                      bounds)[0]
                self.assertEqual([r.split(": ", 1)[1] for r in refusals], [message])

    def test_the_arena_is_replayed(self):
        source, asserts, fragment, gate = self.system(
            "xmc4800-relax.yaml", [("    args: [/dev/uart0, /svc/console]\n", ""), ("    args: [/dev/spi0, /dev/spi0]\n", "")])
        placed = [line for line in asserts.splitlines() if re.match(r"__kickos_system_arena_\d+ = ", line)]
        self.assertTrue(placed[0].startswith("__kickos_system_arena_0 = "))
        self.assertIn("__kickos_system_arena_a_0 = ALIGN(__kickos_system_arena_gs_start, 0x200);", asserts)
        self.assertIn("__kickos_system_arena_b_1 = ALIGN(__kickos_system_arena_0, ", asserts)
        self.assertEqual(asserts.count("<= __kickos_system_ranges,"), len(placed))
        self.assertIn("__kickos_system_ranges = __kickos_system_range_t_start;", asserts)
        self.assertIn("the arena cannot hold root's boot stack", asserts)
        self.assertIn("task `sensor`'s stack", asserts)

    def test_a_task_s_ram_bytes_are_carved_off_the_top_and_bound_every_block(self):
        source, asserts, fragment, gate = self.system(
            "xmc4800-relax.yaml", [("budgets: { threads: 1 }\n", "budgets: { threads: 1, ram_bytes: 0x6000 }\n")])
        self.assertIn("__kickos_system_range_t_start = __kickos_ram_end;", asserts)
        self.assertRegex(asserts, r"__kickos_system_range_b_\d+ = \(__kickos_system_range_t_start - 0x6000\) / 0x4000 \* 0x4000;")
        self.assertRegex(asserts, r"__kickos_system_ranges = __kickos_system_range_t_\d+;")
        self.assertIn("ASSERT(__kickos_boot_top <= __kickos_system_ranges,", asserts)
        self.assertRegex(asserts, r"the 24576 bytes task `\w+` sets aside")

    DMA = [("ends: never\n", "ends: never\naccepts: [cached_incoherent]\ndma: { /raw/dma: 0x1800, /raw/dma2: 0x5001 }\n"),
           ("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/dma, /raw/dma2]\n    accepts: [bus_master]")]
    DMA_CHIP = ("  gpio: { window", "  dma: { window: [0x09020000, 0x1000], bus_master: true }\n"
                "  dma2: { window: [0x09050000, 0x2000], bus_master: true }\n  gpio: { window")

    def test_each_dma_block_is_a_row_of_whole_pages_and_a_run_no_budget_pays_for(self):
        chip_file = os.path.join(self.root, "virt_arm64", "chip.yaml")
        text = read(chip_file)
        write(chip_file, mutate(text, [self.DMA_CHIP])[0])
        try:
            source, asserts, fragment, gate = self.system("qemu-arm64.yaml", self.DMA)
            pools = self.sized("qemu-arm64.yaml", self.DMA)[0]
        finally:
            write(chip_file, text)
        self.assertIn('set(KICKOS_COMPOSE_DMA "{0x9050000u, 0x2000u, 0x6000u}, {0x9020000u, 0x1000u, 0x2000u}")', fragment)
        frames = int(re.search(r"set\(KICKOS_COMPOSE_POOL_FRAMES (\d+)\)", fragment).group(1))
        self.assertGreater(frames, 0x8000)
        self.assertEqual(frames % 0x1000, 0)
        self.assertEqual(pools["frame_runs"], self.sized("qemu-arm64.yaml")[0]["frame_runs"] + 2)
        source, asserts, fragment, gate = self.system("qemu-arm64.yaml")
        self.assertIn('set(KICKOS_COMPOSE_DMA "")', fragment)
        self.assertIn("set(KICKOS_COMPOSE_POOL_FRAMES 0)", fragment)

    def test_a_region_board_carves_the_dma_blocks_with_the_ranges_the_largest_alignment_first(self):
        source, asserts, fragment, gate = self.system(
            "xmc4800-relax.yaml",
            [("budgets: { threads: 1 }\n", "budgets: { threads: 1, ram_bytes: 0x6000 }\n"),
             ("ends: never\n", "ends: never\naccepts: [bus_master]\ndynamic_devices: [/raw/gpdma0, /raw/gpdma1]\n"
              "dma: { /raw/gpdma0: 100, /raw/gpdma1: 0x5000 }\n")])
        self.assertIn('set(KICKOS_COMPOSE_DMA "{0x50018000u, 0x8000u, 0x8000u}, {0x50014000u, 0x4000u, 0x80u}")', fragment)
        order = re.findall(r"^__kickos_system_range_(dma\d+|\d+) = ", asserts, re.M)
        self.assertEqual((order[0], order[-1]), ("dma0", "dma1"))
        self.assertGreater(len(order), 2)
        self.assertIn("__kickos_system_ranges = __kickos_system_range_t_dma1;", asserts)
        self.assertIn("the 32768 bytes device `/raw/gpdma1` sets aside with its `dma`", asserts)

    def system_heap(self, edits, manifest_edits=()):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", edits, manifest_edits)
        self.assertEqual(refusals, [])
        report, texts = emit.emit_system(path, manifest)
        return texts

    def test_a_composition_naming_no_board_takes_what_it_leaves_out_from_the_board_default(self):
        default = os.path.join("boards", "qemu-arm64", "composition.yaml")
        os.makedirs(os.path.dirname(os.path.join(self.scratch, default)), exist_ok=True)
        write(os.path.join(self.scratch, default), mutate(read(os.path.join(TREE, default)),
                                                          [("heap: 65536\n", "heap: 12288\n"),
                                                           ("    stack: 20480\n", "    stack: 24576\n")])[0])
        refusals, table, path, manifest = self.table(
            "qemu-arm64.yaml", [("board: qemu-arm64\n", ""), ("heap: 65536\n", ""), ("    stack: 8192\n", "")],
            [("descriptions:\n", "default:\n  composition: %s\ndescriptions:\n" % default)])
        self.assertEqual(refusals, [])
        self.assertEqual([(t.name, t.stack) for t in table.tasks if t.name == "app"], [("app", 24576)])
        report, (source, asserts, fragment, gate) = emit.emit_system(path, manifest)
        self.assertIn("set(KICKOS_COMPOSE_HEAP 12288)\n", fragment)

    def test_the_cores_of_a_task_are_the_bits_of_its_mask(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", [("    cores: [2]\n", "    cores: [3, 0]\n")])
        self.assertEqual(refusals, [])
        self.assertEqual({t.name: t.core_mask for t in table.tasks}, {"sensor": 0x2, "app": 0x9, "health": 0})
        self.assertIn("            .core_mask = 0x9u,\n", emit.render(table, path))

    def test_a_ceiling_left_out_is_the_priority(self):
        refusals, table, path, manifest = self.table(
            "qemu-arm64.yaml", [("    priority: 9\n", "    priority: 9\n    ceiling: 12\n")])
        self.assertEqual(refusals, [])
        self.assertEqual({t.name: (t.priority, t.ceiling) for t in table.tasks},
                         {"sensor": (9, 12), "app": (8, 8), "health": (10, 10)})

    # User code reads the table's places: each window of a task has one, from 0 with no gap.
    def test_each_window_of_a_task_has_a_place_of_its_own(self):
        lined = [("devices: [/raw/rtc]", "devices: [/raw/rtc, /raw/gpio]\n    lines: { irq: /raw/virtio/3/irq }"),
                  ("cache: cached", "cache: uncached"),
                  ("    watches: [sensor]\n", "    watches: [sensor]\n    authority: [system, memory]\n")]
        systems = [("xmc4800-relax.yaml", []), ("qemu-x86_64.yaml", []), ("qemu-arm64.yaml", lined)]
        placed = 0
        for name, edits in systems:
            refusals, table, path, manifest = self.table(name, edits)
            self.assertEqual(refusals, [], name)
            for task in table.tasks:
                declared = [g for g in emit.decl_grants(table, task) if g.kind in ("window", "ports")]
                held = table.grants[task.first_grant:task.first_grant + task.grant_count]
                windows = [g for g in held if g.window is not None]
                self.assertEqual(sorted(g.window for g in windows), list(range(len(windows))), task.name)
                placed = placed + len(declared)
                for g in declared:
                    self.assertIsNotNone(g.window, "%s %s" % (task.name, g.path))
        self.assertGreater(placed, 0, "no device window was read")

    def test_each_task_is_declared_in_table_order_with_its_static_grants(self):
        edits = [("devices: [/raw/rtc]",
                  "devices: [/raw/rtc, /raw/gpio]\n    lines: { irq: /raw/virtio/3/irq }"),
                 ("cache: cached", "cache: uncached"),
                 ("    watches: [sensor]\n", "    watches: [sensor]\n    authority: [system, memory]\n")]
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", edits)
        self.assertEqual(refusals, [])
        decls = "\n".join(emit.render_decls(table, table.tasks))
        self.assertIn("    struct kos_task_decl decl[%d];" % len(table.tasks), decls)
        sensor = [n for n, t in enumerate(table.tasks) if t.name == "sensor"][0]
        held = emit.decl_grants(table, table.tasks[sensor])
        self.assertEqual(sorted(g.kind for g in held), ["line", "window", "window"])
        self.assertIn("{ .kind = KOS_DECL_DEVICE, .size = 0x1000u, .base = 0x9030000u }", decls)
        self.assertIn("{ .kind = KOS_DECL_LINE, .line = %d, .line_index = 0 }" % (48 + 3), decls)
        entry = decls.split("    .decl = {")[1].split("        [%d] = {" % sensor)[1].split("        },")[0]
        self.assertIn(".priority = %d," % table.tasks[sensor].priority, entry)
        self.assertIn(".ceiling = %d," % table.tasks[sensor].ceiling, entry)
        self.assertIn(".grant_count = 3,", entry)
        self.assertIn(".flags = KOS_DECL_RESTARTS,", entry)
        self.assertIn(".grants = offsetof(struct kickos_image_decls, grant) + ", entry)
        self.assertIn(".name = offsetof(struct kickos_image_decls, names) + ", entry)
        report, (source, asserts, fragment, gate) = emit.emit_system(path, manifest)
        self.assertIn("set(KICKOS_COMPOSE_DECLS %d)\n" % len(table.tasks), fragment)

        refusals, table, path, manifest = self.table("xmc4800-relax.yaml")
        self.assertEqual(refusals, [])
        decls = "\n".join(emit.render_decls(table, table.tasks))
        self.assertIn(".flags = KOS_DECL_CONSOLE,", decls)

    # The pools KICKOS_SYSTEM_POOLS takes, and the kind whose budgets each sums.
    SIZED = (("threads", "THREADS"), ("endpoints", "ENDPOINTS"), ("notifies", "NOTIFICATIONS"),
             ("irq_bindings", "IRQ_BINDINGS"), ("frame_runs", "FRAME_RUNS"), ("ram_owners", "RAM_BLOCKS"),
             ("cap_slab", "CAP_SLOTS"))
    POOLS = ("threads", "tasks", "domains", "endpoints", "notifies", "irq_bindings", "frame_runs", "ram_owners",
             "cap_slab", "cap_dir")
    KINDS = ("THREADS", "RAM_BYTES", "RAM_BLOCKS", "PAGES", "ENDPOINTS", "NOTIFICATIONS", "IRQ_BINDINGS",
             "FRAME_RUNS", "CAP_SLOTS")

    def sized(self, name, edits=(), manifest_edits=()):
        """(each pool's emitted size, each declaration's emitted budgets, the init's), read back from
        the emitted C and fragment, never from the tool's model."""
        refusals, table, path, manifest = self.table(name, edits, manifest_edits)
        self.assertEqual(refusals, [])
        report, (source, asserts, fragment, gate) = emit.emit_system(path, manifest)
        pools = re.search(r'set\(KICKOS_COMPOSE_POOLS "([0-9;]*)"\)', fragment).group(1).split(";")
        init = re.search(r'set\(KICKOS_COMPOSE_INIT_BUDGETS "([0-9;]*)"\)', fragment).group(1).split(";")
        whole = source.split("#if KOS_TABLE_ALL\n")[1].split("#elif")[0]
        decls = []
        for block in re.findall(r"\.budgets = \{(.*?)\}", whole, re.S):
            decls.append({kind: int(figure) for kind, figure in re.findall(r"\[KOS_BUDGET_(\w+)\] = (\d+)u", block)})
        return (dict(zip(self.POOLS, (int(n) for n in pools))), decls,
                dict(zip(self.KINDS, (int(n) for n in init))), table)

    def check_sums(self, name, edits=(), manifest_edits=(), reserve=None, cores=1, translating=False,
                   blocks=1):
        reserve = reserve or {}
        pools, decls, init, table = self.sized(name, edits, manifest_edits)
        console = "\nstdout: kernel\n" not in read(os.path.join(self.systems, "emitted-" + name))
        for pool, kind in self.SIZED:
            total = init[kind] + reserve.get(kind, 0) + sum(decl.get(kind, 0) for decl in decls)
            if pool == "ram_owners" and translating:
                total = 0
            if pool == "frame_runs" and not translating:
                total = 0
            if pool == "endpoints" and console:
                total = total + 1  # the kernel's standard output
            self.assertEqual(pools[pool], total, "%s is not the sum of the %s budgets" % (pool, kind))
        self.assertEqual(pools["tasks"], cores + 1 + len(decls))
        if translating:
            self.assertEqual(pools["domains"], 3 + 3 * len(decls))
        else:
            self.assertEqual(pools["domains"], 2 + max(1, blocks))
        # A directory row seats the widest table, a declaration's or the init's.
        widest = max([init["CAP_SLOTS"]] + [decl["CAP_SLOTS"] for decl in decls])
        self.assertEqual(pools["cap_dir"], min(widest, 248) // 8)
        for decl in decls:
            self.assertEqual(decl["CAP_SLOTS"] % 8, 0)
        return pools, decls, init

    def test_a_restart_without_a_count_is_named_in_the_table(self):
        for restart, stated in (("always", "KOS_RESTART_ALWAYS"), ("{ max: 254 }", "254")):
            refusals, table, path, manifest = self.table("qemu-arm64.yaml", [("restart: { max: 3 }", "restart: " + restart)])
            self.assertEqual(refusals, [])
            source = emit.render(table, path)
            self.assertIn("            .restart_max = %s,\n" % stated, source)
            self.assertIn(".flags = KOS_DECL_RESTARTS,", source)

    def test_every_pool_is_the_sum_of_its_budgets(self):
        self.check_sums("xmc4800-relax.yaml")
        self.check_sums("qemu-arm64.yaml", cores=4, translating=True)
        self.check_sums("qemu-x86_64.yaml", cores=2, translating=True)

    # The kernel's standard output holds an endpoint no budget pays for, where there is a console.
    def test_a_published_console_adds_one_endpoint_and_no_budget(self):
        pools, decls, init = self.check_sums("xmc4800-relax.yaml")
        budgets = init["ENDPOINTS"] + sum(decl["ENDPOINTS"] for decl in decls)
        self.assertEqual(pools["endpoints"], budgets + 1)
        kernel = self.sized("xmc4800-relax.yaml", XMC_KERNEL_CONSOLE)
        self.assertEqual(kernel[0]["endpoints"],
                         kernel[2]["ENDPOINTS"] + sum(decl["ENDPOINTS"] for decl in kernel[1]))

    # A creator may pass a task started on request a block, which takes a domain of its own on a region board.
    def test_a_region_board_sizes_its_domains_by_the_tasks_started_on_request(self):
        second = (ON_REQUEST[0], ON_REQUEST[1] + ON_REQUEST[1][len(ON_REQUEST[0]):].replace("spare", "spare2"))
        self.check_sums("xmc4800-relax.yaml", blocks=0)
        self.check_sums("xmc4800-relax.yaml", [ON_REQUEST], blocks=1)
        self.check_sums("xmc4800-relax.yaml", [second], blocks=2)

    def test_a_stated_budget_default_and_reserve_size_the_pools(self):
        edits = [("budgets: { threads: 1 }\n", "budgets: { threads: 3, notifications: 2 }\n"
                  "reserve: { threads: 5, endpoints: 2, ram_blocks: 4 }\n"),
                 ("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { threads: 6, endpoints: 9 }\n")]
        pools, decls, init = self.check_sums("xmc4800-relax.yaml", edits,
                                             reserve={"THREADS": 5, "ENDPOINTS": 2, "RAM_BLOCKS": 4})
        threads = sorted(decl["THREADS"] for decl in decls)
        # The defaulted tasks' 3, and the sensor's 6.
        self.assertEqual(threads, [3, 3, 3, 3, 6])
        self.assertIn(9, [decl["ENDPOINTS"] for decl in decls])
        self.assertEqual(init["THREADS"], 1)

    def test_a_default_below_what_a_task_holds_is_raised_to_it(self):
        pools, decls, init = self.check_sums("xmc4800-relax.yaml",
                                             manifest_edits=[("  endpoints: { default: 4,", "  endpoints: { default: 0,")])
        # The sensor serves one endpoint and uses the bus's.
        self.assertIn(2, [decl["ENDPOINTS"] for decl in decls])

    def test_a_task_s_table_is_as_stated_in_whole_chunks(self):
        edits = [("heap: 16384\n", "heap: 16384\ncaps: 12\n"),
                 ("    serves: /svc/sensor\n", "    serves: /svc/sensor\n    budgets: { threads: 6 }\n    caps: 100\n")]
        pools, decls, init = self.check_sums("xmc4800-relax.yaml", edits)
        # The sensor's own, and the composition's for every other task, however many threads each has.
        self.assertEqual(sorted(decl["CAP_SLOTS"] for decl in decls), [16, 16, 16, 16, 104])

    def test_a_task_s_table_defaults_to_a_slot_per_object_and_per_capability_it_is_passed(self):
        edits = [("    serves: /svc/sensor\n", "    serves: /svc/sensor\n"
                  "    budgets: { endpoints: %d, notifications: 9, irq_bindings: 5 }\n")]
        # The reserved index, the objects, and the three it is passed: its endpoint, its notification
        # and its line.
        for endpoints, slots in ((6, 24), (7, 32)):
            stated = [(old, new % endpoints) for old, new in edits]
            pools, decls, init = self.check_sums("xmc4800-relax.yaml", stated)
            mine = [decl["CAP_SLOTS"] for decl in decls if decl["ENDPOINTS"] == endpoints]
            self.assertEqual(mine, [slots])
        # Never past the widest table.
        pools, decls, init = self.check_sums("xmc4800-relax.yaml", [(edits[0][0], edits[0][1] % 250)])
        self.assertIn(248, [decl["CAP_SLOTS"] for decl in decls])

    def test_the_init_s_table_is_what_it_holds_in_whole_chunks(self):
        run = self.cost("qemu-x86_64.yaml")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        holds = int(re.search(r"^cap_slots (\d+)$", run.stdout, re.M).group(1))
        pools, decls, init = self.check_sums("qemu-x86_64.yaml", cores=2, translating=True)
        self.assertEqual(init["CAP_SLOTS"], (holds + 7) // 8 * 8)

    def test_the_fragment_names_the_program_serving_stdout(self):
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml")
        report, (source, asserts, fragment, gate) = emit.emit_system(path, manifest)
        self.assertIn("set(KICKOS_COMPOSE_STDOUT \"uart\")\n", fragment)
        source, asserts, fragment, gate = self.system_heap([])
        self.assertIn("set(KICKOS_COMPOSE_STDOUT \"kernel\")\n", fragment)

    def test_the_fragment_carries_the_panic_led(self):
        text = ("version: 1\nboard: %s\nstdout: kernel\nends: never\n%sheap: 0\ntasks:\n  - name: main\n    program: main\n"
                "    stack: 1024\n    priority: 9\n")
        path = os.path.join(self.systems, "led.yaml")
        manifest = os.path.join(self.scratch, "manifest.yaml")
        for board, build, line, led in (
                ("xmc4800-relax", MANIFESTS["xmc4800-relax.yaml"], "", "0x48028500, 5, 9, KICKOS_LED_HIGH"),
                ("xmc4800-relax", MANIFESTS["xmc4800-relax.yaml"], "panic_led: led2\n", "0x48028500, 5, 8, KICKOS_LED_HIGH"),
                ("xmc4800-relax", MANIFESTS["xmc4800-relax.yaml"], "panic_led: none\n", "0, 0, 0, KICKOS_LED_NONE"),
                ("esp32c6-wroom", C6_MANIFEST, "accepts: [no_protection, no_privilege_split]\n",
                 "0x60091000, 0, 8, KICKOS_LED_ADDRESSABLE"),
                ("frdmk64f", K64F_MANIFEST, "", "0x400FF040, 1, 22, KICKOS_LED_LOW"),
                ("frdmk64f", K64F_MANIFEST, "panic_led: blue\n", "0x400FF040, 1, 21, KICKOS_LED_LOW"),
                ("pizero2350", RP_MANIFEST, "", "0, 0, 0, KICKOS_LED_NONE")):
            with self.subTest(board=board, line=line):
                write(path, text % (board, line))
                write(manifest, build)
                report, texts = emit.emit_system(path, manifest)
                self.assertEqual([str(r) for r in report.refusals], [])
                self.assertIn("set(KICKOS_COMPOSE_PANIC_LED \"%s\")\n" % led, texts[2])

    def test_a_heap_of_zero_stays_zero(self):
        source, asserts, fragment, gate = self.system_heap([("heap: 65536\n", "heap: 0\n")])
        self.assertIn("set(KICKOS_COMPOSE_HEAP 0)\n", fragment)
        self.assertNotIn("_heap_carve", asserts)

    def test_the_heap_is_carried_to_the_link(self):
        source, asserts, fragment, gate = self.system_heap([("heap: 65536\n", "heap: 4096\n")])
        self.assertIn("set(KICKOS_COMPOSE_HEAP 4096)\n", fragment)
        self.assertEqual(re.findall(r"ASSERT\(__kickos_image(\d+)_heap_carve >= (\d+),", asserts),
                         [("1", "4096"), ("2", "4096"), ("3", "4096")])
        self.assertIn('set(KICKOS_COMPOSE_PROGRAMS "0|sensor|4096|sensor;1|app|4096|main;2|health|4096|health")\n',
                      fragment)

    def test_a_task_states_its_own_heap(self):
        for figure, held in (("0", "0"), ("2048", "2048"), ("0x8000", "32768")):
            with self.subTest(heap=figure):
                source, asserts, fragment, gate = self.system_heap(
                    [("    program: sensor\n", "    program: sensor\n    heap: %s\n" % figure)])
                self.assertIn("set(KICKOS_COMPOSE_HEAP 65536)\n", fragment)
                self.assertIn("ASSERT(KICKOS_USER_HEAP_SIZE == 65536,", asserts)
                self.assertIn('set(KICKOS_COMPOSE_PROGRAMS "0|sensor|%s|sensor;1|app|65536|main;'
                              '2|health|65536|health")\n' % held, fragment)
                want = [("2", "65536"), ("3", "65536")]
                if held != "0":
                    want.insert(0, ("1", held))
                self.assertEqual(re.findall(r"ASSERT\(__kickos_image(\d+)_heap_carve >= (\d+),", asserts), want)

    def test_the_pad_is_checked_against_the_heap(self):
        refusals, table, path, manifest = self.table("xmc4800-relax.yaml")
        report, (source, asserts, fragment, gate) = emit.emit_system(path, manifest)
        self.assertIn("PROVIDE(__kickos_image3_heap_carve = __kickos_image3_heap_end - __kickos_image3_heap_start);\n"
                      "ASSERT(__kickos_image3_heap_carve >= 16384,\n"
                      "       \"KickOS: task `sensor`'s 16384-byte `heap` in %s is more than its image carves, "
                      "__kickos_image3_heap_carve: link" % path, asserts)
        self.assertIn("link exactly one system target, and define no KICKOS_USER_HEAP_SIZE of the app's own", asserts)

    def test_the_asserts_cite_the_composition_by_its_path(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml")
        report, (source, asserts, fragment, gate) = emit.emit_system(path, manifest)
        self.assertIn("so its `stack` in %s would have to grow" % path, asserts)
        self.assertIn("is not the 65536-byte heap of %s, which" % path, asserts)
        self.assertIn("65536-byte `heap` in %s is more than its image carves" % path, asserts)

    def test_a_program_started_on_request_takes_the_endpoint_it_serves_from_its_creator(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", [ON_REQUEST_SERVING])
        self.assertEqual(refusals, [])
        grants = self.grants_of(table, "spare")
        self.assertEqual([(g.kind, g.path, g.cap_slot) for g in grants], [("endpoint_serve", "/svc/spare", 0)])
        self.assertTrue([t for t in table.tasks if t.name == "spare"][0].on_request)

    def test_a_program_task_runs_its_main_and_the_fragment_names_its_program(self):
        edits = [("program: main", "program: app-prog"), ("program: health", "program: main")]
        source, asserts, fragment, gate = self.system("qemu-x86_64.yaml", edits)
        self.assertIn("extern int main(int argc, char** argv);\n", source)
        self.assertEqual(source.count(".entry = { .program = main },"), 3)
        self.assertIn('set(KICKOS_COMPOSE_PROGRAMS "0|sensor|16384|sensor;1|app|16384|app-prog;2|health|16384|main")\n', fragment)

    def emit_cli(self, path, manifest, outputs):
        env = dict(os.environ)
        env["PYTHONPATH"] = os.path.join(TREE, "tools", "compose")
        return subprocess.run([sys.executable, "-m", "kickos_compose", "emit", path, "--manifest", manifest,
                               "-o", outputs[0], "--asserts", outputs[1], "--fragment", outputs[2]],
                              env=env, capture_output=True, text=True)

    def test_a_refused_system_leaves_none_of_its_three_files(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml")
        outputs = [os.path.join(self.scratch, name) for name in ("system.c", "system.ld", "system.cmake")]
        run = self.emit_cli(path, manifest, outputs)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertEqual([os.path.isfile(output) for output in outputs], [True, True, True])
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/rtc9]")])
        run = self.emit_cli(path, manifest, outputs)
        self.assertEqual(run.returncode, REFUSED)
        self.assertEqual([os.path.isfile(output) for output in outputs], [False, False, False])

    def test_only_a_refusal_exits_refused(self):
        refusals, table, path, manifest = self.table("qemu-arm64.yaml", [("devices: [/raw/rtc]", "devices: [/raw/rtc9]")])
        outputs = [os.path.join(self.scratch, name) for name in ("system.c", "system.ld", "system.cmake")]
        self.assertEqual(self.emit_cli(path, manifest, outputs).returncode, REFUSED)
        missing = os.path.join(self.scratch, "no-manifest.yaml")
        run = self.emit_cli(path, missing, outputs)
        self.assertNotIn(run.returncode, (0, REFUSED), run.stdout + run.stderr)

    def cost(self, name, edits=(), manifest_edits=()):
        path = os.path.join(self.systems, "cost-" + name)
        write(path, mutate(read(os.path.join(SYSTEMS, name)), edits)[0])
        manifest = os.path.join(self.scratch, "manifest.yaml")
        write(manifest, mutate(MANIFESTS[name], manifest_edits)[0])
        env = dict(os.environ)
        env["PYTHONPATH"] = os.path.join(TREE, "tools", "compose")
        return subprocess.run([sys.executable, "-m", "kickos_compose", "cost", path, "--manifest", manifest],
                              env=env, capture_output=True, text=True)

    def test_cost_prints_what_the_init_spends(self):
        run = self.cost("qemu-x86_64.yaml")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertEqual(run.stdout, "cap_slots 8\nendpoints 1\nnotifications 2\nthreads 3\ntasks 3\nirq_handles 0\ndomains 6\n"
                                     "reservations 6\nself_grants 2\n")

    def test_the_init_is_budgeted_for_the_line_of_a_task_it_starts(self):
        # Two tasks take a line, and the init claims one task's at a time.
        pools, decls, init, table = self.sized("xmc4800-relax.yaml")
        lines = [grant for grant in table.grants if grant.kind == "line"]
        self.assertEqual(len(lines), 2)
        self.assertEqual(init["IRQ_BINDINGS"], 1)
        # What it keeps, its line, and the copy the line is bound through.
        self.assertGreaterEqual(init["CAP_SLOTS"], 1 + 1 + 3 + 1 + 1)

    def test_the_init_holds_nothing_for_a_task_started_on_request(self):
        mains = [("program: sensor", "program: main"), ("program: health", "program: main")]
        for edit in (ON_REQUEST, ON_REQUEST_SERVING):
            alone = self.cost("qemu-x86_64.yaml", mains)
            run = self.cost("qemu-x86_64.yaml", mains + [edit])
            self.assertEqual(alone.returncode, 0, alone.stdout + alone.stderr)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            for figure in ("cap_slots", "endpoints"):
                self.assertEqual(re.search(r"^%s \d+$" % figure, run.stdout, re.M).group(0),
                                 re.search(r"^%s \d+$" % figure, alone.stdout, re.M).group(0), edit)

    def test_cost_of_a_refused_composition_prints_its_refusals(self):
        run = self.cost("qemu-x86_64.yaml", [("devices: [/raw/cmos_rtc]", "devices: [/raw/cmos_rtc9]")])
        self.assertEqual(run.returncode, REFUSED)
        self.assertIn("1 refusal(s) in 1 composition(s) read", run.stdout)

class Partitioned(unittest.TestCase):
    """What a partition's node compositions emit: crossings, placed regions and the gate rows."""

    def setUp(self):
        self.scratch = tempfile.mkdtemp(prefix="kickos-partition-")
        shutil.copytree(PLATFORM, os.path.join(self.scratch, "platform"))
        self.manifest = os.path.join(self.scratch, "manifest.yaml")

    def tearDown(self):
        shutil.rmtree(self.scratch)

    def nodes(self, texts, manifest, edits=None):
        write(self.manifest, manifest)
        paths = []
        for k, text in enumerate(texts):
            path = os.path.join(self.scratch, "systems", "node%d.yaml" % k)
            write(path, mutate(text, (edits or {}).get(k, []))[0])
            paths.append(path)
        return paths

    def rows(self, texts, manifest, edits=None):
        report, found = partition.admit_partition(self.nodes(texts, manifest, edits), self.manifest)
        self.assertEqual([str(r) for r in report.refusals], [])
        return [(r.gate, r.node, r.base, r.size, r.access, r.register) for r in found.rows]

    def test_a_crossing_is_a_port_grant(self):
        paths = self.nodes(ARM64_PAIR, ARM64_AMP)
        report, texts = emit.emit_system(None, self.manifest, "table.c", paths)
        self.assertEqual([str(r) for r in report.refusals], [])
        source = texts[0]
        self.assertIn(".kind = KOS_GRANT_PORT,", source)
        self.assertIn(".flags = KOS_CAP_SIGNAL,", source)
        self.assertIn(".offset = 0x0u, .flags = KOS_MEM_NOCACHE | KOS_TABLE_REGION_PARTITION", source)
        self.assertIn("set(KICKOS_COMPOSE_GATE 1)", texts[2])
        self.assertIn("kickos_gate_row_count = 0;", texts[3])

    def test_a_partition_region_takes_the_type_of_the_window(self):
        for cache, flags in (("uncached", "KOS_MEM_NOCACHE | KOS_TABLE_REGION_PARTITION"),
                             ("cached", "KOS_TABLE_REGION_PARTITION")):
            paths = self.nodes(ARM64_PAIR, mutate(ARM64_AMP, [("window_cache: uncached", "window_cache: " + cache)])[0])
            report, texts = emit.emit_system(None, self.manifest, "table.c", paths)
            self.assertEqual([str(r) for r in report.refusals], [])
            self.assertIn(".offset = 0x0u, .flags = %s" % flags, texts[0])

    def test_a_far_stdout_is_a_port_in_the_fragment(self):
        paths = self.nodes(ARM64_PAIR, ARM64_AMP, FAR_STDOUT)
        report, texts = emit.emit_system(None, self.manifest, "table.c", paths)
        self.assertEqual([str(r) for r in report.refusals], [])
        self.assertIn("set(KICKOS_COMPOSE_STDOUT \"kernel\")\n", texts[2])
        self.assertIn("set(KICKOS_COMPOSE_STDOUT_PORT 255)\n", texts[2])
        write(self.manifest, mutate(ARM64_AMP, [("    node: 0\n", "    node: 1\n")])[0])
        report, texts = emit.emit_system(None, self.manifest, "table.c", paths)
        self.assertEqual([str(r) for r in report.refusals], [])
        self.assertIn("set(KICKOS_COMPOSE_STDOUT_PORT 2)\n", texts[2])

    def test_each_node_s_image_carries_the_panic_led_its_composition_names(self):
        blue, none = "0x3022000, 2, 24, KICKOS_LED_HIGH", "0, 0, 0, KICKOS_LED_NONE"
        for first, second, leds in ((None, None, (blue, none)), (None, "blue", (blue, blue)), ("none", "blue", (none, blue)),
                                    ("none", None, (none, none)), ("blue", "none", (blue, none))):
            edits = {0: list(FAR_STDOUT[0]), 1: list(FAR_STDOUT[1])}
            for node, name in enumerate((first, second)):
                if name is not None:
                    edits[node].append(panic_led(name))
            for node, led in enumerate(leds):
                with self.subTest(first=first, second=second, node=node):
                    paths = self.nodes(DUO_PAIR, DUO_CONSOLES.replace("    node: 0\n", "    node: %d\n" % node), edits)
                    report, texts = emit.emit_system(None, self.manifest, "table.c", paths)
                    self.assertEqual([str(r) for r in report.refusals], [])
                    self.assertIn("set(KICKOS_COMPOSE_PANIC_LED \"%s\")\n" % led, texts[2])

    # A partition region of a granule and one byte, declared first on node 0 and last on node 1.
    LOG = {0: [("  - name: /shm/book\n", "  - name: /shm/log\n    size: 0x1001\n"
                "    partition: true\n  - name: /shm/book\n")],
           1: [("    partition: true\ntasks:", "    partition: true\n  - name: /shm/log\n    size: 0x1001\n"
                "    partition: true\ntasks:")]}

    def test_partition_regions_are_placed_in_node_0_s_declaration_order(self):
        paths = self.nodes(ARM64_PAIR, ARM64_AMP, self.LOG)
        report, found = partition.admit_partition(paths, self.manifest)
        self.assertEqual([str(r) for r in report.refusals], [])
        self.assertEqual(found.admitted[0].offsets, {"/shm/log": 0, "/shm/book": 0x2000})
        self.assertEqual(found.admitted[1].offsets, {"/shm/log": 0, "/shm/book": 0x2000})

    def test_a_partition_region_reaches_the_table_on_whole_granules(self):
        paths = self.nodes(ARM64_PAIR, ARM64_AMP, self.LOG)
        report, texts = emit.emit_system(None, self.manifest, "table.c", paths)
        self.assertEqual([str(r) for r in report.refusals], [])
        self.assertIn(".size = 0x2000u, .offset = 0x0u, .flags = KOS_MEM_NOCACHE | KOS_TABLE_REGION_PARTITION",
                      texts[0])
        self.assertIn(".size = 0x1000u, .offset = 0x2000u, .flags = KOS_MEM_NOCACHE | KOS_TABLE_REGION_PARTITION",
                      texts[0])

    def admitted(self, edits):
        """(the paths, each node's composition admitted and not yet placed, the manifest)."""
        paths = self.nodes(ARM64_PAIR, ARM64_AMP, edits)
        report = Report()
        found = read_manifest(self.manifest, report)
        admitted = [admit_composition(path, read(path), None, report, Cache(), partition.node_manifest(found, k),
                                      partition=True) for k, path in enumerate(paths)]
        self.assertEqual([str(r) for r in report.refusals], [])
        return paths, admitted, found

    def test_a_region_one_node_keeps_its_own_is_neither_placed_nor_flagged_there(self):
        paths, admitted, found = self.admitted({1: [LOCAL]})
        report = Report()
        partition.place_regions([File(path, report) for path in paths], admitted, found)
        self.assertEqual([r.rule for r in report.refusals], ["partition.region"])
        self.assertEqual((admitted[0].offsets, admitted[1].offsets), ({"/shm/book": 0}, {}))
        self.assertEqual([region.offset for region in emit.build(admitted[1]).regions], [None])

    def test_the_table_flags_a_declared_partition_region_alone_and_only_once_placed(self):
        paths, admitted, found = self.admitted({})
        with self.assertRaisesRegex(ValueError, "partition region `/shm/book` was never placed"):
            emit.build(admitted[0])
        paths, admitted, found = self.admitted({1: [LOCAL]})
        admitted[1].offsets["/shm/book"] = 0
        self.assertEqual([region.offset for region in emit.build(admitted[1]).regions], [None])

    def test_the_c6_rows_give_each_node_its_grants_and_nothing_else(self):
        hp = ("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/timg0]\n")
        lp = ("    serves: /amp/3\n", "    serves: /amp/3\n    devices: [/raw/timg1]\n")
        rows = self.rows(C6_PAIR, C6_AMP, {0: [hp], 1: [lp]})
        self.assertEqual(rows, [
            (0, 0, 0x60008000, 0x1000, "rw", 0),
            (0, 1, 0x40878000, 0x8000, "rw", 0), (0, 1, 0x60009000, 0x1000, "rw", 0),
            (0, 1, 0x4083C000, 0x3C000, "rwx", 0),
            (1, 1, 0x600B0170, 0x18, "rw", 0), (1, 1, 0x600B0C00, 0x400, "rw", 0),
            (1, 1, 0x70000000, 0x400, "rwx", 0),
        ])

    def test_a_dynamic_device_opens_for_its_node_as_a_held_one_does(self):
        dynamic = ("heap: 0\n", "heap: 0\ndynamic_devices: [/raw/uart1]\n")
        rows = self.rows(C6_PAIR, C6_AMP, {0: [dynamic]})
        self.assertIn((0, 0, 0x60001000, 0x1000, "rw", 0), rows)
        self.assertEqual([row for row in rows if row[1] == 0], [(0, 0, 0x60001000, 0x1000, "rw", 0)])

    SELFTEST = os.path.join(TREE, "user", "apps", "common", "selftest")

    def dynamic_rows(self, rows, admitted):
        """Node 0's rows over the C6's peripherals that no task of `admitted` holds."""
        held = [(g.base, g.end()) for made in admitted for task in made.tasks for g in task.grants]
        return [row for row in rows if row[1] == 0 and 0x60000000 <= row[2] < 0x600D0000
                and not any(base < row[2] + row[3] and row[2] < end for base, end in held)]

    # The selftest's device arms (window_get, dev_window_exclusive, dev_window_out_buffer,
    # periph_reg_write_unheld) take a window no task holds, which the APM must open to user mode.
    def test_the_c6_selftest_opens_a_dynamic_window_for_its_device_arms(self):
        shutil.copytree(os.path.join(TREE, "boards"), os.path.join(self.scratch, "boards"))
        manifest = defaulted(C6_MANIFEST, "esp32c6-wroom")
        path = self.nodes([read(os.path.join(self.SELFTEST, "systems", "esp32c6-wroom", "system.yaml"))],
                          manifest)[0]
        report, made = emit.admitted_of(path, self.manifest)
        self.assertEqual([str(r) for r in report.refusals], [])
        rows = [(r.gate, r.node, r.base, r.size, r.access, r.register)
                for r in emit.single_gate(File(path, report), made)]
        self.assertNotEqual(self.dynamic_rows(rows, [made]), [], rows)

        amp = os.path.join(self.SELFTEST, "systems", "esp32c6-wroom", "amp2")
        manifest = amp_of(manifest, 1, "[[0, 2], [1, 3], [1, 4], [0, 6], [1, 7]]", "0x4000", "cached",
                          "[[0x40800000, 0x33000], [0x40833000, 0x45000]]", "[0x40878000, 0x8000]")
        paths = self.nodes([read(os.path.join(amp, "node0.yaml")), read(os.path.join(amp, "echo1.yaml"))], manifest)
        report, found = partition.admit_partition(paths, self.manifest)
        self.assertEqual([str(r) for r in report.refusals], [])
        rows = [(r.gate, r.node, r.base, r.size, r.access, r.register) for r in found.rows]
        self.assertNotEqual(self.dynamic_rows(rows, found.admitted), [], rows)

    AMPPING = os.path.join(TREE, "user", "apps", "common", "ampping", "systems", "esp32c6-wroom", "amp2")

    # The LP node admits by the partition's rows as the HP does, its own among them.
    def test_every_node_of_the_c6_partition_links_the_gate(self):
        manifest = amp_of(C6_MANIFEST, 1, "[[1, 3], [0, 6]]", "0x4000", "cached",
                          "[[0x40800000, 0x3C000], [0x4083C000, 0x3C000]]", "[0x40878000, 0x8000]")
        texts = [read(os.path.join(self.AMPPING, "node%d.yaml" % k)) for k in range(2)]
        for node in range(2):
            paths = self.nodes(texts, manifest.replace("    node: 0\n", "    node: %d\n" % node))
            report, emitted = emit.emit_system(None, self.manifest, "table.c", paths)
            self.assertEqual([str(r) for r in report.refusals], [])
            self.assertIn("set(KICKOS_COMPOSE_GATE 1)\n", emitted[2])
            self.assertIn("{ .base = 0x60008000ull, .size = 0x1000ull, .gate = 0, .reg = 0x0u, .node = 0,", emitted[3])
            self.assertIn("{ .base = 0x60009000ull, .size = 0x1000ull, .gate = 0, .reg = 0x0u, .node = 1,", emitted[3])

    def test_the_c6_rows_give_node_1_the_slice_the_list_sizes(self):
        uneven = C6_AMP.replace("[[0x40800000, 0x3C000], [0x4083C000, 0x3C000]]",
                                "[[0x40800000, 0x50000], [0x40850000, 0x28000]]")
        self.assertIn((0, 1, 0x40850000, 0x28000, "rwx", 0), self.rows(C6_PAIR, uneven))

    def test_the_rp2350_rows_name_each_granted_register(self):
        hp = ("    uses: [/amp/3]\n", "    uses: [/amp/3]\n    devices: [/raw/uart0]\n")
        self.assertEqual(self.rows(RP_PAIR, RP_AMP, {0: [hp]}), [(0, 0, 0x40070000, 0x4000, "rw", 0xA0)])

    def test_the_rp2350_rows_give_a_kernel_console_to_its_node(self):
        console = (0, 0, 0x40078000, 0x4000, "rw", 0xA4)
        self.assertEqual(self.rows(RP_PAIR, RP_CONSOLES, FAR_STDOUT), [console])
        # Its driver holding it adds no second row.
        own = {0: RP_OWN_CONSOLE + FAR_STDOUT[0], 1: FAR_STDOUT[1]}
        self.assertEqual(self.rows(RP_PAIR, RP_CONSOLES, own), [console])
        far = RP_CONSOLES.replace("[/raw/uart1, none]", "[none, /raw/uart1]")
        self.assertEqual(self.rows(RP_PAIR, far, {0: [("stdout: kernel", "stdout: /amp/3")]}),
                         [(0, 1, 0x40078000, 0x4000, "rw", 0xA4)])

    def test_a_build_of_one_node_grants_a_device_no_gate_register_names(self):
        held = [("    watches: [witness]\n", "    devices: [/raw/dma]\n    accepts: [bus_master]\n")]
        for text, manifest, edits in ((RP_WATCHER, RP_MANIFEST, held), (IMX_SYSTEM, IMX_MANIFEST, [])):
            path = self.nodes([text], manifest, {0: edits})[0]
            report, texts = emit.emit_system(path, self.manifest)
            self.assertEqual([str(r) for r in report.refusals], [])
            self.assertIn("kickos_gate_row_count = 0;", texts[3])

    def test_a_node_admitted_alone_prints_what_went_unchecked(self):
        env = dict(os.environ)
        env["PYTHONPATH"] = os.path.join(TREE, "tools", "compose")

        def said(path, *command):
            run = subprocess.run([sys.executable, "-m", "kickos_compose", *command, path, "--manifest", self.manifest],
                                 env=env, capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            return run.stdout

        output = os.path.join(self.scratch, "alone.c")
        unchecked = "%s: node 0 of 2 is admitted apart from its partition"
        alone = self.nodes([RP_WATCHER], RP_AMP)[0]
        for command in (["admit"], ["emit", "-o", output]):
            self.assertIn(unchecked % alone, said(alone, *command))
        write(self.manifest, RP_MANIFEST)
        self.assertEqual(said(alone, "emit", "-o", output), "")

    def test_only_node_0_and_a_chip_with_a_gate_emit_one(self):
        node_1 = ("    node: 0\n", "    node: 1\n")
        lone_c6 = mutate(C6_AMP, [("  amp:\n    node: 0\n    nodes: 2\n    ports: [[0, 2], [1, 3]]\n"
                                   "    share: 0x4000\n    window_cache: cached\n"
                                   "    slices: [[0x40800000, 0x3C000], [0x4083C000, 0x3C000]]\n"
                                   "    window: [0x40878000, 0x8000]\n", "")])[0]
        cases = [(ARM64_PAIR, ARM64_AMP, {}, "kickos_gate_row_count = 0;"),
                 (ARM64_PAIR, mutate(ARM64_AMP, [node_1])[0], {}, None),
                 (C6_PAIR, mutate(C6_AMP, [node_1])[0], {},
                  ".base = 0x4083C000ull, .size = 0x3C000ull, .gate = 0, .reg = 0x0u, .node = 1,"),
                 (C6_PAIR[:1], lone_c6, {0: LONE}, "kickos_gate_row_count = 0;")]
        for texts, manifest, edits, wanted in cases:
            paths = self.nodes(texts, manifest, edits)
            if len(paths) > 1:
                report, emitted = emit.emit_system(None, self.manifest, "table.c", paths)
            else:
                report, emitted = emit.emit_system(paths[0], self.manifest)
            self.assertEqual([str(r) for r in report.refusals], [])
            if wanted is None:
                self.assertEqual(emitted[3], None)
            else:
                self.assertIn(wanted, emitted[3])

    def test_the_command_line_refuses_a_partition_as_it_refuses_a_composition(self):
        paths = self.nodes(ARM64_PAIR, ARM64_AMP, {1: [("    serves: /amp/3\n", "")]})
        env = dict(os.environ)
        env["PYTHONPATH"] = os.path.join(TREE, "tools", "compose")
        run = subprocess.run([sys.executable, "-m", "kickos_compose", "partition"] + paths
                             + ["--manifest", self.manifest], env=env, capture_output=True, text=True)
        self.assertEqual(run.returncode, REFUSED, run.stdout + run.stderr)
        self.assertIn("partition.unserved", run.stdout)


class BadgeLayout(unittest.TestCase):
    """The export manifest's badge layout is <kickos/sys/rights.h>'s, so a change there reaches the
    composer, and a header stating none is refused by name."""

    def layout_of(self, text):
        scratch = tempfile.mkdtemp(prefix="kickos-rights-")
        try:
            path = os.path.join(scratch, "rights.h")
            write(path, text)
            return manifest_fields.badge_layout(path)
        finally:
            shutil.rmtree(scratch)

    def test_the_writer_reads_the_header_the_services_include(self):
        self.assertEqual(os.path.realpath(genmanifest.RIGHTS_HEADER), os.path.realpath(RIGHTS_HEADER))

    def test_a_moved_bit_or_a_wider_field_reaches_the_manifest(self):
        text = read(RIGHTS_HEADER)
        first = SELECT_BITS + CLIENT_BITS
        found = self.layout_of(mutate(text, [("X(TRANSFER, transfer, 4)", "X(TRANSFER, transfer, 6)")])[0])
        self.assertEqual((found[0], found[1], found[2]["transfer"]), (SELECT_BITS, CLIENT_BITS, first + 6))
        found = self.layout_of(mutate(text, [("#define KOS_BADGE_SELECT_BITS %du" % SELECT_BITS,
                                              "#define KOS_BADGE_SELECT_BITS 12u")])[0])
        self.assertEqual((found[0], found[2]["write"]), (12, 12 + CLIENT_BITS))

    def test_a_header_missing_a_field_of_the_badge_is_refused_by_name(self):
        for field, width in (("SELECT", SELECT_BITS), ("CLIENT", CLIENT_BITS)):
            text = mutate(read(RIGHTS_HEADER), [("#define KOS_BADGE_%s_BITS %du\n" % (field, width), "")])[0]
            with self.assertRaisesRegex(manifest_fields.BadgeLayoutError, "KOS_BADGE_%s_BITS" % field):
                self.layout_of(text)


class Reserved(unittest.TestCase):
    """The init's private block and its reservations name the same shared regions."""

    def test_a_region_admitted_no_size_has_no_record_and_no_reservation(self):
        class Region:
            def __init__(self, size):
                self.size = size
                self.partition = False

        class Manifest:
            status_record_size = 12
            private_record_size = 64

        shared = {"/shm/a": Region(64), "/shm/b": Region(None)}
        reserved = supply.init_reservations([], shared, Manifest())
        self.assertEqual(reserved, [64, 64])
        self.assertEqual(supply.private_block([], shared, Manifest()), 64)


def ld_eval(text, env):
    """Evaluates the `symbol = expression;` statements of an ld fragment over `env`, as ld's
    unsigned arithmetic: the strings of ASSERTs are dropped and their conditions kept in order."""
    text = re.sub(r'"[^"]*"', '""', text).replace('"")', '"");')
    asserts = []
    for statement in text.split(";"):
        statement = statement.strip()
        if not statement or statement.startswith("PROVIDE"):
            continue
        found = re.match(r"ASSERT\((.*), \"\"\)$", statement, re.S)
        if found:
            asserts.append(found.group(1))
            continue
        name, expression = re.match(r"(\w+)\s*=\s*(.*)$", statement, re.S).groups()
        expression = expression.replace("/", "//")
        env[name] = eval(expression, {"ALIGN": lambda v, a: -(-v // a) * a}, env) % (1 << 64)
    return [bool(eval(c.replace("/", "//"), {}, env)) for c in asserts]


class ArenaReplays(unittest.TestCase):
    """arch/common/ram_arena.h has three replays that must place alike: region.py ArenaModel,
    emit.py arena_step and the ld macros of arch/common/boot_arena.ld.h. A bank line sits on a
    multiple of every alignment drawn, as chip.bank-line requires."""

    BLOCKS = ((0x200, 0x200), (0x1000, 0x1000), (0x40, 0x40), (0x2000, 0x2000), (0x100, 0x100),
              (0x20, 0x20), (0x60, 0x20), (0x400, 0x400), (0x30, 0x10), (0x800, 0x800),
              (0x20, 0x100), (0x10, 0x400), (0x1800, 0x800), (0x3000, 0x1000))

    def emitted(self, start, sequence, line):
        """The cursor after each block of `sequence` and the kept range after the last, as the
        emitted statements place them."""
        env = {"s": start}
        text = ["Ac_start = s; Ags_start = s; Age_start = s;"]
        prev = "start"
        for n, (size, align) in enumerate(sequence):
            text.extend(emit.arena_step(str(n), prev, size, align, line))
            prev = str(n)
        ld_eval(" ".join(text).replace("__kickos_system_arena_", "A"), env)
        return [env["A%d" % n] for n in range(len(sequence))], (env["Ags_" + prev], env["Age_" + prev])

    def boot_macros(self, line, defs, env):
        """The boot and pool asserts of arch/common/boot_arena.ld.h over `env`, on a chip whose
        chip_layout.h states `line` or no bank line."""
        cpp = shutil.which("cpp")
        self.assertIsNotNone(cpp, "no cpp: the boot macros are replayed through it")
        with tempfile.TemporaryDirectory(prefix="kickos-boot-arena-") as layout:
            with open(os.path.join(layout, "chip_layout.h"), "w") as fh:
                if line is not None:
                    fh.write("#define KICKOS_LAYOUT_BANK_LINE 0x%X\n" % line)
            source = ('#include "boot_arena.ld.h"\nKICKOS_BOOT_ARENA_ASSERT(ram_start, ram_end)\n'
                      "KICKOS_POOL_ARENA_ASSERT(ram_start, ram_end)\n")
            done = subprocess.run([cpp, "-P", "-I", os.path.join(TREE, "arch", "common"), "-I", layout]
                                  + defs + ["-"], input=source, text=True, capture_output=True, check=True)
        return ld_eval(done.stdout, env)

    def test_the_emitted_statements_carve_every_range_as_the_model_does(self):
        rng = random.Random(11)
        crossed = kept = 0
        for k in range(400):
            floor, top = 0x1000, 0x40000 - rng.randrange(0, 0x1000, 16)
            line = None
            if k % 2:
                line = rng.randrange(0x4000, 0x3C000, 0x2000)
            env = {"R_%s_start" % kind: top for kind in ("t", "ss", "se")}
            model = region.RangeModel(floor, top, line)
            prev = "start"
            for n in range(8):
                align = 32 << rng.randrange(0, 9)
                size = rng.randrange(32, 0x5000, 32)
                was = model.top
                carved = model.carve(size, align)
                if carved is None:
                    break
                ld_eval(" ".join(emit.range_step(str(n), prev, size, align, line))
                        .replace("__kickos_system_range_", "R_"), env)
                self.assertEqual([env["R_%d" % n]] + [env["R_%s_%d" % (kind, n)] for kind in ("t", "ss", "se")],
                                 [carved, model.top, model.ss, model.se], (top, line, size, align))
                kept += model.top == was
                crossed += line is not None and model.top != was and carved + size <= line < was
                prev = str(n)
        self.assertGreater(kept, 0)
        self.assertGreater(crossed, 0)

    def test_the_emitted_statements_place_every_sequence_as_the_model_does(self):
        rng = random.Random(7)
        crossed = 0
        for k in range(600):
            start = rng.randrange(0, 0x3000, 16)
            line = None
            if k % 2:
                line = rng.randrange(0x2000, 0x14000, 0x2000)
            sequence = [rng.choice(self.BLOCKS) for _ in range(rng.randrange(1, 12))]
            model = region.ArenaModel(start, line)
            cursors = []
            for size, align in sequence:
                bumped = region.align_up(model.cursor, align)
                at = model.place(size, align)
                cursors.append(model.cursor)
                if line is not None:
                    self.assertFalse(at < line < at + size, (start, line, sequence))
                    crossed += at == region.align_up(line, align) and bumped < line < bumped + size
            self.assertEqual(self.emitted(start, sequence, line), (cursors, (model.gs, model.ge)))
        self.assertGreater(crossed, 0)

    # (idle, root, private, stack): (size, align) each, three stacks, from 0x1000 with the line at
    # 0x4000; the blocks each replay places, and the arena ends the boot and the pool assert need.
    CROSSINGS = (
        # Root's stack runs across the line.
        (((0x400, 0x400), (0x3000, 0x1000), (0x40, 0x40), (0x1800, 0x800)),
         [0x1000, 0x4000, 0x1400, 0x1800, 0x7000, 0x8800], (0x3000, 0x4000), 0x7000, 0xA000),
        # The pool's second stack does.
        (((0x400, 0x400), (0x800, 0x800), (0x40, 0x40), (0x1800, 0x800)),
         [0x1000, 0x1800, 0x1400, 0x2000, 0x4000, 0x5800], (0x3800, 0x4000), 0x2000, 0x7000),
    )

    def test_a_block_that_would_run_across_the_line_starts_at_it_in_every_replay(self):
        start, line = 0x1000, 0x4000
        for blocks, places, kept, boots, pools in self.CROSSINGS:
            idle, root, private, stack = blocks
            sequence = [idle, root, private, stack, stack, stack]
            model = region.ArenaModel(start, line)
            self.assertEqual([model.place(size, align) for size, align in sequence], places)
            self.assertEqual((model.gs, model.ge), kept)
            cursors, emitted_kept = self.emitted(start, sequence, line)
            self.assertEqual((cursors[-1], emitted_kept), (model.cursor, kept))
            self.assertEqual(model.cursor, pools)
            defs = []
            for name, (size, align) in (("BOOT_IDLE", idle), ("BOOT_ROOT", root), ("BOOT_PRIVATE", private),
                                        ("POOL_STACK", stack)):
                defs += ["-DKICKOS_%s_SIZE=%d" % (name, size), "-DKICKOS_%s_ALIGN=%d" % (name, align)]
            defs.append("-DKICKOS_POOL_STACK_COUNT=pool_stacks")
            for end in (boots - 1, boots, pools - 1, pools):
                env = {"ram_start": start, "ram_end": end, "pool_stacks": 3}
                self.assertEqual(self.boot_macros(line, defs, env), [end >= boots, end >= pools], hex(end))

    def test_the_boot_macros_refuse_exactly_when_the_model_does(self):
        rng = random.Random(11)
        for k in range(400):
            idle = rng.choice(((0x200, 0x200), (0x400, 0x400), (0x2000, 0x2000), (0x600, 0x200)))
            root = rng.choice(((0x400, 0x400), (0x1000, 0x1000), (0x2000, 0x2000), (0x1800, 0x800),
                               (0x3000, 0x1000)))
            private = rng.choice(((0x40, 0x40), (0x80, 0x80), (0x200, 0x200), (0x60, 0x20)))
            stack, stack_align = rng.choice(((0x1000, 0x1000), (0x2000, 0x2000), (0x400, 0x1000),
                                              (0x800, 0x2000), (0x1800, 0x800), (0x1400, 0x400)))
            count = rng.randrange(0, 6)
            start = rng.randrange(0, 0x3000, 16)
            end = start + rng.randrange(0x2000, 0x10000, 0x400)
            defs = ["-DKICKOS_BOOT_IDLE_SIZE=%d" % idle[0], "-DKICKOS_BOOT_IDLE_ALIGN=%d" % idle[1],
                    "-DKICKOS_BOOT_ROOT_SIZE=%d" % root[0], "-DKICKOS_BOOT_ROOT_ALIGN=%d" % root[1],
                    "-DKICKOS_BOOT_PRIVATE_SIZE=%d" % private[0], "-DKICKOS_BOOT_PRIVATE_ALIGN=%d" % private[1],
                    "-DKICKOS_POOL_STACK_SIZE=%d" % stack, "-DKICKOS_POOL_STACK_ALIGN=%d" % stack_align,
                    "-DKICKOS_POOL_STACK_COUNT=pool_stacks"]
            line = None
            if k % 2:
                line = rng.randrange(0x2000, 0x14000, 0x2000)
            env = {"ram_start": start, "ram_end": end, "pool_stacks": count}
            boot, pool = self.boot_macros(line, defs, env)
            model = region.ArenaModel(start, line)
            for size, align in (idle, root):
                model.place(size, align)
            boots = model.cursor <= end
            model.place(*private)
            for _ in range(count):
                model.place(stack, stack_align)
            self.assertEqual(boot, boots)
            self.assertEqual(pool, model.cursor <= end,
                             (idle, root, private, stack, stack_align, count, start, end, line))


if __name__ == "__main__":
    unittest.main()
