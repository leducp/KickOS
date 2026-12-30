// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// constinit keeps the instances in BSS with no constructor, so kernel() stays signal-safe; the
// compiler refuses the declaration the day a Kernel member loses its initialiser.

#include <kickos/instance.h>

namespace kickos
{
    namespace detail
    {
        constinit InstanceLocal<Kernel> g_instance;
    }
}
