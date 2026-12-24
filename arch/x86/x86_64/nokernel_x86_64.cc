// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/arch/arch.h>
#include <kickos/arch/x2probe.h>
#include <kickos/chip_com1.h>
#include <kickos/diag.h>

#include <stddef.h>
#include <stdint.h>

extern "C"
{

bool kickos_fault_kill_thread(void* frame)
{
    (void)frame;
    return false;
}

void kickos_fault_report_begin(void)
{
}

bool kickos_fault_frame_on_kernel_stack(void const* frame, size_t bytes)
{
    (void)frame;
    (void)bytes;
    return false;
}

uintptr_t kickos_fault_stack_top(void)
{
    return 0;
}

void kickos_fault_record(char const* status_name, uint64_t status,
                         uintptr_t pc, uintptr_t addr, int addr_valid)
{
    (void)status_name;
    (void)status;
    (void)pc;
    (void)addr;
    (void)addr_valid;
}

void kickos_x86_64_fault_report_open(void)
{
    kickos::q35::com1_puts(KDIAG_FATAL);
}

[[noreturn]] void kickos_x86_64_fault_report_close(void)
{
    kickos::q35::com1_puts("  " KICKOS_X2_TOKEN " halting\n");
    while (true)
    {
        __asm__ volatile("cli\n\thlt");
    }
}

[[noreturn]] void kickos_thread_fault_exit(void)
{
    while (true)
    {
        __asm__ volatile("cli\n\thlt");
    }
}

[[noreturn]] void kickos_user_thread_return(void)
{
    while (true)
    {
        __asm__ volatile("cli\n\thlt");
    }
}

void (*kickos_image_thread_return)(void) = kickos_user_thread_return;

uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                          uintptr_t a4)
{
    (void)nr;
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;
    (void)a4;
    return 0;
}

arch_phys_addr_t kickos_frame_alloc(void)
{
    return 0;
}

void kickos_frame_free(arch_phys_addr_t frame)
{
    (void)frame;
}

void kickos_leaf_free(arch_phys_addr_t frame)
{
    (void)frame;
}

}
