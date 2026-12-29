# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The manifest's open-ended field sets, which tools/manifest/genmanifest.py writes from and
# manifest.py reads against. Standard library only: the writer runs under the configure's Python,
# outside the tool's uv environment.

import re

# Every bound the kernel build states, by name rather than by list, so a new knob is exported where
# it is declared, and the range table a reservation spends. KICKOS_MAX_THREAD_WINDOWS is the
# protection unit's region budget and sits there.
POOL = re.compile(r"KICKOS_(MAX_[A-Z0-9_]+|ASPACE_RANGES|ARGV_MAX)")
WINDOWS_KNOB = "KICKOS_MAX_THREAD_WINDOWS"
# A kind's default budget, KICKOS_BUDGET_<KIND> for each kind of <kickos/sys/budget.h>.
BUDGET_KNOB = "KICKOS_BUDGET_%s"
# One kind of <kickos/sys/budget.h>'s KOS_BUDGET_KINDS: X(NAME, key, pool).
BUDGET_KIND = re.compile(r"^\s*X\(\s*([A-Z0-9_]+)\s*,\s*([a-z0-9_]+)\s*,\s*([a-z0-9_]+)\s*\)\s*\\?\s*$")

DRIVER_FIELDS = ("windows", "lines", "triggers", "entry", "threads", "endpoints", "notifications", "block",
                 "block_cache", "posture", "barrier", "console", "usb_device", "start",
                 "authority", "rights", "device", "chip_selects", "events", "bus")
# A catalogue entry may leave these out.
DRIVER_OPTIONAL = ("authority", "rights", "device", "chip_selects", "events", "bus")
# The widths of a badge's low fields in <kickos/sys/rights.h>, and one right of its KOS_RIGHTS: X(NAME, name, bit).
BADGE_FIELD = re.compile(r"^#define KOS_BADGE_(SELECT|CLIENT)_BITS ([0-9]+)u$")
RIGHT = re.compile(r"^\s*X\(\s*[A-Z0-9_]+\s*,\s*([a-z0-9_]+)\s*,\s*([0-9]+)\s*\)\s*\\?\s*$")


def is_pool(name):
    return POOL.fullmatch(name) is not None and name != WINDOWS_KNOB


def budget_kinds(header):
    """The kinds <kickos/sys/budget.h> lists, in its order, as (NAME, key, pool)."""
    kinds = []
    with open(header, encoding="utf-8") as stream:
        for line in stream:
            match = BUDGET_KIND.match(line)
            if match is not None:
                kinds.append(match.groups())
    return kinds


class BadgeLayoutError(Exception):
    """<kickos/sys/rights.h> states no badge layout this reader recognises."""


def badge_layout(header):
    """(the chip-select mask's width, the client number's above it, {right: its badge bit}) <kickos/sys/rights.h>
    states."""
    widths = {}
    rights = {}
    with open(header, encoding="utf-8") as stream:
        for line in stream:
            match = BADGE_FIELD.match(line.rstrip("\n"))
            if match is not None:
                widths[match.group(1)] = int(match.group(2))
            match = RIGHT.match(line)
            if match is not None:
                rights[match.group(1)] = int(match.group(2))
    for field in ("SELECT", "CLIENT"):
        if field not in widths:
            raise BadgeLayoutError("%s states no `#define KOS_BADGE_%s_BITS <n>u`" % (header, field))
    if not rights:
        raise BadgeLayoutError("%s lists no right in KOS_RIGHTS" % header)
    first = widths["SELECT"] + widths["CLIENT"]
    return widths["SELECT"], widths["CLIENT"], {name: first + bit for name, bit in rights.items()}
