# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# kickos_simcon: the host sim's console driver, the buffered UART service writing what it is sent to
# host fd 1. It claims no line: the doorbell alone wakes its transmit thread.
#
# The knobs of tests/integration/check_sim_drvdeath.sh. The window and the wedge ones START a
# window thread on the register window the host mapped at boot, which a declaration cannot name and
# which takes the memory authority.
set(_service uart::console_thread)
set(_authority "")
if(KICKOS_SIMCON_IRQ_WEDGE OR KICKOS_SIMCON_WINDOW_THREAD)
  set(_authority AUTHORITY memory)
endif()
if(KICKOS_SIMCON_WINDOW_THREAD AND NOT KICKOS_SIMCON_IRQ_WEDGE)
  set(_service simconsole_service)
endif()
kickos_add_driver(simcon BLOCK ${KICKOS_UART_BLOCK_SIZE} INIT block_init
                  BARRIER 1 READY uart::KOS_UART_READY_OFFSET
                  POSTURE handover CONSOLE EVENTS START simcon_console_start ${_authority}
                  RIGHTS write read control
                  THREAD uartirq PRIORITY 1 ENTRY simconsole_irq ARG block CAPS notify:wait
                  THREAD service ENTRY ${_service} ARG block CAPS ep:wait notify:signal:doorbell)

# The driver ends after it wrote N served lines, 0 serving forever.
if(KICKOS_SIMCON_EXIT_AFTER)
  target_compile_definitions(kickos_simcon PRIVATE KICKOS_SIMCON_EXIT_AFTER=${KICKOS_SIMCON_EXIT_AFTER})
endif()
# The driver dies before it ever receives.
if(KICKOS_SIMCON_DIE_AT_BRINGUP)
  target_compile_definitions(kickos_simcon PRIVATE KICKOS_SIMCON_DIE_AT_BRINGUP=1)
endif()
# A second thread holds the console's register window past the receiver's death. The gate app
# carries the same knob (user/apps/common/drvdeath).
if(KICKOS_SIMCON_WINDOW_THREAD)
  target_compile_definitions(kickos_simcon PRIVATE KICKOS_SIMCON_WINDOW_THREAD=1)
endif()
# A thread takes the register window and never sets the readiness latch the receiver waits on.
if(KICKOS_SIMCON_IRQ_WEDGE)
  target_compile_definitions(kickos_simcon PRIVATE KICKOS_SIMCON_IRQ_WEDGE=1)
endif()
