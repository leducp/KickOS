# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The console drivers the suite runs under, one row each: <board>/<driver>, `uart` being the program
# KickOS ships and any other a packaged driver, then the keys of the console task that follow its
# `driver`, and after a ^ a key of the composition itself.
# console.yaml.in is the composition every row fills.
set(_selftest_console_rows
    "blackpill/f4uartirq|devices: [/raw/console]|lines: { global: /raw/console/global }|core: 0"
    "esp32-wroom/lx6uart|devices: [/raw/console]|lines: { irq: /raw/console/irq }|core: 0"
    "esp32c6-wroom/c6uart|devices: [/raw/console]|lines: { irq: /raw/console/irq }|core: 0|^dynamic_devices: [/raw/uart1]"
    "f411disco/f4uartirq|devices: [/raw/console]|lines: { global: /raw/console/global }|core: 0"
    "frdmk64f/k64uartirq|devices: [/raw/console]|accepts: [coarse_gate, device_not_isolated]|lines: { rxtx: /raw/console/rxtx, err: /raw/console/err }|core: 0"
    "milkv-duo/dwusb|devices: [/raw/usb0]|accepts: [bus_master]|lines: { irq: /raw/usb0/irq }|core: 0"
    "milkv-duo/ns16550irq|devices: [/raw/console]|lines: { irq: /raw/console/irq }|core: 0"
    "picopi/pl011uart|devices: [/raw/console]|lines: { irq: /raw/console/irq }|core: 0"
    "picopi/rpusb|devices: [/raw/usbctrl]|lines: { irq: /raw/usbctrl/irq }|core: 0"
    "pizero2350/pl011uart|devices: [/raw/console]|lines: { irq: /raw/console/irq }|core: 0"
    "pizero2350/rpusb|devices: [/raw/usbctrl]|lines: { irq: /raw/usbctrl/irq }|core: 0"
    "qemu-arm64/uart|devices: [/raw/console]|lines: { irq: /raw/console/global }|core: 0"
    "qemu-riscv64/ns16550irq|devices: [/raw/console]|lines: { irq: /raw/console/irq }|core: 0"
    "rx72m/uart|devices: [/raw/console]|lines: { txi: /raw/console/txi, rxi: /raw/console/rxi, eri: /raw/console/eri }|core: 0"
    "sim/uart|devices: [/raw/console]|lines: { tx: /raw/console/tx }"
    "teensy41/rt1062usb|devices: [/raw/usb1]|accepts: [bus_master]|lines: { irq: /raw/usb1/irq }|core: 0"
    "xmc4800-relax/xmcuartirq|devices: [/raw/console]|lines: { irq: /raw/console/sr0 }|core: 0")
