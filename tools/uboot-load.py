# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# /// script
# requires-python = ">=3.12"
# dependencies = ["pyserial==3.5", "xmodem==0.4.7"]
# ///
#
# Start a KickOS image from RAM through a U-Boot prompt. Nothing is written to storage.
#
#   uv run --script tools/uboot-load.py --port <tty> [options] <app elf>
#
# What the ELF loads goes over gzipped, as one flat image: by XMODEM on the console itself, or by
# TFTP with --tftp <dir>, a directory a TFTP server already serves. U-Boot then unpacks it at the
# address the ELF names and jumps to its entry.
#
# U-Boot needs loadx (or tftpboot), unzip and go. On arm64 also dcache and icache, because KickOS
# enters with the MMU and the caches off and go leaves them on. On RISC-V icache, for its fence.i.

import argparse
import gzip
import io
import os
import re
import struct
import sys
import termios
import time

PT_LOAD = 1
EM_AARCH64 = 183
EM_RISCV = 243
MIB = 1 << 20


class LoadError(Exception):
    pass


def say(message):
    sys.stderr.write("load: %s\n" % message)
    sys.stderr.flush()


class Image:
    """What a 64-bit little-endian ELF loads, by physical address."""

    def __init__(self, data):
        if len(data) < 64 or data[:6] != b"\x7fELF\x02\x01":
            raise LoadError("not a 64-bit little-endian ELF")
        self.machine, = struct.unpack_from("<H", data, 18)
        if self.machine not in (EM_AARCH64, EM_RISCV):
            raise LoadError("ELF machine %d is neither arm64 nor RISC-V" % self.machine)
        self.entry, phoff = struct.unpack_from("<QQ", data, 24)
        phentsize, phnum = struct.unpack_from("<HH", data, 54)
        spans = []
        for i in range(phnum):
            kind, _, offset, vaddr, paddr, filesz, memsz = struct.unpack_from(
                "<IIQQQQQ", data, phoff + i * phentsize)
            if kind != PT_LOAD or memsz == 0:
                continue
            spans.append((paddr, paddr + memsz, data[offset:offset + filesz]))
            if vaddr != paddr and vaddr <= self.entry < vaddr + memsz:
                self.entry += paddr - vaddr
        loaded = [span for span in spans if span[2]]
        if not loaded:
            raise LoadError("the ELF loads nothing")
        self.base = min(span[0] for span in loaded)
        self.end = max(span[1] for span in spans)
        if not self.base <= self.entry < self.end:
            raise LoadError("entry 0x%x is outside the image" % self.entry)
        self.flat = bytearray(max(start + len(body) for start, _, body in loaded) - self.base)
        for start, _, body in loaded:
            self.flat[start - self.base:start - self.base + len(body)] = body

    def staging(self):
        """The first MiB boundary past everything the image occupies, its .bss included."""
        return (self.end + MIB - 1) // MIB * MIB


class UBoot:
    def __init__(self, port):
        self.port = port
        self.count = 0

    def read(self):
        return self.port.read(max(1, self.port.in_waiting))

    def wait(self, pattern, seconds):
        """Everything read up to a match of `pattern`, and the match; (text, None) on a timeout."""
        text = b""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            text += self.read()
            found = re.search(pattern, text)
            if found:
                return text, found
        return text, None

    def poke(self):
        self.count += 1
        self.port.write(b"\recho KOS%d\r" % self.count)
        return self.wait(rb"\nKOS%d\r" % self.count, 1)[1]

    def quiet(self, seconds):
        """Hold the line to the board low until the board prints, or for `seconds`: idling high,
        it feeds a board that is off through its receive pin."""
        try:
            self.port.break_condition = True
        except (OSError, termios.error):
            pass
        try:
            self.wait(rb"[ -~]{4}", seconds)
        finally:
            try:
                self.port.break_condition = False
            except (OSError, termios.error):
                pass

    def attach(self, seconds):
        """Reach the prompt. The first byte sent stops an autoboot countdown."""
        end = time.monotonic() + seconds
        told = False
        while time.monotonic() < end:
            if self.poke():
                return
            if not told:
                say("no U-Boot prompt yet: reset the board")
                told = True
            self.quiet(4)
        raise LoadError("no U-Boot prompt within %d s" % seconds)

    def run(self, command, seconds=10):
        """Run one command and return whether it succeeded, and its output."""
        self.count += 1
        self.port.write(b"%s; echo KOS%d:$?\r" % (command.encode(), self.count))
        text, found = self.wait(rb"\nKOS%d:(\d+)\r" % self.count, seconds)
        if not found:
            raise LoadError("'%s' did not finish within %d s: %s" % (command, seconds, tail(text)))
        body = text[:found.start()].split(b"\n", 1)
        return found.group(1) == b"0", body[-1]

    def must(self, command, seconds=10):
        done, text = self.run(command, seconds)
        if not done:
            raise LoadError("'%s' failed: %s" % (command, tail(text)))
        return text


def tail(text):
    lines = [line.strip() for line in text.decode(errors="replace").splitlines() if line.strip()]
    return " / ".join(lines[-3:])


def send_serial(uboot, data, staging):
    import xmodem

    uboot.count += 1
    mark = uboot.count
    uboot.port.write(b"loadx 0x%x; echo KOS%d:$?\r" % (staging, mark))
    # Past the whole line: its address is in capitals, and a C there reads as the receiver's.
    text, found = uboot.wait(rb"bps\.\.\.\r?\n|\nKOS%d:" % mark, 10)
    if not found or not found.group(0).startswith(b"bps"):
        raise LoadError("loadx did not start: %s" % tail(text))

    def getc(size, timeout=1):
        uboot.port.timeout = timeout
        data = uboot.port.read(size)
        uboot.port.timeout = 0.1
        return data or None

    def putc(data, timeout=1):
        return uboot.port.write(data)

    if not xmodem.XMODEM1k(getc, putc).send(io.BytesIO(data), retry=16):
        raise LoadError("the serial transfer failed")
    text, found = uboot.wait(rb"\nKOS%d:(\d+)\r" % mark, 10)
    if not found or found.group(1) != b"0":
        raise LoadError("loadx failed: %s" % tail(text))


def send_tftp(uboot, data, staging, directory, name, server):
    path = os.path.join(directory, name)
    with open(path + ".part", "wb") as f:
        f.write(data)
    os.chmod(path + ".part", 0o644)
    os.replace(path + ".part", path)
    if not uboot.run("test -n \"${ipaddr}\"")[0]:
        uboot.must("setenv autoload no")
        uboot.must("dhcp", 60)
    if server:
        uboot.must("setenv serverip %s" % server)
    uboot.must("tftpboot 0x%x %s" % (staging, name), 120)


def prepare_caches(uboot, machine):
    if machine == EM_AARCH64:
        uboot.must("dcache off")
        uboot.must("icache off")
        return
    # U-Boot's RISC-V icache flush is a fence.i; its dcache flush is empty.
    if not uboot.run("icache flush")[0]:
        say("this U-Boot has no icache command: the core may fetch stale code in place of the image")


def follow(uboot):
    try:
        while True:
            sys.stdout.buffer.write(uboot.read())
            sys.stdout.buffer.flush()
    except KeyboardInterrupt:
        pass


def main(argv):
    parser = argparse.ArgumentParser(description="Start a KickOS image from RAM through U-Boot.")
    parser.add_argument("elf")
    parser.add_argument("--port", required=True, help="serial device of the U-Boot console")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--tftp", metavar="DIR", help="send by TFTP; DIR is what the server serves")
    parser.add_argument("--server", metavar="IP", help="TFTP server, else the one DHCP gave")
    parser.add_argument("--staging", type=lambda text: int(text, 0),
                        help="where the compressed image lands (default: just above the image)")
    parser.add_argument("--wait", type=int, default=60, help="seconds to wait for the prompt")
    parser.add_argument("--before", metavar="COMMAND", action="append", default=[],
                        help="a U-Boot command to run once the image is in place, as one that "
                             "starts a watchdog; may be given more than once")
    parser.add_argument("--no-console", action="store_true",
                        help="return once the image is started, instead of printing its console")
    args = parser.parse_args(argv)

    import serial

    try:
        with open(args.elf, "rb") as f:
            image = Image(f.read())
        data = gzip.compress(image.flat, 9, mtime=0)
        staging = args.staging
        if staging is None:
            staging = image.staging()
        uboot = UBoot(serial.serial_for_url(args.port, args.baud, timeout=0.1))
        uboot.attach(args.wait)
        start = time.monotonic()
        if args.tftp:
            name = "kickos-%s.gz" % os.path.basename(args.elf)
            send_tftp(uboot, data, staging, args.tftp, name, args.server)
        else:
            send_serial(uboot, data, staging)
        say("%d bytes sent in %.1f s" % (len(data), time.monotonic() - start))
        uboot.must("unzip 0x%x 0x%x" % (staging, image.base), 30)
        for command in args.before:
            uboot.must(command)
        prepare_caches(uboot, image.machine)
        uboot.port.write(b"go 0x%x\r" % image.entry)
        text, found = uboot.wait(rb"## Starting application at[^\n]*\n", 5)
        if not found:
            raise LoadError("go did not start the image: %s" % tail(text))
        say("started at 0x%x" % image.entry)
        if not args.no_console:
            sys.stdout.buffer.write(text[found.end():])
            follow(uboot)
    except (LoadError, OSError) as error:
        say(str(error))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
