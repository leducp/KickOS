# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# CV1800B, its C906 main core: the rv64imac multilib, soft float. The core's FPU and vector unit
# stay off, sstatus.FS and VS being zero in every thread's frame.
#
# The extensions are spelled out as virt_rv64's cpu.cmake does. medany: rv64_start.inc's
# pre-translation code reaches its own symbols PC-relative at the physical alias the image is
# loaded at, while every VMA is high.
set(KICKOS_MCPU -march=rv64imac_zicsr_zifencei_zmmul_zaamo_zalrsc_zca -mabi=lp64 -mcmodel=medany)
