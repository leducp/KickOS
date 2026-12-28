# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Put a monitor and a U-Boot into a Milk-V Duo's fip.bin.
#
#   python3 fip.py <stock fip.bin> <monitor.bin> <u-boot-dtb.bin> <out>
#
# The first stage and the DDR settings stay the stock file's, byte for byte, and the second core
# gets no image. The layout is the one Sophgo's fiptool writes (github.com/sophgo/fiptool,
# commit 7f59889c91f7).

import binascii
import lzma
import struct
import sys

BLOCK = 512
MAGIC1 = b"CVBL01\n\0"
MAGIC2 = b"CVLD02\n\0"
PARAM2_AT = 212 + 12     # offset, in the first header, of the second header's own
PARAM2_SIZE = 0x1000
MONITOR_BASE = 0x80000000
UBOOT_BASE = 0x80200000
LOADER_HEADER = struct.Struct("<I4sIIQII")

# The second header's words after its magic and checksum.
DDR_SUM, DDR_AT, DDR_SIZE = 1, 2, 3
CORE2_SUM, CORE2_AT, CORE2_SIZE, CORE2_BASE = 5, 6, 7, 8
MONITOR_SUM, MONITOR_AT, MONITOR_SIZE, MONITOR_RUN = 9, 10, 11, 12
LOADER_AT = 14


def checksum(data):
    return 0xCAFE0000 | binascii.crc_hqx(data, 0)


def padded(data):
    return data + b"\0" * (-len(data) % BLOCK)


def refuse(message):
    sys.exit("fip: %s" % message)


def loader(uboot):
    """U-Boot, compressed, behind the header the first stage reads."""
    packer = lzma.LZMACompressor(lzma.FORMAT_ALONE, preset=lzma.PRESET_EXTREME)
    body = packer.compress(uboot) + packer.flush()
    body += b"\0" * (-(LOADER_HEADER.size + len(body)) % BLOCK)
    size = LOADER_HEADER.size + len(body)
    summed = LOADER_HEADER.pack(0, b"B3MA", 0, size, UBOOT_BASE - LOADER_HEADER.size, 0, 0) + body
    return summed[:8] + struct.pack("<I", checksum(summed[12:])) + summed[12:]


def main(argv):
    if len(argv) != 4:
        refuse("usage: fip.py <stock fip.bin> <monitor.bin> <u-boot-dtb.bin> <out>")
    stock, monitor, uboot = [open(path, "rb").read() for path in argv[:3]]
    if stock[:8] != MAGIC1:
        refuse("%s is no CV1800B fip.bin" % argv[0])
    at, = struct.unpack_from("<I", stock, PARAM2_AT)
    if stock[at:at + 8] != MAGIC2:
        refuse("%s has no second header at 0x%x" % (argv[0], at))
    words = list(struct.unpack_from("<%dI" % ((PARAM2_SIZE - 12) // 4), stock, at + 12))
    ddr = stock[words[DDR_AT]:words[DDR_AT] + words[DDR_SIZE]]
    if checksum(ddr) != words[DDR_SUM]:
        refuse("%s: the DDR settings do not match their checksum" % argv[0])
    monitor = padded(monitor)
    words[DDR_AT] = at + PARAM2_SIZE
    words[CORE2_SUM] = checksum(b"")
    words[CORE2_AT] = words[DDR_AT] + len(ddr)
    words[CORE2_SIZE] = 0
    words[CORE2_BASE] = 0
    words[MONITOR_SUM] = checksum(monitor)
    words[MONITOR_AT] = words[CORE2_AT]
    words[MONITOR_SIZE] = len(monitor)
    words[MONITOR_RUN] = MONITOR_BASE
    words[LOADER_AT] = words[MONITOR_AT] + len(monitor)
    data = struct.pack("<%dI" % len(words), *words)
    with open(argv[3], "wb") as out:
        out.write(stock[:at] + MAGIC2 + struct.pack("<I", checksum(data)) + data + ddr + monitor + loader(uboot))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
