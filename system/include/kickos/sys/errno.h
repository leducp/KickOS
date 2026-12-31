// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The KickOS fleet-wide syscall error taxonomy. A syscall that can fail returns its
// error as the NEGATED code (-KOS_Exxx); a handle/count/byte-count success is
// non-negative, so the two never collide. Pointer-returning (ram_alloc) and Hz-returning
// (cpu_clock_hz/set) syscalls stay OUT of this scheme; see their own contracts.
//
// Lives in the kickos_system library alongside cap_index.h; keep it dependency-free.
// Shared verbatim by the kernel dispatch and the userspace wrappers.
//
// The magnitude is the C library's errno: `errno = -rc` and `strerror(-rc)` are right, except
// for KOS_ENOTIFY, which is KickOS's own. The numbers are newlib's, which user/src/errno_match.cc
// checks. Every code is returned NEGATIVE; there is no positive success-variant.
// -KOS_EOWNERDEAD is the one a caller must special-case as HELD: the mutex was ACQUIRED (see
// kos_mutex_lock).

#ifndef KICKOS_SYS_ERRNO_H
#define KICKOS_SYS_ERRNO_H

enum kos_errno
{
    KOS_EPERM = 1,       // privilege or authority denied, or not the owner
    KOS_ENOENT = 2,      // no such name: a program or a declared instance
    KOS_ESRCH = 3,       // no such caller: no call of that reply address waits for this thread
    KOS_EIO = 5,         // input/output error: a device or its controller failed the transfer
    KOS_ENXIO = 6,       // no such device or address: nothing answers there
    KOS_EBADF = 9,       // handle names nothing valid: bad index, empty, stale gen, wrong type
    KOS_EAGAIN = 11,     // retry may succeed: a KOS_POLL wait that would block, a budget at its
                         // ceiling; I2C arbitration loss can follow a partial transfer
    KOS_ENOMEM = 12,     // allocation or MPU descriptor capacity exhausted
    KOS_EACCES = 13,     // permission denied: no grant of the device, or a cap lacking a right
    KOS_EFAULT = 14,     // user buffer/pointer not owned by the caller (isolation reject)
    KOS_EBUSY = 16,      // resource held/in-use: a polled lock or join, a claim of an owned line
    KOS_EINVAL = 22,     // malformed argument: bad prio/stack/mask/count/irq line/alignment/size
    KOS_EMFILE = 24,     // capability table full
    KOS_EPIPE = 32,      // the server died holding the request, or a far node stopped or could not take it
    KOS_EDEADLK = 45,    // self/recursive lock, a cycle-closing lock, a join of oneself
    KOS_ENOSYS = 88,     // syscall or architecture backend unavailable
    KOS_ECONNREFUSED = 111, // endpoint has no receiver and no holder able to seat one
    KOS_ENETDOWN = 115,  // the network interface is down: no link
    KOS_ETIMEDOUT = 116, // deadline expired before completion; effects depend on the operation
    KOS_EALREADY = 120,  // requested state already present, and the call changed nothing
    KOS_EMSGSIZE = 122,  // message longer than the device or the protocol takes, e.g. an Ethernet frame
    KOS_ENOTSUP = 134,   // valid request unsupported by the device, e.g. frame format or rate
    KOS_EOVERFLOW = 139, // a count would exceed its field: a refcount or semaphore at its maximum
    KOS_ECANCELED = 140, // operation cancelled before it completed: the wait of a killed thread, which is
                         // expected to exit, or a request that a newer one of its client withdrew
    KOS_EOWNERDEAD = 142, // a mutex acquired after owner death
    KOS_ENOTIFY = 255    // IRQ notification without a message; service the notified lines
};

#endif
