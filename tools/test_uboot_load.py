# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# tools/uboot-load.py against a U-Boot prompt played here: where it puts the compressed image, and what it
# refuses before it sends a byte. A load over U-Boot hangs the board, which then needs its power cut.

import contextlib
import importlib.util
import io
import os
import struct
import sys
import tempfile
import types
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
SPEC = importlib.util.spec_from_file_location("uboot_load", os.path.join(HERE, "uboot-load.py"))
tool = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(tool)

EM_RISCV = 243
EM_AARCH64 = 183
KIB = 1 << 10
MIB = 1 << 20


def bdinfo(start, size, relocaddr, reserved=(), more=()):
    """What U-Boot prints: 2025.01 on QEMU, and 2026.10, the same but for the numbers."""
    lines = ["boot_params = 0x%016x" % 0, "DRAM bank   = 0x%016x" % 0, "-> start    = 0x%016x" % start,
             "-> size     = 0x%016x" % size, "flashstart  = 0x%016x" % 0, "baudrate    = 115200 bps",
             "relocaddr   = 0x%016x" % relocaddr, "reloc off   = 0x%016x" % (relocaddr - start), "Build       = 64-bit",
             "current eth = unknown", "IP addr     = <NULL>"]
    lines.extend("%-11s = 0x%016x" % row for row in more)
    if reserved:
        lines.extend(["lmb_dump_all:", " memory.count = 0x1",
                      " memory[0]\t[0x%x-0x%x], 0x%x bytes, flags: none" % (start, start + size - 1, size),
                      " reserved.count = 0x%x" % len(reserved)])
        lines.extend(" reserved[%d]\t[0x%x-0x%x], 0x%x bytes, flags: no-overwrite" % (k, low, high, high + 1 - low)
                     for k, (low, high) in enumerate(reserved))
    lines.append("devicetree  = board")
    return "".join(line + "\r\n" for line in lines)


# The Milk-V Duo: 63.25 MiB of DRAM for U-Boot, which runs at its top, its heap and its stack below.
DUO_RELOC = 0x83ED0000
DUO = bdinfo(0x80000000, 0x3F40000, DUO_RELOC, [(0x8268F000, 0x83F3FFFF)], [("fdt_blob", 0x8368FB00)])
# The same board from a U-Boot that lists no reserved range.
DUO_BARE = bdinfo(0x80000000, 0x3F40000, DUO_RELOC, (), [("fdt_blob", 0x8368FB00)])
# qemu-arm64 at 128 MiB, as printed.
ARM64 = bdinfo(0x40000000, 0x8000000, 0x476B8000, [(0x45574000, 0x45576FFF), (0x45577DE0, 0x47FFFFFF)],
               [("fdt_blob", 0x46577DF0), ("TLB addr", 0x47FE0000), ("irq_sp", 0x46577DE0), ("sp start", 0x46577DE0)])


def elf(segments, machine=EM_RISCV):
    """A 64-bit little-endian ELF of segments (address, file bytes, memory size), entered at the first."""
    at = 64 + 56 * len(segments)
    head = bytearray(b"\x7fELF\x02\x01" + bytes(58))
    struct.pack_into("<H", head, 18, machine)
    struct.pack_into("<QQ", head, 24, segments[0][0], 64)
    struct.pack_into("<HH", head, 54, 56, len(segments))
    body = b""
    for address, data, memsz in segments:
        head += struct.pack("<IIQQQQQQ", 1, 7, at + len(body), address, address, len(data), memsz, 0x1000)
        body += data
    return bytes(head) + body


class Prompt:
    """The port of a board at its prompt. `sent` lists the commands it was given."""

    def __init__(self, info):
        self.info = info
        self.sent = []
        self.out = b""
        self.after_transfer = b""
        self.timeout = 0

    @property
    def in_waiting(self):
        return len(self.out)

    def read(self, count):
        got, self.out = self.out[:count], self.out[count:]
        return got

    def write(self, data):
        for line in data.decode().split("\r"):
            if line:
                self.answer(line)

    def answer(self, line):
        command, _, mark = line.partition("; echo ")
        self.sent.append(command)
        text = ""
        code = 0
        if command.startswith("echo "):
            mark = command[len("echo "):]
        elif command == "bdinfo" and self.info is None:
            text, code = "Unknown command 'bdinfo' - try 'help'\r\n", 1
        elif command == "bdinfo":
            text = self.info
        elif command.startswith("loadx "):
            text = "## Ready for binary (xmodem) download to 0x%s at 115200 bps...\r\n" % command[-8:].upper()
        elif command.startswith("go "):
            text = "## Starting application at %s ...\r\n" % command[3:]
        end = ("%s\r\n=> " % mark.replace("$?", str(code))).encode()
        self.out += ("%s\r\n%s" % (line, text)).encode()
        if command.startswith("loadx "):
            self.after_transfer = end
        else:
            self.out += end


class Load(unittest.TestCase):
    def load(self, segments, info, *options, machine=EM_RISCV):
        """(status, what the tool said, the commands U-Boot was given, the bytes sent)."""
        port = Prompt(info)
        sizes = []

        class Modem:
            def __init__(self, getc, putc):
                pass

            def send(self, stream, retry):
                sizes.append(len(stream.read()))
                port.out += b"\r\n" + port.after_transfer
                return True

        modules = {"serial": types.SimpleNamespace(serial_for_url=lambda *args, **more: port),
                   "xmodem": types.SimpleNamespace(XMODEM1k=Modem)}
        said = io.StringIO()
        with tempfile.NamedTemporaryFile(suffix=".elf") as image, mock.patch.dict(sys.modules, modules), \
                contextlib.redirect_stderr(said), mock.patch.object(tool, "follow", lambda uboot: None), \
                mock.patch.object(sys, "stdout", types.SimpleNamespace(buffer=io.BytesIO())):
            image.write(elf(segments, machine))
            image.flush()
            status = tool.main(["--port", "tty", *options, image.name])
        return status, said.getvalue(), port.sent, sum(sizes)

    def staged(self, segments, info, *options, machine=EM_RISCV):
        status, said, sent, size = self.load(segments, info, *options, machine=machine)
        self.assertEqual(status, 0, said)
        where = [int(command.split()[1], 16) for command in sent if command.startswith("loadx ")]
        self.assertEqual(len(where), 1)
        self.assertIn("unzip 0x%x 0x%x" % (where[0], segments[0][0]), sent)
        return where[0], size

    def refused(self, segments, info, words, *options, machine=EM_RISCV):
        status, said, sent, size = self.load(segments, info, *options, machine=machine)
        self.assertEqual(status, 1)
        self.assertIn(words, said)
        self.assertEqual((size, [command for command in sent if command.split()[0] in ("loadx", "tftpboot", "unzip", "go")]),
                         (0, []))

    # hello on node 0 of the Duo's AMP pair: 64 MiB, whose last 2 MiB hold the window's .bss, inside U-Boot.
    NODE0_ALONE = [(0x80000000, os.urandom(90 * KIB), 0x1F0A8), (0x80400000, b"data", 0x82A000), (0x83E00000, b"", 0x14B8)]

    def test_a_segment_of_the_image_under_u_boot_does_not_draw_the_file_onto_it(self):
        for info in (DUO, DUO_BARE):
            at, size = self.staged(self.NODE0_ALONE, info)
            self.assertEqual(at, 0x80D00000, "the first MiB above node 0's memory")
            self.assertLess(at + size, 0x8268F000)

    def test_an_image_with_room_above_it_is_staged_there(self):
        self.assertEqual(self.staged([(0x80000000, b"text", 0xC6E000)], DUO)[0], 0x80D00000)
        self.assertEqual(self.staged([(0x40200000, b"text", 0x1800)], ARM64, machine=EM_AARCH64)[0], 0x40300000)

    def test_both_images_of_the_pair_keep_the_range_they_unpack_to(self):
        pair = [(0x80000000, b"n0", 2), (0x82000000, bytes(0x411000), 0x411000)]
        self.assertEqual(self.staged(pair, DUO)[0], 0x82500000)

    def test_a_gap_below_is_used_where_nothing_fits_above(self):
        high = [(0x81000000, os.urandom(8 * KIB), 0x1690000)]
        self.assertEqual(self.staged(high, DUO)[0], 0x80000000)

    def test_the_file_ends_where_u_boot_begins_at_the_latest(self):
        memory = tool.Memory(ARM64.encode())
        image = tool.Image(elf([(0x40000000, b"text", 0x5400000)], EM_AARCH64))
        self.assertEqual(memory.place(image, 0x174000), 0x45400000)
        self.assertIsNone(memory.place(image, 0x174001))

    def test_a_segment_apart_from_the_rest_is_kept_clear_too(self):
        apart = [(0x80000000, b"text", 0x1000), (0x80100000, b"", 0x1000)]
        self.assertEqual(self.staged(apart, DUO)[0], 0x80200000)

    def test_no_room_is_refused_before_a_byte_is_sent(self):
        self.refused([(0x80000000, os.urandom(4 * KIB), 0x2690000)], DUO, "no room for the")
        self.refused([(0x80000000, os.urandom(700 * KIB), 0x2600000 - 0x10000)], DUO, "beside the image itself and U-Boot, which "
                     "keeps 0x8268f000 to 0x83f3ffff: nothing was sent")

    def test_an_image_over_u_boot_is_refused(self):
        self.refused([(0x83E00000, b"text", 0x1000)], DUO, "the image unpacks to 0x83e00000 to 0x83e00003, over U-Boot")
        self.refused([(0x80000000, b"text", 0x1000), (0x83F00000, b"data", 4)], DUO, "over U-Boot, which keeps 0x8268f000")
        self.refused([(0x46000000, b"text", 0x1000)], ARM64, "over U-Boot", machine=EM_AARCH64)

    def test_a_staging_address_of_the_caller_is_held_to_the_same(self):
        self.assertEqual(self.staged(self.NODE0_ALONE, DUO, "--staging", "0x81000000")[0], 0x81000000)
        self.refused(self.NODE0_ALONE, DUO, "--staging 0x83f00000 puts", "--staging", "0x83f00000")
        self.refused(self.NODE0_ALONE, DUO, "over where the image unpacks", "--staging", "0x80000000")

    def test_a_u_boot_that_does_not_say_where_it_runs_needs_an_address(self):
        self.refused(self.NODE0_ALONE, None, "has no bdinfo command")
        self.refused(self.NODE0_ALONE, "Build       = 64-bit\r\n", "does not say where U-Boot runs")
        self.assertEqual(self.staged(self.NODE0_ALONE, None, "--staging", "0x81000000")[0], 0x81000000)


if __name__ == "__main__":
    unittest.main()
