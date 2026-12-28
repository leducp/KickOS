#!/usr/bin/env python3
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# tools/uboot-load.py loads `hello` through a real U-Boot under QEMU, and hello ping-pongs.
#
#   check_uboot_load.py <hello.elf> serial|tftp

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
UBOOT = "/usr/lib/u-boot/qemu-riscv64/u-boot.bin"
SKIP = 77


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def read(path):
    with open(path, "rb") as f:
        return f.read().decode(errors="replace")


def wait_for(path, pattern, process, end):
    while time.monotonic() < end:
        found = re.search(pattern, read(path), re.M)
        if found or process.poll() is not None:
            return found
        time.sleep(0.1)
    return None


def main():
    if len(sys.argv) != 3 or sys.argv[2] not in ("serial", "tftp"):
        print("usage: check_uboot_load.py <hello.elf> serial|tftp")
        return 2
    elf, transport = sys.argv[1:]
    if not os.path.exists(UBOOT):
        print("SKIP: no %s (Debian package u-boot-qemu)" % UBOOT)
        return SKIP
    if not shutil.which("uv"):
        print("FAIL: uv not found on PATH; tools/uboot-load.py runs under uv")
        return 1
    end = time.monotonic() + int(os.environ.get("QEMU_TIMEOUT") or 60)
    with tempfile.TemporaryDirectory() as work:
        served = os.path.join(work, "tftp")
        os.mkdir(served)
        qemu = ["qemu-system-riscv64", "-M", "virt", "-m", "256M", "-bios", UBOOT, "-semihosting",
                "-display", "none", "-monitor", "none", "-serial", "pty"]
        load = ["uv", "run", "--quiet", "--script", os.path.join(ROOT, "tools", "uboot-load.py")]
        if transport == "tftp":
            qemu += ["-netdev", "user,id=n0,tftp=" + served, "-device", "virtio-net-device,netdev=n0"]
            load += ["--tftp", served, "--server", "10.0.2.2"]
        else:
            qemu += ["-nic", "none"]
        machine_log = os.path.join(work, "qemu.log")
        console_log = os.path.join(work, "console.log")
        started = []
        try:
            with open(machine_log, "wb") as log:
                machine = subprocess.Popen(qemu, stdout=log, stderr=log)
            started.append(machine)
            pty = wait_for(machine_log, r"/dev/pts/\d+", machine, end)
            if not pty:
                print("FAIL: QEMU gave no console: %s" % read(machine_log))
                return 1
            with open(console_log, "wb") as log:
                loader = subprocess.Popen(load + ["--port", pty.group(0), elf],
                                          stdout=log, stderr=log)
            started.append(loader)
            played = wait_for(console_log, r"^ *pong 3\s*$", loader, end)
        finally:
            for process in reversed(started):
                stop(process)
        print(read(console_log))
    if not played:
        print("FAIL: hello did not reach 'pong 3' through U-Boot (%s)" % transport)
        return 1
    print("PASS: U-Boot started hello from RAM (%s)" % transport)
    return 0


if __name__ == "__main__":
    sys.exit(main())
