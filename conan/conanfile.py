# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

from conan import ConanFile


class KickOSDev(ConanFile):
    """Host-side development dependencies for KickOS: the host unit-test layer.

    Board builds take nothing from here: every cross board builds with the KickOS toolchain
    conan/toolchains provisions, a separate consumer. This one emits CMakeDeps and not
    CMakeToolchain: every KickOS preset already pins its own toolchainFile, and a second one
    would silently replace the compiler selection.
    """

    settings = "os", "compiler", "build_type", "arch"

    generators = "CMakeDeps"

    def requirements(self):
        self.requires("gtest/1.15.0")
