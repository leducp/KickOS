// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kos_window_take and kos_window_release over the REAL system-call, address-space and task layers
// at the translating posture: the place each takes and frees, each refusal and that it changes
// nothing, what the rest of the system sees between two passes, and a kill in each gap.

#include "../common/seam_pools.h"

#include <kickos/dma.h>
#include <kickos/task.h>

#include <setjmp.h>
#include <stdint.h>

#include "stub_seam.h"
#include "sys_fixture.h"

extern "C"
{
    alignas(4096) unsigned char g_sys_image[SYS_IMAGE_BYTES];
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            kos_window const ONE = {reinterpret_cast<void*>(STUB_DEVICE_BASE), STUB_DEVICE_SIZE, 0u, KOS_WINDOW_DEVICE, 0};
            kos_window const WIDE = {reinterpret_cast<void*>(STUB_WIDE_DEVICE_BASE), STUB_WIDE_DEVICE_SIZE, 0u, KOS_WINDOW_DEVICE, 0};

            uintptr_t base_of(kos_window const& w)
            {
                return reinterpret_cast<uintptr_t>(w.address);
            }
            constexpr uint32_t WIDE_PAGES = STUB_WIDE_DEVICE_SIZE / SYS_GRANULE;
            static_assert(WIDE_PAGES > ASPACE_MAP_PASS_PAGES, "a wide window takes passes");

            Thread* g_victim = nullptr;
            jmp_buf g_slain;
            uint32_t g_slay_at = 0;
            void (*g_between)() = nullptr;
            uint32_t g_gaps = 0;

            void gap_hook(uint32_t at)
            {
                if (running() != g_victim)
                {
                    return;
                }
                g_gaps++;
                if (g_between != nullptr)
                {
                    Thread* const c = running();
                    g_between();
                    running() = c;
                }
                if (at == g_slay_at)
                {
                    longjmp(g_slain, 1);
                }
            }

            class WindowSpace;
            WindowSpace* g_test = nullptr;

            class WindowSpace : public SysFixture
            {
              public:
                void SetUp() override
                {
                    SysFixture::SetUp();
                    ASSERT_TRUE(dma_blocks_seat());
                    g_test = this;
                    g_periph = {};
                    mate_ = member(6, MAIN_PRIO, task_);
                }

                void TearDown() override
                {
                    on_window(nullptr);
                    g_between = nullptr;
                    SysFixture::TearDown();
                }

                // Each thread that asks reads its `window` from its own page.
                int32_t take_at(Thread* t, uintptr_t va, kos_window const& w, uint32_t* place)
                {
                    *host<kos_window>(va) = w;
                    return value(call_as(t, KOS_SYS_WINDOW_TAKE, va), place);
                }

                int32_t take(kos_window const& w, uint32_t* place = nullptr)
                {
                    uint32_t at = 0;
                    if (place == nullptr)
                    {
                        place = &at;
                    }
                    return take_at(main_, uva(MAIN_PARAMS, WINDOWS_AT), w, place);
                }

                int32_t mate_take(kos_window const& w, uint32_t* place)
                {
                    return take_at(mate_, uva(EDIT_PARAMS, WINDOWS_AT), w, place);
                }

                static int32_t release(Thread* t, uint32_t place)
                {
                    return err(call_as(t, KOS_SYS_WINDOW_RELEASE, place));
                }

                int32_t get(Thread* t, uint32_t place, kos_window* w)
                {
                    int32_t const rc = err(call_as(t, KOS_SYS_WINDOW_GET, place, va_word_at()));
                    *w = *host<kos_window>(va_word_at());
                    return rc;
                }

                uintptr_t va_word_at() const
                {
                    return uva(EDIT_OUT);
                }

                static int32_t clock_gate(Thread* t, uint32_t place)
                {
                    return err(call_as(t, KOS_SYS_PERIPH_ENABLE, place));
                }

                // How many pages of [base, base + pages) `t`'s space maps, anywhere.
                static uint32_t mapped(Thread const* t, uintptr_t base, uint32_t pages)
                {
                    VirtualRanges const* const ranges = domain_ranges(thread_domain(t));
                    uint32_t n = 0;
                    for (size_t i = 0; i < VirtualRanges::capacity(); i++)
                    {
                        VirtualRange const* const e = ranges->at(i);
                        for (uint32_t p = 0; e != nullptr and p < e->pages; p++)
                        {
                            arch_phys_addr_t const pa = arch_aspace_frame_at(
                                domain_space(thread_domain(t)), e->base + p * G);
                            if (pa >= base and pa < base + pages * G)
                            {
                                n++;
                            }
                        }
                    }
                    return n;
                }

                static size_t ranges_of(Thread const* t)
                {
                    return domain_ranges(thread_domain(t))->count();
                }

                static bool free_now(kos_window const& w)
                {
                    return dev_window_free(base_of(w), w.size);
                }

                // `t` slain at its `at`-th gap inside `call`, then run to its end: false where the
                // call opens fewer.
                template <typename Call>
                bool slay_at(Thread* t, uint32_t at, Call call)
                {
                    sys_seam_reset();
                    g_victim = t;
                    g_slay_at = at;
                    g_gaps = 0;
                    on_window(gap_hook);
                    bool slain = true;
                    if (setjmp(g_slain) == 0)
                    {
                        call();
                        slain = false;
                    }
                    on_window(nullptr);
                    if (slain)
                    {
                        running() = t;
                        run_exit(KOS_EXIT_CANCELLED);
                        running() = main_;
                    }
                    return slain;
                }

                template <typename Call>
                uint32_t gaps(void (*between)(), Call call)
                {
                    g_between = between;
                    EXPECT_FALSE(slay_at(main_, UINT32_MAX, call));
                    g_between = nullptr;
                    return g_gaps;
                }

                void kill_in_each_gap(bool releasing);

                Thread* mate_ = nullptr;
            };

            TEST_F(WindowSpace, a_window_takes_the_lowest_free_place_and_no_other_one_moves)
            {
                uint32_t place = 9;
                EXPECT_EQ(take(WIDE, &place), 0);
                EXPECT_EQ(place, 0u);
                EXPECT_EQ(take(ONE, &place), 0);
                EXPECT_EQ(place, 1u);
                EXPECT_EQ(mapped(mate_, base_of(WIDE), WIDE_PAGES), WIDE_PAGES);

                EXPECT_EQ(release(mate_, 0), 0) << "a sibling gives back what another took";
                EXPECT_EQ(mapped(main_, base_of(WIDE), WIDE_PAGES), 0u);
                kos_window w = {};
                EXPECT_EQ(get(main_, 0, &w), -KOS_EBADF);
                ASSERT_EQ(get(mate_, 1, &w), 0) << "the other place keeps its number";
                EXPECT_EQ(arch_aspace_frame_at(domain_space(thread_domain(main_)), base_of(w)),
                          base_of(ONE));
                EXPECT_EQ(clock_gate(mate_, 1), 0);
                EXPECT_EQ(g_periph.base, base_of(ONE));
                EXPECT_EQ(clock_gate(mate_, 0), -KOS_EBADF);

                EXPECT_EQ(take(WIDE, &place), 0);
                EXPECT_EQ(place, 0u);
            }

            uint32_t g_left = 0;

            void count_mapped()
            {
                g_left += WindowSpace::mapped(running(), base_of(WIDE), WIDE_PAGES);
            }

            TEST_F(WindowSpace, the_device_goes_off_once_no_page_of_it_is_mapped)
            {
                ASSERT_EQ(take(WIDE), 0);
                g_left = 0;
                count_mapped();
                ASSERT_EQ(g_left, WIDE_PAGES) << "fixture: the probe counts nothing";
                g_left = 0;
                g_periph_disable_probe = count_mapped;
                EXPECT_EQ(release(main_, 0), 0);
                EXPECT_EQ(g_periph_disables, 1u);
                EXPECT_EQ(g_left, 0u) << "the device went off under a thread that reaches it";
            }

            TEST_F(WindowSpace, the_console_s_window_stays_with_the_task_that_serves_it)
            {
                ASSERT_EQ(take(ONE), 0);
                g_console_window_served = true;
                EXPECT_EQ(release(main_, 0), -KOS_EBUSY);
                EXPECT_EQ(g_periph_disables, 0u);
                g_console_window_served = false;
                EXPECT_EQ(release(main_, 0), 0);
            }

            TEST_F(WindowSpace, a_release_shuts_the_device_then_another_task_takes_it_at_once)
            {
                kos_task_t h = KOS_TASK_NONE;
                running() = main_;
                h = new_task(main_, 0, 0, 0);
                Thread* const other = entry_of(h);
                ASSERT_NE(other, nullptr);
                seat_authority(other, KOS_AUTH_MEMORY);
                uintptr_t const page = reserve(other, G, 0);
                uint32_t place = 0;
                ASSERT_EQ(take(ONE, &place), 0);
                EXPECT_EQ(take_at(other, page, ONE, &place), -KOS_EBUSY);
                EXPECT_EQ(g_periph_disables, 0u);

                EXPECT_EQ(release(main_, 0), 0);
                ASSERT_EQ(g_periph_disables, 1u);
                EXPECT_EQ(g_periph_disabled[0], base_of(ONE));
                EXPECT_EQ(g_periph_disables_held, 1u) << "shut while no other may hold it";
                EXPECT_EQ(take_at(other, page, ONE, &place), 0);
                EXPECT_EQ(place, 0u);
                EXPECT_EQ(release(main_, 0), -KOS_EBADF) << "it is another task's now";
            }

            TEST_F(WindowSpace, each_refusal_changes_nothing)
            {
                uintptr_t const block = reserve_only(G);
                size_t const before = ranges_of(main_);
                auto const refused = [&](kos_window w, uint32_t auth) {
                    seat_authority(main_, auth);
                    int32_t const rc = take(w);
                    seat_authority(main_, KOS_AUTH_ALL);
                    EXPECT_EQ(ranges_of(main_), before);
                    EXPECT_TRUE(free_now(ONE));
                    return rc;
                };
                uint32_t place = 0;
                auto const from = [&](uintptr_t va) {
                    return value(call_as(main_, KOS_SYS_WINDOW_TAKE, va), &place);
                };
                EXPECT_EQ(from(0), -KOS_EINVAL);
                EXPECT_EQ(from(uva(0) + 1u), -KOS_EINVAL);
                EXPECT_EQ(from(base_of(ONE)), -KOS_EFAULT);
                uint32_t const all = KOS_AUTH_ALL;
                EXPECT_EQ(refused({reinterpret_cast<void*>(block), G, 0u, KOS_WINDOW_MEMORY, 0}, all), -KOS_EINVAL);
                EXPECT_EQ(refused({ONE.address, G, 0u, 7, 0}, all), -KOS_EINVAL);
                EXPECT_EQ(refused({ONE.address, 0, 0u, KOS_WINDOW_DEVICE, 0}, all), -KOS_EINVAL);
                EXPECT_EQ(refused({ONE.address, G, 0u, KOS_WINDOW_DEVICE, KOS_WINDOW_RO}, all),
                          -KOS_EINVAL);
                EXPECT_EQ(refused({reinterpret_cast<void*>(base_of(ONE) + G), G, 0u, KOS_WINDOW_DEVICE, 0}, all), -KOS_EINVAL);
                EXPECT_EQ(refused({reinterpret_cast<void*>(0x3F8u), 8, 0u, KOS_WINDOW_PORTS, 0}, all), -KOS_ENOTSUP);
                EXPECT_EQ(refused(ONE, all & ~KOS_AUTH_MEMORY), -KOS_EPERM);
                g_device_masters_bus = true;
                EXPECT_EQ(refused(ONE, all & ~KOS_AUTH_BUS_MASTER), -KOS_EPERM);
                g_device_masters_bus = false;
                EXPECT_EQ(g_periph_disables, 0u);

                EXPECT_EQ(release(main_, 0), -KOS_EBADF);
                EXPECT_EQ(release(main_, KICKOS_MAX_THREAD_WINDOWS), -KOS_EBADF);
                EXPECT_EQ(release(main_, UINT32_MAX), -KOS_EBADF);
            }

            TEST_F(WindowSpace, a_full_list_is_out_of_memory_and_a_held_device_is_busy_first)
            {
                for (uint32_t i = 0; i < KICKOS_MAX_THREAD_WINDOWS; i++)
                {
                    uint32_t place = 9;
                    ASSERT_EQ(take({reinterpret_cast<void*>(base_of(WIDE) + i * G), G, 0u, KOS_WINDOW_DEVICE, 0}, &place), 0);
                    EXPECT_EQ(place, i);
                }
                EXPECT_EQ(take(WIDE), -KOS_EBUSY);
                EXPECT_EQ(take(ONE), -KOS_ENOMEM);
                EXPECT_TRUE(free_now(ONE));
                EXPECT_EQ(release(main_, 2), 0);
                uint32_t place = 9;
                EXPECT_EQ(take(ONE, &place), 0);
                EXPECT_EQ(place, 2u);
            }

            uint32_t g_part_way = 0;

            // What the rest of the task and of the system is answered between two passes.
            void nobody_has_it()
            {
                kos_window w = {};
                Thread* const mate = g_test->mate_;
                EXPECT_EQ(g_test->get(mate, 0, &w), -KOS_EBADF);
                EXPECT_EQ(g_test->clock_gate(mate, 0), -KOS_EBADF);
                EXPECT_EQ(g_test->release(mate, 0), -KOS_EBADF);
                if (g_test->mapped(mate, base_of(WIDE), WIDE_PAGES) == 0)
                {
                    return; // given back, the call not returned yet
                }
                g_part_way++;
                EXPECT_FALSE(g_test->free_now(WIDE)) << "a page may still be mapped";
                uint32_t place = 9;
                EXPECT_EQ(g_test->mate_take(WIDE, &place), -KOS_EBUSY);
                if (g_gaps == 1)
                {
                    EXPECT_EQ(g_test->mate_take(ONE, &place), 0);
                    EXPECT_EQ(place, 1u) << "the place is not free yet";
                    EXPECT_EQ(g_test->release(mate, 1), 0);
                }
            }

            TEST_F(WindowSpace, a_window_part_way_is_nobodys)
            {
                uint32_t place = 9;
                g_part_way = 0;
                (void)gaps(nobody_has_it, [&] { EXPECT_EQ(take(WIDE, &place), 0); });
                EXPECT_EQ(g_part_way, 1u);
                EXPECT_EQ(place, 0u);
                EXPECT_EQ(mapped(mate_, base_of(WIDE), WIDE_PAGES), WIDE_PAGES);
                kos_window w = {};
                EXPECT_EQ(get(mate_, 0, &w), 0);
                EXPECT_EQ(w.size, WIDE.size);
                (void)gaps(nobody_has_it, [&] { EXPECT_EQ(release(main_, 0), 0); });
                EXPECT_EQ(g_part_way, 2u);
                EXPECT_TRUE(free_now(WIDE));
                EXPECT_EQ(mapped(mate_, base_of(WIDE), WIDE_PAGES), 0u);
            }

            // A slain thread leaves its task as before its take, or as after its release: a fresh
            // sibling in each gap in turn, until the call opens no such gap.
            void WindowSpace::kill_in_each_gap(bool releasing)
            {
                uint32_t slain = 0;
                size_t const before = ranges_of(mate_);
                for (uint32_t at = 1; at < 8; at++)
                {
                    Thread* const t = member(7 + static_cast<int>(at), MAIN_PRIO, task_);
                    uint32_t place = 0;
                    if (releasing)
                    {
                        ASSERT_EQ(take(WIDE, &place), 0);
                    }
                    bool const killed = slay_at(t, at, [&] {
                        if (releasing)
                        {
                            EXPECT_EQ(release(t, place), 0);
                            return;
                        }
                        EXPECT_EQ(take_at(t, uva(MAIN_PARAMS, WINDOWS_AT), WIDE, &place), 0);
                    });
                    running() = main_;
                    if (not killed)
                    {
                        break;
                    }
                    slain++;
                    EXPECT_EQ(mapped(mate_, base_of(WIDE), WIDE_PAGES), 0u) << "gap " << at;
                    EXPECT_TRUE(free_now(WIDE)) << "gap " << at;
                    EXPECT_EQ(ranges_of(mate_), before) << "gap " << at;
                    EXPECT_EQ(take(WIDE, &place), 0) << "the task goes on";
                    EXPECT_EQ(release(mate_, place), 0);
                }
                EXPECT_GE(slain, 1u);
            }

            TEST_F(WindowSpace, a_thread_killed_in_any_gap_of_a_take_leaves_nothing)
            {
                kill_in_each_gap(false);
            }

            TEST_F(WindowSpace, a_thread_killed_in_any_gap_of_a_release_leaves_nothing)
            {
                kill_in_each_gap(true);
            }

            TEST_F(WindowSpace, taken_and_given_back_many_times_leaves_what_the_first_time_left)
            {
                auto const used = [] {
                    HostPoolMark const m = host_pool_mark();
                    size_t n = 0;
                    for (size_t i = 0; i < HOST_POOL_FRAMES; i++)
                    {
                        if (m.used[i])
                        {
                            n++;
                        }
                    }
                    return n;
                };
                size_t frames = 0;
                size_t const ranges = ranges_of(main_);
                for (uint32_t i = 0; i < 300; i++)
                {
                    uint32_t place = 9;
                    ASSERT_EQ(take(WIDE, &place), 0) << i;
                    ASSERT_EQ(place, 0u);
                    ASSERT_EQ(release(main_, 0), 0);
                    if (i == 0)
                    {
                        frames = used();
                    }
                }
                EXPECT_EQ(used(), frames);
                EXPECT_EQ(ranges_of(main_), ranges);
            }

            TEST_F(WindowSpace, a_window_the_create_gave_goes_as_one_taken_and_memory_stays)
            {
                running() = main_;
                uintptr_t const block = reserve_only(G);
                kos_task_params* const p = task_params(MAIN_PARAMS, 0, 0, 0);
                kos_window* const list = host<kos_window>(uva(MAIN_PARAMS, WINDOWS_AT));
                list[0] = {reinterpret_cast<void*>(block), G, 0u, KOS_WINDOW_MEMORY, 0};
                list[1] = ONE;
                p->windows = reinterpret_cast<kos_window const*>(uva(MAIN_PARAMS, WINDOWS_AT));
                p->window_count = 2;
                kos_task_t h = KOS_TASK_NONE;
                ASSERT_EQ(create_staged(main_, MAIN_PARAMS, MAIN_OUT, &h), 0);
                Thread* const t = entry_of(h);
                ASSERT_NE(t, nullptr);
                seat_authority(t, KOS_AUTH_MEMORY);
                EXPECT_EQ(release(t, 0), -KOS_EINVAL);
                EXPECT_EQ(release(t, 1), 0);
                EXPECT_TRUE(free_now(ONE));
                uintptr_t const page = reserve(t, G, 0);
                uint32_t place = 9;
                EXPECT_EQ(take_at(t, page, ONE, &place), 0);
                EXPECT_EQ(place, 1u) << "the memory window keeps its place";
            }

            void mate_cannot_release()
            {
                EXPECT_EQ(g_test->release(g_test->mate_, 0), -KOS_EBUSY);
            }

            TEST_F(WindowSpace, a_device_whose_dma_memory_the_task_has_stays)
            {
                ASSERT_EQ(take(ONE), 0);
                EXPECT_GE(gaps(mate_cannot_release, [&] {
                    EXPECT_EQ(err(call_as(main_, KOS_SYS_DMA_GET, 0, 1, uva(MAIN_OUT))), 0);
                }), 1u);
                EXPECT_EQ(release(main_, 0), -KOS_EBUSY);
                EXPECT_EQ(g_periph_disables, 0u);
                EXPECT_EQ(clock_gate(mate_, 0), 0) << "a refused release leaves it whole";
            }

            TEST_F(WindowSpace, a_thread_that_died_clearing_the_dma_memory_does_not_hold_it)
            {
                ASSERT_EQ(take(ONE), 0);
                Thread* const t = member(7, MAIN_PRIO, task_);
                ASSERT_TRUE(slay_at(t, 1, [&] {
                    (void)call_as(t, KOS_SYS_DMA_GET, 0, 1, uva(MAIN_OUT));
                }));
                EXPECT_EQ(release(main_, 0), 0);
            }
        }
    }
}
