// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/image.h>

#include <kickos/arch/arch.h>
#include <kickos/aspace.h>
#include <kickos/chip_limits.h>
#include <kickos/config/system.h>
#include <kickos/grant.h>
#include <kickos/instance_local.h>
#include <kickos/kernel.h>
#include <kickos/klink.h>
#include <kickos/pools.h>
#include <kickos/kruntime.h>
#include <kickos/sys/cap_rights.h>
#include <kickos/sys/init.h>

#include "chip_tables.h"

extern "C"
{
    // The final link's table of header addresses, each the image's first code byte.
    extern kos_image_header const* const __kickos_image_table[] KICKOS_LINK_BOUND;
    extern kos_image_header const* const __kickos_image_table_end[] KICKOS_LINK_BOUND;

#if not KICKOS_ARCH_SIM
    extern unsigned char __kickos_build_id[] KICKOS_LINK_BOUND;
#if not KICKOS_HAVE_ASPACE
    extern unsigned char __kickos_image_data_in_place[] KICKOS_LINK_BOUND;
#endif
#endif

#if KICKOS_IMAGE_CAS
    // [lowest load, highest store] over every image's CAS window, which the switcher tests
    // before it walks the image table. Empty until the records are published.
    uintptr_t g_kickos_ucas_span[2] = {UINTPTR_MAX, 0};
#endif
}

namespace kickos
{
    namespace
    {
        // The table and every bound are link-time words, read through volatile so none folds
        // into a constant the kernel's code model cannot materialise.
        kos_image_header const* const* const volatile g_table = __kickos_image_table;
        kos_image_header const* const* const volatile g_table_end = __kickos_image_table_end;
#if not KICKOS_ARCH_SIM
        unsigned char* const volatile g_build_id = __kickos_build_id;
#if not KICKOS_HAVE_ASPACE
        unsigned char* const volatile g_data_in_place = __kickos_image_data_in_place;
#endif
#endif

        // One limit this kernel was built with, by name: what the host holds each program to
        // beside the image's own bounds (tools/image_check.py), a list being one row per entry.
        struct ImageLimit
        {
            char name[16];
            uint64_t a;
            uint64_t b;
        };

#if KICKOS_KERNEL_LINE_COUNT > 0
        constexpr uint64_t KERNEL_LINES[] = {KICKOS_KERNEL_LINES};
#endif

        // The numbers past the controller's own, one per pin.
#ifdef KICKOS_PIN_INTERRUPTS
        constexpr uint64_t PIN_LINES = KICKOS_CHIP_PIN_COUNT;
#else
        constexpr uint64_t PIN_LINES = 0;
#endif

        constexpr ImageLimit LIMITS[] = {
            {"header_size", sizeof(kos_image_header), 0},
            {"decl_size", sizeof(kos_task_decl), 0},
            {"grant_size", sizeof(kos_decl_grant), 0},
            {"init_args_size", sizeof(kos_init_args), 0},
            {"pools", offsetof(KernelPools, task_count), offsetof(KernelPools, decl_count)},
            {"align", alignof(kos_task_decl), alignof(kos_decl_grant)},
            // Of every chip: the check asks them where the chip states it has them.
            {"device_alias", BIT_BAND_ALIASES[0].base, BIT_BAND_ALIASES[0].size},
            {"aliased", BIT_BAND_DEVICES.base, BIT_BAND_DEVICES.size},
            {"sram_alias", BIT_BAND_ALIASES[1].base, BIT_BAND_ALIASES[1].size},
            {"checks", KICKOS_MEMORY_ENFORCED and not KICKOS_ARCH_SIM, KICKOS_MEMORY_ENFORCED},
            {"stack_align", KICKOS_STACK_ALIGN, 0},
            {"priority", KICKOS_PRIO_MIN, KICKOS_PRIO_MAX},
            {"cores", KICKOS_CORE_SET_ALL, 0},
            {"authority", KOS_AUTH_ALL, 0},
            {"grants", KICKOS_MAX_THREAD_WINDOWS, KICKOS_MAX_SPAWN_GRANTS},
            {"irq_lines", KICKOS_MAX_IRQ + PIN_LINES, 0},
#if KICKOS_LIBC_REENT
            {"reent", KICKOS_REENT_CELL_WORDS * sizeof(void*), KICKOS_REENT_CARVE_MAX},
#else
            {"reent", 0, 0},
#endif
#if not KICKOS_HAVE_ASPACE and not KICKOS_ARCH_SIM
            {"region", KICKOS_CHIP_REGION_GRANULE, KICKOS_CHIP_REGION_POW2},
            {"region_window", KICKOS_HAVE_MPU, 0},
#endif
        };

        template <size_t N>
        struct ImageLimits
        {
            ImageLimit row[N];
        };

        constexpr size_t LIMIT_ROWS = sizeof(LIMITS) / sizeof(LIMITS[0]) + KICKOS_KERNEL_LINE_COUNT
                                      + chip::window_apertures.count + chip::reserved_blocks.count
                                      + chip::port_apertures.count;

        constexpr ImageLimits<LIMIT_ROWS> image_limits()
        {
            ImageLimits<LIMIT_ROWS> all{};
            size_t n = 0;
            for (ImageLimit const& l : LIMITS)
            {
                all.row[n++] = l;
            }
            for (struct arch_reserved_block const& a : chip::window_apertures)
            {
                all.row[n++] = {"aperture", a.base, a.size};
            }
            for (struct arch_reserved_block const& a : chip::reserved_blocks)
            {
                all.row[n++] = {"reserved", a.base, a.size};
            }
            for (struct arch_reserved_block const& a : chip::port_apertures)
            {
                all.row[n++] = {"ports", a.base, a.size};
            }
#if KICKOS_KERNEL_LINE_COUNT > 0
            for (uint64_t const line : KERNEL_LINES)
            {
                all.row[n++] = {"kernel_line", line, 0};
            }
#endif
            return all;
        }

        // The section takes no memory on the target: the flags end its directive, and the line
        // comment after them drops the ones the compiler adds.
        __attribute__((used, section(".kickos_image_limits,\"\",%progbits\n#")))
        constinit ImageLimits<LIMIT_ROWS> const g_image_limits = image_limits();

#if KICKOS_IMAGE_CAS
        static_assert(offsetof(kos_image_header, cas_start) == KICKOS_IMAGE_HEADER_OFF_CAS_START
                          and offsetof(kos_image_header, cas_store)
                                  == KICKOS_IMAGE_HEADER_OFF_CAS_STORE,
                      "the switch reads each header's CAS window at these offsets");

        // Widens the switcher's span to the CAS window of header `h`.
        void ucas_span_add(kos_image_header const& h)
        {
            if (h.cas_start == 0)
            {
                return;
            }
            // A Thumb function's address carries bit 0, a stacked PC never does.
            uintptr_t start = h.cas_start;
#if defined(__thumb__)
            start = start & ~static_cast<uintptr_t>(1);
#endif
            if (start < g_kickos_ucas_span[0])
            {
                g_kickos_ucas_span[0] = start;
            }
            if (h.cas_store > g_kickos_ucas_span[1])
            {
                g_kickos_ucas_span[1] = h.cas_store;
            }
        }
#endif

        // Per instance: the multi-instance sim boots its kernels at once over one image. Where
        // no backend translates, the kernel reads each header where the link's table names it;
        // where one does, through the headers kept in the pools' storage.
        struct Records
        {
            size_t count;
            size_t decls; // every image's declarations together
        };
        constinit InstanceLocal<Records> g_records = {};

        uintptr_t addr(void const* p)
        {
            return reinterpret_cast<uintptr_t>(p);
        }

        void const* image_view(size_t image, uintptr_t a)
        {
            void* const alias = aspace_image_alias(image, reinterpret_cast<void const*>(a));
            if (alias != nullptr)
            {
                return alias;
            }
            return reinterpret_cast<void const*>(a);
        }

        // What the boot holds every header to before it reads another field of it: that it and
        // this kernel are one build. Every other rule was held when the system was linked.
        bool of_this_build(kos_image_header const& h)
        {
            struct
            {
                uintptr_t build_id;
                size_t header_size;
            } b = {0, sizeof(kos_image_header)};
#if not KICKOS_ARCH_SIM
            b.build_id = addr(g_build_id);
#endif
#define KOS_IMAGE_BUILD_RULE(name, text, ...)                                                      \
    if (not (__VA_ARGS__))                                                                         \
    {                                                                                              \
        return false;                                                                              \
    }
#include <kickos/sys/image_rules.def>
            return true;
        }

        // The kernel's own view of a header image `image`'s view names.
        kos_image_header const* kernel_view(size_t image, kos_image_header const* h)
        {
            void* const alias = aspace_image_alias(image, h);
            if (alias != nullptr)
            {
                return static_cast<kos_image_header const*>(alias);
            }
            return h;
        }

        kos_image_header const* header_of(size_t i)
        {
#if KICKOS_HAVE_ASPACE
            return pool_local(kickos_kernel_pools.image_headers)[i];
#else
            return g_table[i];
#endif
        }
    }

    void image_records_publish(void)
    {
        size_t const n = static_cast<size_t>(addr(g_table_end) - addr(g_table))
                         / sizeof(kos_image_header const*);
        // The init's program and one per task, the most the pools hold.
        if (n == 0 or n > static_cast<size_t>(kickos_kernel_pools.task_count) + 1u)
        {
            kpanic("more programs than the task pool holds");
        }
        Records& r = g_records.get();
        for (size_t i = 0; i < n; i++)
        {
            kos_image_header const* const h = kernel_view(i, g_table[i]);
            if (not of_this_build(*h))
            {
                kpanic("a program is not from the kernel's build");
            }
#if KICKOS_HAVE_ASPACE
            pool_local(kickos_kernel_pools.image_headers)[r.count] = h;
#elif not KICKOS_ARCH_SIM
            // Where the loader placed .data where it runs, its template is filled here, before
            // anything writes it, for the image's start stub to copy back at every start.
            if (addr(g_data_in_place) != 0 and h->data_load != h->data_start)
            {
                kmemcpy(reinterpret_cast<void*>(h->data_load),
                        reinterpret_cast<void const*>(h->data_start),
                        static_cast<size_t>(h->data_end - h->data_start));
            }
#endif
#if KICKOS_IMAGE_CAS
            ucas_span_add(*h);
#endif
            r.count++;
            // A task's number is held to this total alone, then indexes the pool.
            if (h->decl_count > static_cast<size_t>(kickos_kernel_pools.decl_count) - r.decls)
            {
                kpanic("more declarations than the task pool holds");
            }
            r.decls = r.decls + h->decl_count;
        }
        kickos_image_thread_return
            = reinterpret_cast<void (*)(void)>(header_of(0)->thread_return);
    }

    size_t image_count(void)
    {
        return g_records.get().count;
    }

    kos_image_header const& image_record(size_t i)
    {
        return *header_of(i);
    }

    namespace
    {
        // The image holding declaration i, and i's place in it; r.count past the last.
        size_t decl_image(size_t i, size_t* local)
        {
            Records const& r = g_records.get();
            size_t k = 0;
            while (k < r.count and i >= header_of(k)->decl_count)
            {
                i = i - header_of(k)->decl_count;
                k++;
            }
            *local = i;
            return k;
        }

        // The image whose declaration array holds `d`.
        size_t decl_owner(kos_task_decl const* d)
        {
            Records const& r = g_records.get();
            for (size_t k = 0; k + 1 < r.count; k++)
            {
                kos_task_decl const* const first
                    = static_cast<kos_task_decl const*>(image_view(k, header_of(k)->decls));
                if (d >= first and d < first + header_of(k)->decl_count)
                {
                    return k;
                }
            }
            return r.count - 1;
        }
    }

    kos_task_decl const* image_decl(size_t i)
    {
        Records const& r = g_records.get();
        size_t local = 0;
        size_t const k = decl_image(i, &local);
        if (k >= r.count)
        {
            return nullptr;
        }
        return static_cast<kos_task_decl const*>(image_view(k, header_of(k)->decls)) + local;
    }

    size_t image_decl_count(void)
    {
        return g_records.get().decls;
    }

    size_t image_of_decl(size_t i)
    {
        size_t local = 0;
        return decl_image(i, &local);
    }

    uintptr_t image_decl_start(size_t i)
    {
        size_t local = 0;
        return header_of(decl_image(i, &local))->decl_start;
    }

    char const* image_decl_name(kos_task_decl const* d)
    {
        size_t const k = decl_owner(d);
        return static_cast<char const*>(image_view(k, header_of(k)->decls + d->name));
    }

    kos_decl_grant const* image_decl_grants(kos_task_decl const* d)
    {
        size_t const k = decl_owner(d);
        return static_cast<kos_decl_grant const*>(image_view(k, header_of(k)->decls + d->grants));
    }

    void image_thread_return_select(size_t i)
    {
        kickos_image_thread_return
            = reinterpret_cast<void (*)(void)>(header_of(i)->thread_return);
    }
}

void (*kickos_image_thread_return)(void) = nullptr;
