# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# tools/bench/cap_cdc.py hands the judges the bytes the console sent: a line the host's default
# line discipline read before the tty went raw arrives as LF LF and leaves as CR LF.

import importlib.util
import os
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, '..', '..', 'tools', 'bench', 'cap_cdc.py')

spec = importlib.util.spec_from_file_location('cap_cdc', TOOL)
cap_cdc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cap_cdc)


def run(chunks):
    uncook = cap_cdc.Uncook()
    out = b''.join(uncook.feed(chunk) for chunk in chunks)
    return out + uncook.flush()


class Uncook(unittest.TestCase):
    def test_cooked_identity_rows_come_back_as_sent(self):
        self.assertEqual(run([b'\n\n   KickOS 0.10.0\n\n   board   picopi\n\n']),
                         b'\r\n   KickOS 0.10.0\r\n   board   picopi\r\n')

    def test_raw_crlf_passes_unchanged(self):
        self.assertEqual(run([b'ok 1 - a\r\nok 2 - b\r\n']), b'ok 1 - a\r\nok 2 - b\r\n')

    def test_a_cooked_prefix_then_raw_bytes(self):
        self.assertEqual(run([b'1..3\n\nok 1\r\n']), b'1..3\r\nok 1\r\n')

    def test_a_pair_split_across_reads(self):
        self.assertEqual(run([b'x\n', b'\ny\r\n']), b'x\r\ny\r\n')

    def test_a_lone_lf_is_left_alone(self):
        self.assertEqual(run([b'a\nb']), b'a\nb')
        self.assertEqual(run([b'a\n']), b'a\n')


if __name__ == '__main__':
    unittest.main()
