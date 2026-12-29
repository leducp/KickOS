# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The RAM region rule: the bytes one region descriptor names for a block and the alignment the
# block sits on, as arch_ram_region_size and arch_ram_region_align answer them
# (arch/include/kickos/arch/arch.h). tests/unit/ramalign holds the two equal.

from .manifest import Manifest

# What a build whose arch_mpu_min_region is 0 rounds and aligns to.
NO_UNIT_GRANULE = 16


def seam_manifest(min_region, pow2, stride):
    """The window rule and stride of a build with these seams."""
    manifest = Manifest()
    # Not the export manifest's granule of 16, which rounds a want of 0 up where C answers 0.
    manifest.window_rule = "none"
    if min_region != 0:
        manifest.window_rule = "granule"
        manifest.smallest_window = min_region
        if pow2 != 0:
            manifest.window_rule = "pow2"
    manifest.stack_stride = None
    if stride != 0:
        manifest.stack_stride = stride
    return manifest


def ram_size(want, manifest):
    """arch_ram_region_size()."""
    if manifest.window_rule not in ("pow2", "granule"):
        return -(-want // NO_UNIT_GRANULE) * NO_UNIT_GRANULE
    smallest = manifest.smallest_window
    want = max(want, smallest)
    if manifest.window_rule == "granule":
        return -(-want // smallest) * smallest
    return pow2_ceil(want)


def ram_align(want, manifest):
    """arch_ram_region_align()."""
    geometry = NO_UNIT_GRANULE
    if manifest.window_rule == "granule":
        geometry = manifest.smallest_window
    if manifest.window_rule == "pow2":
        geometry = ram_size(want, manifest)
    stride = manifest.stack_stride
    if stride is not None and ram_size(want, manifest) == stride and stride > geometry:
        geometry = stride
    return geometry


def region_unit(manifest):
    if manifest.window_rule in ("pow2", "granule"):
        return manifest.smallest_window
    return NO_UNIT_GRANULE


def range_size(budget, manifest):
    """arch_ram_range_size(): the bytes a task's range of a `budget`-byte RAM_BYTES budget holds."""
    return budget // region_unit(manifest) * region_unit(manifest)


def range_align(size, manifest):
    """arch_ram_range_align()."""
    align = region_unit(manifest)
    if manifest.window_rule == "pow2":
        while align * 2 <= size:
            align = align * 2
    stride = manifest.stack_stride
    if stride is not None and size >= stride and stride > align:
        align = stride
    return align


# What dma_block_align (kernel/include/kickos/dma.h) aligns a DMA block to at most, past its region's own.
DMA_ALIGN_MAX = 4096


def dma_align(size, manifest):
    """dma_block_align(): the alignment of a device's DMA block of `size` bytes, a size ram_size answers."""
    align = region_unit(manifest)
    if manifest.window_rule == "pow2":
        align = size
    return max(align, min(pow2_ceil(size), DMA_ALIGN_MAX))


def pow2_ceil(want):
    power = 1
    while power < want:
        power = power * 2
    return power


def boot_figures(wants, min_region, pow2, stride, word_bits):
    """Each want's (size, alignment) on a build with these seams, or the first want whose figure a
    word of `word_bits` cannot hold, which arch_ram_region_size answers unrounded."""
    manifest = seam_manifest(min_region, pow2, stride)
    figures = []
    for want in wants:
        size, align = ram_size(want, manifest), ram_align(want, manifest)
        if max(size, align) >> word_bits:
            return None, want
        figures.append((size, align))
    return figures, None


def align_up(value, align):
    return -(-value // align) * align


class ArenaModel:
    """arch/common/ram_arena.h from `base`, with the bank `line` no block runs across or None: the
    bump cursor and the one kept free range [gs, ge). The cursor is compared with the arena's end
    by the caller."""

    def __init__(self, base, line=None):
        self.cursor = base
        self.gs = base
        self.ge = base
        self.line = line

    def place(self, size, align):
        """The address a block of `size` on `align` lands at."""
        at = align_up(self.gs, align)
        if at + size <= self.ge:
            before = at - self.gs
            after = self.ge - at - size
            if after >= before:
                self.gs = at + size
            else:
                self.ge = at
            return at
        at = align_up(self.cursor, align)
        if self.line is not None and at < self.line < at + size:
            at = align_up(self.line, align)
        if at - self.cursor > self.ge - self.gs:
            self.gs = self.cursor
            self.ge = at
        self.cursor = at + size
        return at


class RangeModel:
    """arch/common/ram_arena.h ram_arena_carve from `top` down to `floor`, with the bank `line` no range
    runs across or None: where the last range ends, and the one kept piece [ss, se) an alignment made
    it skip."""

    def __init__(self, floor, top, line=None):
        self.floor = floor
        self.top = top
        self.ss = top
        self.se = top
        self.line = line

    def carve(self, size, align):
        """The address a range of `size` on `align` lands at, or None where it does not fit."""
        at = (self.se - size) // align * align
        if at >= self.ss:
            below = at - self.ss
            above = self.se - at - size
            if above > below:
                self.ss = at + size
            else:
                self.se = at
            return at
        at = (self.top - size) // align * align
        skipped = at + size
        if self.line is not None and at < self.line < at + size:
            at = (self.line - size) // align * align
            skipped = self.line
        if at < self.floor:
            return None
        if self.top - skipped > self.se - self.ss:
            self.ss = skipped
            self.se = self.top
        self.top = at
        return at
