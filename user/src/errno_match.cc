// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Every KOS_E* code has the number of the C library's errno of that name. The switch has no default
// label, so -Wswitch refuses a code added to kos_errno with no line here.

#include <kickos/sys/errno.h>

#include <errno.h>

namespace
{
#define KICKOS_SAME_ERRNO(name)                                             \
    case KOS_##name:                                                        \
    {                                                                       \
        static_assert(KOS_##name == name, "not the C library's " #name);    \
        break;                                                              \
    }

    [[maybe_unused]] void same_errnos(kos_errno code)
    {
        switch (code)
        {
            KICKOS_SAME_ERRNO(EPERM)
            KICKOS_SAME_ERRNO(ENOENT)
            KICKOS_SAME_ERRNO(ESRCH)
            KICKOS_SAME_ERRNO(EIO)
            KICKOS_SAME_ERRNO(ENXIO)
            KICKOS_SAME_ERRNO(EBADF)
            KICKOS_SAME_ERRNO(EAGAIN)
            KICKOS_SAME_ERRNO(ENOMEM)
            KICKOS_SAME_ERRNO(EACCES)
            KICKOS_SAME_ERRNO(EFAULT)
            KICKOS_SAME_ERRNO(EBUSY)
            KICKOS_SAME_ERRNO(EINVAL)
            KICKOS_SAME_ERRNO(EMFILE)
            KICKOS_SAME_ERRNO(EPIPE)
            KICKOS_SAME_ERRNO(EDEADLK)
            KICKOS_SAME_ERRNO(ENOSYS)
            KICKOS_SAME_ERRNO(ECONNREFUSED)
            KICKOS_SAME_ERRNO(ENETDOWN)
            KICKOS_SAME_ERRNO(ETIMEDOUT)
            KICKOS_SAME_ERRNO(EALREADY)
            KICKOS_SAME_ERRNO(EMSGSIZE)
            KICKOS_SAME_ERRNO(ENOTSUP)
            KICKOS_SAME_ERRNO(EOVERFLOW)
            KICKOS_SAME_ERRNO(ECANCELED)
            KICKOS_SAME_ERRNO(EOWNERDEAD)
            case KOS_ENOTIFY:
            {
                break;
            }
        }
    }
}
