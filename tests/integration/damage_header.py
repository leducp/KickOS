# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Copies a file holding a program's header and damages one field of the first header in it, found
# by the words every header of one build starts with.
#
#   damage_header.py <tools dir> <build id> <in> <out> <field> <value to xor in>
#
# or lowers one count of the kernel's pools, which it finds by the bytes around it:
#
#   damage_header.py <tools dir> --pool <nm> <the image as an ELF file> <in> <out>
#                    <task_count or decl_count> <less by, or all>

import os
import sys

sys.path.insert(0, sys.argv[1])
sys.dont_write_bytecode = True

import image_check


def short_pool(nm, elf, source, target, which, less):
    image = image_check.Elf(elf)
    names = image_check.symbols(nm, elf)
    pools = names['kickos_kernel_pools']
    at = dict(zip(('task_count', 'decl_count'), image_check.limits(image)['pools'][0]))[which]
    around = image.read(pools, at + 4)
    with open(source, 'rb') as fh:
        data = bytearray(fh.read())
    if data.count(around) != 1:
        sys.stderr.write('damage_header: not one copy of the pools in ' + source + '\n')
        return 1
    count = data.find(around) + at
    value = 0
    if less != 'all':
        value = int.from_bytes(around[at:], 'little') - int(less)
    data[count:count + 4] = value.to_bytes(4, 'little')
    write(target, data)
    return 0


def write(target, data):
    with open(target, 'wb') as fh:
        fh.write(data)
    os.chmod(target, 0o755)


def main(argv):
    if argv[0] == '--pool':
        return short_pool(*argv[1:])
    build_id, source, target, field, flip = argv
    abi = image_check.Abi()
    with open(source, 'rb') as fh:
        data = bytearray(fh.read())
    for word in (4, 8):
        fields = {name: (at, size) for name, at, size in abi.layout('kos_image_header', word)}
        first = (abi.constants['KOS_IMAGE_MAGIC'].to_bytes(4, 'little')
                 + abi.constants['KOS_IMAGE_VERSION'].to_bytes(2, 'little')
                 + abi.size('kos_image_header', word).to_bytes(2, 'little')
                 + int(build_id, 16).to_bytes(word, 'little'))
        found = data.find(first)
        if found >= 0:
            at, size = fields[field]
            at += found
            value = int.from_bytes(data[at:at + size], 'little') ^ int(flip, 0)
            data[at:at + size] = value.to_bytes(size, 'little')
            write(target, data)
            return 0
    sys.stderr.write('damage_header: no program header in ' + source + '\n')
    return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[2:]))
