// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

namespace
{
    struct Base
    {
        virtual ~Base() = default;
    };

    struct Derived : Base
    {
    };
}

int ilk_plain_cxx(int pick)
{
    Base base;
    Derived derived;
    Base* seen = &base;
    if (pick != 0)
    {
        seen = &derived;
    }
    try
    {
        if (dynamic_cast<Derived*>(seen) == nullptr)
        {
            throw 1;
        }
        return 0;
    }
    catch (int caught)
    {
        return caught;
    }
}
