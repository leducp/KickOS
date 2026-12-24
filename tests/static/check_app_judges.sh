#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Every capture judge (kickos_app_judge) against PLANTED captures: the fixtures in
# tests/integration/app_captures are written by hand from each app's own print statements, or
# recorded on a board where a fixture's own note says so. A judge passes its fixture and refuses
# each damaged copy the table below names, with the token the row names, so no check it holds is
# vacuous and each refusal is the clause the row aims at. A row is
#   <judge>|<fixture>|<CMakeCache line or empty>|<token>|<op>|<literal>|<replacement>[|<op>|<literal>|<replacement>]
# where op `drop` removes every line carrying the literal, `swap` replaces its first occurrence
# on each line, `after` adds the replacement as a line after each line carrying it, `order`
# exchanges the first line carrying the literal with the first line carrying the replacement,
# `cut` removes the last line carrying the literal and every line after it, `last-<op>` applies
# drop, swap or after to the last line carrying the literal alone, `cache` judges the fixture
# whole with the replacement as the cache line instead, `source:<path>` judges it whole over a
# source tree holding only <path>, the replacement added as a line after each line of it
# carrying the literal, and `source-swap:<path>` does the same
# with the literal's first occurrence on each line replaced instead. An edit
# applies to the fixture and its arrival stamps alike; `log-<op>` edits the fixture alone,
# `times-<op>` the stamps alone and `bus-<op>` its record of the bus after the window alone. A second edit applies to the first's result. A judge refuses as `FAIL: <token>: ...` (gate.sh jfail).
# A row whose token is PASS names a damaged copy the judge must pass instead: an edge it accepts.
# <judge> is the script, then `;<arg>` for each argument its kickos_app_judge ARGS pass it, and
# `;@<fitting>` for each bench fitting the rig declares on the board; none declares none.
# Every judge an app CMake or a gate fragment names must have a passing row, and every app a
# board directory builds names a judge or sits on WAIVED. With --listing, every
# (judge, arguments) pair one build's image listing names must have a row.
# A passing judge names each verdict clause a capture does not carry as `NOT EVALUATED: <clause>`,
# and each (judge, arguments) pair's fixture must print exactly the clauses OWED declares for it.
# A judge reads an exit status only through status_clause (tests/lib/gate.sh), which prints that
# line over a capture, so a pair whose path reads one owes it and must have its OWED row.

set -u
. "$(dirname "$0")/../lib/gate.sh"

rc=0

# <board>/<app> per line: a board app judged by no capture.
WAIVED=""

ROWS="tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||word|drop|[f411spi] word 2:|
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||error|swap|rx=0x3c PASS|rx=0x3d FAIL
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||error|after|poking UNGRANTED|[f411spi] UNGRANTED ACCESS DID NOT FAULT
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||loopback-start|drop|starting loopback|
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||loopback|drop|loopback PASS|
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||announce|drop|poking UNGRANTED|
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||announce|order|loopback PASS|poking UNGRANTED
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||killed|drop|=== THREAD FAULT ===|
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||kill-address|swap|ADDR=0x40020400|ADDR=0x40020404
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||kill-address|swap|ADDR=0x40020400|ADDR=0x40020404|after|poking UNGRANTED|  ADDR=0x40020400
tests/integration/check_f411spi.sh;@spi1-loopback|f411spi.capture||panic|swap|PC=0x080002f4|KERNEL PANIC: PC=0x080002f4
tests/integration/check_f411spi.sh|f411spi.capture||announce|drop|poking UNGRANTED|
tests/integration/check_f411spi.sh|f411spi-unwired.capture||word|drop|[f411spi] word 2:|
tests/integration/check_f411spi.sh|f411spi-unwired.capture||word|order|[f411spi] word 1:|[f411spi] word 3:
tests/integration/check_f411spi.sh|f411spi-unwired.capture||loopback-start|drop|starting loopback|
tests/integration/check_f411spi.sh|f411spi-unwired.capture||loopback|drop|loopback FAIL|
tests/integration/check_f411spi.sh|f411spi-unwired.capture||error|after|poking UNGRANTED|[f411spi] UNGRANTED ACCESS DID NOT FAULT
tests/integration/check_f411spi.sh|f411spi-unwired.capture||error|after|[f411spi] word 0:|[f411spi] ERROR: planted rc -1
tests/integration/check_f411spi.sh|f411spi-unwired.capture||error|after|[f411spi] word 1:|[f411spi] TXE timeout on word 2
tests/integration/check_f411spi.sh|f411spi-unwired.capture||announce|drop|poking UNGRANTED|
tests/integration/check_f411spi.sh|f411spi-unwired.capture||announce|order|loopback FAIL|poking UNGRANTED
tests/integration/check_f411spi.sh|f411spi-unwired.capture||killed|drop|=== THREAD FAULT ===|
tests/integration/check_f411spi.sh|f411spi-unwired.capture||kill-address|swap|ADDR=0x40020400|ADDR=0x40020404
tests/integration/check_f411spi.sh|f411spi-unwired.capture||panic|swap|PC=0x080002f4|KERNEL PANIC: PC=0x080002f4
tests/integration/check_k64drv.sh|k64drv.capture||timer-start|drop|counting the 1 kHz LPO|
tests/integration/check_wallclock.sh|wallclock.capture||mark-1|drop|[wallclock] mark 1|
tests/integration/check_wallclock.sh|wallclock.capture||mark-2|drop|[wallclock] mark 2|
tests/integration/check_wallclock.sh|wallclock.capture||mark-2|order|[wallclock] mark 1|[wallclock] mark 2
tests/integration/check_wallclock.sh|wallclock.capture||done|drop|[wallclock] done|
tests/integration/check_wallclock.sh|wallclock.capture||mark-3|drop|[wallclock] mark 3|
tests/integration/check_wallclock.sh|wallclock.capture||set|swap|answered 0,|answered -1,
tests/integration/check_wallclock.sh|wallclock.capture||wall|swap|the wall clock 86401000055575 ns|the wall clock 1000055575 ns
tests/integration/check_wallclock.sh|wallclock.capture||wall|swap|the wall clock 86401000055575 ns|the wall clock 172801000055575 ns
tests/integration/check_wallclock.sh|wallclock.capture||wall|swap|the wall clock 86401000055575 ns|the wall clock 86402000055575 ns
tests/integration/check_wallclock.sh|wallclock.capture||steady|swap|advanced 1000057000 ns over|advanced 86401000057000 ns over
tests/integration/check_wallclock.sh|wallclock.capture||steady|swap|advanced 1000057000 ns over|advanced 999999999 ns over
tests/integration/check_wallclock.sh|wallclock.capture||declared|swap|over a sleep of 1000000000 ns|over a sleep of 1000000001 ns
tests/integration/check_wallclock.sh|wallclock.capture||interval|source:user/apps/common/wallclock/main.cc|auto const from = std::chrono::steady_clock::now();|        kos::print(planted);
tests/integration/check_wallclock.sh|wallclock.capture||panic|after|[wallclock] mark 2|KERNEL PANIC: planted
tests/integration/check_wallclock.sh|wallclock.capture||declared|swap|sleeping 5000000000 ns|sleeping 5000000001 ns
tests/integration/check_wallclock.sh|wallclock.capture||declared|swap|mark 0, sleeping 5000000000|mark 0, sleeping 4000000000
tests/integration/check_wallclock.sh|wallclock.capture||sleep-short|swap|mark 2, the kernel clock advanced 5000039925 ns|mark 2, the kernel clock advanced 4999039925 ns
tests/integration/check_wallclock.sh|wallclock.capture||kernel-long|swap|mark 2, the kernel clock advanced 5000039925 ns|mark 2, the kernel clock advanced 5060000000 ns|swap|19.218760|19.250668
tests/integration/check_wallclock.sh|wallclock.capture||kernel-host|swap|mark 2, the kernel clock advanced 5000039925 ns|mark 2, the kernel clock advanced 5040000000 ns|swap|19.218760|19.200668
tests/integration/check_wallclock.sh|wallclock.capture||interval|source:user/apps/common/wallclock/main.cc|auto const from = kos::now();|        kos::print(planted);
tests/integration/check_wallclock.sh|wallclock.capture||host-time|swap|19.218760|34.218760
tests/integration/check_wallclock.sh|wallclock.capture||host-time|swap|19.218760|16.718760
tests/integration/check_wallclock.sh|wallclock.capture||host-time|swap|19.218760|19.281260
tests/integration/check_wallclock.sh|wallclock.capture||no-times|times-drop|.||times-drop|#|
tests/integration/check_wallclock.sh|wallclock.capture||stamps|times-swap|mark 2, the kernel clock advanced 5000039925 ns|mark 2, the kernel clock advanced 5000039926 ns
tests/integration/check_wallclock.sh|wallclock.capture||stamps|times-drop|[wallclock] mark 0|
tests/integration/check_wallclock.sh|wallclock.capture||stamps|log-drop|[wallclock] mark 0|
tests/integration/check_wallclock.sh|wallclock-nomark0.capture||mark-2|drop|[wallclock] mark 2|
tests/integration/check_wallclock.sh|wallclock-usb.capture||no-banner|drop|   KickOS 0.5.1  -  microkernel RTOS|
tests/integration/check_wallclock.sh|wallclock-usb.capture||mark-2|drop|[wallclock] mark 2|
tests/integration/check_wallclock.sh|wallclock-nomark0.capture||host-time|swap|11.222058|11.272058
tests/integration/check_k64drv.sh|k64drv.capture||tick|drop|[k64drv] tick 7|
tests/integration/check_k64drv.sh|k64drv.capture||tick|swap|[k64drv] tick 2|[k64drv] tick 22
tests/integration/check_k64drv.sh|k64drv.capture||tick|order|[k64drv] tick 4|[k64drv] tick 5
tests/integration/check_k64drv.sh|k64drv.capture||slot-read|drop|a thread holding no window|
tests/integration/check_k64drv.sh|k64drv.capture||done|drop|[k64drv] done|
tests/integration/check_k64drv.sh|k64drv.capture||fault|after|[k64drv] tick 10|=== THREAD FAULT === thread 'k64read' killed, system continues
tests/integration/check_k64drv.sh|k64drv.capture||error|after|[k64drv] tick 3|[k64drv] ERROR: planted rc -1
tests/integration/check_k64drv.sh|k64drv.capture||panic|after|[k64drv] done|KERNEL PANIC: planted
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||start|drop|START privileged retune harness|
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||line|swap|[clockretune] spin MAX:|[ck.u.spin MAX:
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||line|swap|both retunes|both ret.nes
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||line|drop|[clockretune] spin MAX:|
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||line|after|[clockretune] spin MAX:|planted
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||line|drop|clock retune test done|
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||monotonic|swap|MONOTONIC OK: no backward step, no phantom jump|MONOTONIC FAIL: backward step across retune
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||rate|swap|after set(LOW): cpu_clock_hz = 20971520|after set(LOW): cpu_clock_hz = 120000000
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||rate|swap|after set(MAX): cpu_clock_hz = 120000000|after set(MAX): cpu_clock_hz = 20971520
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||ratio|swap|x100 = 57|x100 = 37
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||ratio|swap|x100 = 57|x100 = 59
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||sleep|swap|LOW measured 200|LOW measured 199
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||sleep|swap|LOW measured 200|LOW measured 211
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||panic|after|clock retune test done|KERNEL PANIC: planted
tests/integration/check_clockretune.sh|clockretune-frdmk64f.capture||fault|after|clock retune test done|=== THREAD FAULT === thread 'main' killed, system continues
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||ctor-line|drop|pre-publish ctor line|
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||driver-up|drop|[k64uartirq] device up|
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||main-line|drop|post-publish line|
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||main-line|order|[k64uartirq] device up|post-publish line
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||main-line|order|pre-publish ctor line|post-publish line
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||worker-line|drop|[worker] line 3|
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||worker-line|order|[worker] line 1|[worker] line 2
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||worker-done|drop|[worker] done|
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||error|after|[worker] line 1|[uartconsole] ERROR: planted
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||panic|after|[worker] done|KERNEL PANIC: planted
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f.capture||verdict|cache||UARTCONSOLE_SCRAMBLE_TEST:BOOL=ON
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f-scramble.capture|UARTCONSOLE_SCRAMBLE_TEST:BOOL=ON|verdict|drop|KERNEL PANIC|
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f-scramble.capture|UARTCONSOLE_SCRAMBLE_TEST:BOOL=ON|driver-up|drop|[k64uartirq] device up|
tests/integration/check_uartconsole.sh;[k64uartirq] device up (IRQ TX/RX)|uartconsole-frdmk64f-scramble.capture|UARTCONSOLE_SCRAMBLE_TEST:BOOL=ON|panic|cache||UARTCONSOLE_SCRAMBLE_TEST:BOOL=OFF
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|driver-up|drop|SPI service up|
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|case|drop|zero-tx loopback: PASS|
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|error|swap|single-byte loopback: PASS|single-byte loopback: FAIL (rc=-5)
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|case|swap|single-byte loopback: PASS|single-byte loopback: MISMATCH
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|case|order|single-byte loopback: PASS|zero-tx loopback: PASS
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|loopback|drop|loopback PASS (the SPI|
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|panic|after|loopback PASS (the SPI|KERNEL PANIC: planted
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|byte-test|cache||K64DSPI_LOOPBACK:BOOL=OFF
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||byte-test|drop|BYTE_TEST PASS|
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||device-open|drop|device open rc=|
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||case|cache||K64DSPI_LOOPBACK:BOOL=ON
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||posture|cache||KICKOS_SPI_LOCAL_ENGINE:BOOL=ON
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||error|swap|BYTE_TEST PASS: ESC SPI link OK (read 0x87654321)|BYTE_TEST FAIL: a transfer failed
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||byte-test|swap|BYTE_TEST PASS: ESC SPI link OK (read 0x87654321)|BYTE_TEST MISMATCH: no valid signature
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||xfer|swap|0x87654321 (xfer OK)|(xfer ERR rc=-5)
tests/integration/check_k64dspi.sh|k64dspi-lan9252.capture||device-open|drop|device open rc=|
tests/integration/check_k64dspi.sh|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|driver-up|drop|SPI service up|
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||byte-test|drop|BYTE_TEST attempt 1:|
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||byte-test|drop|BYTE_TEST MISMATCH|
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||byte-test|order|BYTE_TEST attempt 1:|BYTE_TEST MISMATCH
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||device-open|drop|device open rc=|
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||transfer|drop|[k64dspi] transfer rc=4 (want 4)|
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||halted|swap|halted transfer rc=-5 (want -5)|halted transfer rc=200 (want -5)
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||recovered|drop|transfer after the halt|
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||slowest|swap|slowest-pair transfer rc=2 (want 2)|slowest-pair transfer rc=-5 (want 2)
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||close|drop|bus close rc=0|
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||error|after|slowest pair at|[k64dspi] ERROR: planted rc -1
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||open|after|reads MCR|[k64dspi] the probe read MCR=0x80000000: the slot stayed open
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||killed|drop|thread 'k64dprb' killed|
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||kill-address|swap|ADDR=0x4002c000|ADDR=0x4002c004
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||death-announce|drop|the holder ended; a task holding no window|
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||verdict|drop|PASS: the probe after|
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||panic|after|PASS: the probe after|KERNEL PANIC: planted
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||transfer|drop|[k64dspi] transfer rc=4 (want 4)|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||halted|swap|halted transfer rc=-5 (want -5)|halted transfer rc=200 (want -5)
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||recovered|drop|transfer after the halt|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||slowest|swap|slowest-pair transfer rc=2 (want 2)|slowest-pair transfer rc=-5 (want 2)
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||close|drop|bus close rc=0|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||error|after|slowest pair at|[k64dspi] ERROR: planted rc -1
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||open|after|reads MCR|[k64dspi] the probe read MCR=0x80000000: the slot stayed open
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||killed|drop|thread 'k64dprb' killed|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||kill-address|swap|ADDR=0x4002c000|ADDR=0x4002c004
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||death-announce|drop|the holder ended; a task holding no window|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||verdict|drop|PASS: the probe after|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||panic|after|PASS: the probe after|KERNEL PANIC: planted
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||reopen|drop|transfer after the reopen|
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||returns|drop|the holder returns with the bus open|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||announce|drop|after the close, a thread holding no window|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||killed|drop|thread 'k64cprb' killed|
tests/integration/check_k64dspi_witness.sh;close|k64dspi_close.capture||killed|after|after the close, a thread holding no window|[k64dspi] the holder outlived its probe
tests/integration/check_k64dspi_witness.sh;death|k64dspi_death.capture||error|after|the holder returns with the bus open|[k64dspi] FAIL: the holder did not end within 30 s
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||driver-up|drop|SPI service up|
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||error|after|BYTE_TEST attempt 2:|[k64dspi] ERROR: planted
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||panic|after|BYTE_TEST MISMATCH|KERNEL PANIC: planted
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||xfer|swap|0x0 (xfer OK)|(xfer ERR rc=-5)
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||error|swap|0x0 (xfer OK)|(xfer ERR rc=-5)|swap|BYTE_TEST MISMATCH: no valid signature; check CS (D9/PTC4), baud/mode, or shield seating|BYTE_TEST FAIL: a transfer failed
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||error|swap|BYTE_TEST MISMATCH|BYTE_TEST FAIL
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||device-open|swap|rc=0 achieved=10000000 Hz|rc=-16 achieved=0 Hz
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||posture|cache||KICKOS_SPI_LOCAL_ENGINE:BOOL=ON
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|case|drop|zero-tx loopback: MISMATCH|
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|case|drop|device open: PASS|
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|error|swap|device open: PASS|device open: FAIL (rc=-16)
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|device-open|swap|rc=0 achieved=1000000 Hz|rc=-16 achieved=0 Hz
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|error|swap|single-byte loopback: MISMATCH|single-byte loopback: FAIL (rc=-5)
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|error|swap|loopback: MISMATCH|loopback: FAIL (rc=-5)|swap|loopback MISMATCH (every transfer completed, rx != tx)|loopback FAIL (see per-case lines above)
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|loopback|drop|loopback MISMATCH (every|
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|error|after|zero-tx loopback: MISMATCH|[k64dspi] ERROR: planted
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|panic|after|loopback MISMATCH (every|KERNEL PANIC: planted
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|verdict|swap|: MISMATCH|: PASS
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|verdict|swap|loopback MISMATCH (every transfer completed, rx != tx)|loopback PASS (the SPI bus echoes tx == rx)
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|verdict|swap|zero-tx loopback: MISMATCH|zero-tx loopback: PASS|after|loopback MISMATCH (every|[k64dspi] loopback PASS (the SPI bus echoes tx == rx)
tests/integration/check_k64dspi.sh|k64dspi-loopback-unwired.capture|K64DSPI_LOOPBACK:BOOL=ON|case|after|single-byte loopback: MISMATCH|[k64dspi] single-byte loopback: PASS
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|verdict|after|loopback PASS (the SPI|[k64dspi] loopback MISMATCH (every transfer completed, rx != tx)
tests/integration/check_k64dspi.sh;@dspi0-loopback|k64dspi-loopback.capture|K64DSPI_LOOPBACK:BOOL=ON|case|after|zero-tx loopback: PASS|[k64dspi] zero-tx loopback: MISMATCH
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||verdict|drop|BYTE_TEST attempt 8:|
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||verdict|swap|attempt 3: 0x0 (xfer OK)|attempt 3: 0x87654321 (xfer OK)
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||verdict|swap|BYTE_TEST MISMATCH: no valid signature; check CS (D9/PTC4), baud/mode, or shield seating|BYTE_TEST PASS: ESC SPI link OK (read 0x87654321)
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||verdict|swap|attempt 8: 0x0 (xfer OK)|attempt 8: 0x87654321 (xfer OK)
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||verdict|order|BYTE_TEST attempt 1:|BYTE_TEST attempt 2:
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||verdict|after|BYTE_TEST attempt 8:|[k64dspi] BYTE_TEST attempt 9: 0x0 (xfer OK)
tests/integration/check_k64dspi.sh|k64dspi-lan9252-unwired.capture||verdict|after|BYTE_TEST MISMATCH|[k64dspi] LAN9252 BYTE_TEST PASS: ESC SPI link OK (read 0x87654321)
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||verdict|after|BYTE_TEST attempt 1:|[k64dspi] BYTE_TEST attempt 2: 0x0 (xfer OK)
tests/integration/check_k64dspi.sh;@lan9252|k64dspi-lan9252.capture||verdict|swap|attempt 1: 0x87654321 (xfer OK)|attempt 1: 0x0 (xfer OK)
tests/integration/check_rxdrv.sh|rxdrv.capture||mux|swap|general I/O rc 0|general I/O rc -16
tests/integration/check_rxdrv.sh|rxdrv.capture||console-pin|drop|refused (-KOS_EACCES)|
tests/integration/check_rxdrv.sh|rxdrv.capture||no-select|drop|PMR without PSEL|
tests/integration/check_rxdrv.sh|rxdrv.capture||analog|drop|pinmux P80 ASEL|
tests/integration/check_rxdrv.sh|rxdrv.capture||holder|drop|PASS periph_enable holder|
tests/integration/check_rxdrv.sh|rxdrv.capture||error|swap|PASS periph_enable holder|FAIL periph_enable holder
tests/integration/check_rxdrv.sh|rxdrv.capture||blink-start|drop|blinking LED6|
tests/integration/check_rxdrv.sh|rxdrv.capture||blink|drop|PASS (pad tracked|
tests/integration/check_rxdrv.sh|rxdrv.capture||non-holder|drop|periph_enable non-holder|
tests/integration/check_rxdrv.sh|rxdrv.capture||non-holder|order|PASS (pad tracked|periph_enable non-holder
tests/integration/check_rxdrv.sh|rxdrv.capture||announce|drop|poking UNGRANTED|
tests/integration/check_rxdrv.sh|rxdrv.capture||killed|swap|thread 'rxpoke'|thread 'rxdrv'
tests/integration/check_rxdrv.sh|rxdrv.capture||kill-address|swap|ADDR=0x8c199|ADDR=0x8c068
tests/integration/check_rxdrv.sh|rxdrv.capture||error|after|poking UNGRANTED|[rxdrv] UNGRANTED ACCESS DID NOT FAULT (MPU not enforcing)
tests/integration/check_rxdrv.sh|rxdrv.capture||panic|after|ADDR=0x8c199|KERNEL PANIC: planted
tests/integration/check_rxirq.sh|rxirq.capture||mux|swap|input rc 0 (want 0)|input rc -16 (want 0)
tests/integration/check_rxirq.sh|rxirq.capture||claim|swap|line 79 rc 0 (want 0)|line 79 rc -1 (want 0)
tests/integration/check_rxirq.sh|rxirq.capture||claim|order|[rxirq] pinmux P07|[rxirq] claim line
tests/integration/check_rxirq.sh|rxirq.capture||cycle|cut|[rxirq] cycle 3:|
tests/integration/check_rxirq.sh|rxirq.capture||cycle|swap|cycle 4: pad 0/1,|cycle 4: pad 0/1;
tests/integration/check_rxirq.sh|rxirq.capture||pad|swap|cycle 1: pad 0/1|cycle 1: pad 1/1
tests/integration/check_rxirq.sh|rxirq.capture||wake|swap|cycle 2: pad 0/1, low woke rc 0|cycle 2: pad 0/1, low woke rc -110
tests/integration/check_rxirq.sh|rxirq.capture||wake|swap|cycle 3: pad 0/1, low woke rc 0 bits 0x1|cycle 3: pad 0/1, low woke rc 0 bits 0x0
tests/integration/check_rxirq.sh|rxirq.capture||quiet|swap|0x1, high rc -110|0x1, high rc 0
tests/integration/check_rxirq.sh|rxirq.capture||pass|order|[rxirq] cycle 5:|[rxirq] PASS
tests/integration/check_rxirq.sh|rxirq.capture||pass|drop|[rxirq] PASS|
tests/integration/check_rxirq.sh|rxirq.capture||error|after|[rxirq] cycle 5:|[rxirq] FAIL
tests/integration/check_rxirq.sh|rxirq.capture||panic|after|[rxirq] cycle 2:|KERNEL PANIC: planted
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||open|swap|open rc 0|open rc -11
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||open|swap|with 4 lines|with 0 lines
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||error|after|open rc 0|[i2cscan] ERROR: 0x50 rc -11
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||format|after|open rc 0|[i2cscan] 0x%02x present
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||count|drop|0 devices|
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||pass|drop|[i2cscan] PASS|
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||pass|order|0 devices|[i2cscan] PASS
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||fault|after|[i2cscan] PASS|=== THREAD FAULT === thread 'main' killed, system continues
tests/integration/check_i2cscan.sh|i2cscan-rx72m.capture||panic|after|open rc 0|KERNEL PANIC: planted
tests/integration/check_c6blink.sh|c6blink.capture||holder|swap|holder rc 0 (want 0)|holder rc -1 (want 0)
tests/integration/check_c6blink.sh|c6blink.capture||blink-start|drop|blinking GPIO10|
tests/integration/check_c6blink.sh|c6blink.capture||blink|drop|PASS (pad tracked|
tests/integration/check_c6blink.sh|c6blink.capture||error|swap|[c6blink] blink 4 pad=1/1|[c6blink] FAIL blink 4 pad=1/0
tests/integration/check_c6blink.sh|c6blink.capture||cpu-gpio|drop|out-sel 28 rc|
tests/integration/check_c6blink.sh|c6blink.capture||error|swap|PASS pinmux out-sel 35 rc -22|FAIL pinmux out-sel 35 rc 0
tests/integration/check_c6blink.sh|c6blink.capture||foreign-signal|drop|out-sel 9 rc|
tests/integration/check_c6blink.sh|c6blink.capture||no-signal|drop|no out-sel rc|
tests/integration/check_c6blink.sh|c6blink.capture||non-holder|drop|periph_enable non-holder|
tests/integration/check_c6blink.sh|c6blink.capture||non-holder|order|no out-sel rc|periph_enable non-holder
tests/integration/check_c6blink.sh|c6blink.capture||cpu-gpio|order|PASS (pad tracked|out-sel 28 rc
tests/integration/check_c6blink.sh|c6blink.capture||announce|drop|poking UNGRANTED|
tests/integration/check_c6blink.sh|c6blink.capture||killed|swap|thread 'c6poke'|thread 'c6blink'
tests/integration/check_c6blink.sh|c6blink.capture||kill-address|swap|ADDR=0x6009157c|ADDR=0x60091040
tests/integration/check_c6blink.sh|c6blink.capture||panic|after|ADDR=0x6009157c|=== RISC-V TRAP ===
tests/integration/check_c6txidle.sh|c6txidle.capture||tail|swap|<<<TXIDLE-END>>>|<<<TXIDLE-END>>
tests/integration/check_c6txidle.sh|c6txidle.capture||tail|swap|<<<TXIDLE-END>>>|<<<TXIDLE-END>>~
tests/integration/check_c6txidle.sh|c6txidle.capture||tail|drop|[c6txidle] TAIL|
tests/integration/check_c6txidle.sh|c6txidle.capture||timing|drop|flush held|
tests/integration/check_c6txidle.sh|c6txidle.capture||timing|order|[c6txidle] TAIL|[c6txidle] frame
tests/integration/check_c6txidle.sh|c6txidle.capture||state|drop|ST_UTX_OUT 2|
tests/integration/check_c6txidle.sh|c6txidle.capture||verdict|drop|PASS the flush|
tests/integration/check_c6txidle.sh|c6txidle.capture||verdict|after|ST_UTX_OUT 2|[c6txidle] FAIL the flush returned before the last frame could finish
tests/integration/check_c6txidle.sh|c6txidle.capture||error|after|[c6txidle] TAIL|[c6txidle] ERROR: the console FIFO never stayed empty
tests/integration/check_c6txidle.sh|c6txidle.capture||panic|after|PASS the flush|KERNEL PANIC: planted
tests/integration/check_xmccshold.sh|xmccshold.capture||error|swap|FEM=1: MSLS edges = 2 : PASS|FEM=1: MSLS edges = 8 : FAIL
tests/integration/check_xmccshold.sh|xmccshold.capture||fault|after|FEM=0: MSLS edges|=== THREAD FAULT === thread 'xmccshold' killed, system continues
tests/integration/check_xmccshold.sh|xmccshold.capture||fem1-run|drop|run 1 FEM=1|
tests/integration/check_xmccshold.sh|xmccshold.capture||fem1-verdict|drop|FEM=1: MSLS edges|
tests/integration/check_xmccshold.sh|xmccshold.capture||fem1-verdict|order|run 1 FEM=1|run 2 FEM=0
tests/integration/check_xmccshold.sh|xmccshold.capture||fem0-run|drop|run 2 FEM=0|
tests/integration/check_xmccshold.sh|xmccshold.capture||verdict|drop|VERDICT: hardware|
tests/integration/check_xmccshold.sh|xmccshold.capture||panic|after|VERDICT: hardware|KERNEL PANIC: planted
tests/integration/check_pvprobe.sh|pvprobe.capture||error|after|probe up (granted|[pvprobe] ERROR: planted
tests/integration/check_pvprobe.sh|pvprobe.capture||probe-up|drop|probe up (granted|
tests/integration/check_pvprobe.sh|pvprobe.capture||seam-b|drop|seam BRG: rc=0 wrote=0x2aa0000|
tests/integration/check_pvprobe.sh|pvprobe.capture||pv-landed|swap|FDR[PV]: post=0x2aa DROPPED (post == pre)|FDR[PV]: post=0x155 LANDED (post == written)
tests/integration/check_pvprobe.sh|pvprobe.capture||pv-landed|swap|BRG[PV]: post=0x2aa0000 DROPPED (post == pre)|BRG[PV]: post=0x1550000 LANDED (post == written)
tests/integration/check_pvprobe.sh|pvprobe.capture||pv-landed|swap|CCR[PV]: post=0x4000 DROPPED (post == pre)|CCR[PV]: post=0xc001 LANDED (post == written)
tests/integration/check_pvprobe.sh|pvprobe.capture||pv-dropped|drop|BRG[PV]: post=|
tests/integration/check_pvprobe.sh|pvprobe.capture||sctr-landed|swap|post=0x7070101 LANDED (post == written)|post=0x3030100 DROPPED (post == pre)
tests/integration/check_pvprobe.sh|pvprobe.capture||seam-a|swap|wrote=0x155 read=0x155 exact|wrote=0x155 read=0x154 DIFF (reserved/read-only bits)
tests/integration/check_pvprobe.sh|pvprobe.capture||mask|swap|post=0xc001 unchanged|post=0xc000 CHANGED (value was not refused whole)
tests/integration/check_pvprobe.sh|pvprobe.capture||mask|drop|mask refusal:|
tests/integration/check_pvprobe.sh|pvprobe.capture||refusals|swap|off-allowlist rc=-1 (|off-allowlist rc=0 (
tests/integration/check_pvprobe.sh|pvprobe.capture||refusals|swap|unheld-window rc=-9|unheld-window rc=0
tests/integration/check_pvprobe.sh|pvprobe.capture||refusals|order|mask refusal:|refusals: off-allowlist
tests/integration/check_pvprobe.sh|pvprobe.capture||in-reset|swap|U1C0 in reset: rc=-5|U1C0 in reset: rc=0
tests/integration/check_pvprobe.sh|pvprobe.capture||in-reset|drop|U1C0 in reset:|
tests/integration/check_pvprobe.sh|pvprobe.capture||enabled|swap|seam U1C0 FDR: rc=0 wrote=0x155 read=0x155 exact|seam U1C0 FDR: rc=0 wrote=0x155 read=0x0 DIFF (reserved/read-only bits)
tests/integration/check_pvprobe.sh|pvprobe.capture||announce|drop|poking UNGRANTED|
tests/integration/check_pvprobe.sh|pvprobe.capture||killed|drop|=== THREAD FAULT ===|
tests/integration/check_pvprobe.sh|pvprobe.capture||kill-address|swap|ADDR=0x50004648|ADDR=0x50004640
tests/integration/check_pvprobe.sh|pvprobe.capture||kill-address|swap|ADDR=0x50004648|ADDR=0x50004640|after|poking UNGRANTED|  ADDR=0x50004648
tests/integration/check_pvprobe.sh|pvprobe.capture||panic|after|ADDR=0x50004648|KERNEL PANIC: planted
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||error|after|[worker] line 2|[uartconsole] ERROR: planted
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||ctor-line|drop|pre-publish ctor line|
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||driver-up|drop|[xmcuartirq] device up|
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||main-line|drop|post-publish line|
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||main-line|order|[xmcuartirq] device up|post-publish line
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||main-line|order|pre-publish ctor line|post-publish line
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||worker-line|drop|[worker] line 3|
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||worker-done|drop|[worker] done|
tests/integration/check_uartconsole.sh;[xmcuartirq] device up (IRQ TX)|uartconsole-xmc4800-relax.capture||panic|after|[worker] done|KERNEL PANIC: planted
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||error|after|[worker] line 2|[uartconsole] ERROR: planted
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||ctor-line|drop|pre-publish ctor line|
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||driver-up|drop|[pl011uart] device up|
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||main-line|drop|post-publish line|
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||main-line|order|[pl011uart] device up|post-publish line
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||main-line|order|pre-publish ctor line|post-publish line
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||worker-line|drop|[worker] line 3|
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||worker-done|drop|[worker] done|
tests/integration/check_uartconsole.sh;[pl011uart] device up (IRQ TX/RX)|uartconsole-picopi.capture||panic|after|[worker] done|KERNEL PANIC: planted
tests/integration/check_conreclaim.sh|conreclaim.capture||driver-up|drop|[testusic] driver up|
tests/integration/check_conreclaim.sh|conreclaim.capture||writer|drop|writing through the test console driver|
tests/integration/check_conreclaim.sh|conreclaim.capture||writer|order|[testusic] driver up|[conreclaim] writing through
tests/integration/check_conreclaim.sh|conreclaim.capture||scramble|drop|scrambling the channel|
tests/integration/check_conreclaim.sh|conreclaim.capture||verdict|drop|KERNEL PANIC|
tests/integration/check_conreclaim.sh|conreclaim.capture||verdict|swap|KERNEL PANIC: [conreclaim] PASS|[conreclaim] PASS
tests/integration/check_conreclaim.sh|conreclaim.capture||error|after|writing through the test console driver|[conreclaim] ERROR: the scramble request was answered -38, status 0
tests/integration/check_conreclaim.sh|conreclaim.capture||error|after|[testusic] driver up|[testusic] ERROR: channel open refused
tests/integration/check_xmcssc.sh|xmcssc.capture||bus-open|drop|bus open: PASS|
tests/integration/check_xmcssc.sh|xmcssc.capture||error|swap|zero-tx loopback: PASS|zero-tx loopback: FAIL
tests/integration/check_xmcssc.sh|xmcssc.capture||case|drop|multi-byte loopback: PASS|
tests/integration/check_xmcssc.sh|xmcssc.capture||case|order|single-byte loopback: PASS|zero-tx loopback: PASS
tests/integration/check_xmcssc.sh|xmcssc.capture||loopback|drop|loopback PASS (the SSC|
tests/integration/check_xmcssc.sh|xmcssc.capture||panic|after|loopback PASS (the SSC|KERNEL PANIC: planted
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||case|drop|holder opens its slot 0|
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||case|drop|holder transfers on its slot 0|
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||case|drop|intruder opens its slot 1|
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||error|swap|intruder opens its slot 1: PASS|intruder opens its slot 1: FAIL
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||refused|swap|holder's slot 0: PASS (rc=-13)|holder's slot 0: PASS (rc=-22)
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||refused-xfer|drop|refused a transfer on slot 0|
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||refused-xfer|order|refused a transfer on slot 0|refused the holder's slot 0
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||verdict|drop|[xmcslots] PASS|
tests/integration/check_spi_slots.sh;xmcslots|xmcssc_slots.capture||panic|after|[xmcslots] PASS|KERNEL PANIC: planted
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||case|drop|holder opens its slot 0|
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||case|drop|holder transfers on its slot 0|
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||case|drop|intruder opens its slot 1|
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||error|swap|intruder opens its slot 1: PASS|intruder opens its slot 1: FAIL
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||refused|swap|holder's slot 0: PASS (rc=-13)|holder's slot 0: PASS (rc=-22)
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||refused-xfer|drop|refused a transfer on slot 0|
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||refused-xfer|order|refused a transfer on slot 0|refused the holder's slot 0
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||verdict|drop|[k64slots] PASS|
tests/integration/check_spi_slots.sh;k64slots|k64dspi_slots.capture||panic|after|[k64slots] PASS|KERNEL PANIC: planted
tests/integration/check_inprstorm.sh|inprstorm.capture||root-up|drop|MARKER: root up|
tests/integration/check_inprstorm.sh|inprstorm.capture||reroute|drop|rerouting INPR|
tests/integration/check_inprstorm.sh|inprstorm.capture||reroute|order|rerouting INPR|MARKER: root up
tests/integration/check_inprstorm.sh|inprstorm.capture||no-fifo|after|rerouting INPR|[inprstorm] CCFG.TB=0: TX FIFO absent, vector unavailable
tests/integration/check_inprstorm.sh|inprstorm.capture||heartbeat-1|drop|[inprstorm] heartbeat |
tests/integration/check_inprstorm.sh|inprstorm.capture||heartbeat-2|drop|[inprstorm] heartbeat 7||drop|[inprstorm] heartbeat 8|
tests/integration/check_inprstorm.sh|inprstorm.capture||panic|after|rerouting INPR|KERNEL PANIC: planted
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||load|drop|load:0x40833000|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||load|swap|load:0x40833000|load:0x4083d000
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||load|drop|load:0x40800000|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||lp-rtc|drop|# c6amp: LP RTC|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||clock|drop|ampping: gate: node 0 runs at|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||clock|swap|node 0 runs at 160000000 Hz|node 0 runs at 120000000 Hz
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||clock|swap|node 0 runs at 160000000 Hz|node 0 runs at 40000000 Hz
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||clock|swap|node 0 runs at 160000000 Hz|node 0 runs at 80000000 Hz
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||clock|swap|node 0 runs at 160000000 Hz|node 0 runs at 1600000000 Hz
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||clock|swap|node 1 at 20000000 Hz|node 1 at 16000000 Hz
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||clock|swap|node 1 at 20000000 Hz|node 1 at 0 Hz
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||alive|swap|2 of 2 node app(s)|1 of 2 node app(s)
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||relay|drop|ampping: node 1 serves port 3|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||relay|swap|ampping: node 1 serves|ampping: nodampping: node 1 serves
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||gate|swap|node 1 read 0x2206072 from its timg1|node 1 read 0x0 from its timg1
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||memory|drop|ampping: gate: node 1 stored|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||memory|swap|node 0 reads 0x600df00d there|node 0 reads 0xbadc0de5 there
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||memory|swap|to 0x408194c8,|to 0x408194cc,
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||memory|swap|to 0x408194c8,|to 0x40850000,|swap|word at 0x408194c8|word at 0x40850000
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||memory|swap|to 0x408194c8,|to 0x40833000,|swap|word at 0x408194c8|word at 0x40833000
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||PASS|swap|0x408194c8|0x40832ffc|swap|0x408194c8|0x40832ffc
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||apm|drop|KickOS: APM HP_APM_M2|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||apm|swap|refused master 1 mode|refused master 16 mode
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||apm|swap|at 0x408194c8, status|at 0x408194cc, status
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||apm|swap|status 0x00000001|status 0x00000002
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||apm|swap|: node 1 stop requested|: reported
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||apm|swap|KickOS: APM HP_APM_M2|KickOS: APM HP_APM_M1
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||apm|swap|refused master 1 mode 2|refused master 1 mode 4
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||stopped|drop|ampping: gate: node 1's count|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||stopped|swap|then 6 200 ms|then 206 200 ms
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||stopped|swap|count read 6, then 6|count read 3, then 3
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||epipe|drop|ampping: gate: node 0's call parked|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||epipe|swap|ended rc -32,|ended rc -110,
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||epipe|swap|ended rc -32,|ended rc 4,
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||epipe|swap|after the stop rc -32|after the stop rc 4
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||call|drop|ampping: node 0 calls node 1 port 3|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||round|drop|  ping 3 -> pong 4|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||served|swap|its own record says 4|its own record says 3
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||done|drop|ampping: node 0 done|
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||panic|after|ampping: node 0 done|KERNEL PANIC: planted
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||panic|after|ampping: node 0 done|=== RISC-V TRAP ===
tests/integration/check_c6_amp_capture.sh;0x40800000;0x40833000|ampping-c6.capture||fault|after|ampping: node 0 done|=== THREAD FAULT === thread 'ampping' killed, system continues
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||readback|drop|# accessctrl: 0xa0|
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||readback|swap|# accessctrl: 0xa0 = 0x9c|# accessctrl: 0xa0 = 0xbc
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||banners|after|# accessctrl: 0xa0|   KickOS 0.5.1  -  microkernel RTOS
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||gate|drop|ampping: gate: node 0 read 0x11|
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||relay|drop|ampping: node 1 serves port 3|
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||relay|swap|ampping: node 1 serves|ampping: nodampping: node 1 serves
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||gate|swap|read 0x11 from its uart0|read 0x11 from its uart0, node 1's kernel's read of it took a fault
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||fault|after|ampping: node 0 done|=== THREAD FAULT === thread 'ampping' killed, system continues
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||alive|swap|2 of 2 node app(s)|1 of 2 node app(s)
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||call|drop|ampping: node 0 calls node 1 port 3|
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||round|drop|  ping 2 -> pong 3|
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||served|swap|its own record says 4|its own record says 3
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||done|drop|ampping: node 0 done|
tests/integration/check_pizero_amp_gate.sh|ampping-pizero.capture||panic|after|ampping: node 0 done|KERNEL PANIC: planted
tests/integration/check_system_default.sh;sysdefault: main returns 3;3|sysdefault.capture||line|drop|sysdefault: main returns 3|
tests/integration/check_system_default.sh;sysdefault: main returns 3;3|sysdefault.capture||line|swap|main returns 3|main returns 4
tests/integration/check_system_default.sh;sysdefault: main returns 3;3|sysdefault.capture||panic|after|sysdefault: main returns 3|KERNEL PANIC: planted
tests/integration/check_system_default.sh;sysdefault: main returns 3;3|sysdefault.capture||fault|after|sysdefault: main returns 3|=== THREAD FAULT === thread 'main' killed, system continues
tests/integration/check_qemu_hello.sh|hello.capture||rounds|drop|pong 3|
tests/integration/check_qemu_hello.sh|hello.capture||rounds|drop|ping 3|
tests/integration/check_qemu_hello.sh|hello.capture||cpu|swap|cpu     rxv3|cpu     unknown
tests/integration/check_qemu_hello.sh|hello.capture||cpu|drop|   cpu |
tests/integration/check_qemu_hello.sh|hello.capture||panic|after|pong 4|KERNEL PANIC: planted
tests/integration/check_stress.sh|stress.capture||start|drop|stress: scheduler|
tests/integration/check_stress.sh|stress.capture||skip|swap|STRESS PASS|STRESS SKIP (board thread pool too small)
tests/integration/check_stress.sh|stress.capture||error|after|stress: runnable|STRESS FAIL
tests/integration/check_stress.sh|stress.capture||verdict|drop|STRESS PASS|
tests/integration/check_stress.sh|stress.capture||panic|after|STRESS PASS|KERNEL PANIC: planted
tests/integration/check_qemu_tlsprobe.sh|tlsprobe.capture||error|after|[tlsprobe] w1 |[tlsprobe] FAIL w1 read its peer's value
tests/integration/check_restartwit.sh|restartwit.capture||pristine|after|[restartwit] pristine start|[restartwit] FAIL a start read data its image does not hold
tests/integration/check_restartwit.sh|restartwit.capture||starts|drop|[restartwit] pristine start|
tests/integration/check_restartwit.sh|restartwit.capture||ended|drop|[restartwit] the witness ended twice|
tests/integration/check_restartwit.sh|restartwit.capture||panic|after|[restartwit] the witness ended twice|KERNEL PANIC: planted
tests/integration/check_qemu_tlsprobe.sh|tlsprobe.capture||verdict|drop|[tlsprobe] PASS|
tests/integration/check_qemu_tlsprobe.sh|tlsprobe.capture||panic|after|[tlsprobe] PASS|KERNEL PANIC: planted
tests/integration/check_qemu_tlsprobe.sh|tlsprobe.capture||peer|drop|[tlsprobe] peer PASS|
tests/integration/check_qemu_tlsprobe.sh|tlsprobe.capture||peer|swap|peer PASS|peer FAIL: template missing in the peer's entry thread
tests/integration/check_qemu_tlsprobe.sh;--image=tlsprobe_wide|tlsprobe.capture||verdict|drop|[tlsprobe] PASS|
tests/integration/check_qemu_tlsprobe.sh;--image=tlsprobe_wide|tlsprobe.capture||banner|after|   cpu     rxv3|   app     tlsprobe 0.5.1
tests/integration/check_svcfp.sh|svcfp.capture||verdict|drop|[svcfp] PASS|
tests/integration/check_svcfp.sh|svcfp.capture||error|after|[svcfp] PASS|[svcfp] CORRUPTED: plain syscall: FPSCR 0x63c0009f came back 0x0
tests/integration/check_svcfp.sh|svcfp.capture||error|swap|[svcfp] PASS: s0-s15 and FPSCR survived a refused register call and a plain syscall|[svcfp] ERROR: plain syscall: the FPSCR mark did not take, so nothing here was witnessed
tests/integration/check_svcfp.sh|svcfp.capture||panic|after|[svcfp] PASS|KERNEL PANIC: planted
tests/integration/check_qemu_cxxtest.sh|cxxtest.capture||error|swap|PASS: typeid|FAIL: typeid
tests/integration/check_qemu_cxxtest.sh|cxxtest.capture||verdict|drop|ALL PASS|
tests/integration/check_qemu_cxxtest.sh|cxxtest.capture||panic|after|ALL PASS|KERNEL PANIC: planted
tests/integration/check_qemu_cxxtest.sh|cxxtest.capture||arm|drop|PASS: a detached thread that starts and detaches threads keeps its own record|
tests/integration/check_qemu_cxxtest.sh|cxxtest.capture||arm|drop|PASS: exception caught by exact type|
tests/integration/check_qemu_cxxtest.sh|cxxtest.capture||arm|drop|PASS: getentropy refuses with ENOSYS|
tests/integration/check_mutexbench.sh|mutexbench.capture||load|drop|mutexbench: load:|
tests/integration/check_mutexbench.sh|mutexbench.capture||done|drop|mutexbench: done|
tests/integration/check_mutexbench.sh|mutexbench.capture||refused|after|  sem-handoff:|  sem-wake-crowd: FAIL (a thread main's budget seats was refused)
tests/integration/check_mutexbench.sh|mutexbench.capture||panic|after|mutexbench: done|KERNEL PANIC: planted
tests/integration/check_mutexbench.sh|mutexbench.capture||handoff|swap|load: 5 threads|load: 2 threads
tests/integration/check_mutexbench.sh|mutexbench.capture||mutex-handoff|drop|  mutex-handoff-round:|
tests/integration/check_mutexbench.sh|mutexbench.capture||sem-handoff|drop|  sem-handoff-round:|
tests/integration/check_mutexbench.sh|mutexbench.capture||mutex-handoff-loaded|swap|1 pairs parked]|2 pairs parked]
tests/integration/check_mutexbench.sh|mutexbench.capture||mutex-handoff-loaded|swap|1 load pairs|0 load pairs
tests/integration/check_mutexbench.sh|mutexbench.capture||mutex-handoff-window|swap|SKIP (no address spaces)|SKIP (planted)
tests/integration/check_mutexbench.sh|mutexbench.capture||mutex-handoff-window|swap|SKIP (no address spaces)|SKIP (no block or no peer program)
tests/integration/check_mutexbench.sh;aspace|mutexbench-mmu.capture||mutex-handoff-window|swap|mutex-handoff-window-round: 100949 ns/round  (1000 rounds / 100 ms) [one core; 1 pairs parked; 95 of 96 ranges taken]|mutex-handoff-window: SKIP (no address spaces)
tests/integration/check_mutexbench.sh;aspace|mutexbench-mmu.capture||mutex-handoff-window|swap|mutex-handoff-window-round: 100949 ns/round  (1000 rounds / 100 ms) [one core; 1 pairs parked; 95 of 96 ranges taken]|mutex-handoff-window: SKIP (no block or no peer program)
tests/integration/check_mutexbench.sh;aspace|mutexbench-mmu.capture||mutex-handoff-window|swap|1 pairs parked; 95 of 96|2 pairs parked; 95 of 96
tests/integration/check_mutexbench.sh|mutexbench-small-heap.capture||crowd|swap|sem-wake-crowd: SKIP (no heap for the samples, 4000 bytes)|sem-wake-crowd: SKIP (the clock steps 10000 us)
tests/integration/check_mutexbench.sh|mutexbench-small-heap.capture||crowd|swap|   heap    1 KiB available|   heap    64 KiB available
tests/integration/check_mutexbench.sh|mutexbench-small-heap.capture||crowd|drop|   heap    1 KiB available|
tests/integration/check_mutexbench.sh|mutexbench-small-heap.capture||crowd|swap|sem-wake-crowd: SKIP (no heap for the samples, 4000 bytes)|sem-wake-crowd: SKIP (no heap for the samples, 1000 bytes)
tests/integration/check_mutexbench.sh|mutexbench.capture||crowd|swap|[2 waiters parked|[1 waiters parked
tests/integration/check_mutexbench.sh|mutexbench.capture||crowd|swap|a crowd of 2|a crowd of 0
tests/integration/check_mutexbench.sh|mutexbench.capture||crowd|swap|sem-wake-crowd: 1900/2300/4100 ns  (p50/p99/max, n=200) [2 waiters parked, one woken]|sem-wake-crowd: SKIP (the clock steps 1000 us)
tests/integration/check_mutexbench.sh|mutexbench.capture||crowd|swap|sem-wake-crowd: 1900/2300/4100 ns  (p50/p99/max, n=200) [2 waiters parked, one woken]|sem-wake-crowd: SKIP (no heap for the samples, 4000 bytes)
tests/integration/check_userbench.sh|userbench.capture||header|drop|microbenchmark: switch, IPC, spawn and wake costs|
tests/integration/check_userbench.sh|userbench.capture||clock|drop|cpu clock:|
tests/integration/check_userbench.sh|userbench.capture||posture|drop|bench: posture:|
tests/integration/check_userbench.sh|userbench.capture||posture|swap|clock fine|clock coarse
tests/integration/check_userbench.sh|userbench.capture||posture|swap|aspace yes|aspace maybe
tests/integration/check_userbench.sh|userbench.capture||done|drop|bench: done|
tests/integration/check_userbench.sh|userbench.capture||refused|after|  reach-lost:|  walk: FAIL (1 odd returns)
tests/integration/check_userbench.sh|userbench.capture||refused|swap|  e2e-local: 20399/27622/2315224 ns  (p50/p99/max, n=1000) [tare 60 ns]|  e2e-local: FAIL (no wake after 12 samples)
tests/integration/check_userbench.sh|userbench.capture||refused|after|  w4-push:|  push-probe: STALL round=3/200 (hog 1 never ran)
tests/integration/check_userbench.sh|userbench.capture||panic|after|bench: done|KERNEL PANIC: planted
tests/integration/check_userbench.sh|userbench.capture||callreply|drop|  call/reply: 64 B|
tests/integration/check_userbench.sh|userbench.capture||callreply|last-drop|[generic path]|
tests/integration/check_userbench.sh|userbench.capture||callreply|drop|D1 donates]|
tests/integration/check_userbench.sh|userbench.capture||throughput|last-drop|  throughput:|
tests/integration/check_userbench.sh|userbench.capture||walk|drop|  reach-lost:|
tests/integration/check_userbench.sh|userbench.capture||walk|swap|  owner-exit: 6387|  owner-exit: SKIP (main's threads seat no waiter)
tests/integration/check_userbench.sh|userbench.capture||walk|swap|(k=0 2786 ns|(k=1 2786 ns
tests/integration/check_userbench.sh|userbench.capture||walk|swap|k=3 8125 ns, k=5 10180 ns|k=0 8125 ns, k=0 10180 ns
tests/integration/check_userbench.sh|userbench-average.capture||walk|swap|k=2 3532 ns|k=0 3532 ns
tests/integration/check_userbench.sh|userbench.capture||walk|swap|median of 16)|mean of 16)
tests/integration/check_userbench.sh|userbench.capture||e2e|drop|  e2e-local:|
tests/integration/check_userbench.sh|userbench.capture||e2e|swap|  e2e-local: 20399/27622/2315224 ns  (p50/p99/max, n=1000)|  e2e-local: 20399 ns avg  (n=1000)
tests/integration/check_userbench.sh|userbench.capture||xcore|drop|  xcore-wake 0-1:|
tests/integration/check_userbench.sh|userbench.capture||xcore|swap|cores 2,|cores 3,|swap|# smp sched: 2|# smp sched: 3
tests/integration/check_userbench.sh|userbench.capture||workload|drop|  w4-reseat:|
tests/integration/check_userbench.sh|userbench.capture||workload|drop|  w2:|
tests/integration/check_userbench.sh|userbench.capture||vec|drop|  switch-vec:|
tests/integration/check_userbench.sh;flash|userbench-c6.capture||flash|drop|  flash text:|
tests/integration/check_userbench.sh;flash|userbench-c6.capture||flash|swap|hit 100 ns, miss 4099 ns|hit 100 ns, miss 100 ns
tests/integration/check_userbench.sh;flash|userbench-c6.capture||flash|swap|hit 100 ns, miss 4099 ns|hit 100 ns, miss 399 ns
tests/integration/check_userbench.sh;flash|userbench-c6.capture||posture|swap|flash yes|flash no
tests/integration/check_userbench.sh|userbench.capture||posture|swap|cores 2,|cores 1,
tests/integration/check_userbench.sh|userbench.capture||posture|drop|# smp sched:|
tests/integration/check_userbench.sh|userbench.capture||posture|swap|aspace yes|aspace no
tests/integration/check_userbench.sh|userbench.capture||posture|drop|   mmu     enforce|
tests/integration/check_userbench.sh|userbench.capture||posture|swap|vector yes|vector no
tests/integration/check_userbench.sh|userbench.capture||posture|swap|flash no|flash yes
tests/integration/check_userbench.sh|userbench.capture||posture|drop|   arch    |
tests/integration/check_userbench.sh|userbench-average.capture||posture|swap|cores 1,|cores 2,
tests/integration/check_userbench.sh|userbench-average.capture||posture|swap|vector no|vector yes
tests/integration/check_userbench.sh|userbench.capture||xtask|drop|  xtask ping-pong:|
tests/integration/check_userbench.sh|userbench.capture||xtask|swap|  xtask call/reply: 16 B  73226 ns|  xtask call/reply: SKIP (task pool too small)
tests/integration/check_userbench.sh|userbench.capture||spawn|swap|spawn/exit: task 335747 ns|spawn/exit: task SKIP (refused after 3 reps)
tests/integration/check_userbench.sh|userbench-average.capture||walk|swap|  owner-exit: 750|  owner-exit: SKIP (main's threads seat no waiter)
tests/integration/check_userbench.sh|userbench-average.capture||walk|swap|mean of 16)|median of 16)
tests/integration/check_userbench.sh|userbench-average.capture||walk|drop|  word-wake:|
tests/integration/check_userbench.sh|userbench-average.capture||e2e|swap|  e2e-local: 8399 ns avg  (n=1000)|  e2e-local: 8399/8400/8500 ns  (p50/p99/max, n=1000)
tests/integration/check_userbench.sh|userbench-average.capture||done|drop|bench: done|
tests/integration/check_qemu_cxxterm.sh|cxxterm.capture||throw|drop|cxxterm: throwing|
tests/integration/check_qemu_cxxterm.sh|cxxterm.capture||returned|after|cxxterm: throwing|cxxterm: returned
tests/integration/check_qemu_cxxterm.sh|cxxterm.capture||terminate|swap|[St13runtime_error]|[St9exception]
tests/integration/check_qemu_cxxterm.sh|cxxterm.capture||terminate|drop|terminate: uncaught|
tests/integration/check_qemu_cxxterm.sh|cxxterm.capture||panic|after|terminate: uncaught|KERNEL PANIC: planted
tests/integration/check_qemu_cxxterm.sh;--orphan|cxxterm-orphan.capture||throw|drop|cxxterm: locking|
tests/integration/check_qemu_cxxterm.sh;--orphan|cxxterm-orphan.capture||returned|after|cxxterm: locking|cxxterm: returned from a refused lock
tests/integration/check_qemu_cxxterm.sh;--orphan|cxxterm-orphan.capture||terminate|swap|[St12system_error]|[St9exception]
tests/integration/check_qemu_cxxterm.sh;--orphan|cxxterm-orphan.capture||terminate|drop|terminate: uncaught|
tests/integration/check_qemu_cxxterm.sh;--orphan|cxxterm-orphan.capture||panic|after|terminate: uncaught|KERNEL PANIC: planted
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||sibling|drop|cxxterm: sibling running|
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||throw|drop|cxxterm: worker throwing|
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||returned|after|cxxterm: worker throwing|cxxterm: worker returned from an uncaught throw
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||terminate|swap|[St13runtime_error]|[St9exception]
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||terminate|drop|terminate: uncaught|
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||scope|after|cxxterm: worker throwing|cxxterm: the peer task still runs after its worker's uncaught throw
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||status|swap|status 134|status 1
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||status|drop|the peer task is dead|
tests/integration/check_qemu_cxxterm.sh;--worker|cxxterm-worker.capture||panic|after|terminate: uncaught|KERNEL PANIC: planted
tests/integration/check_libcrace.sh|libcrace.capture||start|drop|libcrace: 4 workers|
tests/integration/check_libcrace.sh|libcrace.capture||stdout|drop|libcrace: main's stdout is buffered|
tests/integration/check_libcrace.sh|libcrace-unbuffered.capture||stdout|drop|libcrace: main's stdout is unbuffered|
tests/integration/check_libcrace.sh|libcrace.capture||malloc-kill|drop|killed waiting for malloc|
tests/integration/check_libcrace.sh|libcrace.capture||libc-kill|drop|holding stdout's lock handed|
tests/integration/check_libcrace.sh|libcrace.capture||malloc-reask|drop|asked again at the kernel|
tests/integration/check_libcrace.sh|libcrace.capture||malloc-reask|swap|asked again at the kernel and ended there|took the lock freed under it
tests/integration/check_libcrace.sh|libcrace.capture||malloc-release|drop|killed while running released malloc|
tests/integration/check_libcrace.sh|libcrace.capture||malloc-release|swap|released malloc, and its taker's task lived|died holding malloc, and its taker's task ended
tests/integration/check_libcrace.sh|libcrace.capture||getenv-kill|drop|getenv with a kill pending took|
tests/integration/check_libcrace.sh|libcrace.capture||getenv-kill|swap|took the free libc lock with no entry|died at the libc lock
tests/integration/check_libcrace.sh|libcrace.capture||malloc-dead|drop|dead malloc holder arms did not run|
tests/integration/check_libcrace.sh|libcrace.capture||malloc-dead|cache||KICKOS_LIBCRACE_DEAD_ARMS:INTERNAL=1
tests/integration/check_libcrace.sh|libcrace.capture||malloc-wait|drop|a printf completed while malloc|
tests/integration/check_libcrace.sh|libcrace.capture||malloc-wait|swap|a printf completed while malloc was held|a printf waited behind the malloc lock
tests/integration/check_libcrace.sh|libcrace.capture||heap-end|drop|heap ran out at its end|
tests/integration/check_libcrace.sh|libcrace.capture||fclose-walk|drop|fclose and fflush(NULL) raced|
tests/integration/check_libcrace.sh|libcrace.capture||freopen-walk|drop|a failing freopen and a walk|
tests/integration/check_libcrace.sh|libcrace.capture||exit-handler|drop|an exit handler took a lock|
tests/integration/check_libcrace.sh|libcrace.capture||exit-handler|swap|an exit handler took a lock its holder kept while it registered a handler|an exit handler waited behind the atexit lock
tests/integration/check_libcrace.sh|libcrace.capture||heap-end|swap|ran out at its end|ran out 120 B short of its 4096 B
tests/integration/check_libcrace.sh|libcrace.capture||torn|swap|w1 i1 iiii|w1 i1 iiij
tests/integration/check_libcrace.sh|libcrace.capture||torn|swap|w2 i0 o|w2 i0libcrace w1 i0 o
tests/integration/check_libcrace.sh|libcrace.capture||torn|swap|libcrace w2 i0 o|libclibcrace w2 i0 o
tests/integration/check_libcrace.sh|libcrace.capture||duplicated|after|libcrace w0 i1 |libcrace w0 i1 bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
tests/integration/check_libcrace.sh|libcrace.capture||lost|drop|libcrace w3 i1 |
tests/integration/check_libcrace.sh|libcrace.capture||lost|drop|libcrace w2 done|
tests/integration/check_libcrace.sh|libcrace.capture||heap|swap|w3 done torn=0|w3 done torn=1
tests/integration/check_libcrace.sh|libcrace.capture||raced|swap|w2 done torn=0 raced=1|w2 done torn=0 raced=0
tests/integration/check_libcrace.sh|libcrace.capture||overlap|drop|libcrace w2 began|
tests/integration/check_libcrace.sh|libcrace.capture||overlap|after|libcrace w0 done|libcrace w2 began
tests/integration/check_libcrace.sh|libcrace.capture||done|drop|libcrace: all workers done|
tests/integration/check_libcrace.sh|libcrace.capture||panic|after|libcrace w0 done|KERNEL PANIC: planted
tests/integration/check_libcrace.sh|libcrace-dead.capture|KICKOS_LIBCRACE_DEAD_ARMS:INTERNAL=1|malloc-dead|drop|from a dead holder ended its task|
tests/integration/check_libcrace.sh|libcrace-dead.capture|KICKOS_LIBCRACE_DEAD_ARMS:INTERNAL=1|malloc-dead|swap|from a dead holder ended its task|from a dead holder did not end its task
tests/integration/check_libcrace.sh|libcrace-dead.capture|KICKOS_LIBCRACE_DEAD_ARMS:INTERNAL=1|malloc-unwatched|drop|died in unwatched ended the next taker|
tests/integration/check_libcrace.sh|libcrace-dead.capture|KICKOS_LIBCRACE_DEAD_ARMS:INTERNAL=1|malloc-unwatched|swap|unwatched ended the next taker's task|unwatched let the next taker run
tests/integration/check_libcrace.sh|libcrace-dead.capture|KICKOS_LIBCRACE_DEAD_ARMS:INTERNAL=1|malloc-dead|cache||KICKOS_LIBCRACE_DEAD_ARMS:INTERNAL=0
tests/integration/check_libcrace.sh|libcrace-unbuffered.capture||heap|swap|w3 done torn=0|w3 done torn=1
tests/integration/check_libcrace.sh|libcrace-unbuffered.capture||lost|drop|libcrace w2 done|
tests/integration/check_libcrace.sh|libcrace-unbuffered.capture||raced|swap|w2 done torn=0 raced=1|w2 done torn=0 raced=0
tests/integration/check_libcrace.sh|libcrace-unbuffered.capture||overlap|after|libcrace w0 done|libcrace w2 began
tests/integration/check_libcrace.sh|libcrace-unbuffered.capture||lost|swap|w3 done torn=0|w3 done tolibcrace w1 i3 rn=0
tests/integration/check_libcrace.sh|libcrace-unbuffered.capture||torn|swap|libcrace: main's stdout is unbuffered|libcrace: main's stdout is buffered
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||start|drop|libc_death: start|
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||spawn|after|libc_death: start|libc_death: the victim was refused
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||printed|after|libc_death: start|libc_death: the victim printed
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||parked|after|libc_death: start|libc_death: the victim never died inside printf
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||victim|drop|holding stdout's lock|
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||steal|after|holding stdout's lock|libc_death: the next taker of stdout's lock went on
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||steal|swap|printf holding stdout's lock|setenv holding the environment's lock|after|holding the environment's lock|libc_death: the next taker of the environment's lock went on
tests/integration/check_libc_death.sh;thread-kill|libc_death.capture||panic|after|holding stdout's lock|KERNEL PANIC: planted
tests/integration/check_libc_death.sh;panic|libc_death-panic.capture||victim|drop|holding stdout's lock|
tests/integration/check_libc_death.sh;panic|libc_death-panic.capture||steal|after|holding stdout's lock|libc_death: the next taker of stdout's lock went on
tests/integration/check_libc_death.sh;panic|libc_death-panic.capture||killed|drop|=== XTENSA EXCEPTION|
tests/integration/check_libc_exit.sh;--atexit|libc_exit.capture||spawn|after|regression|worker spawn refused
tests/integration/check_libc_exit.sh;--atexit|libc_exit.capture||worker|drop|worker: exit()|
tests/integration/check_libc_exit.sh;--atexit|libc_exit.capture||survived|after|worker: exit()|main: survived the worker
tests/integration/check_libc_exit.sh;--atexit|libc_exit.capture||unflushed|drop|worker: buffered|
tests/integration/check_libc_exit.sh;--atexit|libc_exit.capture||atexit|drop|main: atexit handler|
tests/integration/check_libc_exit.sh;--atexit|libc_exit.capture||atexit|order|worker: exit()|main: atexit handler
tests/integration/check_libc_exit.sh;--atexit|libc_exit.capture||panic|after|main: atexit handler|KERNEL PANIC: planted
tests/integration/check_libc_exit.sh;--abort|libc_exit-abort.capture||spawn|after|regression|worker spawn refused
tests/integration/check_libc_exit.sh;--abort|libc_exit-abort.capture||worker|drop|worker: abort()|
tests/integration/check_libc_exit.sh;--abort|libc_exit-abort.capture||survived|after|worker: abort()|main: survived the worker
tests/integration/check_libc_exit.sh;--abort|libc_exit-abort.capture||handlers|after|worker: abort()|main: atexit handler
tests/integration/check_libc_exit.sh;--abort|libc_exit-abort.capture||flushed|after|worker: abort()|worker: buffered
tests/integration/check_libc_exit.sh;--abort|libc_exit-abort.capture||panic|after|worker: abort()|KERNEL PANIC: planted
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||main-start|drop|libcmix main: start|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||peer-start|drop|libcmix peer: start|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||main-profile|swap|libcmix main: profile full|libcmix main: profile nano
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||peer-profile|swap|libcmix peer: profile nano|libcmix peer: profile full
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||main-ok-printf|drop|libcmix main: ok printf|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||peer-ok-malloc|drop|libcmix peer: ok malloc|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||main-ok-file_lock|drop|libcmix main: ok file_lock|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||main-ok-profile|drop|libcmix main: ok profile|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||peer-ok-thread|drop|libcmix peer: ok thread|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||peer-thread-profile|swap|libcmix peer: thread profile nano|libcmix peer: thread profile full
tests/integration/check_libcmix.sh;--main;nano;--peer;full|libcmix-nano.capture||main-thread-profile|swap|libcmix main: thread profile nano|libcmix main: thread profile full
tests/integration/check_libcmix.sh;--main;nano;--peer;full|libcmix-nano.capture||peer-ok-profile|drop|libcmix peer: ok profile|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||arm|after|libcmix peer: ok malloc|libcmix peer: FAIL file_lock
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||peer-done|drop|libcmix peer: done|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||peer-destructor|order|libcmix peer: static destructor|libcmix peer: done
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||main-atexit|drop|libcmix main: atexit|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||peer-exit|drop|libcmix main: ok peer_exit|
tests/integration/check_libcmix.sh;--main;full;--peer;nano|libcmix.capture||panic|after|libcmix main: done|KERNEL PANIC: planted
tests/integration/check_libcmix.sh;--main;nano;--peer;full|libcmix-nano.capture||main-profile|swap|libcmix main: profile nano|libcmix main: profile full
tests/integration/check_libcmix.sh;--main;nano;--peer;full|libcmix-nano.capture||peer-profile|swap|libcmix peer: profile full|libcmix peer: profile nano
tests/integration/check_libcmix.sh;--main;nano;--peer;full|libcmix-nano.capture||peer-ok-file_lock|drop|libcmix peer: ok file_lock|
tests/integration/check_uatomic.sh|uatomic.capture||start|drop|uatomic: 3 workers, quantum|
tests/integration/check_uatomic.sh|uatomic.capture||rounds|drop|uatomic: worker 1 ran|
tests/integration/check_uatomic.sh|uatomic.capture||interleaved|swap|rounds, interleaved 1373 times|rounds, interleaved 0 times
tests/integration/check_uatomic.sh|uatomic.capture||int|swap|uatomic: ok int 70656|uatomic: ok int 70657
tests/integration/check_uatomic.sh|uatomic.capture||int|swap|worker 0 ran 23552 rounds|worker 0 ran 23553 rounds
tests/integration/check_uatomic.sh|uatomic.capture||byte|swap|uatomic: ok byte 0|uatomic: ok byte 1
tests/integration/check_uatomic.sh|uatomic.capture||half|swap|uatomic: ok half 60416|uatomic: ok half 60417
tests/integration/check_uatomic.sh|uatomic.capture||done|drop|uatomic: done|
tests/integration/check_uatomic.sh|uatomic.capture||arm|after|uatomic: ok int 70656|uatomic: FAIL byte 1, want 0
tests/integration/check_uatomic.sh|uatomic.capture||panic|after|uatomic: done|KERNEL PANIC: planted
tests/integration/check_slaypeer.sh|slaypeer.capture||setup|after|slay rc: 0|[slaypeer] ERROR: planted
tests/integration/check_slaypeer.sh|slaypeer.capture||kept|after|slay rc: 0|[slaypeer] SLAYPEER FAIL: planted
tests/integration/check_slaypeer.sh|slaypeer.capture||rc|swap|slay rc: 0|slay rc: -110
tests/integration/check_slaypeer.sh|slaypeer.capture||pass|drop|SLAYPEER PASS|
tests/integration/check_slaypeer.sh|slaypeer.capture||panic|after|SLAYPEER PASS|KERNEL PANIC: planted
tests/integration/check_chaincheck.sh;int|chaincheck.capture||arm|drop|[chaincheck] ok - printf %hd negative|
tests/integration/check_chaincheck.sh;int|chaincheck.capture||arm|after|[chaincheck] ok - printf %lx|[chaincheck] ok - printf %f 1
tests/integration/check_chaincheck.sh;int|chaincheck.capture||error|swap|ok - i32 sub to negative|FAIL - i32 sub to negative: got -0xb want -0xc
tests/integration/check_chaincheck.sh;int|chaincheck.capture||verdict|drop|[chaincheck] PASS|
tests/integration/check_chaincheck.sh;int|chaincheck.capture||verdict|swap|PASS (126 arms)|PASS (125 arms)
tests/integration/check_chaincheck.sh;int|chaincheck.capture||panic|after|[chaincheck] PASS|KERNEL PANIC: planted
tests/integration/check_chaincheck.sh;int|chaincheck.capture||arm|source:user/apps/common/chaincheck/main.c|    ck_i64(\"i32 add to max\"|    ck_i64(\"planted arm\", 0, 0);
tests/integration/check_chaincheck.sh;int|chaincheck.capture||source|source:user/apps/common/chaincheck/main.c|    ck_i64(\"i32 add to max\"|    ck_i64(\"i32 sub to negative\", 0, 0);
tests/integration/check_chaincheck.sh;int|chaincheck.capture||source|source:user/apps/common/chaincheck/main.c|    ck_i64(\"i32 add to max\"|    ck_i64(name, 0, 0);
tests/integration/check_chaincheck.sh;int|chaincheck.capture||source|source:user/apps/common/chaincheck/main.c|static void arith32(void)|#if PLANTED
tests/integration/check_chaincheck.sh;int|chaincheck.capture||arm|source-swap:user/apps/common/chaincheck/main.c|\"i32 add to max\"|\"i32 add up to max\"
tests/integration/check_chaincheck.sh;core|chaincheck-core.capture||arm|drop|[chaincheck] ok - strlen|
tests/integration/check_chaincheck.sh;core|chaincheck-core.capture||arm|after|[chaincheck] ok - strlen|[chaincheck] ok - printf %d
tests/integration/check_chaincheck.sh;core|chaincheck-core.capture||error|swap|ok - i32 sub to negative|FAIL - i32 sub to negative: got -0xb want -0xc
tests/integration/check_chaincheck.sh;core|chaincheck-core.capture||verdict|swap|PASS (87 arms)|PASS (86 arms)
tests/integration/check_chaincheck.sh;print|chaincheck-print.capture||arm|drop|[chaincheck] ok - printf %hd negative|
tests/integration/check_chaincheck.sh;print|chaincheck-print.capture||arm|after|[chaincheck] ok - printf %lx|[chaincheck] ok - strlen
tests/integration/check_chaincheck.sh;print|chaincheck-print.capture||error|swap|ok - printf %hd negative|FAIL - printf %hd negative: got [1] want [-1]
tests/integration/check_chaincheck.sh;print|chaincheck-print.capture||verdict|swap|PASS (39 arms)|PASS (38 arms)
tests/integration/check_chaincheck.sh;float|chaincheck-float.capture||arm|drop|[chaincheck] ok - u64 to f64 max|
tests/integration/check_chaincheck.sh;float|chaincheck-float.capture||arm|after|[chaincheck] ok - copysign 1 -0|[chaincheck] ok - printf %f 1
tests/integration/check_chaincheck.sh;float|chaincheck-float.capture||error|swap|ok - u64 to f64 max|FAIL - u64 to f64 max: got 0x43f0000000000000 want 0x43efffffffffffff
tests/integration/check_chaincheck.sh;float|chaincheck-float.capture||verdict|swap|PASS (134 arms)|PASS (126 arms)
tests/integration/check_chaincheck.sh;float|chaincheck-float.capture||source|source:user/apps/common/chaincheck/main.c|static void libm(void)|#if CHAINCHECK_FULL
tests/integration/check_chaincheck.sh;full|chaincheck-full.capture||arm|drop|[chaincheck] ok - printf %zu|
tests/integration/check_chaincheck.sh;full|chaincheck-full.capture||arm|after|[chaincheck] ok - printf %a 0.1|[chaincheck] ok - u64 to f64 max
tests/integration/check_chaincheck.sh;full|chaincheck-full.capture||error|swap|ok - printf %zu|FAIL - printf %zu: got [zu] want [12345]
tests/integration/check_chaincheck.sh;full|chaincheck-full.capture||verdict|swap|PASS (49 arms)|PASS (48 arms)
tests/integration/check_chaincheck.sh;full|chaincheck-full.capture||panic|after|[chaincheck] PASS|KERNEL PANIC: planted
tests/integration/check_app_arms.sh;rootauth;4|rootauth.capture||error|after|[rootauth] ok - declared KOS_AUTH_MEMORY|[rootauth] ERROR: planted
tests/integration/check_app_arms.sh;rootauth;4|rootauth.capture||arms|drop|[rootauth] ok - main narrowed|
tests/integration/check_app_arms.sh;rootauth;4|rootauth.capture||verdict|swap|PASS (4 arms)|PASS (3 arms)
tests/integration/check_app_arms.sh;rootauth;4|rootauth.capture||verdict|drop|[rootauth] PASS|
tests/integration/check_app_arms.sh;rootauth;4|rootauth.capture||panic|after|[rootauth] PASS|KERNEL PANIC: planted
tests/integration/check_qemu_fp.sh|fp_switch.capture||error|after|FP OK: 10 rounds|  FP FAIL: s20 = 7, expected 20 (round 11)
tests/integration/check_qemu_fp.sh|fp_switch.capture||verdict|drop|FP OK:|
tests/integration/check_qemu_fp.sh|fp_switch.capture||panic|after|FP OK: 20 rounds|KERNEL PANIC: planted
tests/integration/check_trapnest.sh;576;292|trapnest.capture||error|after|worker parks sp|[trapnest] ERROR: ticker spawn refused
tests/integration/check_trapnest.sh;576;292|trapnest.capture||worker|drop|[trapnest] worker done|
tests/integration/check_trapnest.sh;576;292|trapnest.capture||join|drop|main ran after the worker|
tests/integration/check_trapnest.sh;576;292|trapnest.capture||band|drop|[trapnest] main band intact|
tests/integration/check_trapnest.sh;576;292|trapnest.capture||band|drop|[trapnest] ticker band intact|
tests/integration/check_trapnest.sh;576;292|trapnest.capture||band|swap|worker band intact: 0 of 292 words written below the parked sp|worker band CORRUPTED: 3 of 292 words written below the parked sp, the lowest 600 bytes above the band's base
tests/integration/check_trapnest.sh;576;292|trapnest.capture||band|swap|main band intact: 0 of 292|main band intact: 0 of 291
tests/integration/check_trapnest.sh;576;292|trapnest.capture||panic|after|main ran after the worker|KERNEL PANIC: planted
tests/integration/check_gpioblink.sh|gpioblink.capture||start|drop|driving port|
tests/integration/check_gpioblink.sh|gpioblink.capture||error|after|driving port|[gpioblink] ERROR: pinmux rc -1, window /raw/port/5
tests/integration/check_gpioblink.sh|gpioblink.capture||function|drop|is refused|
tests/integration/check_gpioblink.sh|gpioblink.capture||error|swap|a function the pin has not is refused|ERROR: a function the pin has not answered rc 0
tests/integration/check_gpioblink.sh|gpioblink.capture||cycle|swap|cycle 4 led=1 readback=1|cycle 4 led=1 readback=0
tests/integration/check_gpioblink.sh|gpioblink.capture||cycle|drop|cycle 9 |
tests/integration/check_gpioblink.sh|gpioblink.capture||verdict|swap|PASS (10 cycles, readback ok)|FAIL (readback did not track the drive)
tests/integration/check_gpioblink.sh|gpioblink.capture||verdict|drop|[gpioblink] PASS|
tests/integration/check_gpioblink.sh|gpioblink.capture||fault|after|[gpioblink] PASS|=== THREAD FAULT === thread 'gpioblink' killed, system continues
tests/integration/check_gpioblink.sh|gpioblink.capture||panic|after|[gpioblink] PASS|KERNEL PANIC: planted
tests/integration/check_specfault.sh|specfault.capture||announce|drop|[specfault] reading|
tests/integration/check_specfault.sh|specfault.capture||error|after|[specfault] reading|[specfault] ERROR: read was permitted (wrap not no-access?)
tests/integration/check_specfault.sh|specfault.capture||fault|drop|=== THREAD FAULT|
tests/integration/check_specfault.sh|specfault.capture||address|swap|ADDR=0x60800000|ADDR=0x60800004
tests/integration/check_specfault.sh|specfault.capture||address|drop|ADDR=|
tests/integration/check_specfault.sh|specfault.capture||address|swap|reading 0x60800000|reading 0x60800004
tests/integration/check_specfault.sh|specfault.capture||order|order|[specfault] reading|=== THREAD FAULT
tests/integration/check_specfault.sh|specfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|swap|PC=0x10010d64|PC=0x10010d66
tests/integration/check_specfault.sh|specfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|drop|  PC=0x|
tests/integration/check_specfault.sh|specfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|site|swap|by the load at|by the access at
tests/integration/check_specfault.sh|specfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|swap|by the load at 0x10010d65|by the load at 0x10010d69
tests/integration/check_specfault.sh|specfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|cache||KICKOS_ARCH:STRING=armv7m
tests/integration/check_specfault.sh|specfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|fault|drop|=== THREAD FAULT|
tests/integration/check_codewindow.sh;below|codewindow-below.capture||error|after|[codewindow] fetching|[codewindow] ERROR: the fetch was permitted
tests/integration/check_codewindow.sh;below|codewindow-below.capture||words|drop|first and last words read|
tests/integration/check_codewindow.sh;below|codewindow-below.capture||announce|drop|[codewindow] fetching|
tests/integration/check_codewindow.sh;below|codewindow-below.capture||announce|drop|[codewindow] window|
tests/integration/check_codewindow.sh;below|codewindow-below.capture||fetch|swap|fetching 0x4081026c|fetching 0x40810268
tests/integration/check_codewindow.sh;below|codewindow-below.capture||killed|drop|=== THREAD FAULT ===|
tests/integration/check_codewindow.sh;below|codewindow-below.capture||kill-address|swap|ADDR=0x4081026c|ADDR=0x40810268
tests/integration/check_codewindow.sh;below|codewindow-below.capture||kill-address|drop|ADDR=|
tests/integration/check_codewindow.sh;below|codewindow-below.capture||panic|after|ADDR=0x4081026c|KERNEL PANIC: planted
tests/integration/check_codewindow.sh;past|codewindow-past.capture||error|after|[codewindow] fetching|[codewindow] ERROR: the fetch was permitted
tests/integration/check_codewindow.sh;past|codewindow-past.capture||words|drop|first and last words read|
tests/integration/check_codewindow.sh;past|codewindow-past.capture||announce|drop|[codewindow] fetching|
tests/integration/check_codewindow.sh;past|codewindow-past.capture||announce|drop|[codewindow] window|
tests/integration/check_codewindow.sh;past|codewindow-past.capture||fetch|swap|fetching 0x40813dc0|fetching 0x40813dc4
tests/integration/check_codewindow.sh;past|codewindow-past.capture||killed|drop|=== THREAD FAULT ===|
tests/integration/check_codewindow.sh;past|codewindow-past.capture||kill-address|swap|ADDR=0x40813dc0|ADDR=0x40813dc4
tests/integration/check_codewindow.sh;past|codewindow-past.capture||kill-address|drop|ADDR=|
tests/integration/check_codewindow.sh;past|codewindow-past.capture||panic|after|ADDR=0x40813dc0|KERNEL PANIC: planted
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||no-banner|drop|   KickOS 0.5.1  -  microkernel RTOS|
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||no-banner|swap|   KickOS 0.5.1  -  microkernel RTOS|[usbcdcwit] commit 0123abcd
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||accepted|swap|accepted=8192 of|accepted=8000 of
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||accepted|swap|err=0|err=-11
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||accepted|drop|accepted=|
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||verdict|after|tx=8213|[usbcdcwit] FAIL (the channel stopped and did not recover)
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||stream|swap|abcdefghijklmnopqrstuvwxyzabcdefgh|ab
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||stream|swap|abcdefghijklmnopqrstuvwxyz|
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||stream|drop|abcdefghijklmnopqrstuvwxyz|
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||rx|swap|spurious=0 rx=0|spurious=0 rx=18
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||rx|swap| rx=0| rxx=0
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||verdict|drop|[usbcdcwit] PASS|
tests/integration/check_usbcdcwit.sh|usbcdcwit.capture||panic|after|[usbcdcwit] PASS|KERNEL PANIC: planted
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||key|drop|HOW TO READ THIS CAPTURE|
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||key|drop|both absent ==|
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||arm|after|park arm:|[reclaimwit] drain arm: kickos_terminate follows the LIVE record, written
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||mute|after| 4. the app then|[reclaimwit] MUTE kernel console while the driver holds it
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||mute|after|park arm:|[reclaimwit] MUTE kernel console after the driver died
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||sink|after|park arm:|[reclaimwit] routed through the driver, which discards it
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||reclaimed|drop|kernel: console driver task ended|
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||reclaimed|after|kernel: console driver task ended|kernel: console driver task ended, console reclaimed
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||live|drop|  [reclaimwit] LIVE |
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||live|after|  [reclaimwit] LIVE |  [reclaimwit] LIVE PASS reclaim fired
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||verdict|swap|LIVE PASS reclaim fired|LIVE FAIL 0 58 0 -111
tests/integration/check_reclaimwit.sh;park|reclaimwit.capture||panic|after|park arm:|KERNEL PANIC: planted
tests/integration/check_reclaimwit.sh;drain|reclaimwit-drain.capture||arm|after|drain arm:|[reclaimwit] park arm: the LIVE record is the last line of the app
tests/integration/check_reclaimwit.sh;drain|reclaimwit-drain.capture||drain-tail|swap|<<<DRAIN-END>>>|<<<DRAIN-
tests/integration/check_reclaimwit.sh;drain|reclaimwit-drain.capture||reclaimed|drop|kernel: console driver task ended|
tests/integration/check_reclaimwit.sh;drain|reclaimwit-drain.capture||live|drop|  [reclaimwit] LIVE |
tests/integration/check_reclaimwit.sh;drain|reclaimwit-drain.capture||verdict|swap|LIVE PASS 0123456789abcdef <<<DRAIN-END>>>|LIVE FAIL 0 58 0 -111
tests/integration/check_reclaimwit.sh;drain|reclaimwit-drain.capture||panic|after|record's last line|KERNEL PANIC: planted
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault.capture||error|after|A: writing my own region|[domain] ERROR: planted
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault.capture||confined|after|A: my region ok|[domain] cross-domain write completed
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault.capture||control|drop|A: my region ok|
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault.capture||announce|drop|expect fault at|
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault.capture||address|swap|ADDR=0x21000|ADDR=0x21004
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault.capture||panic|after|ADDR=0x21000|KERNEL PANIC: planted
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|swap|PC=0x10010d64|PC=0x10010d66
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|drop|  PC=0x|
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|site|swap|by the store at|by the access at
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|swap|by the store at 0x10010d65|by the store at 0x10010d69
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|cache||KICKOS_ARCH:STRING=armv7m
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|killed|drop|=== THREAD FAULT|
tests/integration/check_mpu_fault.sh;thread-kill|mpu_fault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|panic|after|  PC=0x10010d64|KERNEL PANIC: planted
tests/integration/check_rootfault.sh;thread-kill|rootfault.capture||error|after|child: wrote|[rootfault] ERROR: planted
tests/integration/check_rootfault.sh;thread-kill|rootfault.capture||confined|after|main: writing the child|[rootfault] main: NOT confined
tests/integration/check_rootfault.sh;thread-kill|rootfault.capture||control|drop|child: wrote my own|
tests/integration/check_rootfault.sh;thread-kill|rootfault.capture||announce|drop|main: writing the child|
tests/integration/check_rootfault.sh;thread-kill|rootfault.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_rootfault.sh;thread-kill|rootfault.capture||address|swap|ADDR=0x20000|ADDR=0x20004
tests/integration/check_rootfault.sh;thread-kill|rootfault.capture||panic|after|ADDR=0x20000|KERNEL PANIC: planted
tests/integration/check_rootfault.sh;thread-kill|rootfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|swap|PC=0x10010d64|PC=0x10010d66
tests/integration/check_rootfault.sh;thread-kill|rootfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|drop|  PC=0x|
tests/integration/check_rootfault.sh;thread-kill|rootfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|site|swap|by the store at|by the access at
tests/integration/check_rootfault.sh;thread-kill|rootfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|swap|by the store at 0x10010d65|by the store at 0x10010d69
tests/integration/check_rootfault.sh;thread-kill|rootfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|address|cache||KICKOS_ARCH:STRING=armv7m
tests/integration/check_rootfault.sh;thread-kill|rootfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|killed|drop|=== THREAD FAULT|
tests/integration/check_rootfault.sh;thread-kill|rootfault-armv6m.capture|KICKOS_ARCH:STRING=armv6m|panic|after|  PC=0x10010d64|KERNEL PANIC: planted
tests/integration/check_rootfault.sh;panic|rootfault-panic.capture||error|after|child: wrote|[rootfault] ERROR: planted
tests/integration/check_rootfault.sh;panic|rootfault-panic.capture||confined|after|main: writing the child|[rootfault] main: NOT confined
tests/integration/check_rootfault.sh;panic|rootfault-panic.capture||control|drop|child: wrote my own|
tests/integration/check_rootfault.sh;panic|rootfault-panic.capture||announce|drop|main: writing the child|
tests/integration/check_rootfault.sh;panic|rootfault-panic.capture||marker|drop|MPU FAULT: thread|
tests/integration/check_rootfault.sh;panic|rootfault-panic.capture||address|swap|attempted write at 0xffff9e832000|attempted write at 0xffff9e832004
tests/integration/check_app_arms.sh;ringpriv;5|ringpriv.capture||error|after|[ringpriv] ok - CONTROL.SPSEL=1|[ringpriv] ERROR: planted
tests/integration/check_app_arms.sh;ringpriv;5|ringpriv.capture||arms|drop|[ringpriv] ok - a permitted unprivileged msr|
tests/integration/check_app_arms.sh;ringpriv;5|ringpriv.capture||verdict|swap|PASS (5 arms)|PASS (4 arms)
tests/integration/check_app_arms.sh;ringpriv;5|ringpriv.capture||panic|after|[ringpriv] PASS|KERNEL PANIC: planted
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] message on the wire|panicgate.capture||case|drop|[panicgate] case 1|
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] message on the wire|panicgate.capture||line|swap|message on the wire|message on the wir
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] message on the wire|panicgate.capture||line|drop|KERNEL PANIC:|
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] message on the wire|panicgate.capture||returned|after|KERNEL PANIC:|[panicgate] ERROR: kos_panic returned
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] message on the wire|panicgate.capture||fault|after|[panicgate] case 1|=== MPU FAULT === planted
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] message on the wire|panicgate.capture||fault|after|[panicgate] case 1|=== ARMV8A EXCEPTION === planted
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] message on the wire|panicgate.capture||fault|after|[panicgate] case 1|=== RISC-V S-TRAP === planted
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] message on the wire|panicgate.capture||fault|after|[panicgate] case 1|=== X86_64 EXCEPTION === planted
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUV...;CUTME|panicgate-oversized.capture||absent|swap|UV...|UV...CUTME
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUV...;CUTME|panicgate-oversized.capture||line|swap|UV...|UVWXYZ
tests/integration/check_fault_dump.sh;THREAD FAULT|fault.capture||marker|drop|=== THREAD FAULT|
tests/integration/check_fault_dump.sh;THREAD FAULT|fault.capture||doubled|after|=== THREAD FAULT|=== THREAD FAULT === thread 'main' killed, system continues
tests/integration/check_fault_dump.sh;THREAD FAULT|fault.capture||faulted|after|[fault] executing|[fault] ERROR: illegal instruction did not fault
tests/integration/check_system_default.sh;sysdefault: main returns 3 while a thread spins;3|sysdefault-spin.capture||line|drop|while a thread spins|
tests/integration/check_system_default.sh;sysdefault: main returns 3 while a thread spins;3|sysdefault-spin.capture||spinner|after|sched   tickless|sysdefault: spinner never ran
tests/integration/check_system_default.sh;sysdefault: main returns 3 while a thread spins;3|sysdefault-spin.capture||fault|after|while a thread spins|=== THREAD FAULT === thread 'spinner' killed, system continues
tests/integration/check_system_default.sh;sysdefault: main returns 3 while a thread spins;3|sysdefault-spin.capture||panic|after|while a thread spins|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;survive;rxv3;terminated|faultsurvive.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;survive;rxv3;terminated|faultsurvive.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;survive;rxv3;terminated|faultsurvive.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;survive;rxv3;terminated|faultsurvive.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;survive;rxv3;terminated|faultsurvive.capture||error|after|[fs] survivor ran|[fs] ERROR: join did not report the worker gone
tests/integration/check_faultsurvive.sh;survive;rxv3;terminated|faultsurvive.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|faultsurvive-overflow.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|faultsurvive-overflow.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|faultsurvive-overflow.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|faultsurvive-overflow.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|faultsurvive-overflow.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|faultsurvive-overflow.capture||cause|swap|MPESTS=0x6|MPESTS=0x2
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|faultsurvive-overflow.capture||cause|drop|  PC=0x||after|[fs] worker about to fault|  PC=0xffc0061c MPESTS=0x6
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|faultsurvive-overflow.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||refusal|drop|=== RX CONTAINED|
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||order|order|=== RX CONTAINED|[fs] survivor ran
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||kwrite|after|[fs] worker about to fault|[fs] [kword] CORRUPTED: planted
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||kwrite|drop|[fs] [kword] INTACT|
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||order|order|[fs] survivor ran|[fs] [kword] INTACT
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||refusal|drop|=== RX CONTAINED|
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||order|order|[fs] worker about to fault|=== RX CONTAINED
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||order|order|=== RX CONTAINED|[fs] survivor ran
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||kwrite|after|[fs] worker about to fault|[fs] [kword] CORRUPTED: planted
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||kwrite|drop|[fs] [kword] INTACT|
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||order|order|[fs] survivor ran|[fs] [kword] INTACT
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||usp|swap|USP=0x102b4|USP=0x102b6
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||usp|drop|USP=|
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||redirected|after|[fs] worker about to fault|=== THREAD FAULT === thread 'fs_wild' killed, system continues
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||error|after|[fs] worker about to fault|[fs] ERROR: worker did not fault
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||gone|drop|[fs] [wildspin] the spinner is gone|
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||order|order|=== RX CONTAINED|[fs] [wildspin] the spinner is gone
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|faultsurvive-rx-wildspin.capture||order|order|[fs] [wildspin] the spinner is gone|[fs] survivor ran
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||killed|last-drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||killed|last-swap|cause=0x100|cause=0x0
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||killed|order|=== THREAD FAULT|[fs] trap int #5
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||killed|after|[fs] trap brk|[fs] trap brk
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||clock|swap|[clock] STEADY|[clock] JUMPED
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||clock|drop|[fs] [clock]|
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||error|after|[fs] trap int #31|[fs] ERROR: worker did not fault
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|faultsurvive-rx-swtrap.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||reached|drop|[fs] forger running|
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||forged|swap|] USER|] SUPERVISOR|swap|forged 0 word|forged 1 word
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||forged|swap|[first] USER|[first] SUPERVISOR
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||head|drop|[fs] [head] USER|
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||first|drop|[fs] [first] USER|
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||preempt|drop|[fs] [preempt] USER|
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||order|order|[fs] [preempt] USER|[fs] survivor ran
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||killed|after|[fs] [head] USER|=== THREAD FAULT === thread 'fs_first' killed, system continues
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||error|after|[fs] forger running|[fs] ERROR: the head reply was refused (-14)
tests/integration/check_faultsurvive.sh;forge;rxv3;user|faultsurvive-rx-forge.capture||error|swap|[fs] [head] USER|[fs] ERROR: the head reply was not delivered (-14)
tests/integration/check_app_arms.sh;ringpriv;1|ringpriv-noring.capture||arms|drop|[ringpriv] ok - CONTROL.nPRIV=0|
tests/integration/check_app_arms.sh;ringpriv;1|ringpriv-noring.capture||verdict|swap|PASS (1 arms)|PASS (2 arms)
tests/integration/check_app_arms.sh;ringpriv;1|ringpriv-noring.capture||error|after|[ringpriv] ok - CONTROL.nPRIV=0|[ringpriv] ERROR: planted
tests/integration/check_app_arms.sh;ringpriv;2|ringpriv-armv6m.capture||arms|drop|[ringpriv] ok - CONTROL.SPSEL=1|
tests/integration/check_app_arms.sh;ringpriv;2|ringpriv-armv6m.capture||verdict|swap|PASS (2 arms)|PASS (5 arms)
tests/integration/check_fault_dump.sh;HARD FAULT|fault-hard.capture||announce|drop|[fault] executing|
tests/integration/check_fault_dump.sh;HARD FAULT|fault-hard.capture||order|order|[fault] executing|=== HARD FAULT
tests/integration/check_fault_dump.sh;THREAD FAULT|fault.capture||announce|drop|[fault] executing|
tests/integration/check_fault_dump.sh;THREAD FAULT|fault.capture||order|order|[fault] executing|=== THREAD FAULT
tests/integration/check_fault_dump.sh;HARD FAULT|fault-hard.capture||marker|drop|=== HARD FAULT|
tests/integration/check_fault_dump.sh;SIM FAULT|fault-sim.capture||marker|drop|=== SIM FAULT|
tests/integration/check_fault_dump.sh;SIM FAULT|fault-sim.capture||doubled|after|=== SIM FAULT|=== SIM FAULT (illegal instruction) at 0xaaaacd2a0366 ===
tests/integration/check_fault_dump.sh;SIM FAULT|fault-sim.capture||faulted|after|[fault] executing|[fault] ERROR: illegal instruction did not fault
tests/integration/check_fault_dump.sh;SIM FAULT|fault-sim.capture||announce|drop|[fault] executing|
tests/integration/check_fault_dump.sh;SIM FAULT|fault-sim.capture||order|order|[fault] executing|=== SIM FAULT
tests/integration/check_faultsurvive.sh;survive;armv7m;terminated|faultsurvive-armv7m.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;survive;armv7m;terminated|faultsurvive-armv7m.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;survive;armv7m;terminated|faultsurvive-armv7m.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||cause|drop|CFSR=0x100000|
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||cause|swap|CFSR=0x100000|CFSR=0x92
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||cause|swap|CFSR=0x100000|CFSR=0x100010
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|faultsurvive-armv7m-stkof.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow.capture||cause|swap|PC unknown CFSR=0x92|PC=0x30 CFSR=0x92
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow.capture||cause|swap|CFSR=0x92|CFSR=0x2
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow-k64.capture||cause|drop|  SYSMPU ISOLATION FAULT|
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow-k64.capture||cause|swap|CFSR=0x1400|CFSR=0x400
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|faultsurvive-armv7m-overflow-k64.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;fpunread;armv7m;killed|faultsurvive-armv7m-fpunread.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;fpunread;armv7m;killed|faultsurvive-armv7m-fpunread.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;fpunread;armv7m;killed|faultsurvive-armv7m-fpunread.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;fpunread;armv7m;killed|faultsurvive-armv7m-fpunread.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;fpunread;armv7m;killed|faultsurvive-armv7m-fpunread.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;fpunread;armv7m;killed|faultsurvive-armv7m-fpunread.capture||cause|swap|PC unknown CFSR=0x10010|PC=0x5a98 CFSR=0x10010
tests/integration/check_faultsurvive.sh;fpunread;armv7m;killed|faultsurvive-armv7m-fpunread.capture||cause|swap|CFSR=0x10010|CFSR=0x10000
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|faultsurvive-armv7m-offstack.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|faultsurvive-armv7m-offstack.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|faultsurvive-armv7m-offstack.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|faultsurvive-armv7m-offstack.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|faultsurvive-armv7m-offstack.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|faultsurvive-armv7m-offstack.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|faultsurvive-armv7m-offstack.capture||cause|swap|PC unknown CFSR=0x10000|PC=0x8000360 CFSR=0x10000
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|faultsurvive-armv7m-offstack.capture||cause|swap|CFSR=0x10000|CFSR=0x10010
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|faultsurvive-armv7m-unread.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|faultsurvive-armv7m-unread.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|faultsurvive-armv7m-unread.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|faultsurvive-armv7m-unread.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|faultsurvive-armv7m-unread.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|faultsurvive-armv7m-unread.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|faultsurvive-armv7m-unread.capture||cause|swap|PC unknown CFSR=0x10010|PC=0x5a98 CFSR=0x10010
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|faultsurvive-armv7m-unread.capture||cause|swap|CFSR=0x10010|CFSR=0x10000
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||svc|after|=== THREAD FAULT|=== ARMV7M CONTAINED (wild PSP) ===
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||kwrite|drop|[fs] [kword] INTACT|
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||svc|drop|  SVCall dropped|
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||kwrite|after|[fs] survivor ran|[fs] [kword] CORRUPTED: planted
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||cause|swap|PC unknown CFSR=0x10|PC=0x30 CFSR=0x10
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|faultsurvive-armv7m-wildsvc.capture||cause|swap|CFSR=0x10|CFSR=0x2
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||svc|after|=== THREAD FAULT|=== ARMV7M CONTAINED (wild PSP) ===
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||kwrite|drop|[fs] [kword] INTACT|
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||svc|drop|  SVCall dropped|
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||kwrite|after|[fs] survivor ran|[fs] [kword] CORRUPTED: planted
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||cause|swap|  PC unknown|  PC=0x10000430
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|faultsurvive-armv6m-wildsvc.capture||cause|after|  PC unknown|  CFSR=0x10 HFSR=0x0
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||svc|after|=== THREAD FAULT|=== ARMV7M CONTAINED (wild PSP) ===
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||kwrite|drop|[fs] [kword] INTACT|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||svc|drop|  SVCall dropped|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||kwrite|after|[fs] survivor ran|[fs] [kword] CORRUPTED: planted
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||cause|swap|CFSR=0x400|CFSR=0x8200
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc.capture||cause|drop|CFSR=0x400|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc-entry.capture||svc|drop|  taken at exception 11's entry|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc-entry.capture||svc|swap|exception 11's entry|exception 15's entry
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc-entry.capture||error|after|=== THREAD FAULT|[fs] ERROR: worker did not fault
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc-entry.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc-entry.capture||cause|drop|CFSR=0x400|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc-entry.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|faultsurvive-armv7m-storesvc-entry.capture||kwrite|drop|[fs] [kword] INTACT|
tests/integration/check_faultsurvive.sh;bxnsrom;armv7m;killed|faultsurvive-armv7m-bxnsrom.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;bxnsrom;armv7m;killed|faultsurvive-armv7m-bxnsrom.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;bxnsrom;armv7m;killed|faultsurvive-armv7m-bxnsrom.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;bxnsrom;armv7m;killed|faultsurvive-armv7m-bxnsrom.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;bxnsrom;armv7m;killed|faultsurvive-armv7m-bxnsrom.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;bxnsrom;armv7m;killed|faultsurvive-armv7m-bxnsrom.capture||cause|swap|PC unknown CFSR_NS=0x1|PC unknown SFSR=0x1
tests/integration/check_faultsurvive.sh;bxnsrom;armv7m;killed|faultsurvive-armv7m-bxnsrom.capture||cause|swap|CFSR_NS=0x1|CFSR_NS=0x2
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||cause|swap|PC unknown SFSR=0x49|PC=0x0 CFSR=0x0
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||cause|swap|SFSR=0x49|SFSR=0x48
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||cause|swap|PC unknown SFSR=0x49|PC=0x0 CFSR=0x0
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|faultsurvive-armv7m-bxns.capture||cause|swap|SFSR=0x49|SFSR=0x48
tests/integration/check_faultsurvive.sh;survive;armv6m;terminated|faultsurvive-armv6m.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;survive;armv6m;terminated|faultsurvive-armv6m.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|faultsurvive-armv6m-overflow.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|faultsurvive-armv6m-overflow.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|faultsurvive-armv6m-overflow.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|faultsurvive-armv6m-overflow.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|faultsurvive-armv6m-overflow.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|faultsurvive-armv6m-overflow.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|faultsurvive-armv6m-overflow.capture||cause|swap|  PC unknown|  PC=0x10000430
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|faultsurvive-armv6m-overflow.capture||cause|after|  PC unknown|  CFSR=0x10 HFSR=0x0
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|faultsurvive-armv6m-offstack.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|faultsurvive-armv6m-offstack.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|faultsurvive-armv6m-offstack.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|faultsurvive-armv6m-offstack.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|faultsurvive-armv6m-offstack.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|faultsurvive-armv6m-offstack.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|faultsurvive-armv6m-offstack.capture||cause|swap|  PC unknown|  PC=0x10000430
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|faultsurvive-armv6m-offstack.capture||cause|after|  PC unknown|  CFSR=0x10 HFSR=0x0
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||cause|swap|CFSR=0x2000000|CFSR=0x10000
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||cause|drop|  PC=0x|
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||trapped|after|[fs] worker about to fault|[fs] divide by zero returned 0
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|faultsurvive-div0-armv7m.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||cause|swap|DIVBYZERO=0x1|DIVBYZERO=0x0
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||cause|drop|  PC=0x|
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||trapped|after|[fs] worker about to fault|[fs] divide by zero returned 0
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|faultsurvive-div0-armv6m.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;div0;rv32imac;returned:-1|faultsurvive-div0-rv32imac.capture||returned|drop|[fs] divide by zero returned|
tests/integration/check_faultsurvive.sh;div0;rv32imac;returned:-1|faultsurvive-div0-rv32imac.capture||returned|after|[fs] worker about to fault|=== THREAD FAULT === thread 'faulter' killed, system continues
tests/integration/check_faultsurvive.sh;div0;rv32imac;returned:-1|faultsurvive-div0-rv32imac.capture||order|order|[fs] worker about to fault|[fs] divide by zero returned
tests/integration/check_faultsurvive.sh;div0;rv32imac;returned:-1|faultsurvive-div0-rv32imac.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;div0;rv32imac;returned:-1|faultsurvive-div0-rv32imac.capture||order|order|[fs] divide by zero returned|[fs] survivor ran
tests/integration/check_faultsurvive.sh;div0;rv32imac;returned:-1|faultsurvive-div0-rv32imac.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;div0;rv32imac;returned:-1|faultsurvive-div0-rv32imac.capture||quotient|swap|returned -1|returned 0
tests/integration/check_faultsurvive.sh;div0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||returned|drop|[fs] divide by zero returned|
tests/integration/check_faultsurvive.sh;div0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||returned|after|[fs] worker about to fault|=== THREAD FAULT === thread 'faulter' killed, system continues
tests/integration/check_faultsurvive.sh;div0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||order|order|[fs] worker about to fault|[fs] divide by zero returned
tests/integration/check_faultsurvive.sh;div0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;div0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||order|order|[fs] divide by zero returned|[fs] survivor ran
tests/integration/check_faultsurvive.sh;div0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||cause|swap|CFSR=0x2000000|CFSR=0x10000
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||cause|drop|  PC=0x|
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||trapped|after|[fs] worker about to fault|[fs] divide by zero returned 0
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|faultsurvive-div0-armv7m.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||cause|swap|DIVBYZERO=0x1|DIVBYZERO=0x0
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||cause|drop|  PC=0x|
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||trapped|after|[fs] worker about to fault|[fs] divide by zero returned 0
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|faultsurvive-div0-armv6m.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;ldiv0;rv32imac;returned:any|faultsurvive-div0-rv32imac.capture||returned|drop|[fs] divide by zero returned|
tests/integration/check_faultsurvive.sh;ldiv0;rv32imac;returned:any|faultsurvive-div0-rv32imac.capture||returned|after|[fs] worker about to fault|=== THREAD FAULT === thread 'faulter' killed, system continues
tests/integration/check_faultsurvive.sh;ldiv0;rv32imac;returned:any|faultsurvive-div0-rv32imac.capture||order|order|[fs] worker about to fault|[fs] divide by zero returned
tests/integration/check_faultsurvive.sh;ldiv0;rv32imac;returned:any|faultsurvive-div0-rv32imac.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;ldiv0;rv32imac;returned:any|faultsurvive-div0-rv32imac.capture||order|order|[fs] divide by zero returned|[fs] survivor ran
tests/integration/check_faultsurvive.sh;ldiv0;rv32imac;returned:any|faultsurvive-div0-rv32imac.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;ldiv0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||returned|drop|[fs] divide by zero returned|
tests/integration/check_faultsurvive.sh;ldiv0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||returned|after|[fs] worker about to fault|=== THREAD FAULT === thread 'faulter' killed, system continues
tests/integration/check_faultsurvive.sh;ldiv0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||order|order|[fs] worker about to fault|[fs] divide by zero returned
tests/integration/check_faultsurvive.sh;ldiv0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;ldiv0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||order|order|[fs] divide by zero returned|[fs] survivor ran
tests/integration/check_faultsurvive.sh;ldiv0;rxv3;returned:any|faultsurvive-div0-rxv3.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_fault_dump.sh;DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0|fault-div0-armv6m.capture||marker|drop|DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0|
tests/integration/check_fault_dump.sh;DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0|fault-div0-armv6m.capture||doubled|after|DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0|  DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0
tests/integration/check_fault_dump.sh;DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0|fault-div0-armv6m.capture||faulted|after|[fault] executing|[fault] ERROR: the divide by zero did not fault
tests/integration/check_fault_dump.sh;DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0|fault-div0-armv6m.capture||announce|drop|[fault] executing|
tests/integration/check_fault_dump.sh;DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0|fault-div0-armv6m.capture||order|order|[fault] executing|DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0
tests/integration/check_fault_dump.sh;XTENSA EXCEPTION (integer divide by zero)|fault-div0-lx6.capture||marker|drop|XTENSA EXCEPTION (integer divide by zero)|
tests/integration/check_fault_dump.sh;XTENSA EXCEPTION (integer divide by zero)|fault-div0-lx6.capture||doubled|after|XTENSA EXCEPTION (integer divide by zero)|  XTENSA EXCEPTION (integer divide by zero)
tests/integration/check_fault_dump.sh;XTENSA EXCEPTION (integer divide by zero)|fault-div0-lx6.capture||faulted|after|[fault] executing|[fault] ERROR: the divide by zero did not fault
tests/integration/check_fault_dump.sh;XTENSA EXCEPTION (integer divide by zero)|fault-div0-lx6.capture||announce|drop|[fault] executing|
tests/integration/check_fault_dump.sh;XTENSA EXCEPTION (integer divide by zero)|fault-div0-lx6.capture||order|order|[fault] executing|XTENSA EXCEPTION (integer divide by zero)
tests/integration/check_faultsurvive.sh;survive;rv32imac;terminated|faultsurvive-rv32imac.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;survive;rv32imac;terminated|faultsurvive-rv32imac.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;lowedge;rv32imac;terminated|faultsurvive-rv32imac-lowedge.capture||lowband|drop|[lowband] INTACT|
tests/integration/check_faultsurvive.sh;lowedge;rv32imac;terminated|faultsurvive-rv32imac-lowedge.capture||lowband|swap|[lowband] INTACT: the kernel wrote nothing below the parked sp|[lowband] CORRUPTED: the kernel ran below stack_lo on a U-mode sp
tests/integration/check_faultsurvive.sh;lowedge;rv32imac;terminated|faultsurvive-rv32imac-lowedge.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||reached|drop|[fs] worker about to fault|
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||entry|drop|[fs] [forge] child entry|
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||escalated|after|[fs] [forge] no first frame|[fs] [forge] ESCALATED: planted
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||frame|after|[fs] [forge] child entry|[fs] [forge] first frame on the child's user stack, MPP planted
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||verdict|drop|[fs] [forge] no first frame|
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||killed|swap|thread 'forged'|thread 'faulter'
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||order|order|[fs] [forge] no first frame|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||kill-pc|swap|PC=0x42000400|PC=0x42000404
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||kill-cause|swap|mcause=0x2|mcause=0x1
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||order|order|=== THREAD FAULT|[fs] survivor ran
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|faultsurvive-rv32imac-mppforge.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;overflow;rv32imac;contained|faultsurvive-rv32imac-contained.capture||refusal|drop|=== RISC-V CONTAINED|
tests/integration/check_faultsurvive.sh;overflow;rv32imac;contained|faultsurvive-rv32imac-contained.capture||attribution|swap|thread 'faulter' sp|thread 'other' sp
tests/integration/check_faultsurvive.sh;overflow;rv32imac;contained|faultsurvive-rv32imac-contained.capture||order|order|=== RISC-V CONTAINED|[fs] survivor ran
tests/integration/check_faultsurvive.sh;overflow;rv32imac;contained|faultsurvive-rv32imac-contained.capture||order|order|[fs] worker about to fault|=== RISC-V CONTAINED
tests/integration/check_faultsurvive.sh;offstack;rv32imac;contained|faultsurvive-rv32imac-contained.capture||refusal|drop|=== RISC-V CONTAINED|
tests/integration/check_faultsurvive.sh;offstack;rv32imac;contained|faultsurvive-rv32imac-contained.capture||attribution|swap|thread 'faulter' sp|thread 'other' sp
tests/integration/check_faultsurvive.sh;offstack;rv32imac;contained|faultsurvive-rv32imac-contained.capture||order|order|=== RISC-V CONTAINED|[fs] survivor ran
tests/integration/check_faultsurvive.sh;kwrite;rv32imac;contained|faultsurvive-rv32imac-kwrite.capture||refusal|drop|=== RISC-V CONTAINED|
tests/integration/check_faultsurvive.sh;kwrite;rv32imac;contained|faultsurvive-rv32imac-kwrite.capture||attribution|swap|thread 'faulter' sp|thread 'other' sp
tests/integration/check_faultsurvive.sh;kwrite;rv32imac;contained|faultsurvive-rv32imac-kwrite.capture||order|order|=== RISC-V CONTAINED|[fs] survivor ran
tests/integration/check_faultsurvive.sh;misalign;rv32imac;contained|faultsurvive-rv32imac-contained.capture||refusal|drop|=== RISC-V CONTAINED|
tests/integration/check_faultsurvive.sh;misalign;rv32imac;contained|faultsurvive-rv32imac-contained.capture||attribution|swap|thread 'faulter' sp|thread 'other' sp
tests/integration/check_faultsurvive.sh;misalign;rv32imac;contained|faultsurvive-rv32imac-contained.capture||order|order|=== RISC-V CONTAINED|[fs] survivor ran
tests/integration/check_faultsurvive.sh;kwrite;rv32imac;contained|faultsurvive-rv32imac-kwrite.capture||kwrite|after|[fs] worker about to fault|[fs] [kword] CORRUPTED: planted
tests/integration/check_faultsurvive.sh;kwrite;rv32imac;contained|faultsurvive-rv32imac-kwrite.capture||kwrite|drop|[fs] [kword] INTACT|
tests/integration/check_faultsurvive.sh;kwrite;rv32imac;contained|faultsurvive-rv32imac-kwrite.capture||order|order|[fs] survivor ran|[fs] [kword] INTACT
tests/integration/check_faultsurvive.sh;offstack;rxv3;killed|faultsurvive-rx-offstack.capture||killed|drop|=== THREAD FAULT|
tests/integration/check_faultsurvive.sh;offstack;rxv3;killed|faultsurvive-rx-offstack.capture||order|order|[fs] worker about to fault|=== THREAD FAULT
tests/integration/check_faultsurvive.sh;offstack;rxv3;killed|faultsurvive-rx-offstack.capture||survived|drop|[fs] survivor ran|
tests/integration/check_faultsurvive.sh;offstack;rxv3;killed|faultsurvive-rx-offstack.capture||cause|swap|cause=0x50|cause=0x5c
tests/integration/check_faultsurvive.sh;offstack;rxv3;killed|faultsurvive-rx-offstack.capture||panic|after|[fs] survivor ran|KERNEL PANIC: planted
tests/integration/check_faultsurvive.sh;misalign;rxv3;contained|faultsurvive-rx-misalign.capture||usp|swap|USP=0x21ffa|USP=0x21ff8
tests/integration/check_faultsurvive.sh;misalign;rxv3;contained|faultsurvive-rx-misalign.capture||refusal|drop|=== RX CONTAINED|
tests/integration/check_faultsurvive.sh;misalign;rxv3;contained|faultsurvive-rx-misalign.capture||order|order|=== RX CONTAINED|[fs] survivor ran
tests/integration/check_faultsurvive.sh;misalign;rxv3;contained|faultsurvive-rx-misalign.capture||order|order|[fs] worker about to fault|=== RX CONTAINED
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||usp|swap|USP=0x8|USP=0xa
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|faultsurvive-kwrite.capture||usp|drop|USP=|
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: user panic (no readable message)|panicgate-null.capture||line|swap|(no readable message)|(no message)
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: user panic (no readable message)|panicgate-null.capture||order|order|[panicgate] case|KERNEL PANIC:
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] ctl???? end|panicgate-control.capture||line|swap|ctl???? end|ctl??? end
tests/integration/check_qemu_panicgate.sh;KERNEL PANIC: [panicgate] ctl???? end|panicgate-control.capture||fault|after|[panicgate] case 5|=== HARD FAULT === planted
tests/integration/check_qemu_panicgate.sh;[panicgate] the task ended with KOS_EXIT_PANIC, the system runs on;KERNEL PANIC:;[panicgate] task message|panicgate-task.capture||case|drop|[panicgate] case 6|
tests/integration/check_qemu_panicgate.sh;[panicgate] the task ended with KOS_EXIT_PANIC, the system runs on;KERNEL PANIC:;[panicgate] task message|panicgate-task.capture||line|drop|the system runs on|
tests/integration/check_qemu_panicgate.sh;[panicgate] the task ended with KOS_EXIT_PANIC, the system runs on;KERNEL PANIC:;[panicgate] task message|panicgate-task.capture||order|order|[panicgate] case 6|the system runs on
tests/integration/check_qemu_panicgate.sh;[panicgate] the task ended with KOS_EXIT_PANIC, the system runs on;KERNEL PANIC:;[panicgate] task message|panicgate-task.capture||returned|after|[panicgate] case 6|[panicgate] ERROR: the task ended with another status
tests/integration/check_qemu_panicgate.sh;[panicgate] the task ended with KOS_EXIT_PANIC, the system runs on;KERNEL PANIC:;[panicgate] task message|panicgate-task.capture||absent|after|  [panicgate] task message|KERNEL PANIC: [panicgate] task message
tests/integration/check_qemu_panicgate.sh;[panicgate] the task ended with KOS_EXIT_PANIC, the system runs on;KERNEL PANIC:;[panicgate] task message|panicgate-task.capture||also|drop|[panicgate] task message|
tests/integration/check_qemu_panicgate.sh;[panicgate] the task ended with KOS_EXIT_PANIC, the system runs on;KERNEL PANIC:;[panicgate] task message|panicgate-task.capture||fault|after|[panicgate] case 6|=== HARD FAULT === planted
tests/integration/check_mpu_fault.sh;panic|mpu_fault-panic.capture||marker|drop|=== MPU FAULT|
tests/integration/check_mpu_fault.sh;panic|mpu_fault-panic.capture||address|swap|MMFAR=0x20011000|MMFAR=0x20011004
tests/integration/check_mpu_fault.sh;panic|mpu_fault-panic.capture||control|drop|A: my region ok|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||panic|after|[rebootdemo] reboot declined: rc=-38|=== HARD FAULT === planted
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||fault|after|[rebootdemo] reboot declined: rc=-38|=== THREAD FAULT === thread 'main' killed, system continues
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||fault|after|[rebootdemo] reboot declined: rc=-38|arch_reboot: the reset was requested and did not take
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||announce|drop|[rebootdemo] KickOS reboot-to-bootloader demo|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||announce|last-drop|[rebootdemo] KickOS reboot-to-bootloader demo|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||countdown|drop|[rebootdemo] handing the chip to its bootloader in 3s|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||countdown|last-drop|[rebootdemo] handing the chip to its bootloader in 3s|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||decline|drop|[rebootdemo] reboot declined: rc=-38|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||decline|last-drop|[rebootdemo] reboot declined: rc=-38|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||decline|swap|rc=-38|rc=-1
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||decline|last-swap|rc=-38|rc=-5
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||reset|after|[rebootdemo] reboot declined: rc=-38|[rebootdemo] reset declined: rc=-38
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||order|order|[rebootdemo] handing the chip to its bootloader in 3s|[rebootdemo] reboot declined: rc=-38
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||second-boot|cut|KickOS unknown||cut|KickOS 0.5.1|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||second-boot|cut|KickOS unknown||last-drop|KickOS 0.5.1|
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||same-image|last-swap|commit  70a1a9b4|commit  70a1a9b5
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||same-image|drop|   commit  |
tests/integration/check_reboot.sh;reset|rebootdemo-reset.capture||no-banner|drop|KickOS 0.||drop|KickOS unknown|
tests/integration/check_reboot.sh;reset|rebootdemo-reset-truncated.capture||same-image|last-swap|2026-11-05 13:24:|2026-11-04 13:24:44 +0100
tests/integration/check_reboot.sh;reset|rebootdemo-reset-cutline-truncated.capture||same-image|last-swap|commit  70a1a9b4|commit  70a1a9b5
tests/integration/check_reboot.sh;reset|rebootdemo-reset-cutbanner.capture||same-image|last-swap|commit  cf0f12f9d|commit  cf0f12f9e
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|announce|drop|[rebootdemo] KickOS reboot-to-bootloader demo|
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|countdown|drop|[rebootdemo] handing the chip to its bootloader in 3s|
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|order|order|[rebootdemo] KickOS reboot-to-bootloader demo|[rebootdemo] handing the chip to its bootloader in 3s
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|decline|after|[rebootdemo] handing the chip to its bootloader in 3s|[rebootdemo] reboot declined: rc=-38
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|reset|after|[rebootdemo] handing the chip to its bootloader in 3s|[rebootdemo] reset declined: rc=-38
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|reboot|after|[rebootdemo] handing the chip to its bootloader in 3s|   KickOS 0.5.1  -  microkernel RTOS
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|panic|after|[rebootdemo] handing the chip to its bootloader in 3s|KERNEL PANIC: planted
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|fault|after|[rebootdemo] handing the chip to its bootloader in 3s|arch_reboot: rp2040 _reset_to_usb_boot returned
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|loader|bus-swap|present|absent
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|no-bus|bus-drop|2e8a:0003|
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|unrelated|bus-swap|2e8a:0003|ffff:ffff
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|ambiguous|bus-swap|present|ambiguous
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|identity|bus-swap|serial E0C9125B0D9B|none: no serial was given to select it by
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|identity|bus-swap|serial E0C9125B0D9B|port 1-1
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|identity|bus-swap|serial E0C9125B0D9B|serial
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|unrelated|cache||KICKOS_BOARD:STRING=teensy41
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|no-loader|cache||KICKOS_BOARD:STRING=frdmk64f
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|no-board|cache||KICKOS_ARCH:STRING=armv6m
tests/integration/check_reboot.sh;bootloader|rebootdemo-bootloader.capture|KICKOS_BOARD:STRING=picopi|unrelated|source-swap:tools/bench/board-rows.sh|2e8a:0003|2e8a:0004
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||announce|drop|[rebootdemo] KickOS reboot-to-bootloader demo|
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||countdown|drop|[rebootdemo] handing the chip to its bootloader in 3s|
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||decline|drop|reboot declined: rc=-1|
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||decline|swap|reboot declined: rc=-1|reboot declined: rc=-38
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||reset|drop|reset declined: rc=-1|
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||no-banner|swap|KickOS 0.5.1|KickOS
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||reboot|after|reset declined: rc=-1|   KickOS 0.5.1  -  microkernel RTOS
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||panic|after|reset declined: rc=-1|KERNEL PANIC: planted
tests/integration/check_reboot.sh;refused|rebootdemo-refused.capture||fault|after|[rebootdemo] handing the chip to its bootloader in 3s|=== THREAD FAULT === thread 'main' killed, system continues"

OWED="tests/integration/check_fault_dump.sh;HARD FAULT|the fault ended the system with the status its marker implies
tests/integration/check_faultsurvive.sh;div0;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;div0;armv6m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;div0;rv32imac;returned:-1|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;div0;rxv3;returned:any|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;ldiv0;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;ldiv0;armv6m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;ldiv0;rv32imac;returned:any|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;ldiv0;rxv3;returned:any|the system exited 0 once main returned
tests/integration/check_fault_dump.sh;DIVBYZERO: the UDF of __aeabi_idiv0/__aeabi_ldiv0|the fault ended the system with the status its marker implies
tests/integration/check_fault_dump.sh;XTENSA EXCEPTION (integer divide by zero)|the fault ended the system with the status its marker implies
tests/integration/check_fault_dump.sh;SIM FAULT|the fault ended the system with the status its marker implies
tests/integration/check_fault_dump.sh;THREAD FAULT|the fault ended the system with the status its marker implies
tests/integration/check_f411spi.sh|loopback (bench wiring absent)
tests/integration/check_k64dspi.sh|the bus peer (bench wiring absent)
tests/integration/check_faultsurvive.sh;kwrite;rv32imac;contained|the system exited 0 once main outlived the refusal
tests/integration/check_faultsurvive.sh;kwrite;rxv3;contained|the system exited 0 once main outlived the refusal
tests/integration/check_faultsurvive.sh;wildspin;rxv3;contained|the system exited 0 once main outlived the refusal
tests/integration/check_faultsurvive.sh;swtrap;rxv3;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;forge;rxv3;user|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;mppforge;rv32imac;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;lowedge;rv32imac;terminated|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;misalign;rv32imac;contained|the system exited 0 once main outlived the refusal
tests/integration/check_faultsurvive.sh;misalign;rxv3;contained|the system exited 0 once main outlived the refusal
tests/integration/check_faultsurvive.sh;offstack;armv6m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;offstack;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;offstack;rv32imac;contained|the system exited 0 once main outlived the refusal
tests/integration/check_faultsurvive.sh;offstack;rxv3;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;overflow;armv6m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;overflow;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;unread;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;fpunread;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;wildsvc;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;wildsvc;armv6m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;storesvc;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;bxns;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;blxns;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;bxnsrom;armv7m;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;overflow;rv32imac;contained|the system exited 0 once main outlived the refusal
tests/integration/check_faultsurvive.sh;overflow;rxv3;killed|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;survive;armv6m;terminated|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;survive;armv7m;terminated|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;stkof;armv7m;contained|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;survive;rv32imac;terminated|the system exited 0 once main returned
tests/integration/check_faultsurvive.sh;survive;rxv3;terminated|the system exited 0 once main returned
tests/integration/check_libc_death.sh;thread-kill|main's trap ended the system with KOS_EXIT_FAULT (139)
tests/integration/check_libc_exit.sh;--abort|the worker's abort() ended the task, and the system, with status 134
tests/integration/check_libc_exit.sh;--atexit|the worker's exit() ended the task, and the system, with status 3
tests/integration/check_wallclock.sh|wallclock's main returns 0, which ends the system
tests/integration/check_libcmix.sh;--main;full;--peer;nano|main's exit(0) ended the system with status 0
tests/integration/check_libcmix.sh;--main;nano;--peer;full|main's exit(0) ended the system with status 0
tests/integration/check_uatomic.sh|main's return ended the system with status 0
tests/integration/check_libcrace.sh|main returned 0
tests/integration/check_mutexbench.sh|the bench ended
tests/integration/check_mutexbench.sh;aspace|the bench ended
tests/integration/check_userbench.sh|the bench ended
tests/integration/check_userbench.sh;flash|the bench ended
tests/integration/check_qemu_cxxterm.sh|terminate stopped the image
tests/integration/check_qemu_cxxterm.sh;--orphan|terminate stopped the image
tests/integration/check_qemu_cxxterm.sh;--worker|the creator ended the system cleanly
tests/integration/check_reclaimwit.sh;drain|the drain arm shut the system down with main's panic status, 134
tests/integration/check_reboot.sh;refused|the app shut down cleanly with status 0
tests/integration/check_rootfault.sh;thread-kill|main's fault ended the system with KOS_EXIT_FAULT (139)
tests/integration/check_slaypeer.sh|the system exited 0 once main returned past PASS
tests/integration/check_system_default.sh;sysdefault: main returns 3;3|main's task ending ended the system with status 3
tests/integration/check_system_default.sh;sysdefault: main returns 3 while a thread spins;3|main's task ending ended the system with status 3
tests/integration/check_trapnest.sh;576;292|an injected interrupt was taken inside the syscall dispatch"

# --listing <kickos-images.txt>: every judge a build's image listing names, with its arguments,
# has a row above, so no judged (script, args) pair goes without a fixture.
if [ "${1:-}" = --listing ]; then
    [ -f "${2:-}" ] || fail "usage: check_app_judges.sh --listing <kickos-images.txt>"
    PROVED="$(printf '%s\n' "$ROWS" | cut -d '|' -f 1 | sort -u)"
    pairs=0
    while IFS='|' read -r image _stdout judge args _window; do
        case "$judge" in
            tests/integration/check_tap_stream.sh | - | emulator | emulator-owed | inapplicable | "") continue ;;
            *) ;;
        esac
        key="$judge"
        if [ -n "$args" ]; then
            key="$judge;$args"
        fi
        pairs=$((pairs + 1))
        if ! printf '%s\n' "$PROVED" | grep -qxF -- "$key"; then
            bad "$image is judged by $key, which no fixture row proves"
        fi
    done < "$2"
    [ "$rc" -eq 0 ] || exit 1
    echo "PASS: each of $pairs judged image(s) names a judge and arguments a fixture row proves"
    exit 0
fi

require_repo_root
scratch_dir

# <in> <op> <literal> <replacement> <out>: <in> with one edit, with CRLF line ends. A fixture
# named *-truncated.capture loses the newline of its last line, unless the edit changes that line.
plant() {
    _pl_open=0
    case "$1" in
        *-truncated.capture) _pl_open=1 ;;
        *) ;;
    esac
    KOS_PLANT_LIT="$3" KOS_PLANT_NEW="$4" awk -v op="$2" -v open="$_pl_open" '
        BEGIN {
            lit = ENVIRON["KOS_PLANT_LIT"]
            rep = ENVIRON["KOS_PLANT_NEW"]
            last = 0
            if (substr(op, 1, 5) == "last-") {
                op = substr(op, 6)
                last = 1
            }
        }
        {
            sub(/\r/, "")
            n++
            line[n] = $0
            if (lit != "" && a == 0 && index($0, lit) > 0) { a = n }
            if (lit != "" && index($0, lit) > 0) { z = n }
            if (rep != "" && b == 0 && index($0, rep) > 0) { b = n }
        }
        END {
            if (op == "order" && a > 0 && b > 0) {
                t = line[a]
                line[a] = line[b]
                line[b] = t
            }
            for (i = 1; i <= n; i++) {
                if (op == "cut" && z > 0 && i >= z) { break }
                at = 0
                if (lit != "") { at = index(line[i], lit) }
                if (last && i != z) { at = 0 }
                if (op == "drop" && at > 0) { continue }
                if (op == "swap" && at > 0) {
                    line[i] = substr(line[i], 1, at - 1) rep substr(line[i], at + length(lit))
                }
                if (open && i == n && at == 0) {
                    printf "%s", line[i]
                    continue
                }
                printf "%s\r\n", line[i]
                if (op == "after" && at > 0) { printf "%s\r\n", rep }
            }
        }' "$1" > "$5"
}

# <in> <op> <literal> <replacement> <out>: plant over <in>, and over <in>.times and <in>.bus where
# they exist.
plant_pair() {
    _pp_log="$2"
    _pp_times="$2"
    _pp_bus=none
    case "$2" in
        log-*)
            _pp_log="${2#log-}"
            _pp_times=none
            ;;
        times-*)
            _pp_log=none
            _pp_times="${2#times-}"
            ;;
        bus-*)
            _pp_log=none
            _pp_times=none
            _pp_bus="${2#bus-}"
            ;;
    esac
    plant "$1" "$_pp_log" "$3" "$4" "$5"
    for _pp_side in times bus; do
        rm -f "$5.$_pp_side"
    done
    if [ -f "$1.times" ]; then
        plant "$1.times" "$_pp_times" "$3" "$4" "$5.times"
    fi
    if [ -f "$1.bus" ]; then
        plant "$1.bus" "$_pp_bus" "$3" "$4" "$5.bus"
    fi
}

# <a> <b>: the two captures, their arrival stamps and their bus records are the same bytes.
same_pair() {
    cmp -s "$1" "$2" || return 1
    for _sp_side in times bus; do
        if [ -f "$1.$_sp_side" ] || [ -f "$2.$_sp_side" ]; then
            cmp -s "$1.$_sp_side" "$2.$_sp_side" || return 1
        fi
    done
    return 0
}

# <judge> <cache line> <capture>: the judge's exit status over the capture.
judged() {
    printf '%s\n' "$2" > "$TMP/build/CMakeCache.txt"
    _jd_log="$3"
    _jd_ifs="$IFS"
    IFS=';'
    set -f
    # shellcheck disable=SC2086
    set -- $1
    set +f
    IFS="$_jd_ifs"
    _jd_script="$1"
    shift
    KOS_CAPTURE="$_jd_log" sh "$_jd_script" "$TMP/build" "${JUDGE_SOURCE:-$PWD}" cmake "$@" \
        > "$TMP/judge.out" 2>&1
}

# <judge> <output>: the NOT EVALUATED clauses in <output> are not exactly those OWED declares.
owed_differs() {
    _od_got="$(sed -n 's/^NOT EVALUATED: //p' "$2" | sort)"
    _od_want="$(printf '%s\n' "$OWED" \
        | KOS_OD_KEY="$1" awk -F '|' '$1 == ENVIRON["KOS_OD_KEY"] { print $2 }' | sort)"
    [ "$_od_got" != "$_od_want" ]
}

mkdir -p "$TMP/build" "$TMP/fixtures"
passed=""
goodruns=""
while IFS='|' read -r judge fixture cache token op lit rep op2 lit2 rep2; do
    [ -n "$judge" ] || continue
    [ -f "${judge%%;*}" ] || fail "no judge ${judge%%;*}"
    [ -f "tests/integration/app_captures/$fixture" ] || fail "no fixture $fixture"
    [ -n "$token" ] || fail "the row for $judge over $fixture names no token"
    good="$TMP/fixtures/$fixture"
    if [ ! -f "$good" ]; then
        plant_pair "tests/integration/app_captures/$fixture" none "" "" "$good"
    fi
    case "$passed" in
        *"|$judge $fixture $cache|"*) ;;
        *)
            if ! judged "$judge" "$cache" "$good"; then
                bad "$judge refuses its fixture $fixture: $(tail -n 1 "$TMP/judge.out")"
            elif owed_differs "$judge" "$TMP/judge.out"; then
                bad "$judge over $fixture names NOT EVALUATED [$(sed -n 's/^NOT EVALUATED: //p' \
                    "$TMP/judge.out" | paste -sd ';' -)], not the clauses OWED declares for it"
            fi
            passed="$passed|$judge $fixture $cache|"
            goodruns="$goodruns$judge|$fixture|$cache
"
            ;;
    esac
    what="the $op of '$lit'"
    if [ "$op" = cache ]; then
        what="'$rep' for its cache"
        judged "$judge" "$rep" "$good"
        jrc=$?
    elif [ "${op#source:}" != "$op" ] || [ "${op#source-swap:}" != "$op" ]; then
        src="${op#source:}"
        swap=0
        what="'$rep' after '$lit' in $src"
        if [ "${op#source-swap:}" != "$op" ]; then
            src="${op#source-swap:}"
            swap=1
            what="'$rep' for '$lit' in $src"
        fi
        rm -rf "$TMP/source"
        mkdir -p "$TMP/source/$(dirname "$src")"
        KOS_PLANT_LIT="$lit" KOS_PLANT_NEW="$rep" awk -v swap="$swap" '
            {
                lit = ENVIRON["KOS_PLANT_LIT"]
                at = index($0, lit)
                if (swap && at > 0) {
                    $0 = substr($0, 1, at - 1) ENVIRON["KOS_PLANT_NEW"] substr($0, at + length(lit))
                }
                print
                if (!swap && at > 0) { print ENVIRON["KOS_PLANT_NEW"] }
            }' "$src" > "$TMP/source/$src"
        if cmp -s "$src" "$TMP/source/$src"; then
            bad "$what leaves $src unchanged"
            continue
        fi
        JUDGE_SOURCE="$TMP/source" judged "$judge" "$cache" "$good"
        jrc=$?
    else
        plant_pair "$good" "$op" "$lit" "$rep" "$TMP/bad.log"
        if [ -n "$op2" ]; then
            what="$what and the $op2 of '$lit2'"
            plant_pair "$TMP/bad.log" "$op2" "$lit2" "$rep2" "$TMP/bad2.log"
            mv "$TMP/bad2.log" "$TMP/bad.log"
            for side in times bus; do
                rm -f "$TMP/bad.log.$side"
                if [ -f "$TMP/bad2.log.$side" ]; then
                    mv "$TMP/bad2.log.$side" "$TMP/bad.log.$side"
                fi
            done
        fi
        if same_pair "$good" "$TMP/bad.log"; then
            bad "$what leaves $fixture unchanged"
            continue
        fi
        judged "$judge" "$cache" "$TMP/bad.log"
        jrc=$?
    fi
    if [ "$token" = PASS ]; then
        if [ "$jrc" -ne 0 ]; then
            bad "$judge refuses $fixture with $what: $(tail -n 1 "$TMP/judge.out")"
        fi
    elif [ "$jrc" -eq 0 ]; then
        bad "$judge passes $fixture with $what"
    elif ! grep -qF "FAIL: $token:" "$TMP/judge.out"; then
        bad "$judge refuses $fixture with $what, but not as $token: $(tail -n 1 "$TMP/judge.out")"
    fi
done <<ROWS
$ROWS
ROWS

# A bus record holding nothing but an unrelated device in the old three-field shape is refused.
plant tests/integration/app_captures/rebootdemo-bootloader.capture none "" "" "$TMP/bad.log"
printf 'ffff:ffff|present|an unrelated USB device\n' > "$TMP/bad.log.bus"
if judged "tests/integration/check_reboot.sh;bootloader" "KICKOS_BOARD:STRING=picopi" "$TMP/bad.log"; then
    bad "check_reboot.sh passes a bus record naming only an unrelated device"
elif ! grep -qF "FAIL: unrelated:" "$TMP/judge.out"; then
    bad "check_reboot.sh refuses an unrelated device's record, but not as unrelated: $(tail -n 1 "$TMP/judge.out")"
fi

NAMED="$(git ls-files user/apps tests/integration/gates | grep -E '(CMakeLists\.txt|\.cmake)$' \
    | while read -r f; do
        sed -n 's/^ *kickos_app_judge([^ ]* \([^ )]*\).*/\1/p' "$f"
    done | sort -u)"
[ -n "$NAMED" ] || fail "no app CMake names a judge, so the coverage check below reads nothing"
for judge in $NAMED; do
    case "$passed" in
        *"|$judge "*|*"|$judge;"*) ;;
        *) bad "$judge judges an image and no fixture row proves it" ;;
    esac
done

# <judge>: the lines of <judge> that read an exit status other than through status_clause.
raw_status_reads() {
    grep -nE '[$][{]?(RC|KOS_STATUS|POLL_ALIVE)([^A-Za-z0-9_]|$)' "$1"
}

for judge in $NAMED; do
    if raw_status_reads "$judge" > "$TMP/raw"; then
        bad "$judge reads an exit status outside status_clause, at line \
$(head -n 1 "$TMP/raw" | cut -d: -f1)"
    fi
    if grep -qE '(status_clause|cnot_evaluated) ' "$judge" \
        && ! printf '%s\n' "$OWED" | cut -d '|' -f 1 | cut -d ';' -f 1 | grep -qxF -- "$judge"; then
        bad "$judge can name a clause NOT EVALUATED and OWED declares none for it"
    fi
done

# Planted: a new arm that reads the exit status itself is refused.
mkdir -p "$TMP/planted"
awk '/^status_clause / {
         print "if [ \"$atexit\" -eq 1 ] && ! judging_capture && [ \"$RC\" -gt 128 ]; then"
         print "    fail \"planted\""
         print "fi"
     }
     { print }' tests/integration/check_libc_exit.sh > "$TMP/planted/check_libc_exit.sh"
cmp -s tests/integration/check_libc_exit.sh "$TMP/planted/check_libc_exit.sh" \
    && fail "the planted status arm was not added"
raw_status_reads "$TMP/planted/check_libc_exit.sh" > /dev/null \
    || bad "a new arm reading the exit status outside status_clause is not refused"

# Every pair OWED declares is run by a fixture row, so its clauses were compared above.
while IFS= read -r key; do
    printf '%s' "$goodruns" | cut -d '|' -f 1 | grep -qxF -- "$key" \
        || bad "OWED declares $key and no fixture row runs it"
done <<KEYS
$(printf '%s\n' "$OWED" | cut -d '|' -f 1 | sort -u)
KEYS

# Planted: a judge whose NOT EVALUATED line is silenced still passes its fixture, and
# owed_differs refuses it.
key='tests/integration/check_libc_exit.sh;--atexit'
mkdir -p "$TMP/silenced/tests/integration"
cp -R tests/lib "$TMP/silenced/tests/lib"
sed 's/^    echo "NOT EVALUATED: $1"$/    :/' tests/lib/gate.sh > "$TMP/silenced/tests/lib/gate.sh"
cmp -s tests/lib/gate.sh "$TMP/silenced/tests/lib/gate.sh" \
    && fail "cnot_evaluated was not silenced in the planted gate.sh"
cp "${key%%;*}" "$TMP/silenced/${key%%;*}"
run="$(printf '%s' "$goodruns" | KOS_OD_KEY="$key" awk -F '|' '$1 == ENVIRON["KOS_OD_KEY"] { print; exit }')"
plant_pair "tests/integration/app_captures/$(printf '%s' "$run" | cut -d '|' -f 2)" none "" "" \
    "$TMP/good.log"
if ! judged "$TMP/silenced/$key" "$(printf '%s' "$run" | cut -d '|' -f 3)" "$TMP/good.log"; then
    bad "$key with its NOT EVALUATED silenced refuses its fixture: $(tail -n 1 "$TMP/judge.out")"
elif ! owed_differs "$key" "$TMP/judge.out"; then
    bad "$key with its NOT EVALUATED silenced passes its fixture unrefused"
fi

# A fitting reaches a judge as an argument and from nowhere else: a judge run straight from a
# shell that exports a fitting list judges the unjumpered capture as unwired.
plant tests/integration/app_captures/f411spi-unwired.capture none "" "" "$TMP/good.log"
: > "$TMP/build/CMakeCache.txt"
if ! KOS_WIRED=spi1-loopback KOS_FITTINGS=spi1-loopback KOS_CAPTURE="$TMP/good.log" \
        sh tests/integration/check_f411spi.sh "$TMP/build" "$PWD" cmake > "$TMP/judge.out" 2>&1; then
    bad "check_f411spi.sh takes a fitting from the environment: $(tail -n 1 "$TMP/judge.out")"
elif ! grep -qxF 'NOT EVALUATED: loopback (bench wiring absent)' "$TMP/judge.out"; then
    bad "check_f411spi.sh run with a fitting in the environment does not owe the loopback"
fi

BOARD_APPS="$(git ls-files 'user/apps/*/*/CMakeLists.txt' | grep -v '^user/apps/common/')"
[ -n "$BOARD_APPS" ] || fail "git ls-files found no board app, so the judge check below reads nothing"
for f in $BOARD_APPS; do
    app="${f#user/apps/}"
    app="${app%/CMakeLists.txt}"
    if grep -qE '^ *kickos_app_judge\(' "$f"; then
        continue
    fi
    if printf '%s\n' "$WAIVED" | grep -qxF -- "$app"; then
        continue
    fi
    bad "$app names no judge (kickos_app_judge) and is not on WAIVED"
done

[ "$rc" -eq 0 ] || exit 1
echo "PASS: every capture judge passes its fixture and refuses each damaged copy as its row names, and every board app names one"
