// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// <kickos/sys/image_rules.def> compiled as C++ at a word size of 32 or 64 bits on one host, with
// the functions its conditions call.

#ifndef KICKOS_TESTS_UNIT_IMAGECHECK_IMAGE_RULES_H
#define KICKOS_TESTS_UNIT_IMAGECHECK_IMAGE_RULES_H

#include <kickos/sys/budget.h>

#include <stdint.h>
#include <string.h>

#include <vector>

// The structures of <kickos/sys/image.h> at each word size, on one host.
namespace w32
{
#define uintptr_t uint32_t
#define kickos_image_header kickos_image_header_w32
#include <kickos/sys/image.h>
#undef kickos_image_header
#undef uintptr_t
}
#undef KICKOS_SYS_IMAGE_H
namespace w64
{
#define uintptr_t uint64_t
#define kickos_image_header kickos_image_header_w64
#include <kickos/sys/image.h>
#undef kickos_image_header
#undef uintptr_t
}

namespace image_rules
{
    using w64::KOS_DECL_CONSOLE;
    using w64::KOS_DECL_DEVICE;
    using w64::KOS_DECL_LINE;
    using w64::KOS_DECL_ON_REQUEST;
    using w64::KOS_DECL_PORTS;
    using w64::KOS_DECL_RESTARTS;

    struct Bits32
    {
        using Word = uint32_t;
        using Header = w32::kos_image_header;
        using Decl = w32::kos_task_decl;
        using Grant = w32::kos_decl_grant;
    };

    struct Bits64
    {
        using Word = uint64_t;
        using Header = w64::kos_image_header;
        using Decl = w64::kos_task_decl;
        using Grant = w64::kos_decl_grant;
    };

    // The rules, and what their conditions call.
    template <typename Bits>
    struct Rules
    {
        using W = typename Bits::Word;
        using Header = typename Bits::Header;
        using Decl = typename Bits::Decl;
        using Grant = typename Bits::Grant;

        static constexpr W TOP = ~static_cast<W>(0);
        static constexpr W CODE = 0x8000;
        static constexpr W CODE_END = 0x10000;

        struct Span
        {
            W start;
            W end;
        };

        struct Unit
        {
            W granule;
            bool pow2;
        };

        template <typename T>
        struct List : std::vector<T>
        {
            void append(T const& v)
            {
                this->push_back(v);
            }
        };

        struct Bounds
        {
            W word, header_size, decl_size, grant_size, init_args_size, decl_align, grant_align;
            W build_id, stack_align, decls_max, decl_count, prio_min, prio_max, cores, authority;
            W windows_max, lines_max, irq_lines, reent_cell, reent_max;
            bool spans, enforced, data_in_place, task_start;
            Span code, kernel_code, ram, kernel_data, kernel_stacks, arena, tls;
            Unit window_unit, device_unit;
            List<Span> apertures, reserved, device_alias, sram_alias, ports;
            List<W> kernel_lines;
            char text[CODE_END - CODE]; // the code of the program under test
            Grant const* listed[3];     // the grants its declaration lists
        };

        struct Link
        {
            W programs, frames, declarations;
        };

        static Span span(W start, W end)
        {
            return Span{start, end};
        }

        static Unit unit(W granule, bool pow2)
        {
            return Unit{granule, pow2};
        }

        // --- the functions a rule calls ---

        static bool aligned(W v, W a)
        {
            return (v & (a - 1u)) == 0;
        }

        static bool pow2(W v)
        {
            return v != 0 and (v & (v - 1u)) == 0;
        }

        static bool only(W v, W mask)
        {
            return (v & ~mask) == 0;
        }

        static bool any(W v, W mask)
        {
            return (v & mask) != 0;
        }

        static Span code(Header const& x)
        {
            return Span{x.code_start, x.code_end};
        }

        static Span window(Header const& x)
        {
            return Span{x.window_start, x.window_start + x.window_size};
        }

        static Span data(Header const& x)
        {
            return Span{x.data_start, x.data_end};
        }

        static bool byte_in(W p, Span s)
        {
            return p != 0 and p >= s.start and p < s.end;
        }

        static bool within(W start, W end, Span s)
        {
            return start >= s.start and end >= start and end <= s.end;
        }

        static bool fits(W base, W size, Span s)
        {
            return base >= s.start and base <= s.end and size <= s.end - base;
        }

        static bool apart(Span s, Span u)
        {
            return s.start == s.end or u.start == u.end or s.end <= u.start or u.end <= s.start;
        }

        // The other program's strings end where they start.
        static bool text_in(Header const& x, Bounds const& c, W at)
        {
            if (at >= CODE_END)
            {
                return true;
            }
            return memchr(&c.text[at - CODE], 0, x.code_end - at) != nullptr;
        }

        static bool reaches(Header const& x, Bounds const& c, W at, W size)
        {
            if (not c.spans)
            {
                return true;
            }
            return x.decls >= x.code_start and x.decls <= x.code_end
                   and at <= x.code_end - x.decls and size <= x.code_end - x.decls - at;
        }

        static bool named(Header const& x, Bounds const& c, W at)
        {
            return not c.spans or text_in(x, c, x.decls + at);
        }

        static W grants(Decl const& e)
        {
            if (e.grant_count < 3)
            {
                return e.grant_count;
            }
            return 3;
        }

        static W lines(Header const&, Bounds const& c, Decl const& e)
        {
            W n = 0;
            for (W k = 0; k < grants(e); k++)
            {
                if (c.listed[k]->kind == KOS_DECL_LINE)
                {
                    n++;
                }
            }
            return n;
        }

        static W windows(Header const& x, Bounds const& c, Decl const& e)
        {
            return grants(e) - lines(x, c, e);
        }

        static bool one_holds(List<Span> const& rows, W base, W size)
        {
            for (Span const& s : rows)
            {
                if (size != 0 and fits(base, size, s))
                {
                    return true;
                }
            }
            return false;
        }

        static bool none_meets(List<Span> const& rows, W base, W size)
        {
            for (Span const& s : rows)
            {
                if (not apart(Span{base, base + size}, s))
                {
                    return false;
                }
            }
            return true;
        }

        static bool is_one(List<Span> const& rows, W base, W size)
        {
            for (Span const& s : rows)
            {
                if (s.start == base and s.end == base + size)
                {
                    return true;
                }
            }
            return false;
        }

        static bool region(Unit u, W base, W size)
        {
            if (u.granule == 0)
            {
                return true;
            }
            if (size < u.granule or not aligned(size, u.granule) or not aligned(base, u.granule))
            {
                return false;
            }
            return not u.pow2 or (pow2(size) and aligned(base, size));
        }

        static bool eighths(Unit u, W base, W size)
        {
            W const part = u.granule / 8u;
            return u.pow2 and u.granule >= 256u and size != 0 and size < u.granule and size % part == 0
                   and base % part == 0 and base % u.granule + size <= u.granule;
        }

        static bool among(List<W> const& rows, W v)
        {
            for (W const one : rows)
            {
                if (one == v)
                {
                    return true;
                }
            }
            return false;
        }

        // --- the walk ---

#define RULE_(name, text_, ...)                                                                    \
    if (not (__VA_ARGS__))                                                                         \
    {                                                                                              \
        return #name;                                                                              \
    }

        static char const* link_refusal(Bounds const& b, Link const& t)
        {
#define KOS_LINK_RULE RULE_
#include <kickos/sys/image_rules.def>
            return nullptr;
        }

        static char const* grant_refusal(Bounds const& b, Grant const& g)
        {
#define KOS_GRANT_RULE RULE_
#include <kickos/sys/image_rules.def>
            return nullptr;
        }

        static char const* decl_refusal(Bounds const& b, Header const& h, Decl const& d)
        {
#define KOS_DECL_RULE RULE_
#include <kickos/sys/image_rules.def>
            for (W k = 0; k < grants(d); k++)
            {
                char const* const refused = grant_refusal(b, *b.listed[k]);
                if (refused != nullptr)
                {
                    return refused;
                }
            }
            return nullptr;
        }

        static char const* build_refusal(Bounds const& b, Header const& h)
        {
#define KOS_IMAGE_BUILD_RULE RULE_
#include <kickos/sys/image_rules.def>
            return nullptr;
        }

        static char const* header_refusal(Bounds const& b, Header const& h)
        {
#define KOS_IMAGE_RULE RULE_
#define KOS_IMAGE_SPAN_RULE(name, text_, ...) RULE_(name, text_, not b.spans or (__VA_ARGS__))
#include <kickos/sys/image_rules.def>
            return nullptr;
        }

        static char const* peer_refusal(Header const& h, Header const& o)
        {
#define KOS_IMAGE_PEER_RULE RULE_
#include <kickos/sys/image_rules.def>
            return nullptr;
        }

    };
}

#endif
