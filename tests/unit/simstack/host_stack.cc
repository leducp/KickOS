// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The sim's substitute host stack: one block per context slot, whatever its thread count.

#include "sim_host_stack.h"

#include <gtest/gtest.h>

#include <stdlib.h>

using kickos::sim::HostStack;
using kickos::sim::host_stack_for;

namespace
{
    constexpr size_t BYTES = 64 * 1024;

    struct Counting
    {
        size_t* calls;
        void* operator()(size_t bytes) const
        {
            *calls = *calls + 1;
            return malloc(bytes);
        }
    };

    void release(HostStack* head)
    {
        while (head != nullptr)
        {
            HostStack* const next = head->next;
            free(head);
            head = next;
        }
    }
}

TEST(SimHostStack, ASlotCreatedAgainGetsItsBlockBack)
{
    HostStack* head = nullptr;
    size_t calls = 0;
    int slot = 0;
    void* const first = host_stack_for(&head, &slot, BYTES, Counting{&calls});
    ASSERT_NE(first, nullptr);
    for (int i = 0; i < 100; i++)
    {
        EXPECT_EQ(host_stack_for(&head, &slot, BYTES, Counting{&calls}), first);
    }
    EXPECT_EQ(calls, 1u);
    release(head);
}

TEST(SimHostStack, TwoSlotsHoldTwoBlocks)
{
    HostStack* head = nullptr;
    size_t calls = 0;
    int slots[2] = {};
    void* const a = host_stack_for(&head, &slots[0], BYTES, Counting{&calls});
    void* const b = host_stack_for(&head, &slots[1], BYTES, Counting{&calls});
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    EXPECT_NE(a, b);
    EXPECT_EQ(host_stack_for(&head, &slots[0], BYTES, Counting{&calls}), a);
    EXPECT_EQ(calls, 2u);
    release(head);
}

TEST(SimHostStack, ARefusedAllocationLinksNothing)
{
    HostStack* head = nullptr;
    int slot = 0;
    EXPECT_EQ(host_stack_for(&head, &slot, BYTES, [](size_t) -> void* { return nullptr; }),
              nullptr);
    EXPECT_EQ(head, nullptr);
}

TEST(SimHostStack, TheStackIsSixteenByteAligned)
{
    HostStack* head = nullptr;
    size_t calls = 0;
    int slot = 0;
    void* const s = host_stack_for(&head, &slot, BYTES, Counting{&calls});
    EXPECT_EQ(reinterpret_cast<uintptr_t>(s) % 16u, 0u);
    release(head);
}
