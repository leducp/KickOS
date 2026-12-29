# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The check of every program's header and declarations over a linked image, which
# tools/image-link.py runs at the end of each link. The rules are <kickos/sys/image_rules.def>'s
# and the layouts <kickos/sys/image.h>'s, read at the word size of the image. What the system gives
# a program is read from the image too: the bounds its linker script states, its pools, and the
# limits its kernel was built with, which kernel/task/image.cc states in .kickos_image_limits, a
# section that is loaded nowhere.
#
#   python3 image_check.py <nm> <image> [<program>...]
#
# checks a linked image again. Where each program is a link of its own (a translating board),
# <program> are their ELF files, <image>.kimg/image<n>.elf, the init's first.

import ast
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LIMITS = '.kickos_image_limits'
LIMIT_ROW = '<16sQQ'
HEADER = 'kickos_image_header'
PAGE = 0x1000
# A row of the kernel's __kickos_image_frames (tools/image-link.py).
FRAMES_ROW = 48
# What a board whose protection unit names no region aligns a block to.
NO_UNIT_GRANULE = 16
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_TLS = 0x400
SHT_PROGBITS = 1
SHT_NOBITS = 8
SHT_RELA = 4
# R_X86_64_RELATIVE and R_AARCH64_RELATIVE, by e_machine: a host executable is relocated when
# it starts.
RELATIVE = {62: 8, 183: 1027}


class Refused(Exception):
    """The image breaks a rule, or cannot be read."""


class Facts(dict):
    """What an image states, by name."""

    def __missing__(self, name):
        raise Refused('it states no ' + name)


class Record:
    """A structure of the image, or what a rule reads beside it: one attribute per field."""

    def __init__(self, **fields):
        self.__dict__.update(fields)


class Span:
    def __init__(self, start, end):
        self.start = start
        self.end = end


def header_file(name):
    """<kickos/sys/NAME>: beside this file in a package, under user/include in the tree."""
    for path in (os.path.join(HERE, name),
                 os.path.join(HERE, '..', 'user', 'include', 'kickos', 'sys', name)):
        if os.path.exists(path):
            return path
    raise Refused('no ' + name + ' beside ' + HERE)


def uncommented(name):
    with open(header_file(name), encoding='utf-8') as fh:
        return re.sub(r'//[^\n]*', '', fh.read())


class Abi:
    """The constants and structure layouts of <kickos/sys/image.h>."""

    def __init__(self):
        self.text = uncommented('image.h')
        self.constants = {}
        for name, value in re.findall(r'#define (KOS_IMAGE_\w+) (0x[0-9a-fA-F]+|\d+)u\b', self.text):
            self.constants[name] = int(value, 0)
        for name, value, shift in re.findall(r'(KOS_DECL_\w+) = (\d+)(?: << (\d+))?', self.text):
            self.constants[name] = int(value) << int(shift or 0)
        self.layouts = {}

    def layout(self, struct_name, word):
        """[(field, offset, size)] of a structure, whose trailing arrays are left out."""
        key = (struct_name, word)
        if key not in self.layouts:
            body = re.search(r'struct ' + struct_name + r'\n\{(.*?)\n\};', self.text, re.S).group(1)
            sizes = {'uint8_t': 1, 'uint16_t': 2, 'uint32_t': 4, 'uintptr_t': word}
            fields = []
            at = 0
            for kind, name in re.findall(r'(\w+) (\w+);', body):
                size = sizes[kind]
                at = -(-at // size) * size
                fields.append((name, at, size))
                at += size
            self.layouts[key] = fields
        return self.layouts[key]

    def record(self, struct_name, word, data):
        """The structure whose bytes start `data`, every field widened to an int."""
        fields = {}
        for name, at, size in self.layout(struct_name, word):
            fields[name] = int.from_bytes(data[at:at + size], 'little')
        return Record(**fields)

    def size(self, struct_name, word):
        _, at, size = self.layout(struct_name, word)[-1]
        return -(-(at + size) // word) * word


class Elf:
    """A little-endian ELF file of either word size, by the addresses it runs at."""

    def __init__(self, path):
        self.path = path
        with open(path, 'rb') as fh:
            self.data = fh.read()
        if self.data[:4] != b'\x7fELF' or self.data[4] not in (1, 2) or self.data[5] != 1:
            raise Refused(path + ' is no little-endian ELF file')
        self.word = 4 * self.data[4]
        if self.word == 4:
            shoff, = struct.unpack_from('<I', self.data, 0x20)
            entry, count, names = struct.unpack_from('<HHH', self.data, 0x2e)
            form = '<IIIIII'
        else:
            shoff, = struct.unpack_from('<Q', self.data, 0x28)
            entry, count, names = struct.unpack_from('<HHH', self.data, 0x3a)
            form = '<IIQQQQ'
        machine, = struct.unpack_from('<H', self.data, 0x12)
        rows = [struct.unpack_from(form, self.data, shoff + i * entry) for i in range(count)]
        self.spans = []
        self.sections = {}
        # (name, whether the file holds its bytes) of each section of data and bss.
        self.writable = []
        relocated = []
        for name, kind, flags, addr, offset, size in rows:
            at = rows[names][4] + name
            label = self.data[at:self.data.index(b'\0', at)].decode()
            self.sections[label] = (offset, size)
            if flags & (SHF_WRITE | SHF_ALLOC | SHF_TLS) == SHF_WRITE | SHF_ALLOC \
                    and kind in (SHT_PROGBITS, SHT_NOBITS):
                self.writable.append((label, kind == SHT_PROGBITS))
            if flags & SHF_ALLOC and kind != SHT_NOBITS and size:
                self.spans.append((addr, offset, size))
            if flags & SHF_ALLOC and kind == SHT_RELA:
                relocated.append((offset, size))
        self.relative = {}
        if self.word == 8 and machine in RELATIVE:
            for offset, size in relocated:
                for at, info, addend in struct.iter_unpack('<QQq', self.data[offset:offset + size]):
                    if info == RELATIVE[machine]:
                        self.relative[at] = addend

    def section(self, name):
        if name not in self.sections:
            return None
        offset, size = self.sections[name]
        return self.data[offset:offset + size]

    def read(self, address, size):
        """`size` bytes at `address`, or None where the file loads none."""
        for start, offset, length in self.spans:
            if start <= address and address + size <= start + length:
                at = offset + address - start
                found = bytearray(self.data[at:at + size])
                if self.relative:
                    for k in range(0, size - 7):
                        if address + k in self.relative:
                            found[k:k + 8] = struct.pack('<q', self.relative[address + k])
                return bytes(found)
        return None

    def number_at(self, address, size):
        found = self.read(address, size)
        if found is None:
            raise Refused('%s holds nothing at 0x%x' % (self.path, address))
        return int.from_bytes(found, 'little')


def symbols(nm, path):
    """{name: value} of the global symbols `path` defines, as C spells them."""
    r = subprocess.run([nm, '-g', '--defined-only', path], capture_output=True, text=True)
    if r.returncode != 0:
        raise Refused('nm refused ' + path + ': ' + r.stderr.strip())
    found = Facts()
    for line in r.stdout.splitlines():
        row = line.split()
        if len(row) == 3:
            found[row[2]] = int(row[0], 16)
    return found


# --- the functions a rule calls ---

def aligned(v, a):
    return v % a == 0


def pow2(v):
    return v > 0 and v & (v - 1) == 0


def only(v, mask):
    return v & ~mask == 0


def any_bit(v, mask):
    return v & mask != 0


def code(h):
    return Span(h.code_start, h.code_end)


def window(h):
    return Span(h.window_start, h.window_start + h.window_size)


def data(h):
    return Span(h.data_start, h.data_end)


def byte_in(p, s):
    return p != 0 and s.start <= p < s.end


def within(start, end, s):
    return s.start <= start <= end <= s.end


def fits(base, size, s):
    return s.start <= base <= s.end and size <= s.end - base


def apart(s, t):
    return s.start == s.end or t.start == t.end or s.end <= t.start or t.end <= s.start


def text(elf, address, end):
    """The string at `address`, or None where it does not end below `end`."""
    found = elf.read(address, 1)
    if found is None:
        return None
    for start, offset, length in elf.spans:
        if start <= address < start + length:
            stop = min(end, start + length)
            raw = elf.data[offset + address - start:offset + stop - start]
            if b'\0' in raw:
                return raw[:raw.index(b'\0')].decode('ascii', 'replace')
    return None


def text_in(h, b, p):
    return text(b.elf, p, h.code_end) is not None


def reaches(h, b, at, size):
    if not b.spans:
        return True
    return h.code_start <= h.decls <= h.code_end and fits(h.decls + at, size, code(h))


def named(h, b, at):
    return not b.spans or text_in(h, b, h.decls + at)


def one_holds(rows, base, size):
    return size != 0 and any(fits(base, size, s) for s in rows)


def none_meets(rows, base, size):
    return all(apart(Span(base, base + size), s) for s in rows)


def is_one(rows, base, size):
    return any(s.start == base and s.end == base + size for s in rows)


def region(unit, base, size):
    if unit is None:
        return True
    granule, whole = unit
    if size < granule or size % granule != 0 or base % granule != 0:
        return False
    return not whole or (pow2(size) and base % size == 0)


def eighths(unit, base, size):
    granule, whole = unit
    part = granule // 8
    return (whole and granule >= 256 and 0 < size < granule and size % part == 0 and base % part == 0
            and base % granule + size <= granule)


def among(rows, v):
    return v in rows


def grants(h, b, d):
    """The grants of a declaration whose list lies in the program."""
    return [b.structure('kos_decl_grant', h.decls + d.grants + k * b.grant_size)
            for k in range(d.grant_count)]


def lines(h, b, d):
    return sum(g.kind == b.line_kind for g in grants(h, b, d))


def windows(h, b, d):
    return d.grant_count - lines(h, b, d)


FUNCTIONS = {'aligned': aligned, 'pow2': pow2, 'only': only, 'any': any_bit, 'span': Span,
             'code': code, 'window': window, 'data': data, 'byte_in': byte_in, 'within': within,
             'fits': fits, 'apart': apart, 'text_in': text_in, 'reaches': reaches, 'named': named,
             'one_holds': one_holds, 'none_meets': none_meets, 'is_one': is_one, 'region': region, 'eighths': eighths, 'among': among,
             'windows': windows, 'lines': lines}

# What both C++ and Python read alike: no chained comparison, and no operator they order apart.
NUMBER = re.compile(r'0|[1-9][0-9]*|0x[0-9a-fA-F]+')
SHARED = (ast.Expression, ast.BoolOp, ast.And, ast.Or, ast.UnaryOp, ast.Not, ast.Compare, ast.Eq,
          ast.NotEq, ast.Lt, ast.LtE, ast.Gt, ast.GtE, ast.BinOp, ast.Add, ast.Sub, ast.Mult,
          ast.Call, ast.Attribute, ast.Name, ast.Load, ast.Constant)


def read_alike(node, source):
    """Whether C++ gives `node`, a part of the condition `source`, the value Python does."""
    if not isinstance(node, SHARED):
        return False
    if isinstance(node, ast.Constant):
        return NUMBER.fullmatch(ast.get_source_segment(source, node)) is not None
    if isinstance(node, ast.UnaryOp):
        # C++ binds `not` before a comparison and Python after it.
        between = source[node.col_offset + len('not'):node.operand.col_offset]
        return '(' in between or isinstance(node.operand, (ast.Call, ast.Attribute, ast.Name))
    # Python's `and` and `or` give an operand, C++'s a truth value.
    truth = (ast.BoolOp, ast.UnaryOp)
    if isinstance(node, ast.Call):
        return not any(isinstance(a, truth + (ast.Compare,)) for a in node.args)
    if isinstance(node, ast.BinOp):
        return not any(isinstance(a, truth + (ast.Compare,)) for a in (node.left, node.right))
    if isinstance(node, ast.Compare):
        if len(node.ops) > 1:
            return False
        sides = (node.left, node.comparators[0])
        if any(isinstance(a, truth) for a in sides):
            return False
        # A comparison is compared with another, or with a flag of b.
        if any(isinstance(a, ast.Compare) for a in sides):
            return all(isinstance(a, ast.Compare) or (isinstance(a, ast.Attribute)
                                                      and getattr(a.value, 'id', None) == 'b')
                       for a in sides)
    return True


class Rule:
    def __init__(self, kind, name, says, condition):
        self.kind = kind
        self.name = name
        self.says = says
        source = ' '.join(('(' + condition + ')').split())
        try:
            tree = ast.parse(source, mode='eval')
        except SyntaxError as e:
            raise Refused('rule %s is no condition: %s' % (name, e.msg))
        self.reads = []
        for node in ast.walk(tree):
            if not read_alike(node, source):
                raise Refused('rule %s is not one C++ and Python read alike' % name)
            if isinstance(node, ast.Attribute) and isinstance(node.value, ast.Name):
                read = (node.value.id, node.attr)
                if read not in self.reads:
                    self.reads.append(read)
        self.code = compile(tree, name, 'eval')

    def holds(self, constants, **scope):
        names = dict(FUNCTIONS)
        names.update(constants)
        names.update(scope)
        return eval(self.code, {'__builtins__': {}}, names)

    def figures(self, scope):
        """The values the condition read, as `field 0x..`."""
        found = []
        for owner, field in self.reads:
            value = getattr(scope[owner], field, None)
            if isinstance(value, Span):
                value = '0x%x to 0x%x' % (value.start, value.end)
            elif isinstance(value, int) and not isinstance(value, bool):
                value = '0x%x' % value
            else:
                continue
            found.append('%s %s' % (field, value))
        return ', '.join(found)


def rules():
    """The rows of <kickos/sys/image_rules.def>, in its order."""
    source = uncommented('image_rules.def')
    source = source[source.rindex('#endif'):source.index('#undef')]
    rows = [Rule(*row) for row in
            re.findall(r'^KOS_(\w+)_RULE\((\w+), "([^"]*)",\s*(.*?)\)\n(?=\S|\n)', source, re.S | re.M)]
    if len(rows) != len(re.findall(r'_RULE\(', source)):
        raise Refused('image_rules.def holds a rule this reader does not take')
    return rows


class Checker:
    """The rules over one system: `b`, what it gives a program (image_rules.def)."""

    def __init__(self, abi, table, b):
        self.abi = abi
        self.table = table
        self.b = b

    def hold(self, kinds, who, **scope):
        scope['b'] = self.b
        for rule in self.table:
            if rule.kind in kinds and not rule.holds(self.abi.constants, **scope):
                raise Refused('%s: %s (%s: %s)' % (who, rule.says, rule.name, rule.figures(scope)))

    def program(self, who, elf, address, earlier):
        """The header at `address` of `elf`, once it and all it declares hold every rule."""
        def structure(name, at):
            found = elf.read(at, self.abi.size(name, elf.word))
            if found is None:
                raise Refused('%s: no %s at 0x%x' % (who, name, at))
            return self.abi.record(name, elf.word, found)

        b = self.b
        b.elf = elf
        b.structure = structure
        h = structure('kos_image_header', address)
        self.hold(('IMAGE_BUILD',), who, h=h)
        kinds = ['IMAGE']
        if b.spans:
            kinds.append('IMAGE_SPAN')
        self.hold(kinds, who, h=h)
        if b.spans:
            for o in earlier:
                self.hold(('IMAGE_PEER',), who, h=h, o=o)
        for k in range(h.decl_count):
            d = structure('kos_task_decl', h.decls + k * b.decl_size)
            self.hold(('DECL',), who, h=h, d=d)
            for g in grants(h, b, d):
                self.hold(('GRANT',), who, h=h, d=d, g=g)
        return h


def limits(elf):
    """{name: [(a, b)]} of what the kernel states of itself (kernel/task/image.cc)."""
    raw = elf.section(LIMITS)
    if not raw:
        raise Refused(elf.path + ' holds no ' + LIMITS + ', so its kernel states no limit')
    found = Facts()
    for name, a, b in struct.iter_unpack(LIMIT_ROW, raw):
        found.setdefault(name.rstrip(b'\0').decode(), []).append((a, b))
    return found


def bounds(elf, names, abi, own_memory):
    """What the system linked as `elf` gives every program. With `own_memory`, a program's
    memories are its own link's, which check() reads per program."""
    said = limits(elf)

    def one(name):
        return said[name][0]

    def named_span(start, end):
        return Span(names[start], names[end])

    b = Record(word=elf.word)
    for field, struct_name in (('header_size', 'kos_image_header'), ('decl_size', 'kos_task_decl'),
                               ('grant_size', 'kos_decl_grant')):
        setattr(b, field, one(field)[0])
        if struct_name != 'kos_task_decl' and one(field)[0] != abi.size(struct_name, elf.word):
            raise Refused('the kernel of %s was built with another %s' % (elf.path, struct_name))
    b.init_args_size = one('init_args_size')[0]
    b.decl_align, b.grant_align = one('align')
    b.stack_align = one('stack_align')[0]
    b.prio_min, b.prio_max = one('priority')
    b.cores = one('cores')[0]
    b.authority = one('authority')[0]
    b.windows_max, b.lines_max = one('grants')
    b.irq_lines = one('irq_lines')[0]
    b.reent_cell, b.reent_max = one('reent')
    b.spans, b.enforced = (flag != 0 for flag in one('checks'))
    pools = names['kickos_kernel_pools']
    b.decls_max, b.decl_count = (elf.number_at(pools + at, 4) for at in one('pools'))
    for field, name in (('apertures', 'aperture'), ('reserved', 'reserved'), ('ports', 'ports')):
        setattr(b, field, [Span(base, base + size) for base, size in said.get(name, [])])
    for field in ('device_alias', 'sram_alias'):
        present = '__kickos_bitband_present' in names
        setattr(b, field, [Span(base, base + size) for base, size in said.get(field, []) if present])
    if b.device_alias:
        # A device of the kernel is reached through its alias as well.
        alias, (at, size) = b.device_alias[0].start, one('aliased')
        b.reserved += [Span(alias + (s.start - at) * 32, alias + (s.end - at) * 32)
                       for s in b.reserved if at <= s.start and s.end <= at + size]
    b.line_kind = abi.constants['KOS_DECL_LINE']
    b.kernel_lines = [line for line, _ in said.get('kernel_line', [])]
    b.window_unit = None
    b.device_unit = None
    if 'region' in said:
        granule, whole = one('region')
        unit = (granule or NO_UNIT_GRANULE, whole != 0)
        b.device_unit = unit
        if one('region_window')[0]:
            b.window_unit = unit
    b.build_id = names.get('__kickos_build_id', 0)
    b.task_start = own_memory
    b.data_in_place = own_memory
    nothing = Span(0, 0)
    b.kernel_code = b.kernel_data = b.kernel_stacks = b.arena = nothing
    if own_memory:
        b.device_unit = (PAGE, False)
    elif b.spans:
        b.data_in_place = names['__kickos_image_data_in_place'] != 0
        b.code = named_span('__kickos_codemem_start', '__kickos_codemem_end')
        b.kernel_code = named_span('__kickos_kernel_code_start', '__kickos_kernel_code_end')
        b.ram = named_span('__kickos_rammem_start', '__kickos_rammem_end')
        b.kernel_data = named_span('__kickos_kernel_data_start', '__kickos_kernel_data_end')
        b.kernel_stacks = named_span('__kickos_kernel_stack_start', '__kickos_kernel_stack_end')
        b.arena = named_span('__kickos_ram_start', '__kickos_ram_end')
        b.tls = named_span('__kickos_tls_segment_start', '__kickos_tls_segment_end')
    return b


def label(elf, h, n, tasks):
    """What a message calls program `n`: the task it runs, by the composition's name or its own
    declaration's."""
    if n == 0:
        return 'the init (image 0)'
    task = tasks.get(n)
    if task is None and h is not None and h.decl_count:
        name = elf.read(h.decls, 4)
        if name is not None:
            task = text(elf, h.decls + int.from_bytes(name, 'little'), 2 ** 64)
    if not task or not task.isprintable():
        return 'image %d' % n
    return 'program `%s` (image %d)' % (task, n)


def check(image, names, programs=None, tasks=None):
    """Refuses the linked `image`, whose global symbols are `names`, where a program or a declaration
    breaks a rule. `programs` is [(path, header address, (code start and end, window start and end,
    thread-local start and end))] where each program is a link of its own; `tasks` is {n: name} of
    the images the composition names."""
    if '_kickos_kernel_pools' in names:
        # RX's C ABI puts an underscore before every name.
        names = Facts({name[1:]: value for name, value in names.items() if name.startswith('_')})
    abi = Abi()
    elf = Elf(image)
    b = bounds(elf, names, abi, programs is not None)
    checker = Checker(abi, rules(), b)
    table = names['__kickos_image_table']
    count = (names['__kickos_image_table_end'] - table) // elf.word
    total = Record(programs=count, frames=count, declarations=0)
    if '__kickos_image_frames' in names:
        total.frames = (names['__kickos_image_frames_end'] - names['__kickos_image_frames']) // FRAMES_ROW
    headers = []
    checker.hold(('LINK',), 'the system', t=total)
    for n in range(count):
        where = elf
        if programs is None:
            address = elf.number_at(table + n * elf.word, elf.word)
        else:
            path, address, spans = programs[n]
            where = Elf(path)
            b.code, b.ram, b.tls = (Span(*spans[k:k + 2]) for k in (0, 2, 4))
        found = where.read(address, b.header_size)
        h = None
        if found is not None:
            h = abi.record('kos_image_header', elf.word, found)
        earlier = headers
        if programs is not None:
            earlier = []
        headers.append(checker.program(label(where, h, n, tasks or {}), where, address, earlier))
        total.declarations += headers[-1].decl_count
    # Again, now that every declaration is counted.
    checker.hold(('LINK',), 'the system', t=total)


SPAN_NAMES = ('__kickos_app_rom_start', '__kickos_app_rom_end', '__kickos_app_sram_start',
              '__kickos_app_sram_end', '__kickos_tls_segment_start', '__kickos_tls_segment_end')


def main(argv):
    if len(argv) < 3:
        sys.stderr.write('usage: image_check.py <nm> <image> [<program>...]\n')
        return 2
    nm, image = argv[1:3]
    try:
        programs = None
        if len(argv) > 3:
            programs = []
            for path in argv[3:]:
                names = symbols(nm, path)
                programs.append((path, names[HEADER], tuple(names[name] for name in SPAN_NAMES)))
        check(image, symbols(nm, image), programs)
    except (OSError, Refused) as e:
        sys.stderr.write('image_check: ' + image + ': ' + str(e) + '\n')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
