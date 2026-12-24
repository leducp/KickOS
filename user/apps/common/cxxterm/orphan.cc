// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kos::Mutex in a program compiled without exceptions: a lock() of a mutex whose holder was slain
// throws from the C++ library, nothing can catch it, and terminate names it
// (tests/integration/check_qemu_cxxterm.sh --orphan).

#include <kickos/kos.h>

#if defined(__cpp_exceptions)
#error "cxxterm_orphan is the build without exceptions"
#endif

namespace
{
    kos::Mutex g_mutex;
    kos::Semaphore g_held;

    void holder(void*)
    {
        g_mutex.lock();
        g_held.post();
        while (true)
        {
            kos::sleep_for(std::chrono::seconds{1});
        }
    }
}

int main(int, char**)
{
    auto const t = kos::thread::create(holder, nullptr, "holder", 10);
    if (not t.valid())
    {
        kos::print("cxxterm: holder spawn refused\n");
        return 1;
    }
    g_held.wait();
    if (t.cancel(KOS_CANCEL_SLAY) != 0 or t.join() != 0)
    {
        kos::print("cxxterm: the holder did not end\n");
        return 1;
    }
    if (g_mutex.try_lock())
    {
        kos::print("cxxterm: a try took the dead holder's mutex\n");
        return 1;
    }
    kos::print("cxxterm: locking a dead holder's mutex\n");
    g_mutex.lock();
    kos::print("cxxterm: returned from a refused lock\n");
    return 0;
}
