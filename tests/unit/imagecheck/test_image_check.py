# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# tools/image_check.py over linked images of both word sizes: every case of image_cases.def as an
# ELF file holding that system, checked the way the image link checks its output, and one host link
# through tools/image-link.py, which a refused program stops.

import importlib.util
import io
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..', '..', '..')
TOOL = os.path.join(ROOT, 'tools', 'image_check.py')

spec = importlib.util.spec_from_file_location('image_check', TOOL)
image_check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(image_check)

ABI = image_check.Abi()
RULES = {rule.name for rule in image_check.rules()}
CODE = 0x8000
CODE_END = 0x10000
# Where the file holds the image table and the pools, in the kernel's code.
TABLE = 0x2000
POOLS = 0x3000


def cases():
    """(the system's statements, [(rule or None, name, statements)]) of image_cases.def."""
    with open(os.path.join(HERE, 'image_cases.def'), encoding='utf-8') as fh:
        source = re.sub(r'//[^\n]*', '', fh.read())
    system = re.search(r'^IMAGE_SYSTEM\((.*?);\)$', source, re.S | re.M).group(1)
    found = []
    for line in re.findall(r'^IMAGE_\w+\(.*\)$', source, re.M):
        refused = re.fullmatch(r'IMAGE_REFUSED\((\w+), (\w+), (.*)\)', line)
        accepted = re.fullmatch(r'IMAGE_ACCEPTED\((\w+), (.*)\)', line)
        if refused:
            found.append(refused.groups())
        else:
            found.append((None,) + accepted.groups())
    return ' '.join(system.split()), found


SYSTEM, CASES = cases()


class System:
    """The system of image_cases.def with one case's change, as the file a link would write."""

    def __init__(self, word, change):
        self.word = word
        blank = lambda name: ABI.record(name, word, bytes(ABI.size(name, word)))
        self.h, self.o = blank('kos_image_header'), blank('kos_image_header')
        self.d = blank('kos_task_decl')
        self.g, self.p, self.l = (blank('kos_decl_grant') for _ in range(3))
        self.t = image_check.Record()
        # The budgets, which no rule reads, end a declaration.
        self.decl_size = ABI.size('kos_task_decl', word) + 32
        self.b = image_check.Record(header_size=ABI.size('kos_image_header', word),
                                    window_unit=None, device_unit=None, apertures=[], reserved=[], device_alias=[],
                                    sram_alias=[], ports=[], kernel_lines=[])
        self.text = bytearray(0x12000 - CODE)
        scope = dict(ABI.constants)
        scope.update({name: getattr(self, name) for name in 'hodgplbt'})
        scope.update(put=self.put, endless=self.endless, span=image_check.Span,
                     unit=lambda granule, whole: (granule, whole), true=True, false=False,
                     TOP=2 ** (8 * word) - 1)
        exec(SYSTEM, scope)
        self.linked = (self.h.decls, self.d.grants)
        exec(change, scope)

    def put(self, at, text):
        self.text[at - CODE:at - CODE + len(text) + 1] = text.encode() + b'\0'

    def endless(self, at):
        self.text[at - CODE:CODE_END - CODE] = b'x' * (CODE_END - at)

    def pack(self, name, record, size=0):
        out = bytearray(max(size, ABI.size(name, self.word)))
        for field, at, width in ABI.layout(name, self.word):
            out[at:at + width] = getattr(record, field).to_bytes(width, 'little')
        return bytes(out)

    def limits(self):
        """What its kernel states of itself."""
        b, word = self.b, self.word
        region = []
        if b.device_unit is not None or b.window_unit is not None:
            granule, whole = b.device_unit or b.window_unit
            region = [('region', granule, whole), ('region_window', b.window_unit is not None, 0)]
        rows = [('header_size', b.header_size, 0), ('decl_size', self.decl_size, 0),
                ('grant_size', ABI.size('kos_decl_grant', word), 0),
                ('init_args_size', 2 * word, 0), ('align', 4, word), ('pools', 8, 12), ('checks', b.spans, b.enforced),
                ('stack_align', b.stack_align, 0), ('priority', b.prio_min, b.prio_max),
                ('cores', b.cores, 0), ('authority', b.authority, 0),
                ('grants', b.windows_max, b.lines_max), ('irq_lines', b.irq_lines, 0),
                ('reent', b.reent_cell, b.reent_max)] + region
        for name, spans in (('aperture', b.apertures), ('reserved', b.reserved), ('ports', b.ports),
                            ('device_alias', b.device_alias), ('sram_alias', b.sram_alias)):
            rows += [(name, s.start, s.end - s.start) for s in spans]
        rows += [('aliased', 0x40000000, 0x100000)]
        rows += [('kernel_line', line, 0) for line in b.kernel_lines]
        return b''.join(struct.pack(image_check.LIMIT_ROW, name.encode(), x, y)
                        for name, x, y in rows)

    def write(self, path):
        b, word = self.b, self.word
        decls, grants = self.linked
        text = bytearray(self.text)
        for at, data in ((CODE, self.pack('kos_image_header', self.h)),
                         (CODE_END, self.pack('kos_image_header', self.o)),
                         (decls, self.pack('kos_task_decl', self.d, self.decl_size)),
                         (decls + grants, b''.join(self.pack('kos_decl_grant', one)
                                                   for one in (self.g, self.p, self.l)))):
            text[at - CODE:at - CODE + len(data)] = data
        table = b''.join(at.to_bytes(word, 'little') for at in (CODE_END, CODE))
        pools = struct.pack('<8xII', b.decls_max, b.decl_count)
        write_elf(path, word, [('.table', TABLE, table), ('.pools', POOLS, pools),
                               ('.code', CODE, bytes(text)), (image_check.LIMITS, None, self.limits())])

    def names(self):
        """The symbols its link defines."""
        b = self.b
        found = image_check.Facts({
            '__kickos_image_table': TABLE, 'kickos_kernel_pools': POOLS,
            '__kickos_image_table_end': TABLE + self.t.programs * self.word,
            '__kickos_image_frames': 0x4000,
            '__kickos_image_frames_end': 0x4000 + self.t.frames * image_check.FRAMES_ROW,
            '__kickos_build_id': b.build_id})
        if b.device_alias or b.sram_alias:
            found['__kickos_bitband_present'] = 1
        if not b.task_start:
            found['__kickos_image_data_in_place'] = int(b.data_in_place)
            for name, s in (('codemem', b.code), ('kernel_code', b.kernel_code), ('rammem', b.ram),
                            ('kernel_data', b.kernel_data), ('kernel_stack', b.kernel_stacks),
                            ('ram', b.arena), ('tls_segment', b.tls)):
                found['__kickos_%s_start' % name] = s.start
                found['__kickos_%s_end' % name] = s.end
        return found

    def check(self):
        """What the check says of it, None where it accepts it."""
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'image')
            self.write(path)
            programs = None
            if self.b.task_start:
                b = self.b
                spans = (b.code.start, b.code.end, b.ram.start, b.ram.end, b.tls.start, b.tls.end)
                programs = [(path, at, spans) for at in (CODE_END, CODE)]
            try:
                image_check.check(path, self.names(), programs)
            except image_check.Refused as e:
                return str(e)
        return None


def write_elf(path, word, sections):
    """An ELF file of (name, address or None where it is loaded nowhere, bytes)."""
    names = b'\0' + b''.join(name.encode() + b'\0' for name, _, _ in sections) + b'.names\0'
    sections = sections + [('.names', None, names)]
    head = 0x40
    body = bytearray()
    rows = [(0, 0, 0, 0, 0, 0)]
    for name, address, data in sections:
        flags = 0
        if address is not None:
            flags = image_check.SHF_ALLOC
        rows.append((names.index(name.encode() + b'\0'), 1, flags, address or 0, head + len(body),
                     len(data)))
        body += data
    form, entry = '<IIIIII16x', 0x28
    if word == 8:
        form, entry = '<IIQQQQ24x', 0x40
    table = b''.join(struct.pack(form, *row).ljust(entry, b'\0') for row in rows)
    elf = bytearray(b'\x7fELF' + bytes((word // 4, 1, 1)) + bytes(head - 7))
    if word == 8:
        struct.pack_into('<Q', elf, 0x28, head + len(body))
        struct.pack_into('<HHH', elf, 0x3a, entry, len(rows), len(rows) - 1)
    else:
        struct.pack_into('<I', elf, 0x20, head + len(body))
        struct.pack_into('<HHH', elf, 0x2e, entry, len(rows), len(rows) - 1)
    with open(path, 'wb') as fh:
        fh.write(elf + body + table)


def assembly(symbol, section, data, more=''):
    """The object source holding `data` in `section`, at the global `symbol`."""
    return '.section %s\n.globl %s\n%s:\n.byte %s\n%s\n.section .note.GNU-stack,"",%%progbits\n' \
           % (section, symbol, symbol, ','.join(map(str, data)), more)


class HostLink(unittest.TestCase):
    """tools/image-link.py --host over a kernel that is its limits, and two programs."""

    def link(self, change, code='', heap=0, rows=()):
        """The link with `change` made to the headers, `code` in the task's object and `heap` bytes
        of heap, with the program `rows` of its system. `self.names` is then the output's names, as nm prints them."""
        system = System(8, 'b.spans = false; b.enforced = false; b.build_id = 0; o.build_id = 0; '
                           'h.build_id = 0; h.decls = 0; h.decl_count = 0; h.decl_start = 0; ' + change)
        kernel = assembly('kickos_kernel_pools', '.rodata',
                          struct.pack('<8xII', system.b.decls_max, system.b.decl_count),
                          '.globl main\nmain:\n.section .kickos_image_limits,"",%%progbits\n.byte '
                          .replace('%%', '%') + ','.join(map(str, system.limits())))
        header = '.kickos_image_header,"a"'
        sources = {
            'init': assembly('kickos_image_header', header, system.pack('kos_image_header', system.o),
                             '.set __kickos_image_init_object, 1'),
            'task': assembly('kickos_image_header', header, system.pack('kos_image_header', system.h),
                             '.set __kickos_image_task_object, 0\n' + code),
            'kernel': kernel}
        cc = os.environ.get('CC', 'cc')
        with tempfile.TemporaryDirectory() as folder:
            objects = {}
            for name, source in sources.items():
                objects[name] = os.path.join(folder, name + '.o')
                subprocess.run([cc, '-c', '-x', 'assembler', '-', '-o', objects[name]], input=source,
                               text=True, check=True)
            out = os.path.join(folder, 'system')
            done = subprocess.run(
                [sys.executable, '-I', os.path.join(ROOT, 'tools', 'image-link.py'), '--host',
                 '--host-cc=' + cc,
                 os.environ.get('OBJCOPY', 'objcopy'), os.environ.get('NM', 'nm'),
                 os.path.join(ROOT, 'cmake', 'image_names.txt'), '--link', cc, '-nostdlib', '-no-pie',
                 '-Wl,--defsym=KICKOS_USER_HEAP_SIZE=%d' % heap, '-o', out,
                 *['-Wl,--kickos-image-task-program=' + row for row in rows],
                 objects['init'], objects['task'],
                 '-Wl,--kickos-image-link-needs-kickos_image_link,--start-group', objects['kernel'],
                 '-Wl,--end-group,--kickos-image-link-end'], capture_output=True, text=True)
            self.names = ''
            if os.path.exists(out):
                self.names = subprocess.run([os.environ.get('NM', 'nm'), out], capture_output=True,
                                            text=True, check=True).stdout
            return done.returncode, done.stderr, os.path.exists(out)

    def test_a_link_whose_programs_hold_every_rule_writes_its_output(self):
        self.assertEqual(self.link(''), (0, '', True))

    def test_a_task_image_carves_its_own_heap(self):
        for rows, want in (((), 8192), (('0:task:4096:-',), 4096), (('0:task:0:-',), 0)):
            with self.subTest(rows=rows):
                self.assertEqual(self.link('', heap=8192, rows=rows), (0, '', True))
                at = {name: int(value, 16) for value, name in
                      re.findall(r'(?m)^([0-9a-f]+) . __kickos_image1_newlib_(heap_\w+)$', self.names)}
                self.assertEqual(at['heap_end'] - at['heap_start'], want)

    def test_a_refused_program_stops_the_link_and_leaves_no_output(self):
        self.assertEqual(self.link('h.start = 0'),
                         (1, 'image-link: system: image 1: it has no entry (START: start 0x0)\n', False))


    def test_a_name_only_the_pc_defines_is_an_undefined_reference(self):
        rc, said, left = self.link('', '.text\ncall epoll_create')
        self.assertEqual((rc, left), (1, False))
        self.assertIn("image 1 of system: undefined reference to `epoll_create'", said)

    def test_a_weak_reference_never_binds_to_the_pc(self):
        self.assertEqual(self.link('', '.weak epoll_create\n.text\n'
                                       'movq epoll_create@GOTPCREL(%rip), %rax'), (0, '', True))
        self.assertRegex(self.names, r'(?m)^ +w __kickos_absent_epoll_create$')
        self.assertNotIn(' epoll_create', self.names)

    def test_a_thread_local_of_shared_library_code_is_refused(self):
        rc, said, left = self.link('', '.section .tdata,"awT",@progbits\nown: .long 1\n.text\n'
                                       'movq own@gottpoff(%rip), %rax')
        self.assertEqual((rc, left), (1, False))
        self.assertIn('image 1 of system: `own` is a thread_local the code reaches through a table', said)
        for reason in ('-fPIC', 'weak', 'tls_model'):
            self.assertIn(reason, said)

    def test_a_static_destructor_is_refused(self):
        rc, said, left = self.link('', '.section .fini_array,"aw"\n.quad 0')
        self.assertEqual((rc, left), (1, False))
        self.assertIn('image 1 of system: KickOS: .fini_array is non-empty', said)
        self.assertIn('Static destructors are not supported', said)
        rc, said, left = self.link('', '.section .preinit_array,"aw"\n.quad 0')
        self.assertEqual((rc, left), (1, False))
        self.assertIn('image 1 of system: KickOS: .preinit_array is non-empty', said)

    def test_the_heap_stops_short_of_the_simulated_devices(self):
        self.assertEqual(self.link('', heap=0x3f000000), (0, '', True))
        rc, said, left = self.link('', heap=0x40000000)
        self.assertEqual((rc, left), (1, False))
        self.assertIn('the image reaches the addresses of the simulated devices', said)

    def test_a_thread_local_past_a_blocks_alignment_is_refused(self):
        self.assertEqual(self.link('', '.section .tbss,"awT",@nobits\n.balign 16\n.zero 4'),
                         (0, '', True))
        rc, said, left = self.link('', '.section .tbss,"awT",@nobits\n.balign 64\n.zero 4')
        self.assertEqual((rc, left), (1, False))
        self.assertIn('image 1 of system: a thread_local aligned to 64 bytes', said)


class ThreadLocals(unittest.TestCase):
    """place_tls of tools/image-link.py: each access at its distance below the end of the image's own
    span, on 16 bytes, and a debugger's left to the final link against the end it reserves."""

    def test_an_access_is_placed_below_the_thread_pointer(self):
        tool = importlib.util.spec_from_file_location(
            'image_link', os.path.join(ROOT, 'tools', 'image-link.py'))
        image_link = importlib.util.module_from_spec(tool)
        tool.loader.exec_module(image_link)
        source = ('.section .tdata,"awT",@progbits\n.balign 4\n.long 7\nset: .long 8\n'
                  '.section .tbss,"awT",@nobits\n.balign 8\nclear: .zero 12\n'
                  '.data\n.long set@tpoff\n.long clear@tpoff + 4\n'
                  '.section .debug_info,"",@progbits\n.quad clear@dtpoff\n')
        cc = os.environ.get('CC', 'cc')
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'tls.o')
            subprocess.run([cc, '-c', '-x', 'assembler', '-', '-o', path],
                           input=source + '.globl __kickos_tls_top\n', text=True, check=True)
            subprocess.run([os.environ.get('LD', 'ld'), '-r', '-u', '__kickos_tls_top', path,
                            '-o', path + '.r'], check=True)
            self.assertEqual(image_link.place_tls(path + '.r', 'tls'), (8, 20))
            elf = image_check.Elf(path + '.r')
            # The span is 8 bytes set and 12 clear, 20, which end 12 below the pointer.
            self.assertEqual(struct.unpack('<ii', elf.section('.data')), (4 - 32, 8 + 4 - 32))
            said = subprocess.run([os.environ.get('READELF', 'readelf'), '-rW', path + '.r'],
                                  capture_output=True, text=True, check=True).stdout
            self.assertRegex(said, r'R_X86_64_DTPOFF64 .*__kickos_tls_top - 18')
            self.assertNotIn('TPOFF32', said)


class RefusedLink(unittest.TestCase):
    """What tools/image-link.py leaves of an x86_64 link the check refuses."""

    def left(self, said):
        """The files left, and how the link ended, where the check raises `said(image_check)`."""
        tool = importlib.util.spec_from_file_location(
            'image_link', os.path.join(ROOT, 'tools', 'image-link.py'))
        image_link = importlib.util.module_from_spec(tool)
        tool.loader.exec_module(image_link)

        def symbols(nm, path):
            raise said(image_link.image_check)

        image_link.image_check.symbols = symbols
        with tempfile.TemporaryDirectory() as folder:
            for name in ('app.efi', 'app.efi.elf', 'app.efi.map'):
                with open(os.path.join(folder, name), 'w'):
                    pass
            stderr, sys.stderr = sys.stderr, io.StringIO()
            try:
                image_link.check_programs('nm', os.path.join(folder, 'app.efi'))
            except BaseException as e:
                return os.listdir(folder), type(e)
            finally:
                sys.stderr = stderr

    def test_a_refusal_leaves_none_of_its_three_files(self):
        self.assertEqual(self.left(lambda check: check.Refused('x')), ([], SystemExit))

    def test_neither_does_an_error_of_the_check_itself(self):
        self.assertEqual(self.left(lambda check: KeyError('x')), ([], KeyError))


class ImageCheck(unittest.TestCase):
    def test_every_case_at_both_word_sizes(self):
        for word in (4, 8):
            for rule, name, change in CASES:
                with self.subTest(name=name, bits=8 * word):
                    said = System(word, change).check()
                    if rule is None:
                        self.assertIsNone(said)
                    else:
                        self.assertIsNotNone(said, 'accepted')
                        self.assertIn('(%s: ' % rule, said)

    def test_every_rule_has_a_case(self):
        self.assertEqual(RULES - {rule for rule, _, _ in CASES}, set())

    def test_a_refusal_names_the_program_what_is_wrong_and_the_figures(self):
        self.assertEqual(System(4, 'h.start = 0').check(),
                         'program `uart` (image 1): it has no entry (START: start 0x0)')
        self.assertEqual(System(8, 'o.heap_start = 0x20c100').check(),
                         'the init (image 0): its heap is misaligned, overlaps its bss or lies outside '
                         'its writable memory (HEAP: heap_start 0x20c100, heap_end 0x210000, '
                         'bss_end 0x20c200)')

    def test_the_alias_of_a_device_of_the_kernel_is_the_kernels(self):
        alias = ('b.device_alias.append(span(0x42000000, 0x44000000)); g.base = %s; '
                 'b.apertures.append(span(g.base, g.base + g.size))')
        self.assertIn('(DECL_RESERVED: ', System(4, alias % '0x42200000').check())
        self.assertIsNone(System(4, alias % '0x42220000').check())

    def test_a_program_whose_declaration_is_damaged_is_named_by_its_number(self):
        self.assertTrue(System(4, 'd.name = 0').check().startswith('image 1: a declaration\'s name'))

    def test_a_file_that_is_no_image_is_refused(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'image')
            write_elf(path, 4, [('.code', CODE, bytes(16))])
            with self.assertRaisesRegex(image_check.Refused, 'states no limit'):
                image_check.check(path, {}, None)

    def test_a_condition_the_two_languages_read_apart_is_refused(self):
        for condition in ('1 < h.size < 3', 'h.size & 1', '~h.size', 'h.size / 2',
                          'not h.size == 1', 'not h.size == 1 or h.needs == 0', 'not (h.size) == 1',
                          '(h.size == 1 or h.needs) == 1', '(h.size == 1) == 1', 'not (h.size == 1) == 1',
                          '(h.size == 1) + 1 == 2', 'only(h.size or 1, 1)', 'h.size == 1u',
                          'h.size == 010', 'h.size == 1_0', 'h.size == True', 'h.size =='):
            with self.subTest(condition=condition), self.assertRaises(image_check.Refused):
                image_check.Rule('IMAGE', 'X', 'x', condition)


if __name__ == '__main__':
    unittest.main()
