# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Re-measures the kernel C descent a trap entry's reservation has to cover, on whichever
# stack that entry builds on, and fails when the measurement exceeds what it enforces.
#
# Input is the .ci files gcc -fcallgraph-info=su,da leaves next to every object: one VCG
# graph per translation unit, carrying each function's own frame size ("N bytes (static)"),
# its alloca/VLA count, its call edges with file:line:col, and an edge to the literal node
# `__indirect_call` for every call through a pointer. The units of the build's own compile
# database are merged, and the longest weighted path from the declared roots is the answer.
#
# Nothing is defaulted: every figure comes from the declaration files or from the caller.
#
# Node title scoping. An internal-linkage function is titled "<path>:<mangled>", so titles
# are keyed by basename plus mangled tail: two TUs each with a static `helper` do not merge
# into one node, and the same static seen from two .ci files does. A node with no
# frame figure, "bytes (static)" or x86_64's "bytes (dynamic,bounded)", is defined outside the
# C/C++ the compiler saw (assembly, libgcc) and must be declared in the unsized-allowance list
# or the run fails.
#
# Site keys. An indirect call is named by its caller and an ordinal, `<caller>@<n>/<count>`,
# ranking that caller's located sites by (basename, line, column) out of <count> it makes.
# Three failures have to stay apart: a reachable site no record names is UNBOUND, a record
# naming a callee this graph does not hold is an ABSENT CALLEE, and a record whose caller is
# gone, names two nodes, or no longer makes <count> indirect calls is a KEY THAT DOES NOT
# RESOLVE. Never answer the last by re-pointing the ordinal at whatever now sits there: a
# moved count means every ordinal in that body moved, and the re-bind would charge a measured
# callee to a call that does not make it.

import collections
import glob
import json
import os
import re
import shlex
import struct
import subprocess
import sys

NODE_RE = re.compile(r'^node:\s*\{\s*title:\s*"([^"]*)"\s*label:\s*"([^"]*)"')
# x86_64 gcc qualifies a frame its pushes move as "dynamic,bounded", and the figure is then the
# bound. A bare "dynamic" states no bound and is refused where it is read.
FRAME_RE = re.compile(r'(\d+) bytes \((static|dynamic,bounded)\)')
UNBOUNDED_RE = re.compile(r'\d+ bytes \(dynamic\)')
EDGE_RE = re.compile(
    r'^edge:\s*\{\s*sourcename:\s*"([^"]*)"\s*targetname:\s*"([^"]*)"'
    r'(?:\s*label:\s*"([^"]*)")?')
INDIRECT = '__indirect_call'
# gcc writes the .ci beside the object, so a unit's .ci is its compile-database output with
# the extension swapped. Assembly sits in that database and writes none.
CI_SOURCE_EXT = ('.c', '.cc', '.cpp', '.cxx')
# The archives kickos_privatise_runtime rewrites (cmake/kickos.cmake): their .ci files keep the
# names the compiler emitted, and the link resolves those to the kernel's private twins.
PRIVATISED_CI = re.compile(r'/CMakeFiles/kickos_(kernel|arch_[^/]+|chip_[^/]+)\.dir/')
# The SMP trace arm, compiled a second time into objects no image links (kernel/CMakeLists.txt):
# its code is on no path an image runs.
UNLINKED_CI = re.compile(r'/CMakeFiles/kickos_smp_trace_arm\.dir/')
# Appended to a caller key to stand for every unlocated indirect site inside it.
UNLOCATED_SUFFIX = '@indirect'
SITE_PREFIX = '!site '
ORDINAL_SEP = '@'
# A class is a line of a comment in its arch's trap-stack header,
# ` * class <CLASS> <key>=<value>...`, so a figure and the class that enforces it sit in one
# file. Every KICKOS_*DEPTH* the header defines is some class's depth=.
HEADER_CLASS_RE = re.compile(r'^\s*\*\s+class\s+([A-Z][A-Z0-9_]*(?:\s+[a-z]+=\S+)+)\s*(?:\*/)?$')
HEADER_CLASS_LIKE_RE = re.compile(r'^\s*\*\s+class\s+[A-Z]')
HEADER_DEFINE_RE = re.compile(r'^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)')
DEPTH_MACRO_RE = re.compile(r'^KICKOS_[A-Z0-9_]*DEPTH[A-Z0-9_]*$')
# A map's assignment line; rx-elf prefixes a C symbol with one more underscore.
MAIN_STACK_RE = re.compile(r'^\s+0x([0-9a-fA-F]+)\s+_?__kickos_kernel_stack_(start|end)\s+=')


class Bad(Exception):
    pass


def die(msg):
    raise Bad(msg)


# --- declaration files ---------------------------------------------------------

def records(path):
    """Yields (lineno, [fields], reason) with '#' comments and trailing '\\' joins gone."""
    try:
        raw = open(path).read().splitlines()
    except OSError as e:
        die('cannot read declaration file %s: %s' % (path, e))
    joined = []
    pending = ''
    first = 0
    for n, line in enumerate(raw, 1):
        line = line.split('#', 1)[0].rstrip()
        if not line.strip():
            if pending:
                die('%s:%d: continuation line runs into a blank line' % (path, n))
            continue
        if not pending:
            first = n
        if line.endswith('\\'):
            pending += line[:-1] + ' '
            continue
        joined.append((first, pending + line))
        pending = ''
    if pending:
        die('%s: file ends inside a continuation' % path)
    for n, line in joined:
        reason = None
        if ' reason:' in line:
            line, reason = line.split(' reason:', 1)
            reason = reason.strip()
        yield n, line.split(), reason


def header_classes(path):
    """[(where, [CLASS, option...])] of a trap-stack header's class lines."""
    try:
        lines = open(path).read().splitlines()
    except OSError as e:
        die('cannot read the trap-stack header %s: %s' % (path, e))
    found = []
    defined = set()
    for n, line in enumerate(lines, 1):
        m = HEADER_DEFINE_RE.match(line)
        if m:
            defined.add(m.group(1))
            continue
        m = HEADER_CLASS_RE.match(line)
        if m:
            found.append(('%s:%d' % (path, n), m.group(1).split()))
        elif HEADER_CLASS_LIKE_RE.match(line):
            die('%s:%d: a class line reads class <CLASS> <key>=<value>... and nothing else'
                % (path, n))
    if not found:
        die('%s carries no class line, so no trap of its arch is measured' % path)
    depths = set()
    for where, f in found:
        for opt in f[1:]:
            # size= names what reserves the stack, which can live in a header of its own; the
            # compiler's resolution refuses it if no included file defines it.
            for key in ('frame=', 'depth='):
                if opt.startswith(key) and opt[len(key):] not in defined:
                    die('%s: class %s names %s, which %s does not define'
                        % (where, f[0], opt[len(key):], path))
            if opt.startswith('depth='):
                depths.add(opt[len('depth='):])
    for m in sorted(x for x in defined if DEPTH_MACRO_RE.match(x) and x not in depths):
        die('%s defines %s and no class line measures it; a class was deleted, or the figure'
            ' enforces nothing' % (path, m))
    return found


class Decl(object):
    def __init__(self, roots_path, arch, kernel_cores, src):
        self.arch = arch
        self.header = None
        self.header_rel = None
        self.classes = []                            # class names, declaration order
        self.macros = {}                             # class -> (frame macro, depth macro)
        self.trap_stack = set()                      # classes declared stack=trap
        self.kernel_stack = set()                    # classes declared stack=kernel
        self.panic_stack = set()                     # classes declared stack=panic
        self.idle_stack = set()                      # classes declared stack=idle
        self.main_stack = set()                      # classes declared stack=main
        self.main_size = {}                          # stack=main class -> its size= macro
        self.secondary = set()                       # classes declared secondary
        self.at = {}                                 # class -> the one callee it prices below
        self.roots = collections.OrderedDict()        # class -> [(symbol, optional)]
        self.root_levels = {}                         # class -> [level], one per roots entry
        self.levels = {}                              # class -> OrderedDict(level -> reason)
        self.rootless = {}                            # class -> declared reason
        self.excludes = []                           # [(mangled, reason, optional)]
        self.scoped_excludes = []                    # [(mangled, [class], reason, optional)]
        self.unsized = collections.OrderedDict()      # symbol -> (bytes, reason)
        self.unsized_calls = {}                       # symbol -> [(callee, optional)]
        self.recurse = collections.OrderedDict()      # symbol -> (activations, reason)
        self.asmcalls = collections.OrderedDict()     # symbol -> reason
        self.link_maps = None                         # glob under the build dir, or None
        self.tables = []                              # [(symbol, first word, prefix, optional)]
        self.vectors = {}                             # handler -> level, or None for NONE
        self.inits = []                               # [(start symbol, end symbol)]
        self.floor_files = None
        self.floor_nodes = None
        seen_arch = set()
        floor_at = {}                                 # arch -> where its floor is declared
        recs = list(records(roots_path))
        for n, f, _reason in recs:
            if f[0] == 'arch' and len(f) > 1 and f[1] == arch:
                if len(f) != 3 or not f[2].startswith('header='):
                    die('%s:%d: arch record wants exactly header=<path>' % (roots_path, n))
                self.header_rel = f[2][len('header='):]
                self.header = os.path.join(src, self.header_rel)
        if self.header is None:
            die('%s declares nothing for arch %s' % (roots_path, arch))
        for where, f in header_classes(self.header):
            self._class(where, f)
        for n, f, reason in recs:
            where = '%s:%d' % (roots_path, n)
            kind = f[0]
            if kind == 'arch':
                seen_arch.add(f[1])
            if len(f) < 2:
                die('%s: record "%s" has no arch' % (where, kind))
            # Every arch's floor, not just this run's: a duplicate replaces the earlier record,
            # and the arch it disarms is never the one measuring.
            if kind == 'floor':
                self._check_floor(where, f, reason, floor_at)
            if f[1] != arch:
                continue
            if kind == 'arch':
                pass
            elif kind == 'floor':
                self.floor_files = self._number(where, f[2], 'files=')
                self.floor_nodes = self._number(where, f[3], 'nodes=')
            elif kind == 'level':
                self._level(where, f, reason)
            elif kind == 'table':
                self._table(where, f, reason)
            elif kind == 'vector':
                self._vector(where, f, reason)
            elif kind == 'init':
                if reason is None or len(f) != 4:
                    die('%s: init wants <arch> <start symbol> <end symbol> reason: ...' % where)
                self.inits.append((f[2], f[3]))
            elif kind == 'root':
                if len(f) < 4:
                    die('%s: root wants <arch> <CLASS> [?]<symbol> [level=<name>]' % where)
                cls = f[2]
                if cls not in self.roots:
                    die('%s: root names class %s, which %s does not declare'
                        % (where, cls, self.header))
                sym = f[3]
                level = None
                if len(f) == 5 and f[4].startswith('level=') and len(f[4]) > len('level='):
                    level = f[4][len('level='):]
                elif len(f) != 4:
                    die('%s: root wants <arch> <CLASS> [?]<symbol> [level=<name>]' % where)
                if (level is None) != (cls not in self.main_stack):
                    die('%s: a root of a stack=main class names its level=, and no other root'
                        ' does' % where)
                if level is not None and level not in self.levels.get(cls, {}):
                    die('%s: root %s names level %s, which no level record above it declares'
                        ' for class %s' % (where, sym, level, cls))
                # NONE is the deliberate twin of an omitted record: the class runs no C on
                # this stack, so 0 is the answer rather than a silence.
                if sym == 'NONE':
                    if cls in self.main_stack:
                        die('%s: class %s is stack=main, whose stack every interrupt spends;'
                            ' NONE cannot be its answer' % (where, cls))
                    if reason is None:
                        die('%s: root NONE carries no "reason:"; a class that measures'
                            ' nothing has to say why nothing is the right answer' % where)
                    if self.roots[cls]:
                        die('%s: class %s already has a named root, so NONE would'
                            ' contradict it' % (where, cls))
                    self.rootless[cls] = reason
                    continue
                if cls in self.rootless:
                    die('%s: class %s is declared NONE; a named root cannot be added'
                        ' beside it' % (where, cls))
                optional = sym.startswith('?')
                self.roots[cls].append((sym.lstrip('?'), optional))
                self.root_levels[cls].append(level)
            elif kind == 'exclude':
                if reason is None:
                    die('%s: exclude %s carries no "reason:"; an undocumented exclusion is'
                        ' how a margin goes quiet' % (where, f[2]))
                # '?' as on a root: the symbol is absent from some boards' graphs, so its
                # absence contributes nothing instead of failing as a stale declaration.
                if len(f) == 3:
                    self.excludes.append((f[2].lstrip('?'), reason, f[2].startswith('?')))
                    continue
                # class=<CLASS>[,<CLASS>]: a claim about what those classes measure, so it cuts
                # their walks whatever stack they spend, and no other class's.
                if len(f) != 4 or not f[3].startswith('class='):
                    die('%s: exclude wants <arch> <symbol> [class=<CLASS>[,<CLASS>]...]' % where)
                scope = f[3][len('class='):].split(',')
                for cls in scope:
                    if cls not in self.macros:
                        die('%s: exclude %s names class "%s", declared nowhere above it for %s'
                            % (where, f[2], cls, arch))
                self.scoped_excludes.append((f[2].lstrip('?'), scope, reason,
                                             f[2].startswith('?')))
            elif kind == 'unsized':
                if reason is None:
                    die('%s: unsized %s carries no "reason:"; the byte cost has to say'
                        ' where it was measured' % (where, f[2]))
                shape = ('%s: unsized wants <arch> <symbol> <bytes> [cores=1|cores>1]'
                         ' [calls=<callee>[,<callee>]...]' % where)
                if len(f) < 4:
                    die(shape)
                try:
                    cost = int(f[3])
                except ValueError:
                    die('%s: unsized %s cost "%s" is not a number' % (where, f[2], f[3]))
                scope = None
                calls = None
                for opt in f[4:]:
                    if opt.startswith('calls=') and calls is None:
                        calls = [c for c in opt[len('calls='):].split(',')]
                        if '' in calls:
                            die(shape)
                    elif opt.startswith('cores') and scope is None and calls is None:
                        scope = opt
                    else:
                        die(shape)
                if scope is not None:
                    if scope not in (SCOPE_ONE_CORE, SCOPE_MULTI_CORE):
                        die('%s: unsized %s scope "%s" is neither %s nor %s'
                            % (where, f[2], scope, SCOPE_ONE_CORE, SCOPE_MULTI_CORE))
                    if not in_scope(scope, None, kernel_cores):
                        continue
                if f[2] in self.unsized:
                    die('%s: unsized %s declared twice for this posture' % (where, f[2]))
                self.unsized[f[2]] = (cost, reason)
                if calls is not None:
                    self.unsized_calls[f[2]] = [(c.lstrip('?'), c.startswith('?'))
                                                for c in calls]
            elif kind == 'link':
                if reason is None:
                    die('%s: link carries no "reason:"; it has to say which images the maps'
                        ' are of' % where)
                if len(f) != 3 or not f[2].startswith('maps=') or f[2] == 'maps=':
                    die('%s: link wants <arch> maps=<glob under the build directory>' % where)
                if self.link_maps is not None:
                    die('%s: link declared twice for %s' % (where, arch))
                self.link_maps = f[2][len('maps='):]
            elif kind == 'asmcall':
                if reason is None or len(f) != 3:
                    die('%s: asmcall wants <arch> <symbol> reason: ...' % where)
                if f[2] in self.asmcalls:
                    die('%s: asmcall %s declared twice' % (where, f[2]))
                self.asmcalls[f[2]] = reason
            elif kind == 'recurse':
                if reason is None:
                    die('%s: recurse %s carries no "reason:"; the bound has to say what'
                        ' stops the recursion' % (where, f[2]))
                if len(f) != 4:
                    die('%s: recurse wants <arch> <symbol> <activations>' % where)
                try:
                    count = int(f[3])
                except ValueError:
                    die('%s: recurse %s bound "%s" is not a number' % (where, f[2], f[3]))
                if count < 2:
                    die('%s: recurse %s bound %d is not a recursion' % (where, f[2], count))
                if f[2] in self.recurse:
                    die('%s: recurse %s declared twice' % (where, f[2]))
                self.recurse[f[2]] = (count, reason)
            else:
                die('%s: unknown record "%s"' % (where, kind))
        if self.floor_files is None:
            die('%s declares no floor record for arch %s. Without one this gate reports the'
                ' same clean answer over a full build and over an empty directory'
                % (roots_path, arch))
        for other in sorted(seen_arch - set(floor_at)):
            die('%s declares arch %s and no floor record for it, so that arch runs with no'
                ' corpus floor at all' % (roots_path, other))
        for other in sorted(set(floor_at) - seen_arch):
            die('%s: %s declares a floor for %s, which is no declared arch here; the record'
                ' bounds nothing' % (roots_path, floor_at[other], other))
        for cls in self.classes:
            if not self.roots[cls] and cls not in self.rootless:
                die('%s: class %s has no root, so it would measure 0 and always pass.'
                    ' Declare `root %s %s NONE reason: ...` if that is the honest answer'
                    % (roots_path, cls, arch, cls))
        if (self.tables or self.vectors) and len(self.main_stack) != 1:
            die('%s: table and vector records price the one stack=main class of %s, and it'
                ' declares %d' % (roots_path, arch, len(self.main_stack)))
        if self.inits and not self.main_stack:
            die('%s: an init record prices the constructors boot runs on a stack=main class,'
                ' and %s declares none' % (roots_path, arch))
        for handler, level in self.vectors.items():
            if level is not None and level not in self.levels[next(iter(self.main_stack))]:
                die('%s: vector %s names level %s, which the stack=main class does not declare'
                    % (roots_path, handler, level))
        for cls in sorted(self.main_stack):
            if not self.levels.get(cls):
                die('%s: class %s is stack=main and declares no level, so nothing says which'
                    ' of its roots can be live at once' % (roots_path, cls))
            for level in self.levels[cls]:
                if level not in self.root_levels[cls]:
                    die('%s: level %s of class %s has no root, so it would add 0 to the stack'
                        ' it claims to price' % (roots_path, level, cls))

    def _class(self, where, f):
        """One class line: its name, then frame=, depth= and the stack options."""
        name = f[0]
        frame = None
        depth = None
        on_trap = False
        on_kernel = False
        on_panic = False
        on_idle = False
        on_main = False
        at = None
        size = None
        for opt in f[1:]:
            if opt.startswith('frame='):
                frame = opt[len('frame='):]
            elif opt.startswith('size=') and len(opt) > len('size='):
                size = opt[len('size='):]
            elif opt == 'core=secondary':
                self.secondary.add(name)
            elif opt.startswith('at=') and len(opt) > len('at='):
                at = opt[len('at='):]
            elif opt.startswith('depth='):
                depth = opt[len('depth='):]
            elif opt == 'stack=trap':
                on_trap = True
            elif opt == 'stack=kernel':
                on_kernel = True
            elif opt == 'stack=panic':
                on_panic = True
            elif opt == 'stack=idle':
                on_idle = True
            elif opt == 'stack=main':
                on_main = True
            elif opt in ('kstacks=0', 'kstacks=1'):
                # Read by check_trap_redzone.sh, which owns the live posture knob. Accepted
                # here only so a marked record parses: a .ci tree carries no board config to
                # resolve it from.
                pass
            else:
                die('%s: unknown class option "%s"' % (where, opt))
        if frame is None or depth is None:
            die('%s: class %s needs both frame= and depth=' % (where, name))
        if (on_trap + on_kernel + on_panic + on_idle + on_main) > 1:
            die('%s: class %s names two stacks; a frame goes on one of them' % (where, name))
        if name in self.macros:
            die('%s: class %s declared twice' % (where, name))
        if on_trap:
            self.trap_stack.add(name)
        if on_kernel:
            self.kernel_stack.add(name)
        if on_panic:
            self.panic_stack.add(name)
        if on_idle:
            self.idle_stack.add(name)
        if on_main:
            if at is not None:
                die('%s: class %s is stack=main, which sums whole levels; at= prices one callee'
                    % (where, name))
            self.main_stack.add(name)
            self.levels[name] = collections.OrderedDict()
            if size is not None:
                self.main_size[name] = size
        elif size is not None:
            die('%s: class %s names size=, which only a stack=main class takes: every other'
                ' stack is sized by its own knob' % (where, name))
        if name in self.secondary and not on_main:
            die('%s: class %s is core=secondary, which only a stack=main class can be: it names the'
                ' boot stack a secondary core parks on' % (where, name))
        if at is not None:
            self.at[name] = at
        self.classes.append(name)
        self.macros[name] = (frame, depth)
        self.roots[name] = []
        self.root_levels[name] = []

    def _table(self, where, f, reason):
        """A vector table the linked images carry, named by a sized symbol. With entry=, every
        handler from slot entry-from on must start with that 32-bit code word, its first
        halfword low."""
        shape = ('%s: table wants <arch> [?]<symbol> [first=<n>] [prefix=<p>]'
                 ' [entry=<0xhex> entry-from=<n>] reason: ...' % where)
        if reason is None or len(f) < 3:
            die(shape)
        first = 0
        prefix = ''
        entry = None
        entry_from = None
        for opt in f[3:]:
            if opt.startswith('first=') and opt[len('first='):].isdigit():
                first = int(opt[len('first='):])
            elif opt.startswith('prefix=') and len(opt) > len('prefix='):
                prefix = opt[len('prefix='):]
            elif re.fullmatch(r'entry=0x[0-9a-fA-F]{1,8}', opt):
                entry = int(opt[len('entry='):], 16)
            elif opt.startswith('entry-from=') and opt[len('entry-from='):].isdigit():
                entry_from = int(opt[len('entry-from='):])
            else:
                die(shape)
        if (entry is None) != (entry_from is None):
            die(shape)
        self.tables.append((f[2].lstrip('?'), first, prefix, f[2].startswith('?'), entry,
                            entry_from))

    def _vector(self, where, f, reason):
        """An assembly handler a table names: the level whose roots price it, or NONE. A symbol
        ending in `*` names every handler that starts with what precedes it."""
        if reason is None or len(f) != 4 or not (f[3] == 'NONE' or f[3].startswith('level=')):
            die('%s: vector wants <arch> <symbol>[*] level=<name>|NONE reason: ...' % where)
        if '*' in f[2][:-1] or f[2] == '*':
            die('%s: vector %s: a `*` may only end a symbol that names something before it'
                % (where, f[2]))
        if f[2] in self.vectors:
            die('%s: vector %s declared twice' % (where, f[2]))
        level = None
        if f[3] != 'NONE':
            level = f[3][len('level='):]
        self.vectors[f[2]] = level

    def _level(self, where, f, reason):
        """One level of a stack=main class: the roots that can be live at one nesting step."""
        if len(f) != 4:
            die('%s: level wants <arch> <CLASS> <name>' % where)
        if reason is None:
            die('%s: level %s carries no "reason:"; it has to say which priority puts it above'
                ' the level before it' % (where, f[3]))
        cls = f[2]
        if cls not in self.main_stack:
            die('%s: level names class %s, which %s does not declare stack=main'
                % (where, cls, self.header))
        if f[3] in self.levels[cls]:
            die('%s: level %s of class %s declared twice' % (where, f[3], cls))
        self.levels[cls][f[3]] = reason

    @staticmethod
    def _check_floor(where, f, reason, seen):
        """One floor record, whatever arch it names."""
        if len(f) != 4:
            die('%s: floor wants <arch> files=<n> nodes=<n>' % where)
        if reason is None:
            die('%s: floor carries no "reason:"; a figure with no measurement behind'
                ' it is a guess this gate would then trust' % where)
        if f[1] in seen:
            die('%s: floor for %s is declared a second time, the first at %s. The later'
                ' record wins, so a floor can be lowered or disarmed without the measured'
                ' line being touched or even read' % (where, f[1], seen[f[1]]))
        seen[f[1]] = where
        for field, key in ((f[2], 'files='), (f[3], 'nodes=')):
            if Decl._number(where, field, key) < 1:
                die('%s: floor %s is not a positive count. A corpus of nothing clears a floor'
                    ' of zero or less, which is the one case the floor exists to refuse'
                    % (where, field))

    @staticmethod
    def _number(where, field, key):
        if not field.startswith(key):
            die('%s: expected %s<n>, got "%s"' % (where, key, field))
        try:
            return int(field[len(key):])
        except ValueError:
            die('%s: %s"%s" is not a number' % (where, key, field[len(key):]))

    def off_thread(self):
        """Classes whose descent spends no unprivileged thread stack."""
        return (self.trap_stack | self.kernel_stack | self.panic_stack | self.idle_stack
                | self.main_stack)


def split_site_key(key):
    """(caller spec, ordinal, count), the ordinal None for the unlocated aggregate, or None. A
    caller written with a leading `?` is one a graph may not link."""
    key = key.lstrip('?')
    at = key.rfind(ORDINAL_SEP)
    if at < 1:
        return None
    spec = key[:at]
    rest = key[at + 1:]
    if ORDINAL_SEP + rest == UNLOCATED_SUFFIX:
        return (spec, None, None)
    if rest.count('/') != 1:
        return None
    ordinal, count = rest.split('/', 1)
    if not ordinal.isdigit() or not count.isdigit():
        return None
    ordinal = int(ordinal)
    count = int(count)
    if ordinal < 1 or count < 1 or ordinal > count:
        return None
    return (spec, ordinal, count)


def parse_kernel_cores(text):
    if not text.isdigit() or int(text) < 1:
        die('--kernel-cores "%s" is not a core count of at least 1' % text)
    return int(text)


def check_site_shape(where, f):
    """Everything about one `site` record that holds whatever arch or preset is being read."""
    if f[0] != 'site':
        die('%s: unknown record "%s"' % (where, f[0]))
    if len(f) < 5:
        die('%s: site wants <arch> <scope> <site> <callee>...' % where)
    if split_site_key(f[3]) is None:
        die('%s: site "%s" is not <caller>%s<ordinal>/<count> or <caller>%s'
            % (where, f[3], ORDINAL_SEP, UNLOCATED_SUFFIX))
    if 'NONE' in f[4:] and f[4:] != ['NONE']:
        die('%s: NONE cannot be mixed with a named callee' % where)
    if f[2].startswith('cores') and f[2] not in (SCOPE_ONE_CORE, SCOPE_MULTI_CORE):
        die('%s: scope "%s" is neither %s nor %s, so no preset would ever read the record'
            % (where, f[2], SCOPE_ONE_CORE, SCOPE_MULTI_CORE))


# Scopes naming a kernel core count rather than a preset: a call made only above one core
# changes its caller's site count with the count, so its record belongs to every preset on
# that side and to none on the other.
SCOPE_ONE_CORE = 'cores=1'
SCOPE_MULTI_CORE = 'cores>1'


def in_scope(scope, preset, kernel_cores):
    if scope == '*' or scope == preset:
        return True
    if scope == SCOPE_ONE_CORE:
        return kernel_cores == 1
    if scope == SCOPE_MULTI_CORE:
        return kernel_cores > 1
    return False


def expanded(path):
    """The records, each `backend <arch> <preset> <prefix>` as one site per `slot <site> <suffix>`."""
    slots = []
    for n, f, _reason in records(path):
        if f[0] == 'slot' and len(f) == 3:
            slots.append((f[1], f[2]))
        elif f[0] == 'backend' and len(f) == 4 and slots:
            for site, suffix in slots:
                callee = f[3]
                if callee != 'NONE':
                    callee += suffix
                yield n, ['site', f[1], f[2], site, callee]
        else:
            yield n, f


def read_bindings(path, arch, preset, kernel_cores):
    """site key as written -> ([(callee spec, optional)], where), [] for an explicit NONE."""
    out = collections.OrderedDict()
    for n, f in expanded(path):
        where = '%s:%d' % (path, n)
        # Before the scope filter, so a record for an arch this run does not build is still
        # shape-checked.
        check_site_shape(where, f)
        if f[1] != arch:
            continue
        if not in_scope(f[2], preset, kernel_cores):
            continue
        site = f[3]
        # Scope-dependent, so it stays here: one site may be bound once per (arch, preset).
        # Two records naming ONE site through different specs are caught after resolution.
        if site in out:
            die('%s: site %s bound twice for %s/%s' % (where, site, arch, preset))
        if f[4:] == ['NONE']:
            out[site] = ([], where)
            continue
        callees = []
        for spec in f[4:]:
            callees.append((spec.lstrip('?'), spec.startswith('?')))
        out[site] = (callees, where)
    return out


def resolve_bindings(graph, raw):
    """Canonical site key -> [(callee spec, optional)], every record's key resolved first.

    Refuses a key whose caller is absent (unless written `?<caller>`, which is also skipped where
    the caller makes no located indirect call at all, or where every callee is optional and
    absent), ambiguous, or no longer makes the declared number of indirect calls, and says so in
    those words: none of the three leaves the record describing the site it was written for, and
    re-pointing the ordinal would bind silently.
    """
    out = collections.OrderedDict()
    seen = {}
    for key, (callees, where) in raw.items():
        spec, ordinal, count = split_site_key(key)
        hits = graph.match(spec)
        if not hits and key.startswith('?'):
            continue
        if not hits:
            die('%s: KEY DOES NOT RESOLVE: site %s names the caller "%s", which is no node in'
                ' this graph. It was renamed, compiled out or inlined away, so the call this'
                ' record measures is not the one the key now points at'
                % (where, key, spec))
        if len(hits) > 1:
            die('%s: KEY DOES NOT RESOLVE: site %s names the caller "%s", which is %d graph'
                ' nodes (%s). One record cannot bind a site in more than one of them; make'
                ' the caller exact' % (where, key, spec, len(hits), ', '.join(hits[:4])))
        src = hits[0]
        canon = graph.caller_spec(src)
        if ordinal is None:
            if not graph.has_unlocated(src):
                die('%s: KEY DOES NOT RESOLVE: site %s asks for the unlocated aggregate of'
                    ' "%s" and gcc gave every indirect call in it a location here, so the'
                    ' aggregate stands for nothing' % (where, key, spec))
            canon += UNLOCATED_SUFFIX
        else:
            have = len(graph.located(src))
            if have == 0 and key.startswith('?'):
                continue
            if have != count:
                die('%s: KEY DOES NOT RESOLVE: site %s is one of %d indirect calls in "%s"'
                    ' and this graph has %d. The ordinals in that body have all moved:'
                    ' re-read it and re-declare its %d site(s) rather than renumbering this'
                    ' one' % (where, key, count, spec, have, have))
            canon += '%s%d/%d' % (ORDINAL_SEP, ordinal, count)
        # A `?` caller whose callees are all optional is for the graphs that link the callees too.
        if key.startswith('?') and callees and all(opt for _spec, opt in callees) \
                and not any(graph.match(spec) for spec, _opt in callees):
            continue
        if canon in seen:
            die('%s: site %s is the same call as the record at %s; one site is bound once'
                % (where, canon, seen[canon]))
        seen[canon] = where
        out[canon] = callees
    return out


# --- graph ---------------------------------------------------------------------

def node_key(title):
    """"<path>:<mangled>" -> "<basename>:<mangled>"; a bare symbol stays itself."""
    if ':' in title and not title.startswith('_'):
        path, mangled = title.rsplit(':', 1)
        return os.path.basename(path) + ':' + mangled
    return title


def site_key(loc):
    """A .ci edge label, "<path>:<line>:<col>" -> "<basename>:<line>:<col>"."""
    parts = loc.rsplit(':', 2)
    if len(parts) != 3:
        return loc
    return os.path.basename(parts[0]) + ':' + parts[1] + ':' + parts[2]


def site_order(loc):
    """Orders one caller's sites: by basename, then line, then column."""
    parts = loc.rsplit(':', 2)
    if len(parts) == 3:
        try:
            return (0, parts[0], int(parts[1]), int(parts[2]), '')
        except ValueError:
            pass
    return (1, '', 0, 0, loc)


def pretty_name(label):
    """A node label's demangled name, return type and parameter list dropped."""
    head = label.split('\\n')[0]
    depth = 0
    cut = len(head)
    for i, ch in enumerate(head):
        if ch == '<':
            depth += 1
        elif ch == '>':
            depth -= 1
        elif ch == '(' and depth == 0:
            cut = i
            break
    words = head[:cut].split()
    if not words:
        return ''
    return words[-1]


def pretty_leaf(name):
    """A demangled name's own identifier, its namespace and class qualifiers dropped."""
    return name.rsplit('::', 1)[-1]


# --- the corpus, keyed to the build that wrote it ------------------------------

def ninja_tool(build_dir, args):
    """(exit code, stdout, stderr) of one ninja tool over the build graph of build_dir."""
    cache = os.path.join(build_dir, 'CMakeCache.txt')
    ninja = None
    try:
        for line in open(cache):
            if line.startswith('CMAKE_MAKE_PROGRAM:'):
                ninja = line.split('=', 1)[1].strip()
                break
    except OSError as e:
        die('cannot read %s: %s' % (cache, e))
    if not ninja:
        die('%s names no CMAKE_MAKE_PROGRAM, so the build graph cannot be asked what it builds'
            % cache)
    try:
        r = subprocess.run([ninja, '-t'] + args, cwd=build_dir, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
    except OSError as e:
        die('cannot run %s: %s' % (ninja, e))
    return (r.returncode, r.stdout.decode('utf-8', 'replace'),
            r.stderr.decode('utf-8', 'replace'))


def built_files(build_dir):
    """Every file the build graph of build_dir writes, as real paths."""
    rc, out, err = ninja_tool(build_dir, ['targets', 'all'])
    if rc != 0:
        die('ninja cannot list the outputs of %s: %s' % (build_dir, err.strip()))
    files = set()
    for line in out.splitlines():
        path, _sep, rule = line.rpartition(': ')
        if path and rule != 'phony':
            files.add(os.path.realpath(os.path.join(build_dir, path)))
    return files


def target_file(build_dir, target):
    """The path of the one file the build graph builds for `target`, or None when the graph
    has no such target."""
    rc, out, err = ninja_tool(build_dir, ['query', target])
    if rc != 0:
        if 'unknown target' in err:
            return None
        die('ninja cannot query %s in %s: %s' % (target, build_dir, err.strip()))
    lines = out.splitlines()
    at = None
    for n, line in enumerate(lines):
        if line.startswith('  input: '):
            at = n
            break
    if at is None:
        die('ninja query %s in %s printed no input line' % (target, build_dir))
    # CMake names a target by a phony edge over its file, except where the file is the name.
    if lines[at][len('  input: '):].strip() != 'phony':
        return os.path.join(build_dir, target)
    inputs = []
    for line in lines[at + 1:]:
        if not line.startswith('    '):
            break
        inputs.append(line.strip())
    if len(inputs) != 1 or inputs[0].startswith('|'):
        die('%s in %s is no target of one file: ninja names %s'
            % (target, build_dir, ' '.join(inputs)))
    return os.path.join(build_dir, inputs[0])


def entry_output(where, e):
    """The object path one compile-database entry writes; any other shape is refused by name.

    A string where the `arguments` list belongs answers `in` and `index` as a substring
    search, which yields a plausible path and a corpus diagnostic about the wrong thing.
    """
    obj = e.get('output')
    if obj is not None:
        if not isinstance(obj, str):
            die('%s names "output" as something other than a string' % where)
        return obj
    argv = e.get('arguments')
    if argv is None:
        cmd = e.get('command')
        if not isinstance(cmd, str):
            die('%s carries no "output", no "arguments" and no "command" string' % where)
        try:
            argv = shlex.split(cmd)
        except ValueError as exc:
            die('%s has a "command" that does not split as a shell word list: %s'
                % (where, exc))
    if not isinstance(argv, list) or not all(isinstance(a, str) for a in argv):
        die('%s names "arguments" as something other than a list of strings' % where)
    if '-o' not in argv:
        die('%s names no output, so the .ci gcc wrote for it cannot be located' % where)
    at = argv.index('-o')
    if at + 1 >= len(argv):
        die('%s ends at "-o" with no operand, so the object it writes, and the .ci beside it,'
            ' cannot be named' % where)
    return argv[at + 1]


def build_units(build_dir):
    """Absolute .ci path -> source file, one entry per C/C++ unit this build compiles."""
    path = os.path.join(build_dir, 'compile_commands.json')
    try:
        db = json.load(open(path))
    except (OSError, ValueError) as e:
        die('cannot read %s: %s. It is what says which translation units this measurement is'
            ' of, and without it every .ci lying in the tree passes for one of them'
            % (path, e))
    if not isinstance(db, list):
        die('%s does not hold a JSON array, so it is not a compile database and the corpus'
            ' cannot be keyed to it' % path)
    out = {}
    for n, e in enumerate(db):
        if not isinstance(e, dict):
            die('%s: entry %d is not a JSON object' % (path, n))
        src = e.get('file')
        if not isinstance(src, str):
            die('%s: entry %d names no "file" string, so there is no unit to key' % (path, n))
        if os.path.splitext(src)[1] not in CI_SOURCE_EXT:
            continue
        where = '%s: the entry for %s' % (path, src)
        directory = e.get('directory', build_dir)
        if not isinstance(directory, str):
            die('%s names "directory" as something other than a string' % where)
        obj = os.path.realpath(os.path.join(directory, entry_output(where, e)))
        out[os.path.splitext(obj)[0] + '.ci'] = src
    if not out:
        die('%s names no C or C++ translation unit, so this tree compiled nothing this gate'
            ' can measure' % path)
    return out


def corpus(build_dir):
    """The .ci files of this build, refusing a tree that is not exactly this build's.

    The count is not the check: a .ci outlives the unit that wrote it, so a .ci beside no object
    the build graph builds is not read, and one beside such an object that no compile command
    names is refused. The declared floor stays the gross guard on a build that barely started.
    """
    want = {ci: src for ci, src in build_units(build_dir).items() if not UNLINKED_CI.search(ci)}
    # realpath on both sides: the database records the path cmake resolved, and a build
    # directory reached through a symlink globs as the other spelling of it.
    found = set(os.path.realpath(p)
                for p in glob.glob(os.path.join(build_dir, '**', '*.ci'), recursive=True)
                if not UNLINKED_CI.search(p))
    missing = sorted(set(want) - found)
    if missing:
        die('CORPUS IS NOT THIS BUILD: %d translation unit(s) of %s left no .ci file, the'
            ' first being %s, compiled from %s. gcc writes one per unit it compiles, so a unit'
            ' the compile database names and the tree does not hold is a unit this'
            ' measurement never saw: a path dropped from the graph, a build stopped before'
            ' it finished, or a tree compiled without -fcallgraph-info. Every figure below'
            ' would be read off what happened to be there'
            % (len(missing), build_dir, missing[0], want[missing[0]]))
    extra = sorted(found - set(want))
    if extra:
        built = built_files(build_dir)
        unnamed = [p for p in extra
                   if os.path.realpath(p[:-len('.ci')] + '.o') in built
                   or os.path.realpath(p[:-len('.ci')] + '.obj') in built]
        if unnamed:
            die('CORPUS IS NOT THIS BUILD: %d .ci file(s) under %s sit beside an object this'
                ' build compiles and answer to no compile command of it, the first being %s.'
                ' The compile database is what keys a unit to its flags, so that code would'
                ' be measured under no known posture, or not at all'
                % (len(unnamed), build_dir, unnamed[0]))
    return sorted(want)


class Graph(object):
    """This build's .ci files merged, minus the ones the link threw away.

    Compiled is not linked. Beside every backend sits an unextracted <symbol>_default.cc seam
    fallback, and reading it inflates depths and invents recursion; dropped_tus() skips those.
    A `link` record narrows the corpus further, to the units an image's map LOADs.
    """

    def __init__(self, ci_dir, link_maps=None, renames=None):
        self.renames = renames or {}
        self.size = {}
        self.dynobj = {}
        self.label = {}
        self.pretty = {}
        self.edges = collections.defaultdict(set)
        self.sites = collections.defaultdict(set)     # source key -> {location key}
        self.definers = collections.defaultdict(set)  # global key -> {defining TU path}
        self.unbound = set()
        self.dropped = []
        self.unlinked = []
        self.files = 0
        self._spec = {}
        self._located = {}
        self._ci_dir = ci_dir
        found = corpus(ci_dir)
        if link_maps is not None:
            # Keyed by .ci and not by unit: one source compiled into two targets is two units
            # with one title, and only the linked one may define its symbols.
            self.unlinked = [ci for ci in found if not self.linked(ci, link_maps)]
            gone = set(self.unlinked)
            found = [ci for ci in found if ci not in gone]
        tu_of = {}
        defined = collections.defaultdict(set)        # TU path -> {global key}
        for ci in found:
            tu = None
            for line in open(ci):
                line = line.strip()
                if line.startswith('graph:'):
                    m = re.search(r'title:\s*"([^"]*)"', line)
                    if m:
                        tu = m.group(1)
                    continue
                m = NODE_RE.match(line)
                if m and FRAME_RE.search(m.group(2)):
                    key = node_key(m.group(1))
                    if ':' in key:
                        continue                      # file-scoped, cannot collide
                    if tu is None:
                        die('%s: a node before any graph title, so its TU is unknown' % ci)
                    defined[tu].add(key)
                    self.definers[key].add(tu)
            if tu is None:
                die('%s: no graph title, so the .ci file is not the shape this tool parses'
                    % ci)
            tu_of[ci] = tu
        skip = self.dropped_tus(defined)
        for ci in found:
            if tu_of[ci] in skip:
                continue
            self.files += 1
            self._read(ci)
        for tu in sorted(skip):
            self.dropped.append(tu)
            for key in defined[tu]:
                self.definers[key].discard(tu)
        self._index_sites()

    @staticmethod
    def load_set(ci_dir, pattern):
        """Every input the declared link maps LOAD, as real paths.

        A map counts only beside a file the build graph links: a reused tree keeps the maps
        of an earlier build's links.
        """
        if not pattern.endswith('.map'):
            die('link maps=%s does not end in .map, so no linked file can own what it matches'
                % pattern)
        built = built_files(ci_dir)
        maps = sorted(m for m in glob.glob(os.path.join(ci_dir, pattern), recursive=True)
                      if os.path.realpath(m[:-len('.map')]) in built)
        if not maps:
            die('NO LINK MAP: %s matches no map of a file this build links under %s, so no unit'
                ' can be shown to be in an image and the corpus would fall back to everything'
                ' compiled' % (pattern, ci_dir))
        loaded = set()
        for m in maps:
            n = 0
            for line in open(m, errors='replace'):
                if line.startswith('LOAD /'):
                    loaded.add(os.path.realpath(line[len('LOAD '):].strip()))
                    n += 1
            if n == 0:
                die('NO LINK MAP: %s carries no LOAD line, so it names no input of its image'
                    % m)
        return loaded

    def linked(self, ci, pattern):
        """Whether the unit behind this .ci is an input of an image the maps describe.

        A raw object is one when a map LOADs it by path; an archive member is one when a map
        LOADs the archive its target writes beside its CMakeFiles directory. Member
        extraction is the seam rule's business and stays with dropped_tus().
        """
        if not hasattr(self, '_loaded'):
            self._loaded = self.load_set(self._ci_dir, pattern)
        stem = ci[:-len('.ci')]
        for ext in ('.obj', '.o'):
            if os.path.realpath(stem + ext) in self._loaded:
                return True
        m = re.match(r'(.*)/CMakeFiles/([^/]+)\.dir/', ci)
        if m and os.path.realpath('%s/lib%s.a' % (m.group(1), m.group(2))) in self._loaded:
            return True
        return False

    def dropped_tus(self, defined):
        """The seam fallbacks the link cannot have extracted.

        A fallback lives alone in a <name>_default.cc unit (arch/CMakeLists.txt), so one whose
        every global is defined elsewhere is not in the image. Only that naming: two rival non-fallback definitions say nothing
        about which one won, so they stay in and are refused if the walk reaches them.
        """
        skip = set()
        for tu, keys in defined.items():
            if not os.path.basename(tu).endswith('_default.cc'):
                continue
            if not keys:
                continue
            if all(len(self.definers[k]) > 1 for k in keys):
                skip.add(tu)
        return skip

    def _read(self, ci):
        renames = {}
        if PRIVATISED_CI.search(ci):
            renames = self.renames
        for line in open(ci):
            line = line.strip()
            m = NODE_RE.match(line)
            if m:
                key = node_key(m.group(1))
                label = m.group(2)
                self.label[key] = label.split('\\n')[0]
                self.pretty[key] = pretty_name(label)
                if UNBOUNDED_RE.search(label):
                    die('UNBOUNDED FRAME: %s in %s states a dynamic frame with no bound, so no'
                        ' depth through it is one' % (key, ci))
                s = FRAME_RE.search(label)
                if s:
                    self.size[key] = max(self.size.get(key, 0), int(s.group(1)))
                d = re.search(r'(\d+) dynamic objects', label)
                if d and int(d.group(1)) > 0:
                    self.dynobj[key] = max(self.dynobj.get(key, 0), int(d.group(1)))
                continue
            m = EDGE_RE.match(line)
            if m:
                src = node_key(m.group(1))
                tgt = node_key(m.group(2))
                tgt = renames.get(tgt, tgt)
                loc = m.group(3)
                if tgt == INDIRECT:
                    # No label means per-caller and not per-site. The xtensa backend emits its
                    # indirect edges without a location (esp-elf gcc 16.1, where arm/riscv/rx
                    # all label theirs), so every site in one caller collapses to a single key
                    # a binding charges the maximum over. Coarser and still sound: the key is
                    # only reachable when the caller is, and an unbound one is refused exactly
                    # as a located site is.
                    if loc is None:
                        self.sites[src].add(src + UNLOCATED_SUFFIX)
                        continue
                    self.sites[src].add(site_key(loc))
                    continue
                self.edges[src].add(tgt)

    def universe(self):
        keys = set(self.label)
        keys.update(self.size)
        return keys

    def located(self, src):
        """One caller's located sites, in the order the ordinals rank them."""
        if src not in self._located:
            aggregate = src + UNLOCATED_SUFFIX
            out = [s for s in self.sites.get(src, ()) if s != aggregate]
            out.sort(key=site_order)
            self._located[src] = out
        return self._located[src]

    def has_unlocated(self, src):
        return (src + UNLOCATED_SUFFIX) in self.sites.get(src, ())

    def caller_spec(self, src):
        """The shortest spec that names this node and nothing else.

        A mangled tail is not portable enough to prefer: the toolchains spell internal linkage
        differently, so a demangled name is tried before it.
        """
        if src in self._spec:
            return self._spec[src]
        pretty = self.pretty.get(src, '')
        cands = []
        if ':' in src:
            base, tail = src.split(':', 1)
            leaf = pretty_leaf(pretty)
            if leaf:
                cands.append(base + ':' + leaf)
            cands.append(base + ':' + tail)
        else:
            if not src.startswith('_Z'):
                cands.append(src)
            if pretty:
                cands.append(pretty)
            cands.append(src)
        pick = src
        for c in cands:
            if self.match(c) == [src]:
                pick = c
                break
        self._spec[src] = pick
        return pick

    def _index_sites(self):
        """Canonical site key -> (caller node, location), the location None when unlocated.

        One location can sit under several callers, an inlined body carrying the call into each
        of them, and those are different calls: keying by caller keeps them apart where one
        file:line:column would merge them into a single charge.
        """
        self.site_at = collections.OrderedDict()
        for src in sorted(self.sites):
            spec = self.caller_spec(src)
            loc = self.located(src)
            for i, s in enumerate(loc, 1):
                self.site_at['%s%s%d/%d' % (spec, ORDINAL_SEP, i, len(loc))] = (src, s)
            if self.has_unlocated(src):
                self.site_at[spec + UNLOCATED_SUFFIX] = (src, None)

    def all_sites(self):
        return set(self.site_at)

    def where(self, key):
        """A site key with the source location beside it."""
        src, loc = self.site_at[key]
        if loc is None:
            return '%s (gcc emitted no location for it)' % key
        return '%s (%s)' % (key, loc)

    def match(self, spec):
        """Every graph node one declaration spec names.

        A spec carrying '::' is a demangled name, matched whole; <basename>:<name> is a
        file-scoped node of that file whose own identifier, or whose whole mangled tail, is
        exactly <name>; a bare spec is a symbol, a file-scoped node whose tail is exactly
        that, or a demangled name.

        Every match is exact, never a substring. A substring would let a rename that merely
        extends a name keep resolving, and the record would then bind a call in a body nobody
        checked instead of being refused.
        """
        keys = self.universe()
        if '::' in spec:
            return sorted(k for k in keys if self.pretty.get(k) == spec)
        if ':' in spec:
            base, name = spec.rsplit(':', 1)
            hits = []
            for k in keys:
                if not k.startswith(base + ':'):
                    continue
                tail = k.split(':', 1)[1]
                if name == tail or name == pretty_leaf(self.pretty.get(k, '')):
                    hits.append(k)
            return sorted(hits)
        return sorted(k for k in keys
                      if k == spec or k.endswith(':' + spec) or self.pretty.get(k) == spec)

    def resolve(self, spec):
        """One graph key, or None. Ambiguity is refused, never guessed at."""
        hits = self.match(spec)
        if len(hits) > 1:
            die('"%s" matches %d graph nodes (%s); make the declaration exact'
                % (spec, len(hits), ', '.join(hits[:4])))
        if not hits:
            return None
        return hits[0]

    def bind_indirect(self, bindings):
        """Replaces every __indirect_call edge with a per-site pseudo-node.

        The pseudo-node weighs 0 and its out-edges are exactly the callees bound to that
        site. An unbound site becomes a pseudo-node with no out-edge, recorded in
        self.unbound, so the reachability walk can still see it and refuse it.
        """
        for key, (src, _loc) in self.site_at.items():
            pseudo = SITE_PREFIX + key
            self.size[pseudo] = 0
            self.label[pseudo] = 'indirect call at ' + self.where(key)
            self.edges[src].add(pseudo)
            if key not in bindings:
                self.unbound.add(pseudo)
                continue
            resolved = 0
            for spec, optional in bindings[key]:
                target = self.resolve(spec)
                if target is None:
                    if optional:
                        continue
                    die('ABSENT CALLEE: the binding for %s names callee "%s", which is not in'
                        ' the graph; a stale binding rots like a stale margin'
                        % (self.where(key), spec))
                self.edges[pseudo].add(target)
                resolved += 1
            # An explicit NONE is [] and charges 0 by declaration; a non-empty list whose
            # callees all turn out optional and absent would charge 0 silently.
            if bindings[key] and resolved == 0:
                die('site %s declares %d callee(s) and every one is optional and absent'
                    ' from this graph, so the site would charge 0 with nothing measured.'
                    ' Declare it NONE with a reason if that is the honest answer, or bind'
                    ' the callee this image really reaches'
                    % (self.where(key), len(bindings[key])))


# --- longest weighted path -----------------------------------------------------

class Walk(object):
    def __init__(self, graph, excluded, recurse):
        self.g = graph
        self.excluded = excluded
        # node -> activations. Its self-edge is folded into its weight and never walked.
        self.recurse = recurse
        self.memo = {}
        self.stack = []
        self.onstack = set()
        self.cycles = []
        self.memo_to = {}
        self.comp_to = {}
        self.index_to = {}
        self.low_to = {}
        self.stack_to = []

    def out(self, fn):
        for t in sorted(self.g.edges.get(fn, ())):
            if t in self.excluded:
                continue
            if t == fn and fn in self.recurse:
                continue
            yield t

    def weight(self, fn):
        return self.g.size.get(fn, 0) * self.recurse.get(fn, 1)

    def depth(self, fn):
        if fn in self.onstack:
            at = self.stack.index(fn)
            self.cycles.append(list(self.stack[at:]) + [fn])
            return 0
        if fn in self.memo:
            return self.memo[fn]
        self.stack.append(fn)
        self.onstack.add(fn)
        best = 0
        for t in self.out(fn):
            best = max(best, self.depth(t))
        self.stack.pop()
        self.onstack.discard(fn)
        self.memo[fn] = self.weight(fn) + best
        return self.memo[fn]

    def depth_to(self, fn, target):
        """The longest weighted path from fn whose last node is target, target's own frame
        included, or None where no path reaches it. A strongly connected component is charged
        every member's frame, which bounds any simple path through it."""
        key = (fn, target)
        if key not in self.memo_to:
            self.index_to = {}
            self.low_to = {}
            self.stack_to = []
            self.component_to(fn, target)
        return self.memo_to[key]

    def component_to(self, fn, target):
        self.index_to[fn] = len(self.index_to)
        self.low_to[fn] = self.index_to[fn]
        self.stack_to.append(fn)
        succ = []
        if fn != target:
            succ = list(self.out(fn))
        for t in succ:
            if (t, target) in self.memo_to:
                continue
            if t not in self.index_to:
                self.component_to(t, target)
                self.low_to[fn] = min(self.low_to[fn], self.low_to[t])
            else:
                # Seen and not yet charged means still on the stack, in fn's component.
                self.low_to[fn] = min(self.low_to[fn], self.index_to[t])
        if self.low_to[fn] != self.index_to[fn]:
            return
        members = []
        while True:
            m = self.stack_to.pop()
            members.append(m)
            if m == fn:
                break
        # target walks no edge, so it is always a component of its own.
        if fn == target:
            self.memo_to[(fn, target)] = self.weight(fn)
            return
        inside = set(members)
        best = None
        for m in members:
            for t in self.out(m):
                if t in inside:
                    continue
                d = self.memo_to[(t, target)]
                if d is not None and (best is None or d > best):
                    best = d
        if best is not None:
            best += sum(self.weight(m) for m in members)
        component = tuple(members)
        for m in members:
            self.memo_to[(m, target)] = best
            self.comp_to[(m, target)] = component

    def chain_to(self, fn, target):
        """The path depth_to charged. A strongly connected component is one step, named as a
        cycle with the member it is left from, then the deepest edge out of it."""
        chain = []
        while True:
            self.depth_to(fn, target)
            step = '%s[%d]' % (self.g.label.get(fn, fn), self.g.size.get(fn, 0))
            if fn == target:
                return chain + [step]
            members = self.comp_to.get((fn, target), (fn,))
            inside = set(members)
            best = None
            nxt = None
            exit_from = fn
            for m in members:
                for t in self.out(m):
                    if t in inside:
                        continue
                    d = self.depth_to(t, target)
                    if d is not None and (best is None or d > best):
                        best = d
                        nxt = t
                        exit_from = m
            if len(members) > 1 or fn in self.out(fn):
                step += ' (CYCLE of %d, left at %s[%d])' % (
                    len(members), self.g.label.get(exit_from, exit_from),
                    self.g.size.get(exit_from, 0))
            chain.append(step)
            if nxt is None:
                return chain
            fn = nxt

    def chain(self, fn, seen=()):
        if fn in seen:
            return ['%s (CYCLE)' % fn]
        best = -1
        nxt = None
        for t in self.out(fn):
            d = self.depth(t)
            if d > best:
                best = d
                nxt = t
        step = '%s[%d]' % (self.g.label.get(fn, fn), self.g.size.get(fn, 0))
        if fn in self.recurse:
            step += 'x%d' % self.recurse[fn]
        if nxt is None or best == 0:
            return [step]
        return [step] + self.chain(nxt, seen + (fn,))

    def reach(self, roots):
        seen = set()
        todo = list(roots)
        while todo:
            fn = todo.pop()
            if fn in seen:
                continue
            seen.add(fn)
            todo.extend(self.out(fn))
        return seen


def root_keys(graph, decl, cls, report, levels=None):
    """The graph keys of a class's roots. Where `levels` is a dict, it is filled with level ->
    [key] for a stack=main class."""
    keys = []
    for (sym, optional), level in zip(decl.roots[cls], decl.root_levels[cls]):
        key = graph.resolve(sym)
        if key is None:
            if optional:
                report.append('  %-6s root %s: ABSENT, declared optional, contributes 0'
                              % (cls, sym))
                continue
            die('%s root %s is not in the graph and is not declared optional; a root'
                ' nobody measured is a path nobody bounded' % (cls, sym))
        keys.append(key)
        if levels is not None and level is not None:
            levels.setdefault(level, []).append(key)
    if levels is not None and cls in decl.main_stack:
        for level in decl.levels[cls]:
            if not levels.get(level):
                die('%s level %s has no root in this graph: every root it declares is optional'
                    ' and absent, so the level would add 0 to the stack it prices'
                    % (cls, level))
    # A class whose roots are ALL optional and all absent has a non-empty declaration and an
    # empty root set, so it would measure 0 and pass forever.
    if not keys and cls not in decl.rootless:
        die('%s has %d declared root(s) and not one of them is in the graph, so it would'
            ' measure 0 and always pass. Every root it names is optional; if the class truly'
            ' runs no C on its stack, say so with `root <arch> %s NONE reason: ...`'
            % (cls, len(decl.roots[cls]), cls))
    return keys


def nested_depth(walk, order, keys):
    """A stack=main class's depth: one root per level live at once, each level nesting below the
    one before it, so the deepest root of every level, summed. Returns (total, [(level, depth,
    winner)]) in `order`; `keys` maps a level to its graph keys."""
    total = 0
    steps = []
    for level in order:
        best = None
        winner = None
        for key in keys[level]:
            d = walk.depth(key)
            if best is None or d > best:
                best = d
                winner = key
        steps.append((level, best, winner))
        total += best
    return total, steps


EM_ARM = 40


def elf_read(path):
    """(byte order, [section], {name: (value, size, shndx)}, {address: {name}}, word size, code
    mask) of an ELF32 or ELF64 file; a section is (addr, size, offset, type), an address a code
    symbol's ANDed with the code mask, which clears bit 0 on Arm alone."""
    try:
        data = open(path, 'rb').read()
    except OSError as e:
        die('cannot read the linked image %s: %s' % (path, e))
    if data[:4] != b'\x7fELF' or data[4] not in (1, 2):
        die('%s is not an ELF image' % path)
    order = '<'
    if data[5] == 2:
        order = '>'
    wide = data[4] == 2
    machine, = struct.unpack_from(order + 'H', data, 0x12)
    # Bit 0 is the Thumb state bit on EM_ARM alone; elsewhere functions a byte apart are distinct.
    mask = ~0
    if machine == EM_ARM:
        mask = ~1
    if wide:
        shoff, = struct.unpack_from(order + 'Q', data, 0x28)
        shentsize, shnum = struct.unpack_from(order + 'HH', data, 0x3A)
    else:
        shoff, = struct.unpack_from(order + 'I', data, 0x20)
        shentsize, shnum = struct.unpack_from(order + 'HH', data, 0x2E)
    sections = []
    for i in range(shnum):
        at = shoff + i * shentsize
        if wide:
            _n, typ, _fl, addr, off, size, link = struct.unpack_from(order + 'IIQQQQI', data, at)
        else:
            _n, typ, _fl, addr, off, size, link = struct.unpack_from(order + 'IIIIIII', data, at)
        sections.append((addr, size, off, typ, link))
    symbols = {}
    code = collections.defaultdict(set)
    entsize = 16
    if wide:
        entsize = 24
    for addr, size, off, typ, link in sections:
        if typ != 2:
            continue
        stroff = sections[link][2]
        for k in range(size // entsize):
            if wide:
                name, info, _other, shndx, value, ssize = struct.unpack_from(
                    order + 'IBBHQQ', data, off + k * entsize)
            else:
                name, value, ssize, info, _other, shndx = struct.unpack_from(
                    order + 'IIIBBH', data, off + k * entsize)
            end = data.index(b'\0', stroff + name)
            label = data[stroff + name:end].decode('utf-8', 'replace')
            if not label or label.startswith('$') or shndx == 0:
                continue
            symbols.setdefault(label, (value, ssize, shndx))
            if info & 0xf in (0, 2) and shndx < 0xff00:
                code[value & mask].add(label)
    word = 4
    if wide:
        word = 8
    return order, sections, symbols, code, word, mask


def code_word(order, sections, symbols, data, at, labels):
    """The two halfwords at `at`, the first low, read from the section of a symbol in `labels`
    that `at` names, or None."""
    for label in sorted(labels):
        _value, _size, shndx = symbols.get(label, (0, 0, len(sections)))
        if shndx >= len(sections):
            continue
        addr, size, off, typ, _link = sections[shndx]
        if typ == 8 or not (addr <= at and at + 4 <= addr + size):
            continue
        lo, hi = struct.unpack_from(order + 'HH', data, off + at - addr)
        return lo | (hi << 16)
    return None


def vector_refusals(decl, image, roots, priced_ctor):
    """[(key, refusal)] the image's vector tables and constructor array earn: a table entry naming
    a handler no root of the stack=main class is and no vector record prices, and a constructor
    `priced_ctor` refuses, given the names its address carries. The key names the defect without
    the image, so one defect every image links is reported once."""
    order, sections, symbols, code, word, mask = elf_read(image)
    data = None
    out = []
    for sym, first, prefix, optional, entry, entry_from in decl.tables:
        if sym not in symbols:
            if not optional:
                out.append((sym, '%s links no vector table %s' % (image, sym)))
            continue
        value, size, shndx = symbols[sym]
        if size == 0 or size % 4 or shndx >= len(sections):
            out.append((sym, '%s: vector table %s carries no size the image can be read by;'
                               ' give it a .size' % (image, sym)))
            continue
        addr, _ssize, off, typ, _link = sections[shndx]
        if data is None:
            data = open(image, 'rb').read()
        words = struct.unpack_from(order + '%dI' % (size // 4), data, off + value - addr)
        for slot, handler in enumerate(words):
            if slot < first or handler == 0:
                continue
            names = set()
            for n in code.get(handler & mask, ()):
                if n.startswith(prefix):
                    n = n[len(prefix):]
                names.add(n)
            if entry is not None and slot >= entry_from:
                found = code_word(order, sections, symbols, data, handler & mask,
                                  code.get(handler & mask, ()))
                if found != entry:
                    what = ', '.join(sorted(names)) or 'no symbol'
                    shown = 'no code'
                    if found is not None:
                        shown = '0x%08x' % found
                    out.append(((sym, slot, what, 'entry'),
                                'ENTRY WITHOUT ITS BARRIER: %s slot %d of %s names 0x%x (%s), which'
                                ' starts with %s and not 0x%08x'
                                % (sym, slot, image, handler, what, shown, entry)))
            if names & roots or names & set(decl.vectors):
                continue
            if any(n.startswith(v[:-1]) for n in names for v in decl.vectors if v.endswith('*')):
                continue
            what = ', '.join(sorted(names)) or 'no symbol'
            out.append(((sym, slot, what),
                        'UNPRICED VECTOR: %s slot %d of %s holds 0x%x (%s), which no root of the'
                        ' stack=main class is and no vector record prices. Root it at its level,'
                        ' or declare `vector <arch> <handler> level=<name>|NONE reason: ...`'
                        % (sym, slot, image, handler, what)))
    for start, end in decl.inits:
        if start not in symbols or end not in symbols:
            out.append((start, '%s links no %s/%s pair' % (image, start, end)))
            continue
        lo = symbols[start][0]
        hi = symbols[end][0]
        if hi < lo or (hi - lo) % word:
            out.append((start, '%s: %s to %s is not a whole array of %d-byte words'
                        % (image, start, end, word)))
            continue
        fmt = {4: 'I', 8: 'Q'}[word]
        for slot in range((hi - lo) // word):
            at = lo + slot * word
            entry = None
            for addr, ssize, off, typ, _link in sections:
                if typ != 8 and addr <= at < addr + ssize and ssize:
                    if data is None:
                        data = open(image, 'rb').read()
                    entry, = struct.unpack_from(order + fmt, data, off + at - addr)
                    break
            if entry is None:
                out.append((start, '%s: slot %d of %s lies in no loaded section'
                            % (image, slot, start)))
                continue
            names = code.get(entry & mask, set())
            if priced_ctor(names):
                continue
            what = ', '.join(sorted(names)) or 'no symbol'
            out.append(((start, what),
                        'UNPRICED CONSTRUCTOR: slot %d between %s and %s of %s holds 0x%x (%s),'
                        ' which the reset handler calls on the main stack and no stack=main'
                        ' walk reaches. Bind the reset handler\'s walk of the array to it in'
                        ' tests/static/trap_redzone_indirect.txt'
                        % (slot, start, end, image, entry, what)))
    return out


ASM_SOURCE_EXT = ('.S', '.s', '.sx')
# What an assembly unit can pull in that the stale-record check reads raw: a .h it includes is
# C as much as assembly, and its declarations would keep a dead record alive.
ASM_TEXT_EXT = ASM_SOURCE_EXT + ('.inc',)
ASM_COMMENT_RE = re.compile(r'/\*.*?\*/', re.S)
ASM_STRING_RE = re.compile(r'"(?:[^"\\]|\\.)*"')
ASM_LABEL_RE = re.compile(r'^\s*([A-Za-z_.$][A-Za-z0-9_.$]*):')
ASM_TOKEN_RE = re.compile(r'[A-Za-z_.$][A-Za-z0-9_.$]*')
ASM_LINEMARK_RE = re.compile(r'^#\s*(\d+)\s+"((?:[^"\\]|\\.)*)"')
# GAS's comment_chars per arch: the character that starts a comment anywhere on a line. '#' at
# the start of a line is one everywhere; mid-line it is an immediate on arm, aarch64 and rx.
ASM_LINE_COMMENT = {
    'armv6m': '@',
    'armv7m': '@',
    'armv8a': None,
    'rv32imac': '#',
    'rv64imac': '#',
    'x86_64': '#',
    'lx6': '#',
    'rxv3': ';',
}


def asm_comment(arch):
    if arch not in ASM_LINE_COMMENT:
        die('no assembler comment syntax is known for arch %s, so a name in one of its comments'
            ' could not be told from a call' % arch)
    return ASM_LINE_COMMENT[arch]


def asm_code(line, comment):
    """The part of one line the assembler reads: '//' comments, strings and the arch's comment
    character gone. A line starting with '#' is a comment or a directive and reads as empty."""
    if line.lstrip().startswith('#'):
        return ''
    line = line.split('//', 1)[0]
    line = ASM_STRING_RE.sub(' ', line)
    if comment is not None:
        line = line.split(comment, 1)[0]
    return line


def asm_units(build_dir, src, header_rel):
    """The compile-database entries of this build's assembly under the arch family directory the
    trap-stack header belongs to, the arch's own directory and its chips' alike: the files whose
    calls the classes price."""
    if '/include/' not in header_rel:
        die('the arch header %s is not under an <archdir>/include/ path, so the arch\'s'
            ' assembly cannot be found' % header_rel)
    archdir = os.path.realpath(os.path.join(src, header_rel.split('/include/', 1)[0]))
    family = os.path.dirname(archdir)
    path = os.path.join(build_dir, 'compile_commands.json')
    try:
        with open(path) as f:
            db = json.load(f)
    except (OSError, ValueError) as e:
        die('cannot read %s: %s' % (path, e))
    units = {}
    for e in db:
        f = e.get('file', '') if isinstance(e, dict) else ''
        if os.path.splitext(f)[1] not in ASM_SOURCE_EXT:
            continue
        real = os.path.realpath(os.path.join(e.get('directory', build_dir), f))
        if real.startswith(family + os.sep):
            units[real] = e
    if not units:
        die('%s compiles no assembly under %s, so no trap site\'s calls could be read'
            % (path, family))
    return [units[u] for u in sorted(units)]


def asm_preprocess(entry, build_dir):
    """The text the assembler reads for one unit: its own compile command with -E in place of the
    object, so every include and every macro resolves as it does for the image, and only the
    branches this posture assembles are left."""
    argv = entry.get('arguments')
    if argv is None:
        argv = shlex.split(entry.get('command', ''))
    if not argv:
        die('compile database entry for %s carries no command' % entry.get('file'))
    cmd = [argv[0], '-E']
    i = 1
    while i < len(argv):
        a = argv[i]
        if a in ('-o', '-MF', '-MT', '-MQ'):
            i += 2
            continue
        if a not in ('-c', '-MD', '-MMD', '-MP'):
            cmd.append(a)
        i += 1
    try:
        r = subprocess.run(cmd, cwd=entry.get('directory', build_dir), stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, universal_newlines=True)
    except OSError as e:
        die('cannot preprocess %s: %s' % (entry.get('file'), e))
    if r.returncode != 0:
        die('preprocessing %s failed:\n%s' % (entry.get('file'), r.stderr[-2000:]))
    return r.stdout


def asm_references(text, prefix, comment):
    """([(file, line, symbol)], {file}) of a preprocessed assembly unit: every identifier it names
    outside comments and strings, its own labels and `prefix` stripped, each at the source line
    the preprocessor's line markers place it on; and every file those markers name."""
    labels = set()
    refs = []
    files = set()
    where = '<unknown>'
    n = 0
    for line in text.splitlines():
        m = ASM_LINEMARK_RE.match(line)
        if m:
            where = m.group(2)
            n = int(m.group(1))
            files.add(where)
            continue
        code = asm_code(line, comment)
        m = ASM_LABEL_RE.match(code)
        if m:
            labels.add(m.group(1))
        for tok in ASM_TOKEN_RE.findall(code):
            refs.append((where, n, tok))
        n += 1
    out = []
    for where, n, tok in refs:
        if tok in labels:
            continue
        if prefix:
            if not tok.startswith(prefix):
                continue
            tok = tok[len(prefix):]
        out.append((where, n, tok))
    return out, files


def asm_raw_names(paths, prefix, comment):
    """Every identifier the assembly files name in ANY conditional branch, `prefix` stripped: what
    an asmcall record is stale against, a posture that compiles a call out leaving it live."""
    names = set()
    for path in sorted(paths):
        if os.path.splitext(path)[1] not in ASM_TEXT_EXT:
            continue
        try:
            with open(path) as f:
                text = f.read()
        except OSError as e:
            die('cannot read %s: %s' % (path, e))
        text = ASM_COMMENT_RE.sub(lambda m: '\n' * m.group(0).count('\n'), text)
        for line in text.splitlines():
            for tok in ASM_TOKEN_RE.findall(asm_code(line, comment)):
                if prefix:
                    if not tok.startswith(prefix):
                        continue
                    tok = tok[len(prefix):]
                names.add(tok)
    return names


def asm_refusals(refs, raw_names, defined, rooted, priced, asmcalls, report):
    """A refusal per C function the assembly names that no class roots, no priced assembly edge
    or vector record reaches and no asmcall record places off every trap path: its frames would
    land on a stack no figure prices. An asmcall record on a trap path, or naming a function no
    branch of the assembly names, is refused too.

    Which body of the assembly a priced edge leaves from, and which class roots a call, is still
    the reader's to keep honest against the site: the check is per function, not per site."""
    out = []
    named = set()
    for where, n, sym in refs:
        if sym not in defined or sym in named:
            continue
        named.add(sym)
        if sym in rooted or sym in priced or sym in asmcalls:
            continue
        out.append('UNROOTED ASSEMBLY CALL: %s:%d names %s, a C function no class roots and no'
                   ' unsized calls= edge or vector record prices. Its descent runs on a stack no'
                   ' figure here prices; root it in the class of the stack that site runs it on,'
                   ' declare the edge on the assembly body that makes the call, or declare'
                   ' `asmcall <arch> %s reason: ...` if no trap reaches it' % (where, n, sym, sym))
    for sym in asmcalls:
        if sym in rooted:
            out.append('asmcall %s is also a root, so it is on a trap path and off every one'
                       % sym)
        elif sym in priced:
            out.append('asmcall %s is also a priced calls= edge or vector record, so it is on a'
                       ' trap path and off every one' % sym)
        elif sym not in defined:
            report.append('  asmcall %s: not in this graph, unused' % sym)
        elif sym not in raw_names:
            out.append('asmcall %s names a C function no assembly under the arch family names;'
                       ' the record is stale' % sym)
        elif sym not in named:
            report.append('  asmcall %s: compiled out of this posture\'s assembly' % sym)
    return out


def priced_edges(graph, decl, unsized_keys, reach):
    """The callees of the unsized assembly bodies a class reaches, through the calls= edges the
    walk charges: what the assembly calls on a stack some figure prices."""
    out = set()
    for sym, calls in decl.unsized_calls.items():
        body = graph.resolve(sym)
        if body is None or body not in unsized_keys or body not in reach:
            continue
        for callee, _optional in calls:
            key = graph.resolve(callee)
            if key is not None and key in reach and key in graph.edges.get(body, ()):
                out.add(key)
    return out


def linked_images(build):
    """The ELF image beside each link map kickos-image-maps.txt lists: the map's name without
    .map, or that with .elf where the link converts its ELF into another format."""
    try:
        maps = open(os.path.join(build, 'kickos-image-maps.txt')).read().split()
    except OSError as e:
        die('cannot read the link map list of %s: %s' % (build, e))
    out = []
    for m in maps:
        if not m.endswith('.map'):
            continue
        for image in (m[:-len('.map')] + '.elf', m[:-len('.map')]):
            if os.path.isfile(image):
                out.append(image)
                break
    return out


def main_stack_size(build):
    """(bytes, maps read, smallest map) of the main stack every image of a build links: the
    span between __kickos_kernel_stack_start and __kickos_kernel_stack_end in each map
    kickos-image-maps.txt lists, the smallest one binding."""
    listing = os.path.join(build, 'kickos-image-maps.txt')
    try:
        maps = open(listing).read().split()
    except OSError as e:
        die('cannot read %s, the list of the link maps whose main stack a stack=main class is'
            ' compared against: %s' % (listing, e))
    best = None
    where = None
    read = 0
    for path in maps:
        if not os.path.isfile(path):
            continue
        ends = {}
        for line in open(path, errors='replace'):
            m = MAIN_STACK_RE.match(line)
            if m:
                ends.setdefault(m.group(2), int(m.group(1), 16))
        if set(ends) != {'start', 'end'}:
            die('%s links no __kickos_kernel_stack_start/__kickos_kernel_stack_end pair, so its'
                ' main stack cannot be read' % path)
        size = ends['end'] - ends['start']
        if size <= 0:
            die('%s links a main stack of %d bytes' % (path, size))
        read += 1
        if best is None or size < best:
            best = size
            where = path
    if best is None:
        die('none of the %d link maps %s lists exists, so no main stack was read'
            % (len(maps), listing))
    return best, read, where


# --- main ----------------------------------------------------------------------

def usage():
    sys.stderr.write(
        'usage: trap_redzone.py --ci-dir <dir> --src <dir> --arch <arch> --preset <preset>\n'
        '                       --kernel-cores <n> --roots <file> --indirect <file>\n'
        '                       --enforced <CLASS>=<frame>,<depth> [--enforced ...]\n'
        '                       --label-prefix <C symbol prefix, possibly empty>\n'
        '                       [--not-compiled <CLASS>]... [--absent <CLASS>]...\n'
        '                       [--main-size <bytes> --main-map <map>]\n'
        '                       [--stack-size <CLASS>=<bytes>,<macro>]...\n'
        '       trap_redzone.py --check-file <indirect-file>\n'
        '       trap_redzone.py --classes <trap-stack header>\n'
        '       trap_redzone.py --main-stack <build dir>\n')
    return 2


def print_classes(path):
    """The header's classes, one per line: CLASS, frame, depth, stack, kstacks, size, cores."""
    for _where, f in header_classes(path):
        frame = depth = ''
        onstack = 'thread'
        kstacks = 'any'
        size = '-'
        cores = 'any'
        for opt in f[1:]:
            if opt.startswith('frame='):
                frame = opt[len('frame='):]
            elif opt.startswith('depth='):
                depth = opt[len('depth='):]
            elif opt.startswith('size='):
                size = opt[len('size='):]
            elif opt == 'core=secondary':
                cores = 'secondary'
            elif opt in ('stack=trap', 'stack=kernel', 'stack=panic', 'stack=idle',
                         'stack=main'):
                onstack = opt[len('stack='):]
            elif opt in ('kstacks=0', 'kstacks=1'):
                kstacks = opt[len('kstacks='):]
        print('\t'.join((f[0], frame, depth, onstack, kstacks, size, cores)))
    return 0


def check_file(path):
    """Shape-check every record in the bindings file, reading no graph."""
    n_records = 0
    for n, f in expanded(path):
        check_site_shape('%s:%d' % (path, n), f)
        n_records += 1
    if n_records == 0:
        die('%s carries no site record; a shape check over nothing passes for the wrong'
            ' reason' % path)
    print('trap_redzone: %d site record(s) in %s are well formed' % (n_records, path))
    return 0


def read_renames(path):
    """An objcopy --redefine-syms file, as {old: new}."""
    renames = {}
    for line in open(path):
        line = line.split('#', 1)[0].split()
        if not line:
            continue
        if len(line) != 2:
            die('%s: "%s" is not an <old> <new> pair' % (path, ' '.join(line)))
        renames[line[0]] = line[1]
    if not renames:
        die('%s renames nothing' % path)
    return renames


def parse_argv(argv):
    want = {'--ci-dir', '--src', '--arch', '--preset', '--kernel-cores', '--roots', '--indirect'}
    opt = {'privatised': None, 'main-size': None, 'main-map': None, 'label-prefix': None}
    enforced = collections.OrderedDict()
    # Classes this image does not compile, per the caller's read of the live posture knob.
    # Still measured and printed; only the figure comparison is dropped.
    not_compiled = set()
    # Classes whose stack this image does not have at all: their roots are not looked up.
    absent = set()
    # A stack=main class's size= figure, as the caller resolved its macro: CLASS -> (bytes, macro).
    stack_size = {}
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == '--privatised':
            if i + 1 >= len(argv):
                die('--privatised wants <syms file>')
            opt['privatised'] = argv[i + 1]
            i += 2
            continue
        if a in ('--main-size', '--main-map', '--label-prefix'):
            if i + 1 >= len(argv):
                die('%s wants a value' % a)
            opt[a.lstrip('-')] = argv[i + 1]
            i += 2
            continue
        if a == '--not-compiled':
            if i + 1 >= len(argv):
                die('--not-compiled wants <CLASS>')
            not_compiled.add(argv[i + 1])
            i += 2
            continue
        if a == '--absent':
            if i + 1 >= len(argv):
                die('--absent wants <CLASS>')
            absent.add(argv[i + 1])
            i += 2
            continue
        if a == '--stack-size':
            if i + 1 >= len(argv):
                die('--stack-size wants <CLASS>=<bytes>,<macro>')
            spec = argv[i + 1]
            if '=' not in spec or ',' not in spec:
                die('--stack-size "%s" is not <CLASS>=<bytes>,<macro>' % spec)
            cls, rest = spec.split('=', 1)
            nbytes, macro = rest.split(',', 1)
            if not nbytes.isdigit() or int(nbytes) < 1:
                die('--stack-size %s carries "%s", which is not a byte count' % (cls, nbytes))
            stack_size[cls] = (int(nbytes), macro)
            i += 2
            continue
        if a == '--enforced':
            if i + 1 >= len(argv):
                die('--enforced wants <CLASS>=<frame>,<depth>')
            spec = argv[i + 1]
            if '=' not in spec or ',' not in spec:
                die('--enforced "%s" is not <CLASS>=<frame>,<depth>' % spec)
            cls, nums = spec.split('=', 1)
            frame, depth = nums.split(',', 1)
            try:
                enforced[cls] = (int(frame), int(depth))
            except ValueError:
                die('--enforced %s carries a non-numeric figure' % cls)
            i += 2
            continue
        if a in want:
            if i + 1 >= len(argv):
                die('%s wants a value' % a)
            opt[a.lstrip('-')] = argv[i + 1]
            i += 2
            continue
        die('unknown argument "%s"' % a)
    for a in sorted(want):
        if a.lstrip('-') not in opt:
            die('missing %s' % a)
    if opt['label-prefix'] is None:
        die('missing --label-prefix: without the C symbol prefix of this target an assembly'
            ' reference to a C function cannot be told from any other name')
    opt['kernel-cores'] = parse_kernel_cores(opt['kernel-cores'])
    if opt['main-size'] is not None:
        if not opt['main-size'].isdigit() or int(opt['main-size']) < 1:
            die('--main-size "%s" is not a byte count' % opt['main-size'])
        opt['main-size'] = int(opt['main-size'])
    if not enforced:
        die('no --enforced figure; there would be nothing to compare against')
    if (not_compiled or absent) and set(enforced) <= (not_compiled | absent):
        die('every class was passed --not-compiled or --absent, so nothing would be compared at'
            ' all; a posture that enforces no class of an arch is a declaration bug, not a run')
    opt['absent'] = absent
    opt['stack-size'] = stack_size
    return opt, enforced, not_compiled


def run(argv):
    opt, enforced, not_compiled = parse_argv(argv)
    absent = opt['absent']
    arch = opt['arch']
    preset = opt['preset']
    decl = Decl(opt['roots'], arch, opt['kernel-cores'], opt['src'])
    for cls in decl.classes:
        if cls not in enforced:
            die('class %s is declared for %s but no --enforced figure was passed for it'
                % (cls, arch))
    for cls in enforced:
        if cls not in decl.macros:
            die('--enforced names class %s, which %s does not declare' % (cls, decl.header))
    for cls in sorted(not_compiled):
        if cls not in decl.macros:
            die('--not-compiled names class %s, which %s does not declare'
                % (cls, decl.header))
    for cls in sorted(absent):
        if cls not in decl.secondary:
            die('--absent names class %s, which %s does not declare secondary: only a secondary'
                ' core\'s stack can be missing from an image' % (cls, decl.header))
    for cls in sorted(opt['stack-size']):
        if cls not in decl.main_size:
            die('--stack-size names class %s, which %s does not size with size='
                % (cls, decl.header))
    for cls in sorted(decl.main_stack - absent):
        if cls in decl.main_size:
            if cls not in opt['stack-size']:
                die('%s sizes class %s with size=%s and no --stack-size passed its figure'
                    % (decl.header, cls, decl.main_size[cls]))
        elif opt['main-size'] is None:
            die('%s declares stack=main class %s and no --main-size says what the image links'
                % (decl.header, cls))

    def main_size_of(cls):
        if cls in decl.main_size:
            size, macro = opt['stack-size'][cls]
            return size, 'that %s sizes' % macro
        return opt['main-size'], 'linked in %s' % opt['main-map']

    renames = None
    if opt['privatised'] is not None:
        renames = read_renames(opt['privatised'])
    graph = Graph(opt['ci-dir'], decl.link_maps, renames)

    # --- the corpus floor, before any key is resolved and any absence asserted --
    # A tree whose compile database is itself near empty agrees with it at every step. Ahead of
    # the resolution below, which would otherwise name a stale declaration for an unbuilt tree.
    _floor_nodes = len(graph.universe())
    if graph.files < decl.floor_files:
        die('CORPUS FLOOR: %d .ci file(s) under %s, and %s declares a floor of %d for %s.'
            ' This is a partial or interrupted build, not a measured image: every depth'
            ' below it would be the depth of whatever happened to compile'
            % (graph.files, opt['ci-dir'], opt['roots'], decl.floor_files, arch))
    if _floor_nodes < decl.floor_nodes:
        die('CORPUS FLOOR: %d graph node(s), and %s declares a floor of %d for %s. A graph'
            ' this small is not this image'
            % (_floor_nodes, opt['roots'], decl.floor_nodes, arch))

    present = graph.all_sites()
    bindings = resolve_bindings(graph, read_bindings(opt['indirect'], arch, preset,
                                                     opt['kernel-cores']))
    graph.bind_indirect(bindings)

    report = []
    roots = collections.OrderedDict()
    levels = {}                                       # class -> {level: [key]}, stack=main
    for cls in decl.classes:
        levels[cls] = {}
        if cls in absent:
            roots[cls] = []
            report.append('  %-8s ABSENT: this image runs no secondary core, so the stack it'
                          ' prices is not linked and no root of it is looked up' % cls)
            continue
        roots[cls] = root_keys(graph, decl, cls, report, levels[cls])
        if cls in decl.rootless:
            report.append('  %-8s root NONE, so its measured depth is 0 by declaration: %s'
                          % (cls, decl.rootless[cls]))

    excluded = set()
    for spec, reason, optional in decl.excludes:
        key = graph.resolve(spec)
        if key is None:
            if optional:
                report.append('  exclusion %s: not in this graph, unused' % spec)
                continue
            die('declared exclusion %s is not in the graph; the declaration is stale and'
                ' the printed without-exclusions figure would be a duplicate' % spec)
        excluded.add(key)

    scoped = collections.defaultdict(set)             # class -> {excluded key}
    for spec, classes, reason, optional in decl.scoped_excludes:
        key = graph.resolve(spec)
        if key is None:
            if optional:
                report.append('  exclusion %s for %s: not in this graph, unused'
                              % (spec, ','.join(classes)))
                continue
            die('declared exclusion %s for %s is not in the graph; the declaration is stale'
                % (spec, ','.join(classes)))
        for cls in classes:
            scoped[cls].add(key)

    # An allowance the graph does not have is reported, not failed: the list spans the
    # fleet's boards and a given image need not pull every libgcc helper.
    unsized_keys = {}
    for sym, (cost, _reason) in decl.unsized.items():
        key = graph.resolve(sym)
        if key is None:
            report.append('  unsized allowance %s: not in this graph, unused' % sym)
            continue
        if key in graph.size:
            report.append('  unsized allowance %s: the graph sizes it at %d bytes, so the'
                          ' allowance is unused' % (sym, graph.size[key]))
            continue
        unsized_keys[key] = cost
        graph.size[key] = cost
        # The declared calls of an assembly body are the only edges it has: no .ci file
        # carries one, so a callee that is gone must refuse rather than charge nothing.
        for callee, optional in decl.unsized_calls.get(sym, ()):
            target = graph.resolve(callee)
            if target is None:
                if optional:
                    report.append('  unsized %s call %s: not in this graph, unused'
                                  % (sym, callee))
                    continue
                die('ABSENT CALLEE: unsized %s declares a call to "%s", which is not in the'
                    ' graph; the body\'s charge would silently lose that descent'
                    % (sym, callee))
            graph.edges[key].add(target)

    recurse_keys = {}
    for sym, (count, _reason) in decl.recurse.items():
        key = graph.resolve(sym)
        if key is None:
            die('declared recursion %s is not in the graph; the declaration is stale' % sym)
        if key not in graph.edges.get(key, ()):
            die('declared recursion %s has no call edge to itself in this graph; the'
                ' declaration is stale, and a bound it no longer needs would still multiply'
                ' its frame' % sym)
        recurse_keys[key] = count

    walks = {}

    def walk_with(cut):
        cut = frozenset(cut)
        if cut not in walks:
            walks[cut] = Walk(graph, cut, recurse_keys)
        return walks[cut]

    bare = walk_with(())

    # A stack=trap or stack=kernel class is measured with no plain exclusion applied: that set
    # exists only to keep a thread's red zone under the spawn floor, and neither class spends
    # a thread stack. A class= exclusion is a claim about the class and applies on any stack.
    def walk_for(cls):
        base = excluded
        if cls in decl.off_thread():
            base = set()
        return walk_with(set(base) | scoped.get(cls, set()))

    print('trap_redzone: arch=%s preset=%s (%d .ci files read, %d unextracted seam'
          ' fallbacks skipped, %d nodes, %d indirect sites)'
          % (arch, preset, graph.files, len(graph.dropped), len(graph.universe()),
             len(present)))
    if decl.link_maps is not None:
        print('trap_redzone: %d unit(s) compiled into no image %s LOADs skipped'
              % (len(graph.unlinked), decl.link_maps))
    for line in report:
        print(line)

    # An at= class prices what nests below ONE callee, so it measures only the paths that end
    # there. A target no root reaches would measure 0 and pass forever.
    # A class this image does not compile measures 0 and is not compared.
    targets = {}
    for cls, sym in decl.at.items():
        key = graph.resolve(sym)
        if key is None and cls not in not_compiled:
            die('%s prices what nests below at=%s, which is not in the graph' % (cls, sym))
        targets[cls] = key

    def class_depth(walk, cls, key):
        if cls in targets:
            if targets[cls] is None:
                return 0
            d = walk.depth_to(key, targets[cls])
            # depth_to charges a reachable cycle; depth records it, and that fails the gate.
            walk.depth(key)
            if d is None:
                return 0
            return d
        return walk.depth(key)

    measured = {}
    for cls in decl.classes:
        if cls in absent:
            continue
        best = 0
        winner = None
        steps = None
        if cls in decl.main_stack:
            best, steps = nested_depth(walk_for(cls), decl.levels[cls], levels[cls])
        for key in roots[cls]:
            if steps is not None:
                break
            d = class_depth(walk_for(cls), cls, key)
            if winner is None or d > best:
                best = d
                winner = key
        if cls in targets and best == 0 and cls not in not_compiled:
            die('%s prices what nests below at=%s, and no root of it reaches that callee'
                % (cls, decl.at[cls]))
        measured[cls] = best
        frame, enf_depth = enforced[cls]
        macro_frame, macro_depth = decl.macros[cls]
        print()
        where = 'on the interrupted thread stack'
        if cls in decl.trap_stack:
            where = 'on the arch trap stack, exclusions NOT applied'
        if cls in decl.kernel_stack:
            where = 'on the per-thread kernel stack, exclusions NOT applied'
        if cls in decl.panic_stack:
            where = 'on the panic reporter stack, exclusions NOT applied'
        if cls in decl.idle_stack:
            where = 'on idle\'s stack, exclusions NOT applied'
        if cls in decl.main_stack:
            where = 'on the main stack, one root per level summed, exclusions NOT applied'
        if cls in not_compiled:
            where += ', NOT ENFORCED: this image does not compile the entry design this' \
                     ' class describes'
        print('%s: measured depth %d bytes, %s enforces %d bytes (%s)'
              % (cls, best, macro_depth, enf_depth, where))
        print('  red zone = %s %d + %s %d = %d bytes'
              % (macro_frame, frame, macro_depth, enf_depth, frame + enf_depth))
        for level, d, key in steps or ():
            print('  level %s: %d bytes, deepest root %s:' % (level, d, key))
            print('    ' + ' -> '.join(walk_for(cls).chain(key)))
        if steps is not None:
            size, source = main_size_of(cls)
            print('  main stack = %s %d + measured %d = %d bytes of the %d %s'
                  % (macro_frame, frame, best, frame + best, size, source))
        if winner is not None and (cls not in targets or targets[cls] is not None):
            print('  deepest root %s:' % winner)
            if cls in targets:
                print('    ' + ' -> '.join(walk_for(cls).chain_to(winner, targets[cls])))
            else:
                print('    ' + ' -> '.join(walk_for(cls).chain(winner)))

    # Report-only: the same measurement with nothing excluded, so a deliberately excluded
    # tail cannot grow unwatched.
    if decl.excludes or scoped:
        print()
        print('WITHOUT the declared exclusions (report only, never a failure):')
        for spec, reason, _optional in decl.excludes:
            print('  excluded %s' % spec)
            print('    reason: %s' % reason)
        for spec, classes, reason, _optional in decl.scoped_excludes:
            print('  excluded %s from %s' % (spec, ','.join(classes)))
            print('    reason: %s' % reason)
        for cls in decl.classes:
            if cls in absent:
                continue
            if walk_for(cls) is bare:
                print('  %-6s already measured that way, see above' % cls)
                continue
            b = 0
            if cls in decl.main_stack:
                b = nested_depth(bare, decl.levels[cls], levels[cls])[0]
            for key in roots[cls]:
                if cls in decl.main_stack:
                    break
                b = max(b, class_depth(bare, cls, key))
            frame, enf_depth = enforced[cls]
            note = ''
            if cls in not_compiled:
                note = ' (not enforced here at all)'
            print('  %-6s %d bytes measured, %d over the enforced %d, red zone would be %d%s'
                  % (cls, b, b - enf_depth, enf_depth, frame + b, note))

    # Every hard check runs over the reachable set the enforced figure claims to cover, which
    # is the set after exclusions: a node only the excluded tail reaches is outside the claim
    # and reporting it would make the gate unfixable.
    reach = set()
    for cls in decl.classes:
        reach |= walk_for(cls).reach(roots[cls])

    def show(key):
        if key.startswith(SITE_PREFIX):
            return 'indirect call at ' + key[len(SITE_PREFIX):]
        return key

    fails = []
    if decl.tables or decl.inits:
        rooted = set()
        if decl.tables:
            rooted = set(sym for sym, _opt in decl.roots[next(iter(decl.main_stack))])
        main_reach = set()
        for cls in decl.main_stack - absent:
            main_reach |= walk_for(cls).reach(roots[cls])

        def priced_ctor(names):
            prefix = opt['label-prefix']
            for n in names:
                if prefix and n.startswith(prefix):
                    n = n[len(prefix):]
                if set(graph.match(n)) & main_reach:
                    return True
            return False

        images = linked_images(opt['ci-dir'])
        if not images:
            fails.append('no linked image beside the maps of %s, so no vector table or'
                         ' constructor array was read' % opt['ci-dir'])
        seen = set()
        for image in images:
            for key, refusal in vector_refusals(decl, image, rooted, priced_ctor):
                if key not in seen:
                    seen.add(key)
                    fails.append(refusal)
        print('trap_redzone: vector tables and constructors of %d linked image(s) read against'
              ' %s' % (len(images), ', '.join(sorted(decl.main_stack - absent))))
    comment = asm_comment(arch)
    units = asm_units(opt['ci-dir'], opt['src'], decl.header_rel)
    refs = []
    asm_files = set()
    for e in units:
        r, files = asm_references(asm_preprocess(e, opt['ci-dir']), opt['label-prefix'], comment)
        refs += r
        asm_files |= set(os.path.realpath(os.path.join(e.get('directory', opt['ci-dir']), f))
                         for f in files if not f.startswith('<'))
    defined = set(k for k, tus in graph.definers.items() if tus)
    asm_report = []
    fails += asm_refusals(refs, asm_raw_names(asm_files, opt['label-prefix'], comment), defined,
                          set().union(*roots.values()),
                          priced_edges(graph, decl, unsized_keys, reach) | set(decl.vectors),
                          decl.asmcalls,
                          asm_report)
    for line in asm_report:
        print(line)
    src_real = os.path.realpath(opt['src'])
    print('trap_redzone: %d assembly unit(s) read for the C they name, with what they include'
          ' under the source tree: %s'
          % (len(units), ', '.join(sorted(os.path.relpath(f, src_real) for f in asm_files
                                          if f.startswith(src_real + os.sep)
                                          and os.path.splitext(f)[1] in ASM_TEXT_EXT))))
    for cls in sorted(decl.main_stack - absent):
        frame = enforced[cls][0]
        size, source = main_size_of(cls)
        remedy = 'Raise _kernel_stack_size in the chip\'s linker script'
        if cls in decl.main_size:
            remedy = 'Raise %s' % decl.main_size[cls]
        if frame + measured[cls] > size:
            fails.append(
                'MAIN STACK BELOW ITS REQUIREMENT: %s needs %s %d + %d measured = %d bytes for'
                ' its boot chain and one root per level nested on it, and the image has %d (%s).'
                ' The deepest nest runs off the stack\'s base into whatever is linked below it.'
                ' %s; do NOT shrink the depth to fit, it is a measurement.'
                % (cls, decl.macros[cls][0], frame, measured[cls], frame + measured[cls],
                   size, source, remedy))
    for cls in decl.classes:
        if cls in not_compiled or cls in absent:
            continue
        frame, enf_depth = enforced[cls]
        if measured[cls] > enf_depth:
            fails.append(
                'DEPTH EXCEEDS RED ZONE: %s measures %d bytes, %s reserves %d. Raise %s'
                ' to at least %d (red zone %d) or shorten the winning chain above.'
                % (cls, measured[cls], decl.macros[cls][1], enf_depth,
                   decl.macros[cls][1], measured[cls], frame + measured[cls]))

    for pseudo in sorted(graph.unbound & reach):
        site = pseudo[len(SITE_PREFIX):]
        fails.append(
            'UNBOUND INDIRECT SITE: %s is reachable from a trap root and is not in %s.'
            ' Until it is bound, every figure above is a lower bound and not a bound.'
            % (graph.where(site), opt['indirect']))

    for key in sorted(k for k in graph.dynobj if k in reach):
        fails.append(
            'DYNAMIC STACK OBJECT: %s allocates %d alloca/VLA object(s), which have no'
            ' static size. Nothing below it can be bounded.'
            % (key, graph.dynobj[key]))

    seen_cycles = set()
    cycles = []
    for w in walks.values():
        cycles += w.cycles
    for cyc in cycles:
        if not (set(cyc) & reach):
            continue
        rot = tuple(cyc[:-1])
        canon = min(tuple(rot[i:] + rot[:i]) for i in range(len(rot)))
        if canon in seen_cycles:
            continue
        seen_cycles.add(canon)
        ring = list(canon) + [canon[0]]
        fails.append('REACHABLE CYCLE: %s. Recursion has no static bound.'
                     % ' -> '.join(show(k) for k in ring))

    for key in sorted(reach):
        if len(graph.definers.get(key, ())) > 1:
            fails.append(
                'AMBIGUOUS DEFINITION: %s is defined with a frame in %d translation units'
                ' (%s) and the measurement reaches it. Only one of them linked, and the'
                ' merged graph cannot say which, so the depth below it is not a bound.'
                % (key, len(graph.definers[key]),
                   ', '.join(os.path.basename(t) for t in sorted(graph.definers[key]))))
    for key in sorted(reach):
        if key.startswith(SITE_PREFIX) or key in graph.size:
            continue
        fails.append(
            'UNSIZED REACHABLE NODE: %s has no "bytes (static)" (assembly, or a prebuilt'
            ' library) and no entry in the unsized-allowance list of %s. Measure its frame'
            ' from the linked ELF and declare it.' % (key, opt['roots']))

    print()
    for key in sorted(unsized_keys):
        print('charged unsized %s at the declared %d bytes' % (key, unsized_keys[key]))
    print('reachable nodes after exclusions: %d' % len(reach))

    if fails:
        print()
        for f in fails:
            sys.stderr.write('FAIL: %s\n' % f)
        return 1
    print('trap_redzone: depths OK, %s' % ', '.join(
        '%s %d <= %d' % (c, measured[c], enforced[c][1])
        for c in decl.classes if c not in not_compiled and c not in absent))
    if not_compiled:
        print('trap_redzone: measured and NOT enforced here, %s' % ', '.join(
            '%s %d' % (c, measured[c]) for c in sorted(not_compiled)))
    if absent:
        print('trap_redzone: no stack on this image, so not measured, %s'
              % ', '.join(sorted(absent)))
    return 0


def main():
    if len(sys.argv) < 2:
        return usage()
    try:
        if sys.argv[1] in ('--check-file', '--classes', '--main-stack'):
            if len(sys.argv) != 3:
                return usage()
            if sys.argv[1] == '--classes':
                return print_classes(sys.argv[2])
            if sys.argv[1] == '--main-stack':
                print('%d\t%d\t%s' % main_stack_size(sys.argv[2]))
                return 0
            return check_file(sys.argv[2])
        return run(sys.argv[1:])
    except Bad as e:
        sys.stderr.write('FAIL: %s\n' % e)
        return 2


if __name__ == '__main__':
    sys.setrecursionlimit(20000)
    sys.exit(main())
