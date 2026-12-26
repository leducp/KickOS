// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The image records: every image's header (<kickos/sys/image.h>), read in place.

#ifndef KICKOS_IMAGE_H
#define KICKOS_IMAGE_H

#include <kickos/config/system.h>
#include <kickos/sys/image_offsets.h>
#include <kickos/sys/image.h>

#include <stddef.h>
#include <stdint.h>

// The arches with no atomic, whose switch restarts a user CAS interrupted in its window.
#if defined(__ARM_ARCH_6M__) or defined(__RX__)
#define KICKOS_IMAGE_CAS 1
#else
#define KICKOS_IMAGE_CAS 0
#endif

namespace kickos
{
    // Before root exists: publishes every header of the link's table, or panics where one is not
    // from this kernel's build, or where the pools hold fewer programs or declarations. The kernel
    // reads every other field unchecked: the host held each to
    // <kickos/sys/image_rules.def> when it linked the system (tools/image_check.py).
    void image_records_publish(void);

    size_t image_count(void);

    // Published records only, read through the kernel's own view of the header.
    kos_image_header const& image_record(size_t i);

    // The declarations of every image, numbered in image order: declaration i through the
    // kernel's view, null past the last.
    kos_task_decl const* image_decl(size_t i);

    // How many declarations every image holds together.
    size_t image_decl_count(void);

    // The image holding declaration i, image_count() past the last.
    size_t image_of_decl(size_t i);

    // The entry the entry thread of declaration i's task takes, in its image.
    uintptr_t image_decl_start(size_t i);

    // A declaration's NUL-terminated name, through the kernel's view.
    char const* image_decl_name(kos_task_decl const* d);

    // A declaration's grant_count static grants, through the kernel's view.
    kos_decl_grant const* image_decl_grants(kos_task_decl const* d);

    // Seats kickos_image_thread_return with image i's, which the next arch_context_init plants.
    // Caller holds IrqLock.
    void image_thread_return_select(size_t i);
}

// Where an unprivileged thread's entry function returns to, in its image's view, published with
// image 0's record and selected per thread by image_thread_return_select; the arch backends
// plant it.
extern "C" void (*kickos_image_thread_return)(void);

#endif
