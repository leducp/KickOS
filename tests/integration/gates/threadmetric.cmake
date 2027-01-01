# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2027 Philippe Leduc
#
# The Thread-Metric images, present where THREAD_METRIC_DIR names the suite.

get_property(_threadmetric GLOBAL PROPERTY THREADMETRIC_IMAGES)
foreach(_image IN LISTS _threadmetric)
  kickos_unbooted(${_image} "a run that measures: its counts are read, not judged")
endforeach()
