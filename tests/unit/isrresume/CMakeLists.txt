# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The frame x86_64's interrupt exit resumes, and where it ends the lock span.
kickos_add_unit_test(NAME isr_resume
  SOURCES isr_resume.cc
  INCLUDES "${PROJECT_SOURCE_DIR}")

# x86_64's software controller: a carried raise against the mask and the discard.
kickos_add_unit_test(NAME soft_irq
  SOURCES soft_irq.cc
  INCLUDES "${PROJECT_SOURCE_DIR}")
