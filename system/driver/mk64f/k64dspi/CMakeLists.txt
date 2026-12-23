# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# TWO TARGETS OVER ONE ENGINE, and the split is the driver-model ruling.
#
# kickos_spi_k64dspi is the DSPI backend of the SPI class <kickos/driver/spi.h>: the public
# kos_spi_* symbols, for a consumer that owns the DSPI0 window and clocks the bus inline. It is
# one of the two answers system/CMakeLists.txt selects between for this image
# (kickos_select_class_backend). Deliberately NOT a link dependency of the service below, so it
# never enters the shared kickos link group: the selected backend must precede that group on
# the link line, and a group member cannot.
#
# kickos_k64dspi is the SERVICE: the bring-up shim, the endpoint, the driver thread, and its OWN
# private copy of the same engine. An image hosting this service may also hold a consumer that
# reached the public class names through kickos_spi_proxy, and one ELF has one meaning per
# symbol, so the service's four class symbols and the engine's bus mux are RENAMED below. A
# fifth class call that forgets its rename here is reported as a duplicate symbol ONLY where
# another definer of that public name is in the same link; forgetting the rename on ALL FOUR is
# not reported at all, and tests/static/check_class_backend.sh is what catches that. See
# k64dspi.cc.
#
# The DSPI RX-FIFO fill-level read is shared register logic, so both targets link the
# kickos_class_mk64f leaf rather than carrying a local copy. REGDIR puts the board's generated
# board_devices.h on the engine's include path.

kickos_add_driver(spi_k64dspi SOURCES spi_dspi.cc CLASS kickos_class_mk64f REGDIR arch/arm/chip/mk64f)

# No BASE: spi_dspi.cc is base-parameterised across DSPI0/1/2. No line: the pump polls its FIFOs.
# The window grant is inert on coarse-AIPS for the peripheral itself, but it is what authorises the
# driver's kos_periph_enable. START muxes the bus's pins, which takes the pinmux authority.
kickos_add_driver(k64dspi SOURCES k64dspi.cc spi_dspi.cc CLASS kickos_class_mk64f REGDIR arch/arm/chip/mk64f
                  WINDOWS regs BLOCK none BARRIER none
                  POSTURE retain START k64dspi_spi_start CLIENT kickos_spi_proxy SLOTS 4 AUTHORITY pinmux
                  RIGHTS transfer config
                  THREAD service ENTRY bus_thread ARG window WINDOW regs CAPS ep:wait)
target_compile_definitions(kickos_k64dspi PRIVATE
  kos_spi_bus_open=k64dspi_bus_open
  kos_spi_device_open=k64dspi_device_open
  kos_spi_transfer=k64dspi_transfer
  kos_spi_bus_close=k64dspi_bus_close
  k64dspi_bus_mux=k64dspi_service_bus_mux)
