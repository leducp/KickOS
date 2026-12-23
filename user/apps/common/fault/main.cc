// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Deliberate CPU-fault gate, in its own binary because it ends the process: main
// (the default composition's task, unprivileged in every posture) executes an
// undefined/illegal instruction, or with KICKOS_FAULT_DIVIDE a 32- or 64-bit divide by zero.
// The claim is that the DUMP comes out: on a chip whose console ring is armed (the sim arms
// one), the reporter must force the synchronous writer, or the dump is enqueued into a ring
// whose drain interrupt is masked and lost.
// A silent exit-only fault would otherwise pass, and the marker assertion is what
// catches it. Which marker and which exit status the gate pins belongs to the posture;
// CMakeLists.txt picks them.

#include <kickos/kos.h>
#include <kickos/sys/trap.h>

#include <stdint.h>

// Optional pre-crash delay (ms), default 0. Set (e.g. -DKICKOS_FAULT_DELAY_MS=5000) for
// a board whose console re-enumerates on reset (the ESP32-C6 self-hosted
// USB-Serial-JTAG): it lets the host re-attach AFTER the reset before the dump prints,
// so the dump is captured rather than emitted into the enumeration gap and dropped.
#ifndef KICKOS_FAULT_DELAY_MS
#define KICKOS_FAULT_DELAY_MS 0
#endif

#if defined(KICKOS_FAULT_DIVIDE)
#if KICKOS_FAULT_DIVIDE == 32
typedef int32_t fault_div_t;
#else
typedef int64_t fault_div_t;
#endif

// UBSan would report the division before it reached the hardware or the run-time ABI.
__attribute__((noinline, no_sanitize("integer-divide-by-zero"))) static fault_div_t
divide_by_zero()
{
    fault_div_t volatile dividend = 7;
    fault_div_t volatile divisor = 0;
    return dividend / divisor;
}

// A quotient nothing reads lets the compiler drop the division.
static fault_div_t volatile g_quotient;

int main(int, char**)
{
    kos_print("[fault] executing a divide by zero (expect a fault dump)\n");
    g_quotient = divide_by_zero();
    kos_print("[fault] ERROR: the divide by zero did not fault\n");
    return 0;
}
#else
#if defined(KICKOS_FAULT_EL2_TRAP)
#include <stdio.h>

// The instruction check_arm64_el2_trap.sh expects the kernel's fault record to name.
extern "C" char const kickos_fault_el2_insn[];

// This image's kernel leaves DC ZVA trapping to EL2, and its EL2 resumes the one on x1 past the
// instruction (arch/arm64/common/el2.cc): each register the EL2 handler may change holds a value
// of its own across it.
static bool el2_keeps_registers()
{
    static uint64_t seen[20];
    register uint64_t* out __asm("x19") = seen;
    __asm volatile(".irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,30\n"
                   "mov x\\n, #(0xE200 + \\n)\n"
                   ".endr\n"
                   "dc zva, x1\n"
                   ".irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18\n"
                   "str x\\n, [x19, #(8 * \\n)]\n"
                   ".endr\n"
                   "str x30, [x19, #(8 * 19)]"
                   :
                   : "r"(out)
                   : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
                     "x12", "x13", "x14", "x15", "x16", "x17", "x18", "x30", "memory");
    for (unsigned n = 0; n < 19; n++)
    {
        if (seen[n] != 0xE200u + n)
        {
            return false;
        }
    }
    return seen[19] == 0xE200u + 30;
}
#endif

int main(int, char**)
{
    kos_print("[fault] executing an illegal instruction (expect a fault dump)\n");
#if KICKOS_FAULT_DELAY_MS
    kos_sleep_for(kos_ms(KICKOS_FAULT_DELAY_MS));
#endif
#if defined(__RX__)
    __asm volatile("brk"); // BRK traps through rvector[0]
#elif defined(KICKOS_FAULT_EL2_TRAP)
    if (el2_keeps_registers())
    {
        kos_print("[fault] registers whole across the trap to EL2\n");
    }
    else
    {
        kos_print("[fault] ERROR: a register changed across the trap to EL2\n");
    }
    char line[64];
    snprintf(line, sizeof(line), "[fault] trapping at 0x%lx\n",
             static_cast<unsigned long>(reinterpret_cast<uintptr_t>(kickos_fault_el2_insn)));
    kos_print(line);
    __asm volatile(".globl kickos_fault_el2_insn\n"
                   "kickos_fault_el2_insn:\n"
                   "dc zva, x0"
                   :::"memory");
#else
    KOS_TRAP_ILLEGAL();
#endif
    // The fault path never returns. This distinct line makes a target that did not trap
    // fail the gate's negative assertion instead of passing.
    kos_print("[fault] ERROR: illegal instruction did not fault\n");
    return 0;
}
#endif
