// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// <kickos/sys/image_rules.def> as C++, the way a loader on a board would run it: every case of
// image_cases.def against the rules, over headers of both word sizes. test_image_check.py runs
// the same cases through the reader the build runs.

#include "image_rules.h"

#include <gtest/gtest.h>

#include <string.h>

namespace
{
    using image_rules::Bits32;
    using image_rules::Bits64;
    using image_rules::KOS_DECL_DEVICE;
    using image_rules::KOS_DECL_LINE;
    using image_rules::KOS_DECL_PORTS;
    using image_rules::Rules;

    template <typename Bits>
    struct System : Rules<Bits>
    {
        using R = Rules<Bits>;
        using W = typename R::W;

        using R::span;

        typename R::Header h{};
        typename R::Header o{};
        typename R::Decl d{};
        typename R::Grant g{};
        typename R::Grant p{};
        typename R::Grant l{};
        typename R::Bounds b{};
        typename R::Link t{};

        void put(W at, char const* s)
        {
            memcpy(&b.text[at - R::CODE], s, strlen(s) + 1);
        }

        void endless(W at)
        {
            memset(&b.text[at - R::CODE], 'x', R::CODE_END - at);
        }

        System()
        {
            b.word = sizeof(W);
            b.header_size = sizeof(typename R::Header);
            b.decl_size = sizeof(typename R::Decl);
            b.grant_size = sizeof(typename R::Grant);
            b.init_args_size = 2 * sizeof(W);
            b.decl_align = alignof(typename R::Decl);
            b.grant_align = alignof(typename R::Grant);
            b.listed[0] = &g;
            b.listed[1] = &p;
            b.listed[2] = &l;
#define IMAGE_SYSTEM(...) __VA_ARGS__
#define IMAGE_REFUSED(rule, name, ...)
#define IMAGE_ACCEPTED(name, ...)
#include "image_cases.def"
        }

        // The rule that refuses the system, "" where none does.
        char const* refusal() const
        {
            char const* refused = R::link_refusal(b, t);
            for (typename R::Header const* one : {&o, &h})
            {
                if (refused == nullptr)
                {
                    refused = R::build_refusal(b, *one);
                }
                if (refused == nullptr)
                {
                    refused = R::header_refusal(b, *one);
                }
            }
            if (refused == nullptr and b.spans and not b.task_start)
            {
                refused = R::peer_refusal(h, o);
            }
            if (refused == nullptr and h.decl_count != 0)
            {
                refused = R::decl_refusal(b, h, d);
            }
            if (refused == nullptr)
            {
                return "";
            }
            return refused;
        }
    };

    struct Case
    {
        char const* name;
        char const* rule;
        char const* (*on32)();
        char const* (*on64)();
    };

    template <typename Changed>
    char const* answer()
    {
        return Changed().run();
    }

    struct Change
    {
#define IMAGE_SYSTEM(...)
#define IMAGE_REFUSED(rule, name, ...)                                                             \
    template <typename Bits>                                                                       \
    struct name : System<Bits>                                                                     \
    {                                                                                              \
        using S = System<Bits>;                                                                    \
        using S::h, S::o, S::d, S::g, S::p, S::l, S::b, S::t;                                      \
        using S::TOP, S::span, S::unit, S::put, S::endless;                                        \
        char const* run()                                                                          \
        {                                                                                          \
            __VA_ARGS__;                                                                           \
            return this->refusal();                                                                \
        }                                                                                          \
    };
#define IMAGE_ACCEPTED(name, ...) IMAGE_REFUSED(, name, __VA_ARGS__)
#include "image_cases.def"
    };

    Case const CASES[] = {
#define IMAGE_SYSTEM(...)
#define IMAGE_REFUSED(rule, name, ...)                                                             \
    {#name, #rule, answer<Change::name<Bits32>>, answer<Change::name<Bits64>>},
#define IMAGE_ACCEPTED(name, ...) IMAGE_REFUSED(, name, __VA_ARGS__)
#include "image_cases.def"
    };

    class ImageRules : public testing::TestWithParam<Case>
    {
    };

    TEST_P(ImageRules, on_32_bits)
    {
        EXPECT_STREQ(GetParam().on32(), GetParam().rule);
    }

    TEST_P(ImageRules, on_64_bits)
    {
        EXPECT_STREQ(GetParam().on64(), GetParam().rule);
    }

    INSTANTIATE_TEST_SUITE_P(Cases, ImageRules, testing::ValuesIn(CASES),
                             [](testing::TestParamInfo<Case> const& one)
                             { return one.param.name; });
}
