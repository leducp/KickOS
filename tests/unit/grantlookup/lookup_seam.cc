// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "lookup_seam.h"

#include <kickos/driver/held_line.h>
#include <kickos/driver/line_arm.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/init.h>
#include <kickos/sys/task_enter.h>

#include <gtest/gtest.h>

#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

namespace seam
{
    std::vector<kos_window> windows;
    kos_window stale = {};
    std::vector<uint32_t> asked;
    std::vector<kos_cap_t> acked;
    int ack_rc = 0;
    std::vector<int64_t> sleeps;
    std::function<void()> on_sleep;
    kos_self_t const* entered = nullptr;
    kos_table_task entered_record = {};
    std::function<void(kos_self_t const*)> entry_seen;
    char const* entry_print = nullptr;
    int entry_exit = -1;

    void reset()
    {
        windows.clear();
        stale = kos_window{};
        asked.clear();
        acked.clear();
        ack_rc = 0;
        sleeps.clear();
        on_sleep = nullptr;
        entered = nullptr;
        entered_record = {};
        entry_seen = nullptr;
        entry_print = nullptr;
        entry_exit = -1;
    }

    kos_window window(uintptr_t base, uint32_t size, uint8_t kind, uint8_t flags)
    {
        kos_window w = {};
        w.address = reinterpret_cast<void*>(base);
        w.size = size;
        w.kind = kind;
        w.flags = flags;
        return w;
    }

    uint32_t index_of(char const* name)
    {
        auto const tasks = reinterpret_cast<kos_table_task const*>(kickos_table + 1);
        auto const strings = kos_table_strings(kickos_table);
        for (uint32_t i = 0; i < kickos_table->task_count; i++)
        {
            if (strcmp(&strings[tasks[i].name], name) == 0)
            {
                return i;
            }
        }
        ADD_FAILURE() << "no task named " << name << " in the table";
        return 0;
    }

    uint32_t watched_at(char const* watcher, char const* name)
    {
        auto const tasks = reinterpret_cast<kos_table_task const*>(kickos_table + 1);
        auto const grants = reinterpret_cast<kos_table_grant const*>(tasks + kickos_table->task_count);
        auto const refs = reinterpret_cast<kos_table_ref const*>(grants + kickos_table->grant_count);
        kos_table_task const& w = tasks[index_of(watcher)];
        uint32_t const watched = index_of(name);
        for (uint32_t k = 0; k < w.watch_count; k++)
        {
            if (refs[w.first_watch + k].task == watched)
            {
                return k;
            }
        }
        ADD_FAILURE() << watcher << " does not watch " << name;
        return 0;
    }

    namespace
    {
        uintptr_t index_of_record(kos_self_t const* self)
        {
            return static_cast<uintptr_t>(self - reinterpret_cast<kos_table_task const*>(kickos_table + 1));
        }
    }

    kos_self_t const* task(char const* name)
    {
        return reinterpret_cast<kos_table_task const*>(kickos_table + 1) + index_of(name);
    }

    namespace
    {
        // A null `self` is the unset word: the index plus one wraps to zero.
        void run_as(kos_self_t const* self)
        {
            if (self == nullptr)
            {
                kickos_self_enter(~uintptr_t{0});
                return;
            }
            kickos_self_enter(index_of_record(self));
        }
    }

    namespace
    {
        template <typename T, typename Call>
        Found<T> found(Call call)
        {
            Found<T> f = {};
            memset(&f.out, 0xA5, sizeof(f.out));
            f.rc = call(&f.out);
            return f;
        }
    }

    Found<kos_cap_t> endpoint(kos_self_t const* self, char const* name)
    {
        run_as(self);
        return found<kos_cap_t>([&](kos_cap_t* out) { return kos_find_endpoint(name, out); });
    }

    Found<kos_cap_t> served(kos_self_t const* self, char const* name)
    {
        run_as(self);
        return found<kos_cap_t>([&](kos_cap_t* out) { return kos_find_served(name, out); });
    }

    Found<kos_cap_t> hold(kos_self_t const* self, char const* name)
    {
        run_as(self);
        return found<kos_cap_t>([&](kos_cap_t* out) { return kos_find_hold(name, out); });
    }

    Found<struct kos_event> event(kos_self_t const* self, char const* name)
    {
        run_as(self);
        return found<struct kos_event>([&](struct kos_event* out) { return kos_find_event(name, out); });
    }

    Found<struct kos_window> device(kos_self_t const* self, char const* name)
    {
        run_as(self);
        return found<struct kos_window>([&](struct kos_window* out) { return kos_find_device(name, out); });
    }

    Found<struct kos_window> memory(kos_self_t const* self, char const* name)
    {
        run_as(self);
        return found<struct kos_window>([&](struct kos_window* out) { return kos_find_memory(name, out); });
    }

    Found<struct kos_window> ports(kos_self_t const* self, char const* name)
    {
        run_as(self);
        return found<struct kos_window>([&](struct kos_window* out) { return kos_find_ports(name, out); });
    }

    Found<kos_line_t> irq(kos_self_t const* self, char const* name)
    {
        run_as(self);
        return found<kos_line_t>([&](kos_line_t* out) { return kos_find_irq(name, out); });
    }

    Found<uint16_t const*> addresses(kos_self_t const* self, char const* path, uint32_t* count)
    {
        run_as(self);
        return found<uint16_t const*>([&](uint16_t const** out) { return kos_find_addresses(path, out, count); });
    }

    Found<kos_cap_t> watcher(kos_self_t const* self, uint32_t i, uint32_t* badge)
    {
        run_as(self);
        return found<kos_cap_t>([&](kos_cap_t* out) { return kos_find_watcher(i, out, badge); });
    }

    uint16_t held_line(kos_self_t const* self, char const* device)
    {
        run_as(self);
        return kickos::driver::held_line(device);
    }

    Found<struct kos_event> lines_arm(kos_self_t const* self, char const* device, struct kos_event given)
    {
        run_as(self);
        return found<struct kos_event>([&](struct kos_event* out) { return kickos::driver::lines_arm(device, given, out); });
    }

    int task_status(kos_self_t const* self, uint32_t i, struct kos_task_status* out)
    {
        run_as(self);
        return kos_task_status(i, out);
    }

    StatusBlock::StatusBlock(uint32_t size)
        : page_{mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)}
        , size_{size}
    {
        if (page_ == MAP_FAILED)
        {
            ADD_FAILURE() << "no status block";
            page_ = nullptr;
        }
    }

    StatusBlock::~StatusBlock()
    {
        if (page_ != nullptr)
        {
            munmap(page_, size_);
        }
    }

    kickos::init::StatusRecord* StatusBlock::record(uint32_t task)
    {
        return static_cast<kickos::init::StatusRecord*>(page_) + task;
    }

    uintptr_t StatusBlock::base() const
    {
        return reinterpret_cast<uintptr_t>(page_);
    }

    uint32_t StatusBlock::size() const
    {
        return size_;
    }
}

namespace
{
    void enter(kos_self_t const* self)
    {
        seam::entered = self;
        seam::entered_record = *self;
        if (seam::entry_seen)
        {
            seam::entry_seen(self);
        }
        if (seam::entry_print != nullptr)
        {
            printf("%s", seam::entry_print);
        }
        if (seam::entry_exit >= 0)
        {
            kos_thread_exit(seam::entry_exit);
        }
    }
}

extern "C"
{

int kos_window_get(uint32_t index, struct kos_window* out)
{
    seam::asked.push_back(index);
    if (out == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (index >= seam::windows.size())
    {
        *out = seam::stale;
        return -KOS_EINVAL;
    }
    *out = seam::windows[index];
    out->place = static_cast<uint16_t>(index);
    return 0;
}

int kos_irq_ack(kos_cap_t irq_cap)
{
    seam::acked.push_back(irq_cap);
    return seam::ack_rc;
}

void kos_sleep_for(kos_duration_t d)
{
    seam::sleeps.push_back(d.ns);
    if (seam::on_sleep)
    {
        seam::on_sleep();
    }
}

void kos_thread_exit(int code)
{
    throw seam::Exit{code};
}

// The host runs every constructor before main: no image startup to walk, and no image data a
// start copies.
void kickos_image_start_once(void)
{
}

void kickos_image_crt0(void)
{
}

// The system's arguments, which a program without its own reaches.
struct kos_init_args kickos_init_args = {0, nullptr};

// A program image's start, which runs the program its table names: the compositions' `main` has none.
void kickos_program_entry(void* args)
{
    auto const a = static_cast<kos_task_args*>(args);
    kos_table_task const* const t = kickos_task_enter(a);
    struct Program
    {
        char const* name;
        void (*run)(kos_self_t const*);
    };
    static Program const programs[] = {
        {"main", enter},
        {"health", enter},
        {"sensor", enter},
    };
    auto const strings = kos_table_strings(kickos_table);
    char const* const name = &strings[t->program];
    for (Program const& p : programs)
    {
        if (strcmp(p.name, name) == 0)
        {
            seam::TaskSelf self = {*t, static_cast<int>(a->argc), a->argv};
            p.run(&self.task);
            fflush(stdout);
            fflush(stderr);
            kos_thread_exit(0);
        }
    }
    throw seam::Exit{-1};
}

}
