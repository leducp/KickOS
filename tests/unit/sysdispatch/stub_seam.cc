// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the system-call dispatch names beside the calls the gate makes, at both postures: the
// layers no case reaches answer FIXTURE FAIL, and the arch answers the cases read are fixed.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kickos/irq.h>
#include <kickos/sched.h>
#include <kickos/arch/arch.h>
#include <kickos/kernel.h>
#include <kickos/image.h>
#include <kickos/task.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/init.h>

#include "kfixture.h"
#include "stub_seam.h"
#include "syscall_internal.h"

#ifndef KSEAM_REAL_CONSOLE
#define KSEAM_REAL_CONSOLE 0
#endif

namespace
{
    [[noreturn]] void unreached(char const* what)
    {
        printf("FIXTURE FAIL: %s reached\n", what);
        exit(1);
    }
}

namespace kickos
{
    // The endpoint calls are weak: a gate that links the real syscall_ipc.cc takes its own.
    __attribute__((weak)) int endpoint_create(uint32_t*)
    {
        unreached("endpoint_create");
    }

    __attribute__((weak)) int endpoint_badge(Thread*, uint32_t, uint32_t, uint32_t*)
    {
        unreached("endpoint_badge");
    }

    __attribute__((weak)) int32_t endpoint_send(uint32_t, uintptr_t, size_t, uint64_t)
    {
        unreached("endpoint_send");
    }

    __attribute__((weak)) int32_t endpoint_call(uint32_t, uintptr_t, size_t, size_t, uint64_t)
    {
        unreached("endpoint_call");
    }

    __attribute__((weak)) int32_t endpoint_reply_recv(kos_reply_t reply_to, uintptr_t,
                                                       uintptr_t, uintptr_t)
    {
        testfix::g_reply_recvs++;
        testfix::g_reply_to = reply_to;
        return testfix::STUB_REPLY_RECV_RC;
    }

    __attribute__((weak)) int endpoint_reply(kos_reply_t reply_to, uintptr_t buf, size_t len)
    {
        testfix::g_replies++;
        testfix::g_reply_to = reply_to;
        testfix::g_reply_buf = buf;
        testfix::g_reply_len = len;
        return -KOS_ESRCH;
    }

    uint64_t cpu_clock_set(kos_pstate_t)
    {
        unreached("cpu_clock_set");
    }

    int ktime_sleep(uint64_t, uint32_t)
    {
        unreached("ktime_sleep");
    }

#if not KSEAM_REAL_CONSOLE
    int kconsole_write_user(char const*, size_t n, bool wait)
    {
        testfix::g_kconsole_waits = wait;
        testfix::g_kconsole_writes = testfix::g_kconsole_writes + 1u;
        return static_cast<int>(n);
    }

    bool console_window_withheld(uintptr_t, size_t, Task const*)
    {
        return false;
    }
#endif
}

namespace kickos
{
    namespace testfix
    {
        uint32_t g_reboot_outcome = REBOOT_NONE;
        uint32_t g_replies = 0;
        kos_reply_t g_reply_to = 0;
        uintptr_t g_reply_buf = 0;
        size_t g_reply_len = 0;
        uint32_t g_reply_recvs = 0;
        bool g_kconsole_waits = false;
        uint32_t g_handovers_begun = 0;
        uint32_t g_handovers_done = 0;
        void (*g_handover_probe)(void) = nullptr;
        int g_console_line = -1;
        uint32_t g_kconsole_writes = 0;
        uint32_t g_console_drains = 0;
        uintptr_t g_context_entry = 0;
        uintptr_t g_second_arg = 0;
        uint64_t g_clock_now = 0;
        bool g_device_reserved = false;
        PeriphSeen g_periph = {};
        uint32_t g_pinmux_sets = 0;
        int g_handover_refused = 0;
    }
}

extern "C"
{
#if not KSEAM_REAL_CONSOLE
    void console_tx_flush_sync(void)
    {
        kickos::testfix::g_console_drains++;
    }
#endif

    void arch_console_flush_sync(void)
    {
    }

    int arch_reboot(uint32_t outcome)
    {
        kickos::testfix::g_reboot_outcome = outcome;
        printf("SEAM: arch_reboot(%u)\n", static_cast<unsigned>(outcome));
        return -KOS_ENOSYS;
    }

    void arch_shutdown(int status)
    {
        printf("SEAM: arch_shutdown(%d)\n", status);
        exit(0);
    }

    // Every user address the gate hands the kernel lies in a range the caller was granted.
    bool arch_user_text_readable(uintptr_t, size_t)
    {
        return false;
    }

    bool arch_user_data_writable(uintptr_t, size_t)
    {
        return false;
    }

    void arch_context_init(struct arch_context*, void (*entry)(void*), void*, void*, size_t, int)
    {
        kickos::testfix::g_context_entry = reinterpret_cast<uintptr_t>(entry);
        kickos::testfix::g_second_arg = 0;
    }

#if KICKOS_HAVE_ASPACE
    void arch_context_second_arg(struct arch_context*, uintptr_t value)
    {
        kickos::testfix::g_second_arg = value;
    }

    void kickos_task_start(void*, void (*)(void*)) {}
#endif

    uint64_t arch_clock_now(void)
    {
        return kickos::testfix::g_clock_now;
    }

    void* kmemcpy(void* dst, void const* src, size_t n)
    {
        return memcpy(dst, src, n);
    }

    void* kmemset(void* dst, int c, size_t n)
    {
        return memset(dst, c, n);
    }

    struct arch_reserved_span arch_reserved_blocks(void)
    {
        static arch_reserved_block const kernel_device[] = {
            {kickos::testfix::STUB_DEVICE_BASE, kickos::testfix::STUB_DEVICE_SIZE}};
        if (kickos::testfix::g_device_reserved)
        {
            return kernel_device;
        }
        return {};
    }

    struct arch_reserved_span arch_window_apertures(void)
    {
        static arch_reserved_block const apertures[] = {
            {kickos::testfix::STUB_DEVICE_BASE, kickos::testfix::STUB_DEVICE_SIZE},
            {kickos::testfix::STUB_WIDE_DEVICE_BASE, kickos::testfix::STUB_WIDE_DEVICE_SIZE}};
        return apertures;
    }

    struct arch_reserved_span arch_bus_master_apertures(void)
    {
        return {};
    }

    int arch_window_gate_open(uintptr_t, size_t)
    {
        return 1;
    }

    int arch_bitband_present(void)
    {
        return 0;
    }

    uint64_t arch_cpu_clock_hz(void)
    {
        return kickos::testfix::STUB_CPU_CLOCK_HZ;
    }

    uint32_t arch_periph_clock_hz(uintptr_t base)
    {
        kickos::testfix::g_periph.base = base;
        kickos::testfix::g_periph.clocks++;
        return kickos::testfix::STUB_PERIPH_CLOCK_HZ;
    }

    int arch_periph_enable(uintptr_t base)
    {
        kickos::testfix::g_periph.base = base;
        kickos::testfix::g_periph.enables++;
        return 0;
    }

    int arch_periph_reg_write(uintptr_t base, uintptr_t offset, uint32_t value)
    {
        kickos::testfix::g_periph.base = base;
        kickos::testfix::g_periph.offset = offset;
        kickos::testfix::g_periph.value = value;
        kickos::testfix::g_periph.writes++;
        return 0;
    }

    int arch_pinmux_set(uint32_t, uint32_t)
    {
        kickos::testfix::g_pinmux_sets++;
        return 0;
    }

#if not KSEAM_REAL_CONSOLE
    int console_handover_refused(void)
    {
        if (kickos::testfix::g_handed_over_by != nullptr)
        {
            return 1;
        }
        return kickos::testfix::g_handover_refused;
    }

    void console_handover_begin(void)
    {
        kickos::testfix::g_handed_over_by = kickos::sched::current();
        // console_tx_deinit's detach.
        kickos::irq_detach(kickos::testfix::g_console_line);
        kickos::testfix::g_handovers_begun++;
    }

    void console_owner_set_user(void)
    {
        void (*const probe)(void) = kickos::testfix::g_handover_probe;
        kickos::testfix::g_handover_probe = nullptr;
        if (probe != nullptr)
        {
            probe();
        }
        kickos::testfix::g_handed_over_by = nullptr;
        kickos::testfix::g_handovers_done++;
    }

    int console_tx_line(void)
    {
        return kickos::testfix::g_console_line;
    }
#endif
}

#if KICKOS_HAVE_ASPACE
namespace kickos
{
    // aspace_task_start reads its image's entry for every unprivileged thread.
    kos_image_header const& image_record(size_t)
    {
        static kos_image_header const h = [] {
            kos_image_header r{};
            r.task_start = reinterpret_cast<uintptr_t>(kickos_task_start);
            return r;
        }();
        return h;
    }
}
#endif
