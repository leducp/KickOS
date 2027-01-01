# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2027 Philippe Leduc

import os

from conan import ConanFile
from conan.tools.files import copy, get


class ThreadMetric(ConanFile):
    """The Thread-Metric RTOS benchmark's own sources, which user/apps/common/threadmetric
    builds with KickOS's port. Nothing is compiled here."""

    name = "thread-metric"
    version = "2026.05.13"
    license = "MIT"
    url = "https://github.com/sysprog21/thread-metric-benchmark"
    package_type = "build-scripts"
    no_copy_source = True

    def source(self):
        get(self, **self.conan_data["sources"][self.version], strip_root=True)

    def package(self):
        copy(self, "LICENSE", self.source_folder, self.package_folder)
        for folder in ("include", "src"):
            copy(self, "*", os.path.join(self.source_folder, folder),
                 os.path.join(self.package_folder, folder))

    def package_info(self):
        self.cpp_info.includedirs = []
        self.cpp_info.libdirs = []
        self.cpp_info.bindirs = []
