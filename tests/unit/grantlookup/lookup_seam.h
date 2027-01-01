// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The kernel the lookups ask, faked: kos_window_get answers `windows`, kos_sleep_for records and
// runs `on_sleep`, kos_thread_exit throws Exit. Each table's user entries are defined here too.
//
// HOST-ONLY. These are public kos_* names, which a target image linking this TU would take
// from the executable instead of the syscall stubs.

#ifndef KICKOS_TESTS_UNIT_GRANTLOOKUP_LOOKUP_SEAM_H
#define KICKOS_TESTS_UNIT_GRANTLOOKUP_LOOKUP_SEAM_H

#include <kickos/sys.h>
#include <kickos/sys/init_status.h>
#include <kickos/sys/table.h>

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <vector>

namespace seam
{
    // The calling task's windows, in place order.
    extern std::vector<kos_window> windows;
    // What a refused kos_window_get leaves in *out, which the kernel never writes.
    extern kos_window stale;
    // Every index kos_window_get was asked, in order.
    extern std::vector<uint32_t> asked;
    // Every kos_sleep_for duration in nanoseconds, in order.
    extern std::vector<int64_t> sleeps;
    // Run after each sleep is recorded.
    extern std::function<void()> on_sleep;

    // What a user entry saw, what it prints first, and the code it exits with itself, or -1 to
    // return.
    extern kos_self_t const* entered;
    // The record an entry saw, copied, which outlives an entry frame its exit unwinds.
    extern kos_table_task entered_record;
    extern char const* entry_print;
    // Run as the entry is entered, with its `self`.
    extern std::function<void(kos_self_t const*)> entry_seen;
    extern int entry_exit;

    struct Exit
    {
        int code;
    };

    // What an entry takes as `self`: a copy of its table record, and the argv its task started with.
    struct TaskSelf
    {
        kos_table_task task;
        int argc;
        char** argv;
    };

    void reset();

    kos_window window(uintptr_t base, uint32_t size, uint8_t kind, uint8_t flags);

    // The table record named `name`, which must exist.
    kos_self_t const* task(char const* name);
    // What a lookup answered and wrote, over an `out` that held no zero.
    template <typename T>
    struct Found
    {
        int rc;
        T out;
    };

    // The lookups of <kickos/sys.h>, <kickos/driver/held_line.h> and <kickos/driver/line_arm.h> as the task `self`
    // runs them, none for a null `self`.
    Found<kos_cap_t> endpoint(kos_self_t const* self, char const* name);
    Found<kos_cap_t> served(kos_self_t const* self, char const* name);
    Found<kos_cap_t> hold(kos_self_t const* self, char const* path);
    Found<struct kos_event> event(kos_self_t const* self, char const* name);
    Found<uint16_t const*> addresses(kos_self_t const* self, char const* path, uint32_t* count);
    Found<kos_cap_t> watcher(kos_self_t const* self, uint32_t i, uint32_t* badge);
    Found<struct kos_window> device(kos_self_t const* self, char const* name);
    Found<struct kos_window> memory(kos_self_t const* self, char const* name);
    Found<struct kos_window> ports(kos_self_t const* self, char const* name);
    Found<kos_line_t> irq(kos_self_t const* self, char const* name);
    uint16_t held_line(kos_self_t const* self, char const* device);
    Found<struct kos_event> lines_arm(kos_self_t const* self, char const* device, struct kos_event given);
    // The lines kos_irq_ack was called with, and what it answers.
    extern std::vector<kos_cap_t> acked;
    extern int ack_rc;
    int task_status(kos_self_t const* self, uint32_t i, struct kos_task_status* out);
    // A task's place in the table.
    uint32_t index_of(char const* name);
    // Where task `name` sits among `watcher`'s watches, which indexes the watcher's status block.
    uint32_t watched_at(char const* watcher, char const* name);

    // A page-aligned status block of `size` bytes, zeroed, unmapped at destruction.
    class StatusBlock
    {
    public:
        explicit StatusBlock(uint32_t size);
        ~StatusBlock();
        StatusBlock(StatusBlock const&) = delete;
        StatusBlock& operator=(StatusBlock const&) = delete;

        kickos::init::StatusRecord* record(uint32_t task);
        uintptr_t base() const;
        uint32_t size() const;

    private:
        void* page_;
        uint32_t size_;
    };
}

#endif
