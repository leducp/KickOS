# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# TWO TARGETS OVER ONE ENGINE, and the split is the driver-model ruling.
#
# kickos_spi_xmcssc is the SSC backend of the SPI class <kickos/driver/spi.h>: the public
# kos_spi_* symbols, for a consumer that owns the U0C1 window and clocks the bus inline. It is
# one of the two answers system/CMakeLists.txt selects between for this image
# (kickos_select_class_backend). Deliberately NOT a link dependency of the service below, so it
# never enters the shared kickos link group: the selected backend must precede that group on
# the link line, and a group member cannot.
#
# kickos_xmcssc is the SERVICE: the bring-up shim, the endpoint, the driver thread, and its OWN
# private copy of the same engine. An image hosting this service may also hold a consumer that
# reached the public class names through kickos_spi_proxy, and one ELF has one meaning per
# symbol, so the service's five class symbols are RENAMED below. A sixth class call that
# forgets its rename here is reported as a duplicate symbol ONLY where another definer of that
# public name is in the same link; forgetting the rename on ALL FIVE is not reported at all,
# and tests/static/check_class_backend.sh is what catches that. See xmcssc.cc.
#
# REGDIR carries regs/usic.h (the shared USIC offset + bit-field header): definitions only, no
# code. No class leaf: the SSC engine needs no shared register-logic object.

# front/spi_front.cc is the class's open by name, over the chip's generated board_devices.h.
set(_spi_front "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc")
kickos_add_driver(spi_xmcssc SOURCES spi_usic.cc ${_spi_front} REGDIR arch/arm/chip/xmc4800)

# DEVICE: the tool refuses another device in the window role; U0C0 is the console's. EDGE: the engine W1Cs the receive flags before it acks.
kickos_add_driver(xmcssc SOURCES xmcssc.cc spi_usic.cc ${_spi_front} REGDIR arch/arm/chip/xmc4800
                  DEVICE /raw/usic0/ch1 WINDOWS regs LINES irq:edge BLOCK none BARRIER none
                  POSTURE retain START xmc_spi0_start CLIENT kickos_spi_proxy SLOTS 4
                  RIGHTS transfer config
                  THREAD service ENTRY bus_thread ARG instance WINDOW regs CAPS ep:wait notify:wait irq:wait)
target_compile_definitions(kickos_xmcssc PRIVATE
  kos_spi_bus_open=xmcssc_bus_open
  kos_spi_bus_open_window=xmcssc_bus_open_window
  kos_spi_device_open=xmcssc_device_open
  kos_spi_transfer=xmcssc_transfer
  kos_spi_bus_close=xmcssc_bus_close)
