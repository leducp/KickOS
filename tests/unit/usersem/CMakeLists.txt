# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# user/src/sem.cc over the sim's compare-and-swap, with a scripted kernel behind the word wait and
# a clock the script advances.
kickos_add_unit_test(NAME user_sem
  SOURCES sem_wait.cc "${PROJECT_SOURCE_DIR}/user/src/sem.cc"
          "${PROJECT_SOURCE_DIR}/user/src/arch/sim/user_cas.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include"
  KERNEL)

# The std::chrono conversions of <kickos/kos.h>, hosted, over a scripted clock.
kickos_add_unit_test(NAME kos_chrono
  SOURCES kos_chrono.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include"
  KERNEL)

# kos::Mutex and kos::Semaphore under the standard locks, over the real user/src/mutex.cc and
# sem.cc, with a scripted kernel behind their contended entries, and the moves of kos::Irq and
# kos::Notification.
kickos_add_unit_test(NAME kos_locks
  SOURCES kos_locks.cc "${PROJECT_SOURCE_DIR}/user/src/mutex.cc"
          "${PROJECT_SOURCE_DIR}/user/src/mutex_take.cc"
          "${PROJECT_SOURCE_DIR}/user/src/sem.cc"
          "${PROJECT_SOURCE_DIR}/user/src/arch/sim/user_cas.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include"
  KERNEL)
