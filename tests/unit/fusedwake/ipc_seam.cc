// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Address-layer test hooks for the real IPC implementation. Tests own
// disjoint buffers, so copies run normally and permission checks are stubbed.
// syscall_mem.cc requires board MPU state unavailable in this fixture.

#include <string.h>

#include <kickos/aspace.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>

#include "ipc_seam.h"
#include "syscall_internal.h"

namespace kickos::testfix
{
    uintptr_t g_ipc_seam_refuse_rw = 0;
    uintptr_t g_ipc_seam_refuse_write = 0;
    uintptr_t g_ipc_seam_refuse_read = 0;
    uintptr_t g_ipc_seam_refuse_write_from_copy = 0;
    uintptr_t g_ipc_seam_refuse_store = 0;
}

#if ARCH_USER_STORE_CHECKED
extern "C" bool arch_mpu_loaded_writable(uintptr_t base, size_t)
{
    return kickos::testfix::g_ipc_seam_refuse_store == 0
           or base != kickos::testfix::g_ipc_seam_refuse_store;
}
#endif

namespace kickos
{
    bool user_readable_ok(uintptr_t ptr, size_t)
    {
        return testfix::g_ipc_seam_refuse_rw == 0 or ptr != testfix::g_ipc_seam_refuse_rw;
    }

    bool user_readable_and_writable_ok(uintptr_t ptr, size_t, size_t)
    {
        return testfix::g_ipc_seam_refuse_rw == 0 or ptr != testfix::g_ipc_seam_refuse_rw;
    }

    bool kaccess_from_user(void* kdst, UserOwner, uintptr_t usrc, size_t n)
    {
        if (testfix::g_ipc_seam_refuse_read != 0 and usrc == testfix::g_ipc_seam_refuse_read)
        {
            return false;
        }
        if (n != 0)
        {
            memcpy(kdst, reinterpret_cast<void const*>(usrc), n);
        }
        return true;
    }

    bool kaccess_to_user(UserOwner, uintptr_t udst, void const* ksrc, size_t n)
    {
        if (not kstore_admitted(udst, n))
        {
            return false;
        }
        if (testfix::g_ipc_seam_refuse_write != 0 and udst == testfix::g_ipc_seam_refuse_write)
        {
            return false;
        }
        if (n != 0)
        {
            memcpy(reinterpret_cast<void*>(udst), ksrc, n);
        }
        return true;
    }

    CopyRefused ep_copy(UserOwner, uintptr_t dst, UserOwner, uintptr_t src, size_t n)
    {
        if (n != 0 and dst < src + n and src < dst + n)
        {
            return CopyRefused::BOTH;
        }
        if (not kstore_admitted(dst, n)
            or (testfix::g_ipc_seam_refuse_write != 0 and dst == testfix::g_ipc_seam_refuse_write))
        {
            return CopyRefused::DST;
        }
        if (testfix::g_ipc_seam_refuse_read != 0 and src == testfix::g_ipc_seam_refuse_read)
        {
            return CopyRefused::SRC;
        }
        if (testfix::g_ipc_seam_refuse_write_from_copy != 0)
        {
            testfix::g_ipc_seam_refuse_write = testfix::g_ipc_seam_refuse_write_from_copy;
            testfix::g_ipc_seam_refuse_write_from_copy = 0;
        }
        if (n != 0)
        {
            memcpy(reinterpret_cast<void*>(dst), reinterpret_cast<void const*>(src), n);
        }
        return CopyRefused::NONE;
    }

    bool write_recv_out(UserOwner ospace, uintptr_t out, RecvOut const& what)
    {
        return kaccess_to_user(ospace, out, &what, sizeof(what));
    }
}
