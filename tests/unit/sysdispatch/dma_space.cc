// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A device's DMA memory over the REAL system-call, address-space, domain and capability layers at
// the translating posture: its frames stay the device's across every holder, the block is cleared
// for each new task and then synced, a kill leaves nothing behind, and each refusal has its place
// in the order <kickos/sys.h> gives.

#include "../common/seam_pools.h"

#include <kickos/dma.h>

#include <setjmp.h>
#include <stdint.h>
#include <string.h>

#include "stub_seam.h"
#include "sys_fixture.h"

#if not KICKOS_HAVE_ASPACE or not KICKOS_ARCH_ALIAS_DCACHE
#error "this gate's posture syncs a cacheable kernel view outside the lock"
#endif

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
            constexpr uint32_t DEVICE = ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV;
            constexpr uint8_t PLACE = 2;
            // Wider than one pass of a map.
            constexpr uint32_t PAGES = KICKOS_SEAM_DMA_PAGES;
            static_assert(PAGES > ASPACE_MAP_PASS_PAGES, "the map takes more than one pass");

            Thread* g_victim = nullptr;
            jmp_buf g_slain;
            uint32_t g_slay_at = 0;

            void slay_hook(uint32_t at)
            {
                if (running() == g_victim and at == g_slay_at)
                {
                    longjmp(g_slain, 1);
                }
            }

            arch_phys_addr_t g_frames = 0;
            uint32_t g_synced = 0;
            bool g_zero_when_synced = true;

            void sync_hook(void* p, size_t n)
            {
                g_synced++;
                unsigned char const* const b = static_cast<unsigned char const*>(p);
                for (size_t i = 0; i < n; i++)
                {
                    g_zero_when_synced = g_zero_when_synced and b[i] == 0;
                }
            }

            class DmaSpace : public SysFixture
            {
              protected:
                void SetUp() override
                {
                    SysFixture::SetUp();
                    ASSERT_TRUE(dma_blocks_seat());
                    run_ = dma_block(0).run;
                    g_frames = kernel().frame_runs.resolve(run_)->base;
                    memset(bytes(), DIRTY, PAGES * G);
                    g_synced = 0;
                    g_zero_when_synced = true;
                    ASSERT_TRUE(task_->set.add_window(STUB_DEVICE_BASE, STUB_DEVICE_SIZE, DEVICE,
                                                      PLACE, 0));
                }

                static unsigned char* bytes()
                {
                    return host_pool_bytes(g_frames, PAGES);
                }

                static bool all(unsigned char what)
                {
                    for (size_t i = 0; i < PAGES * G; i++)
                    {
                        if (bytes()[i] != what)
                        {
                            return false;
                        }
                    }
                    return true;
                }

                // A task of its own holding the device's window, its answer page in its own space.
                Thread* holder(kos_task_t* h)
                {
                    running() = main_;
                    *h = new_task(main_, 0, 0, 0);
                    Thread* const t = entry_of(*h);
                    if (t == nullptr
                        or not t->task->set.add_window(STUB_DEVICE_BASE, STUB_DEVICE_SIZE, DEVICE,
                                                       PLACE, 0))
                    {
                        return nullptr;
                    }
                    return t;
                }

                static uintptr_t page_of(Thread* t)
                {
                    return reserve(t, G, 0);
                }

                static int32_t get(Thread* t, uintptr_t out, size_t size = 1, uintptr_t place = PLACE)
                {
                    return err(call_as(t, KOS_SYS_DMA_GET, place, size, out));
                }

                static kos_dma_block answer(uintptr_t out)
                {
                    return *host<kos_dma_block>(out);
                }

                static void die(Thread* t)
                {
                    running() = t;
                    run_exit(KOS_EXIT_CANCELLED);
                }

                static uint32_t mapped(Thread const* t, uintptr_t at)
                {
                    uint32_t n = 0;
                    for (uint32_t i = 0; i < PAGES; i++)
                    {
                        if (arch_aspace_frame_at(domain_space(thread_domain(t)), at + i * G)
                            == g_frames + i * G)
                        {
                            n++;
                        }
                    }
                    return n;
                }

                // `t`'s call slain at its `at`-th window, `t` then running its exit.
                void slay_at(Thread* t, uintptr_t out, uint32_t at)
                {
                    sys_seam_reset();
                    g_victim = t;
                    g_slay_at = at;
                    on_window(slay_hook);
                    if (setjmp(g_slain) == 0)
                    {
                        (void)get(t, out);
                        FAIL() << "the call opened no window " << at;
                    }
                    on_window(nullptr);
                }

                int run_ = 0;
            };

            TEST_F(DmaSpace, the_boot_takes_each_block_as_one_run_no_task_pays_for)
            {
                FrameRun const* const f = kernel().frame_runs.resolve(run_);
                ASSERT_NE(f, nullptr);
                EXPECT_EQ(f->pages, PAGES);
                EXPECT_EQ(f->payer, 0u);
                EXPECT_EQ(run_refs(run_), 1u);
                EXPECT_EQ(kernel().frame_runs.resolve(dma_block(1).run)->pages, 1u);
            }

            TEST_F(DmaSpace, a_row_is_a_window_s_exact_base_and_size)
            {
                EXPECT_EQ(dma_row_of(STUB_DEVICE_BASE, STUB_DEVICE_SIZE), 0);
                EXPECT_EQ(dma_row_of(STUB_WIDE_DEVICE_BASE, STUB_WIDE_DEVICE_SIZE), 1);
                EXPECT_EQ(dma_row_of(STUB_DEVICE_BASE, STUB_DEVICE_SIZE / 2u), -1);
                EXPECT_EQ(dma_row_of(STUB_DEVICE_BASE + STUB_DEVICE_SIZE, STUB_DEVICE_SIZE), -1);
            }

            // main_ holds the window, so a create its authority admits is refused as a second holder.
            TEST_F(DmaSpace, only_its_own_authority_bit_gives_a_window_over_a_bus_master)
            {
                kos_task_params* const p = task_params(MAIN_PARAMS, 0, 0, 0);
                *host<kos_window>(uva(MAIN_PARAMS, WINDOWS_AT)) =
                    {reinterpret_cast<void*>(STUB_DEVICE_BASE), STUB_DEVICE_SIZE, 0u, KOS_WINDOW_DEVICE, 0};
                p->windows = reinterpret_cast<kos_window const*>(uva(MAIN_PARAMS, WINDOWS_AT));
                p->window_count = 1;
                kos_task_t t = KOS_TASK_NONE;
                g_device_masters_bus = true;
                testfix::seat_authority(main_, KOS_AUTH_ALL & ~KOS_AUTH_BUS_MASTER);
                EXPECT_EQ(create_staged(main_, MAIN_PARAMS, MAIN_OUT, &t), -KOS_EPERM);
                testfix::seat_authority(main_, KOS_AUTH_TASKS | KOS_AUTH_MEMORY | KOS_AUTH_BUS_MASTER);
                EXPECT_EQ(create_staged(main_, MAIN_PARAMS, MAIN_OUT, &t), -KOS_EBUSY);
                g_device_masters_bus = false;
            }

            TEST_F(DmaSpace, the_first_call_maps_the_whole_block_uncached_and_clear)
            {
                uint32_t const authority = main_->task->authority;
                ASSERT_EQ(authority & AUTH_BUS_MASTER, 0u) << "the window is the whole authorisation";
                ASSERT_EQ(get(main_, uva(MAIN_OUT), 100), 0);
                kos_dma_block const b = answer(uva(MAIN_OUT));
                EXPECT_EQ(b.size, PAGES * G);
                EXPECT_EQ(b.device, g_frames);
                uintptr_t const at = reinterpret_cast<uintptr_t>(b.at);
                EXPECT_EQ(mapped(main_, at), PAGES);
                EXPECT_TRUE(all(0));
                VirtualRange const* const e = domain_ranges(thread_domain(main_))->at_base(at);
                ASSERT_NE(e, nullptr);
                EXPECT_EQ(e->state, VirtualState::Granted);
                EXPECT_EQ(e->memtype, static_cast<uint8_t>(ARCH_MAP_NOCACHE));
                EXPECT_EQ(e->rights, ARCH_MAP_R | ARCH_MAP_W);
                EXPECT_EQ(run_refs(run_), 2u);
                EXPECT_EQ(err(call_as(main_, KOS_SYS_MEM_SELF_GRANT, at, PAGES * G, 0)), -KOS_EPERM)
                    << "a task may not give the block another memory type";
            }

            TEST_F(DmaSpace, a_later_call_answers_the_same_block_and_clears_nothing)
            {
                ASSERT_EQ(get(main_, uva(MAIN_OUT)), 0);
                kos_dma_block const first = answer(uva(MAIN_OUT));
                memset(bytes(), DIRTY, PAGES * G);
                sys_seam_reset();
                ASSERT_EQ(get(main_, uva(EDIT_OUT), PAGES * G), 0);
                kos_dma_block const again = answer(uva(EDIT_OUT));
                EXPECT_EQ(again.at, first.at);
                EXPECT_EQ(again.size, first.size);
                EXPECT_EQ(again.device, first.device);
                EXPECT_TRUE(all(DIRTY));
                EXPECT_EQ(g_syncs, 0u);
                EXPECT_EQ(run_refs(run_), 2u);
            }

            // A line written after its sync would go out to memory over what the device put there.
            TEST_F(DmaSpace, each_page_is_cleared_and_then_synced)
            {
                on_sync(sync_hook);
                ASSERT_EQ(get(main_, uva(MAIN_OUT)), 0);
                EXPECT_EQ(g_synced, PAGES);
                EXPECT_TRUE(g_zero_when_synced) << "a page was synced before it was cleared";
                EXPECT_GE(g_windows, PAGES) << "a window after each page";
            }

            TEST_F(DmaSpace, a_dead_holder_s_block_stays_the_device_s_and_the_next_task_gets_it_clear)
            {
                task_->set.clear();
                kos_task_t h = KOS_TASK_NONE;
                Thread* const first = holder(&h);
                ASSERT_NE(first, nullptr);
                uintptr_t const out = page_of(first);
                ASSERT_EQ(get(first, out), 0);
                memset(bytes(), DIRTY, PAGES * G);
                die(first);
                running() = main_;
                EXPECT_EQ(run_refs(run_), 1u) << "the dead task kept its mapping's reference";
                EXPECT_TRUE(all(DIRTY)) << "cleared at the death, when the device may still run";
                for (uint32_t i = 0; i < PAGES; i++)
                {
                    ASSERT_TRUE(frame_taken(g_frames + i * G)) << "the pool has frame " << i << " again";
                }
                Thread* const second = holder(&h);
                ASSERT_NE(second, nullptr);
                uintptr_t const next = page_of(second);
                ASSERT_EQ(get(second, next), 0);
                EXPECT_EQ(answer(next).device, g_frames);
                EXPECT_TRUE(all(0));
            }

            TEST_F(DmaSpace, a_block_a_task_still_maps_goes_to_no_other)
            {
                ASSERT_EQ(get(main_, uva(MAIN_OUT)), 0);
                task_->set.clear();
                kos_task_t h = KOS_TASK_NONE;
                Thread* const other = holder(&h);
                ASSERT_NE(other, nullptr);
                uintptr_t const out = page_of(other);
                memset(bytes(), DIRTY, PAGES * G);
                EXPECT_EQ(get(other, out), -KOS_EBUSY);
                EXPECT_TRUE(all(DIRTY)) << "a refused call cleared the block under its holder";
                EXPECT_EQ(run_refs(run_), 2u);
            }

            TEST_F(DmaSpace, a_caller_slain_while_it_clears_leaves_nothing_and_the_next_clears_again)
            {
                task_->set.clear();
                kos_task_t h = KOS_TASK_NONE;
                Thread* const first = holder(&h);
                ASSERT_NE(first, nullptr);
                slay_at(first, page_of(first), 3);
                EXPECT_FALSE(all(0)) << "fixture: slain past the clear";
                EXPECT_EQ(run_refs(run_), 1u);
                die(first);
                running() = main_;
                EXPECT_EQ(run_refs(run_), 1u);
                Thread* const second = holder(&h);
                ASSERT_NE(second, nullptr);
                ASSERT_EQ(get(second, page_of(second)), 0);
                EXPECT_TRUE(all(0));
            }

            Thread* g_mate = nullptr;
            uintptr_t g_mate_out = 0;
            int32_t g_mate_rc = 0;
            uint32_t g_mate_calls = 0;

            // At each window of the call under way, `g_mate` asks for the same block.
            void mate_hook(uint32_t)
            {
                Thread* const c = running();
                if (c == g_mate)
                {
                    return;
                }
                uint64_t const rc = call_as(g_mate, KOS_SYS_DMA_GET, PLACE, 1, g_mate_out);
                running() = c;
                if (g_mate_calls == 0 or g_mate_rc == -KOS_EAGAIN)
                {
                    g_mate_rc = err(rc);
                }
                g_mate_calls++;
            }

            TEST_F(DmaSpace, a_sibling_that_asks_while_the_block_is_cleared_and_mapped_is_eagain)
            {
                g_mate = member(8, MAIN_PRIO, task_);
                g_mate_out = uva(EDIT_OUT);
                g_mate_calls = 0;
                on_window(mate_hook);
                ASSERT_EQ(get(main_, uva(MAIN_OUT)), 0);
                on_window(nullptr);
                EXPECT_GT(g_mate_calls, PAGES) << "fixture: not asked in every window";
                EXPECT_EQ(g_mate_rc, -KOS_EAGAIN) << "a sibling took the block half cleared";
                EXPECT_TRUE(all(0));
                memset(bytes(), DIRTY, PAGES * G);
                ASSERT_EQ(get(g_mate, g_mate_out), 0) << "the mark outlived the call";
                EXPECT_EQ(answer(g_mate_out).at, answer(uva(MAIN_OUT)).at);
                EXPECT_TRUE(all(DIRTY)) << "the block cleared under the thread that uses it";
            }

            TEST_F(DmaSpace, a_dead_threads_mark_keeps_no_sibling_out)
            {
                task_->set.clear();
                kos_task_t h = KOS_TASK_NONE;
                Thread* const first = holder(&h);
                ASSERT_NE(first, nullptr);
                Thread* const mate = member(8, MAIN_PRIO, first->task);
                first->task_role = TASK_ROLE_MEMBER;
                uintptr_t const out = page_of(first);
                slay_at(first, out, 3);
                EXPECT_FALSE(all(0)) << "fixture: slain past the clear";
                EXPECT_EQ(get(mate, out), -KOS_EAGAIN) << "slain, but not dead yet";
                die(first);
                ASSERT_EQ(get(mate, out), 0);
                EXPECT_TRUE(all(0)) << "the half cleared block was handed over";
            }

            TEST_F(DmaSpace, a_caller_slain_between_two_passes_unmaps_what_it_mapped)
            {
                task_->set.clear();
                kos_task_t h = KOS_TASK_NONE;
                Thread* const t = holder(&h);
                ASSERT_NE(t, nullptr);
                // A sibling, so the space outlives the caller.
                Thread* const mate = member(8, MAIN_PRIO, t->task);
                t->task_role = TASK_ROLE_MEMBER;
                uintptr_t const out = page_of(t);
                slay_at(t, out, PAGES + 1u);
                uintptr_t const at = aspace_user_va(g_frames);
                ASSERT_EQ(mapped(mate, at), ASPACE_MAP_PASS_PAGES) << "fixture: not between two passes";
                EXPECT_EQ(run_refs(run_), 2u);
                die(t);
                running() = main_;
                EXPECT_EQ(mapped(mate, at), 0u);
                EXPECT_EQ(run_refs(run_), 1u);
                EXPECT_EQ(domain_ranges(thread_domain(mate))->at_base(at), nullptr);
            }

            TEST_F(DmaSpace, a_sibling_that_asks_while_a_dying_caller_unmaps_is_eagain)
            {
                task_->set.clear();
                kos_task_t h = KOS_TASK_NONE;
                Thread* const t = holder(&h);
                ASSERT_NE(t, nullptr);
                g_mate = member(8, MAIN_PRIO, t->task);
                t->task_role = TASK_ROLE_MEMBER;
                g_mate_out = page_of(t);
                slay_at(t, g_mate_out, PAGES + 1u);
                ASSERT_EQ(run_refs(run_), 2u) << "fixture: not between two passes";
                t->dying = true;
                EXPECT_EQ(get(g_mate, g_mate_out), -KOS_EAGAIN);
                t->dying = false;
                die(t);
                EXPECT_EQ(get(g_mate, g_mate_out), 0);
                EXPECT_TRUE(all(0));
            }

            TEST_F(DmaSpace, the_refusals_answer_in_the_order_the_header_gives)
            {
                uintptr_t const out = uva(MAIN_OUT);
                size_t const whole = PAGES * G;
                EXPECT_EQ(get(main_, 0, 0, 0), -KOS_EFAULT);
                EXPECT_EQ(get(main_, out + 1u, 0, 0), -KOS_EFAULT);
                EXPECT_EQ(get(main_, STUB_DEVICE_BASE, 0, 0), -KOS_EFAULT);
                EXPECT_EQ(get(main_, out, 0, 0), -KOS_EBADF) << "an empty place";
                EXPECT_EQ(get(main_, out, 0, STUB_DEVICE_BASE), -KOS_EBADF) << "a place is an index";
                ASSERT_TRUE(task_->set.add_window(STUB_WIDE_DEVICE_BASE, G, DEVICE, 1, 0));
                EXPECT_EQ(get(main_, out, 0, 1), -KOS_ENOENT) << "a window the composition gave no block";
                EXPECT_EQ(get(main_, out, 0), -KOS_EINVAL);
                EXPECT_EQ(get(main_, out, whole + 1u), -KOS_EINVAL);
                ASSERT_TRUE(frame_run_ref(run_)); // as another task's mapping holds it
                EXPECT_EQ(get(main_, out, whole + 1u), -KOS_EINVAL) << "the size answers before the holder";
                EXPECT_EQ(get(main_, out, whole), -KOS_EBUSY);
                frame_run_release(run_);
                EXPECT_EQ(run_refs(run_), 1u) << "a refused call kept a reference";
            }

            TEST_F(DmaSpace, a_space_with_no_room_is_enomem_and_keeps_nothing)
            {
                VirtualRanges* const ranges = domain_ranges_mut(thread_domain(main_));
                uintptr_t va = static_cast<uintptr_t>(0x700000000000ull);
                while (ranges->reserve(va, 1))
                {
                    va += 2u * G;
                }
                EXPECT_EQ(get(main_, uva(MAIN_OUT)), -KOS_ENOMEM);
                EXPECT_EQ(run_refs(run_), 1u);
            }

            class DmaTables : public DmaSpace
            {
              protected:
                void SetUp() override
                {
                    host_aspace_tables_from_pool(true);
                    DmaSpace::SetUp();
                    decls_ = peer_decls();
                    declare(decls_.decl, PEERS);
                }

                void TearDown() override
                {
                    DmaSpace::TearDown();
                    host_aspace_tables_from_pool(false);
                }

                PeerDecls decls_ = {};
            };

            // The frames are the device's, so only the tables the map builds are the task's.
            TEST_F(DmaTables, a_block_costs_its_task_page_tables_alone_and_past_its_pages_is_eagain)
            {
                task_->set.clear();
                kos_task_t h = KOS_TASK_NONE;
                Thread* const t = holder(&h);
                ASSERT_NE(t, nullptr);
                uintptr_t const out = page_of(t);
                int const decl = task_decl_of(t->task);
                ASSERT_GE(decl, 0);
                auto const used = [t] {
                    IrqLock lock;
                    return task_usage(t->task, BudgetKind::PAGES);
                };
                uint32_t const before = used();
                // A leaf table of one page: every page of the block needs its own.
                host_aspace_leaf_table_span(12);
                decls_.decl[decl].budgets[KOS_BUDGET_PAGES] = before + PAGES - 1u;
                EXPECT_EQ(get(t, out), -KOS_EAGAIN);
                EXPECT_EQ(used(), before) << "a refused call kept tables";
                EXPECT_EQ(run_refs(run_), 1u);
                decls_.decl[decl].budgets[KOS_BUDGET_PAGES] = before + 2u * PAGES;
                EXPECT_EQ(get(t, out), 0);
                EXPECT_LE(used(), before + PAGES + 2u) << "the block's own pages were charged";
                host_aspace_leaf_table_span(0);
            }
        }
    }
}
