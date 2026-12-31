# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The consoles the suite runs under, one row each: <board>/<program>, `uart` or `usbcon`, then the keys of
# the console task, but the `args` and `watches` of a `uart`, which are the same on every board, and after a ^
# a key of the composition itself.
# console.yaml.in is the composition every row fills.
set(_selftest_console_rows
    "blackpill/uart|devices: [/raw/console]|cores: [0]"
    "esp32-wroom/uart|devices: [/raw/console]|cores: [0]"
    "esp32c6-wroom/uart|devices: [/raw/console]|cores: [0]|^dynamic_devices: [/raw/uart1]"
    "f411disco/uart|devices: [/raw/console]|cores: [0]"
    "frdmk64f/uart|devices: [/raw/console]|accepts: [coarse_gate, device_not_isolated]|cores: [0]"
    "milkv-duo/usbcon|args: [/raw/usb0, /svc/console]|devices: [/raw/usb0]|watches: [/raw/usb0]|accepts: [bus_master]|cores: [0]"
    "milkv-duo/uart|devices: [/raw/console]|cores: [0]"
    "picopi/uart|devices: [/raw/console]|cores: [0]"
    "picopi/usbcon|args: [/raw/usbctrl, /svc/console]|devices: [/raw/usbctrl]|watches: [/raw/usbctrl]|cores: [0]"
    "pizero2350/uart|devices: [/raw/console]|cores: [0]"
    "pizero2350/usbcon|args: [/raw/usbctrl, /svc/console]|devices: [/raw/usbctrl]|watches: [/raw/usbctrl]|cores: [0]"
    "qemu-arm64/uart|devices: [/raw/console]|cores: [0]"
    "qemu-riscv64/uart|devices: [/raw/console]|cores: [0]"
    "rx72m/uart|devices: [/raw/console]|cores: [0]"
    "sim/uart|devices: [/raw/console]"
    "teensy41/usbcon|args: [/raw/usb1, /svc/console]|devices: [/raw/usb1]|watches: [/raw/usb1]|accepts: [bus_master]|cores: [0]|^dma: { /raw/usb1: 2048 }"
    "xmc4800-relax/uart|devices: [/raw/console]|lines: { irq: /raw/console/sr0 }|cores: [0]")
