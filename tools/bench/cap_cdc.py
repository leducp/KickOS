#!/usr/bin/env python3
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Copy a USB CDC console to stdout until the device leaves. Usage: cap_cdc.py <tty>
#
# A KickOS console sends as soon as the host configures it (kickos/sys/usb_cdc_service.h), so
# what arrives before the tty is raw may be turned from CR to LF, which Uncook undoes, or echoed
# back to it.
import os
import sys
import termios


def raw(fd, speed):
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0  # iflag
    attrs[1] = 0  # oflag
    attrs[2] = (attrs[2] & ~(termios.CSIZE | termios.PARENB | termios.HUPCL)) \
        | termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0  # lflag
    attrs[4] = speed
    attrs[5] = speed
    attrs[6][termios.VMIN] = 1
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)


class Uncook:
    # A silicon console sends CRLF, so ICRNL before raw left LF LF where it sent CR LF.
    def __init__(self):
        self.prev = 0
        self.held = False

    def feed(self, data):
        out = bytearray()
        for byte in data:
            if self.held:
                self.held = False
                if byte == 0x0A:
                    out += b'\r\n'
                    self.prev = 0x0A
                    continue
                out.append(0x0A)
            if byte == 0x0A and self.prev != 0x0D:
                self.held = True
                self.prev = byte
                continue
            out.append(byte)
            self.prev = byte
        return bytes(out)

    def flush(self):
        if self.held:
            self.held = False
            return b'\n'
        return b''


def write_all(data):
    view = memoryview(data)
    while view:
        view = view[os.write(1, view):]


def main():
    fd = os.open(sys.argv[1], os.O_RDONLY | os.O_NOCTTY)
    raw(fd, termios.B115200)
    uncook = Uncook()
    while True:
        try:
            data = os.read(fd, 4096)
        except OSError:
            break  # EIO once the device is gone
        if not data:
            break
        write_all(uncook.feed(data))
    write_all(uncook.flush())


if __name__ == '__main__':
    main()
