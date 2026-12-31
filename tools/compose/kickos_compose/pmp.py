# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The locked PMP entries that hold one node of an own-image AMP partition to what it may touch, as
# arch/riscv/common/rv64_start.inc seats them before the node's kernel runs. Register facts: RISC-V
# Privileged ISA 20260120, section 3.7.
#
# The lowest-numbered entry that matches any byte of an access decides it, so the order of the entries
# is part of what they say. A LOCKED entry also binds machine mode, until the hart resets: the node's
# own machine-mode code sits in memory its kernel writes.

# The entries rv64_start.inc seats, one pmpcfg register's.
SEATED = 8

RIGHTS = {"r": 1 << 0, "w": 1 << 1, "x": 1 << 2}
TOR = 1 << 3
NAPOT = 3 << 3
LOCK = 1 << 7
# The whole address space: every address bit the register has.
EVERYTHING = (1 << 54) - 1


def rights_of(access):
    return sum(RIGHTS[letter] for letter in access)


def block_of(base, end):
    """(base, end) of the smallest naturally aligned power of two, 8 bytes at least, that holds the range."""
    size = 8
    while (base & -size) + size < end:
        size = size * 2
    return base & -size, (base & -size) + size


def range_entries(base, end, access, ahead):
    """[(configuration, address)] over [base, end). `ahead` lists the ranges earlier entries decide: a
    block that reaches past the range into one of them alone gives nothing away, and costs one entry
    where a pair would cost two."""
    what = LOCK | rights_of(access)
    low, high = block_of(base, end)
    spare = [(a, b) for a, b in ((low, base), (end, high)) if a != b]
    if all(any(lo <= a and b <= hi for lo, hi in ahead) for a, b in spare):
        return [(what | NAPOT, low >> 2 | (high - low) // 8 - 1)]
    # The lower bound's own configuration is locked too: open, it could be made an entry that comes first.
    return [(LOCK, base >> 2), (what | TOR, end >> 2)]


def entries_of(rows, open_rest):
    """[(configuration, address, the row it is of or None)] of a node's `rows`, each with a `base`, an
    `end()` and an `access`, in their order, and last the entry over everything else: open, and not
    locked, where `open_rest`, else closed."""
    entries = []
    ahead = []
    for row in rows:
        for cfg, address in range_entries(row.base, row.end(), row.access, ahead):
            entries.append((cfg, address, row))
        ahead.append((row.base, row.end()))
    if open_rest:
        entries.append((NAPOT | rights_of("rwx"), EVERYTHING, None))
    else:
        entries.append((LOCK | NAPOT, EVERYTHING, None))
    return entries


def registers_of(entries):
    """(pmpcfg0, [pmpaddr0 to pmpaddr7])."""
    cfg = 0
    addresses = [0] * SEATED
    for k, (what, address, row) in enumerate(entries):
        cfg = cfg | what << 8 * k
        addresses[k] = address
    return cfg, addresses
