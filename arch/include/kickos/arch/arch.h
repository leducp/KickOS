// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Architecture-neutral KickOS porting interface.

#ifndef KICKOS_ARCH_ARCH_H
#define KICKOS_ARCH_ARCH_H

#include <stddef.h>
#include <stdint.h>

#if defined(__has_include) && __has_include(<kickos/board_config.h>)
#include <kickos/board_config.h>
#endif

#ifndef KICKOS_NUM_CORES
#define KICKOS_NUM_CORES 1
#endif

// Cores scheduled by one kernel; KICKOS_NUM_CORES counts cores driven by the image.
#ifndef KICKOS_KERNEL_CORES
#define KICKOS_KERNEL_CORES 1
#endif

// Isolated cores run only threads whose explicit affinity mask names them. Shared-kernel model
// only.
#ifndef KICKOS_ISOLATED_CORES
#define KICKOS_ISOLATED_CORES 0
#endif

// Mask of this kernel's cores, spelled so a 32-core kernel never shifts by 32.
#define KICKOS_CORE_SET_ALL (~0u >> (32 - KICKOS_KERNEL_CORES))

// Whether one kernel spans every core. A model, independent of the core count.
#ifndef KICKOS_MULTICORE_MODEL_SHARED
#define KICKOS_MULTICORE_MODEL_SHARED 1
#endif

// Whether this image belongs to an AMP partition. Set by the board, not
// derived from core count: a single-core image can still have AMP peers.
#ifndef KICKOS_AMP_NODE
#define KICKOS_AMP_NODE 0
#endif

// Whether each AMP node has its own image.
#ifndef KICKOS_AMP_OWN_IMAGE
#define KICKOS_AMP_OWN_IMAGE 0
#endif

// Several AMP nodes share one image; the core register identifies each node.
#define KICKOS_AMP_SHARED_IMAGE (KICKOS_AMP_NODE && !KICKOS_AMP_OWN_IMAGE)

// Per-arch `struct arch_context`, opaque to the kernel and sized by the arch.
#include <kickos/arch/context.h>

// 1 where the incoming context is installed after arch_switch or the kernel's part of an interrupt, by code of
// the arch's own that then calls kickos_switch_landed. Its context.h defines it, and the kernel's build the simulator's.
#ifndef KICKOS_ARCH_SWITCH_LANDS_LATER
#define KICKOS_ARCH_SWITCH_LANDS_LATER 0
#endif

// An arch with I/O ports defines this in its context.h, beside the context's port set.
#ifndef KICKOS_ARCH_HAS_PORTS
#define KICKOS_ARCH_HAS_PORTS 0
#endif

// A translating arch whose hardware keeps privileged code out of user pages defines this in its
// context.h, and arch_uaccess_guard with it.
#ifndef KICKOS_ARCH_UGUARD
#define KICKOS_ARCH_UGUARD 0
#endif

// A region arch defines this in its context.h where the chip puts a data cache over the arena,
// and arch_dcache_invalidate with it, which kos_ram_alloc's clear calls.
#ifndef KICKOS_ARCH_ARENA_DCACHE
#define KICKOS_ARCH_ARENA_DCACHE 0
#endif

// A translating arch whose kernel view of a frame stays cacheable while a task's leaf maps it
// ARCH_MAP_NOCACHE defines this in its context.h and provides arch_dcache_invalidate.
#ifndef KICKOS_ARCH_ALIAS_DCACHE
#define KICKOS_ARCH_ALIAS_DCACHE 0
#endif

// An arch whose system calls run with interrupts masked and which provides arch_irq_window
// defines this in its context.h.
#ifndef KICKOS_ARCH_IRQ_WINDOW
#define KICKOS_ARCH_IRQ_WINDOW 0
#endif

// An arch that holds each AMP node to its own devices by itself, and answers arch_window_gate_open for
// it, defines this in its context.h.
#ifndef KICKOS_ARCH_NODE_GATE
#define KICKOS_ARCH_NODE_GATE 0
#endif

// Architecture-specific MPU descriptors. Included only with KICKOS_HAVE_MPU;
// otherwise the type stays incomplete and is used only through pointers.
#if KICKOS_HAVE_MPU
#include <kickos/arch/mpu_encoded.h>
#else
struct arch_mpu_encoded;
struct arch_mpu_slot;
#endif

// 0 where an MPU's region read-only to the thread is read-only to the kernel too, defined in
// its mpu_encoded.h.
#ifndef ARCH_MPU_RO_KEEPS_KERNEL_WRITE
#define ARCH_MPU_RO_KEEPS_KERNEL_WRITE 1
#endif
// Where such a region is enforced, every kernel store into user memory first asks
// arch_mpu_loaded_writable: a block another thread holds read-only faults the kernel's store
// while that thread's map is loaded.
#if !ARCH_MPU_RO_KEEPS_KERNEL_WRITE && KICKOS_MEMORY_ENFORCED && !KICKOS_HAVE_ASPACE
#define ARCH_USER_STORE_CHECKED 1
#else
#define ARCH_USER_STORE_CHECKED 0
#endif

// MMIO grants must exclude kernel-owned timers, interrupt and protection
// controllers, bus access gates, and clock/reset registers.
struct arch_reserved_block
{
    uintptr_t base;
    size_t size;
};

// Not std::span: <span> pulls <limits>, whose float members a TU built with
// -mgeneral-regs-only for a hard-float ABI refuses, and such TUs include this header.
struct arch_reserved_span
{
    struct arch_reserved_block const* rows;
    size_t count;

    constexpr arch_reserved_span() : rows(nullptr), count(0)
    {
    }

    template <size_t N>
    constexpr arch_reserved_span(struct arch_reserved_block const (&table)[N]) : rows(table), count(N)
    {
    }

    constexpr struct arch_reserved_block const* begin() const
    {
        return rows;
    }

    constexpr struct arch_reserved_block const* end() const
    {
        return rows + count;
    }
};

// C++ only: extern "C" below is unguarded.
extern "C"
{

// --- One-time backend bring-up ---------------------------------------------
// Called exactly once, before the kernel runs.
void arch_init(void);

// Initialize data and BSS from the linker copy/zero tables before constructors
// and arch_init. Do not access this code's globals before initialization.
// Targets without these tables need not call this.
void kickos_ranges_init(void);

// Terminate the whole system with the given exit status.
void arch_shutdown(int status) __attribute__((noreturn));

// End the system by `outcome`, KOS_SHUTDOWN_REBOOT or KOS_SHUTDOWN_BOOTLOADER (abi.h). Returns
// -KOS_ENOSYS, having changed nothing, for an outcome this chip has no entry for; success never
// returns. The backend masks interrupts itself before handing over.
int arch_reboot(uint32_t outcome);

// Enter the panic reporter on its per-core stack. In order:
// 1. Mask interrupts before changing stacks.
// 2. Load SP from the fourth argument register; leave nothing on the old stack.
// 3. Preserve the first three arguments.
// 4. Branch to kickos_panic_report without a call edge.
// Keep all state in registers, never shared BSS: cores may panic together.
// Implement in assembly except on ARCH_SIM; no fallback is provided. A call edge would put
// the reporter inside the trap red-zone callgraph bounds.
void kickos_panic_stack_enter(char const* msg, char const* file, unsigned line,
                              uintptr_t top) __attribute__((noreturn));

// Panic reporter, entered on the panic stack. msg is never null. file is null, or a tag of
// console.cc's marking a refusal under no lock, with line its value.
void kickos_panic_report(char const* msg, char const* file,
                         unsigned line) __attribute__((noreturn));

// Return the executing core index in [0, KICKOS_NUM_CORES).
// The single-core macro emits no symbol; multicore ports must define the function.
#if KICKOS_NUM_CORES > 1
uint32_t arch_cpu_id(void);
#else
#define arch_cpu_id() 0u
// A fold and never an inline: a single-core image carries no arch_cpu_id at all. Any other
// spelling fails here (a name the preprocessor does not know reads as 0, then `0()`), and the
// macro turns a function definition of it into a macro-argument error.
#if arch_cpu_id() != 0
#error "arch_cpu_id() must fold to the literal 0 at one core"
#endif
#endif

// Send a doorbell to each core in the mask, then wait for every reply.
// A zero mask is a no-op. Separate send/wait calls allow one batch of requests.
// Translation maintenance belongs in map/unmap; use hardware broadcasts when
// available. On ARM64, peers also need an ISB when executable mappings are
// removed or replaced. The doorbell handler supplies that synchronization.
// Handlers must not take the kernel lock; lock acquisition must service
// pending doorbells to prevent deadlock. Publish data before sending: GICv2
// SGI generation provides no ordering (IHI 0048B.b).
// AMP nodes need doorbells even with one local core. Such a node sends and never waits: no peer
// answers it, so it has no arch_ipi_wait at all. The no-op macros below consume their arguments
// without evaluating them.
#if (KICKOS_NUM_CORES > 1 || KICKOS_AMP_NODE)
void arch_ipi_send(uint32_t cores);
#if KICKOS_NUM_CORES > 1
void arch_ipi_wait(uint32_t cores);
// Whether every core in the mask other than the caller has answered the caller's latest send.
bool arch_ipi_answered(uint32_t cores);
#endif

// Full store-to-load barrier, device stores included. Release/acquire alone does not order an
// earlier store against a later load; AMP startup needs this ordering on both nodes, and the store
// may be the one that opens the doorbell.
void arch_ipi_fence(void);
#else
#define arch_ipi_send(cores) ((void)(cores))
#define arch_ipi_wait(cores) ((void)(cores))
#define arch_ipi_fence() ((void)0)
#endif

// The part's bare raise of the doorbell on every core in `cores`, the caller's own included,
// with no rendezvous request and so no answer owed. A raise the calling core makes on itself
// under its own mask is taken at the unmask.
#if KICKOS_KERNEL_CORES > 1
void arch_ipi_raise(uint32_t cores);
#else
#define arch_ipi_raise(cores) ((void)(cores))
#endif

// Primary AMP node only: start the other nodes at their partition image bases.
// Do not zero shared memory here; reset cleared it before nodes published data.
// A node whose slice holds no image is not started: kickos_amp_node_absent names it, ahead of the
// release of any other.
#if KICKOS_AMP_OWN_IMAGE
void arch_amp_release_peers(void);
#else
#define arch_amp_release_peers() ((void)0)
#endif

// Cross-core kernel lock covering capability resolution through use.
// Nonrecursive. Callers mask local interrupts separately to prevent re-entry.
// Acquisition must service pending doorbells while spinning.
#if KICKOS_KERNEL_CORES > 1
void arch_kernel_lock(void);
void arch_kernel_unlock(void);
#if KICKOS_DEBUG
// Nonzero while the calling core holds the lock. A release where this reads zero hands the lock
// to a ticket nobody drew, and every core then spins for good. Defined once for all backends,
// which write its cell (<kickos/arch/klock_owner.h>).
int arch_kernel_lock_held(void);
#endif
#else
#define arch_kernel_lock() ((void)0)
#define arch_kernel_unlock() ((void)0)
#endif

// Build ctx to enter entry(arg) on [stack_base, stack_base + stack_size).
// privileged selects kernel or user mode. If entry returns, a privileged thread calls
// kickos_thread_return() and an unprivileged one its image's kickos_image_thread_return.
void arch_context_init(struct arch_context* ctx,
                       void (*entry)(void* arg), void* arg,
                       void* stack_base, size_t stack_size,
                       int privileged);

#if KICKOS_TLS && KICKOS_TLS_REGISTER
// Seat the thread pointer a context arch_context_init built resumes with.
void arch_context_tls(struct arch_context* ctx, uintptr_t thread_pointer);
#endif

// Rebuild a nonrunning context to enter entry in privileged thread mode at
// the stack top. Idempotent and infallible on every backend. Do not access
// fault status registers; arch_fault_redirect_to_exit handles live contexts.
void arch_ctx_redirect(struct arch_context* ctx, void (*entry)(void* arg),
                       void* stack_base, size_t stack_size);

// Switch from from to to, immediately or at exception return. The scheduler
// must allow deferred completion. Call with interrupts masked or from an ISR;
// backends need not make the switch atomic.
// Above one core the kernel lock is held from the booking to the exit that performs it, so no
// peer sees a booked thread before its frame is parked. Two obligations follow: a booking back
// onto the context the exception interrupted still owes kickos_switch_unlock, and every path
// that enters a thread passes through kickos_switch_unlock or sched::start, which record the
// thread the core now holds.
void arch_switch(struct arch_context* from, struct arch_context* to);

// Enter the first thread. boot is an optional context save slot that backends
// may ignore. Callers must not switch back to it.
void arch_start(struct arch_context* boot, struct arch_context* first);

// The running thread in one read no preemption can split, where a port holds it in a per-core
// register: kickos/arch/current_thread.h defines KICKOS_ARCH_CURRENT_ONE_READ,
// arch_current_load and arch_current_store, and the seating core alone stores. A kernel without
// it reads the core index and that core's cell with interrupts masked.
#if defined(__has_include) && __has_include(<kickos/arch/current_thread.h>)
#include <kickos/arch/current_thread.h>
#endif

// --- Critical section (RAII-wrapped by kernel IrqLock) ---------------------
typedef uintptr_t arch_irq_state_t;
// An arch may define either half inline in kickos/arch/irq_inline.h, marking it with
// KICKOS_ARCH_IRQ_SAVE_INLINE or KICKOS_ARCH_IRQ_RESTORE_INLINE. Every other half stays out of
// line: the host unit fixtures substitute their own definitions.
#if defined(__has_include) && __has_include(<kickos/arch/irq_inline.h>)
#include <kickos/arch/irq_inline.h>
#endif
#ifndef KICKOS_ARCH_IRQ_SAVE_INLINE
arch_irq_state_t arch_irq_save(void);
#endif
#ifndef KICKOS_ARCH_IRQ_RESTORE_INLINE
void arch_irq_restore(arch_irq_state_t state);
#endif

// Take any interrupt pending now, then mask again. Call with interrupts masked and no lock
// held, from a system call whose trap entry masked what the caller ran with unmasked: the
// interrupt nests on the caller's kernel block and may switch it out there.
void arch_irq_window(void);

// Nonzero while executing in interrupt/ISR context. Above one kernel core, call it masked: a
// thread moved between the core lookup and the depth load reads the old core's depth.
int arch_in_isr(void);

// --- Tickless clock + one-shot next-event timer ----------------------------
uint64_t arch_clock_now(void); // monotonic nanoseconds
// The CALLING core's comparator, whose expiry interrupts that core alone.
void arch_timer_arm(uint64_t deadline_ns);
void arch_timer_disarm(void);

// Running core clock in Hz (the CMSIS SystemCoreClock the chip tracks at PLL bring-up). 0 where
// the backend has no silicon core clock (the host sim, a QEMU virt guest).
uint64_t arch_cpu_clock_hz(void);

// The peripheral seams below take `base`. From a system call it is the recorded physical base
// of a device window the calling thread holds, never a value the caller passed; the kernel
// console passes its own block. A translating build admits a device window on whole granules,
// so a block that does not start its granule cannot be named there.

// Return the peripheral register block's clock in Hz, or zero if unknown.
// Only the exact block base is guaranteed. Read-only: drivers must query
// again after a rate change. The fallback returns zero.
uint32_t arch_periph_clock_hz(uintptr_t base);

// Ungate and remove bus supervisor protection for an exact allowlisted block
// base. Refuse gates that expose kernel-reserved registers. Idempotent.
// Return 0, also for a block with nothing to gate; -KOS_EBUSY for a block the kernel holds;
// -KOS_EIO for a block that never leaves reset; -KOS_EPERM on an AMP node that does not reach the
// block's gate; or -KOS_ENOTSUP for a block this chip cannot gate, every block without a backend.
int arch_periph_enable(uintptr_t base);

// Restore the bus supervisor protection arch_periph_enable removed for the same exact base. It
// re-gates only and quiesces nothing: the module and its clock stay as they are, and the next
// open's idle writes recover a module left mid-transfer. A chip whose one gate is the module's
// own stop takes that instead, and the module stops where it is. Idempotent. The kernel calls
// it, masked, for every device window a dying thread drops, so a base it does not table
// touches nothing.
// Return 0, also for a block with nothing to undo and every block without a backend;
// -KOS_EBUSY for a block the kernel holds; -KOS_EIO for a block that would not stop; -KOS_EPERM on
// an AMP node that does not reach the block's gate; or -KOS_ENOTSUP for a block this chip cannot gate.
int arch_periph_disable(uintptr_t base);

// Write value to a privileged register at base + offset. Both must match
// the chip allowlist exactly. The caller has checked alignment and that the word is whole
// inside the window at `base`.
// A backend whose block can be clock gated or held in reset reads that state from the hardware
// at the call and refuses the store: made anyway it is lost, or faults in the kernel and
// terminates the system, by chip.
// Return 0; -KOS_EPERM for an unlisted register or disallowed value bits; -KOS_EIO for a block
// gated or in reset, which arch_periph_enable releases; or -KOS_ENOTSUP without a backend.
// Reject disallowed bits; do not mask them.
int arch_periph_reg_write(uintptr_t base, uintptr_t offset, uint32_t value);

// Write `word`, the chip's encoding of a function and pad, to pin `pin`, its number in the chip
// file. The kernel has judged the number, the pin's holder and the word's function before the
// call. A backend refuses before its first write. The word sets the pin's
// function and its pad: pull, open drain, drive and slew. On a chip whose word also carries a GPIO's
// direction (STM32F411, XMC4800, SAM3X8E, RP2040, RP2350) it sets that, and an output's level where it
// states one, so that no other level is driven and an open-drain line is never driven high. What the
// word does not carry stays as the last holder left it; docs/reference/porting.md lists it per chip.
// Return 0, -KOS_EINVAL for bits the chip does not define, -KOS_EPERM on an AMP node that does not
// reach the pads, or -KOS_ENOSYS without a backend.
int arch_pinmux_set(uint32_t pin, uint32_t word);

// Retune to target (a kos_pstate_t) and return the actual core frequency.
// A safe fallback also returns its nonzero frequency; callers must run the
// coherence hooks after any clock change. Zero means retuning is unsupported.
// The backend adjusts flash wait states and voltage, and reanchors
// arch_clock_now around the PLL/divider change. Call from privileged thread
// context with interrupts masked, never from an ISR.
uint64_t arch_cpu_clock_set(uint32_t target);

// Console clock hooks, with no-op fallbacks:
// flush_sync waits for transmission complete, including the shift register,
// under the caller's IrqLock before retuning or shutdown. Keep the wait bounded
// for panic use; drop remaining output if the UART is stuck. Synchronous
// host consoles need no flush.
// retune sets the baud from the current SystemCoreClock after it changes.
void arch_console_flush_sync(void);
void arch_console_retune(void);

// High-resolution telemetry counter in backend-defined units. The u32 value
// wraps; session anchors let the decoder reconstruct time. Targets without
// a source do not select HAS_TRACE_CLOCK, and Kconfig refuses telemetry there.
uint32_t arch_trace_now(void);

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
// Stamp the thread trace ID into its saved context once. Switch tracing must
// read IDs from the contexts being swapped, since an ISR may change scheduler
// state before the physical swap.
void arch_trace_stamp_id(struct arch_context* ctx, uint16_t id);
#endif

// --- MPU: per-task memory protection ---------------------------------------
enum
{
    ARCH_MPU_NONE = 0,
    ARCH_MPU_R = 1u << 0,
    ARCH_MPU_W = 1u << 1,
    ARCH_MPU_X = 1u << 2,
    ARCH_MPU_DEV = 1u << 3,    // device / MMIO
    ARCH_MPU_NOCACHE = 1u << 4 // Normal, outer+inner non-cacheable
};

// How this chip satisfies the ARCH_MPU_NOCACHE region attribute.
enum arch_mpu_nocache
{
    // A data cache sits in the path and the region descriptor carries no memory type.
    ARCH_MPU_NOCACHE_REFUSED = 0,
    // The region descriptor carries the memory type.
    ARCH_MPU_NOCACHE_PROGRAMMED = 1,
    // No data cache reaches the grantable memory, so the attribute costs nothing to honour.
    ARCH_MPU_NOCACHE_ALREADY = 2
};

// Query at grant admission, not commit: unsupported regions are dropped at
// commit. Describe the built enforcement mode and the arena's memory band.
// Recheck this answer if the linker moves the arena to a different cache type.
int arch_mpu_nocache_support(void);

struct arch_mpu_region
{
    uintptr_t base;
    size_t size;
    uint32_t attr; // OR of the ARCH_MPU_* bits
};

// Encode a task's n regions and return a bitmask of accepted entries. Reject regions
// that fail arch_mpu_region_encodable; never round their bounds. Mark unused
// slots inactive, including all slots when n is zero. Called at mutation,
// not switch time. Defined only with KICKOS_HAVE_MPU.
uint32_t arch_mpu_encode(struct arch_mpu_region const* regions, size_t n,
                         struct arch_mpu_encoded* out);

// Encode a thread's stack, readable and writable, for hardware slot ARCH_MPU_STACK_SLOT, by the
// same rule. Size 0 is no stack. Defined only with KICKOS_HAVE_MPU.
void arch_mpu_encode_stack(uintptr_t base, size_t size, struct arch_mpu_slot* out);

// Replace the active MPU set on switch-in: the regions of the thread's task and its own stack.
// They overlap only where ARCH_MPU_OVERLAP decides the shared bytes as the kernel does
// (kernel/include/kickos/mpuset.h).
// Attributes describe user access. image holds encoded descriptors; regions
// provides addresses for backends such as sim mprotect, which denies all
// unlisted arena memory. image and stack are null only without KICKOS_HAVE_MPU.
void arch_mpu_apply(struct arch_mpu_region const* regions, size_t n,
                    struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack);

// Program the set arch_mpu_apply recorded, after a deferred physical switch. No-op when apply
// programs the hardware at once or no MPU exists; every backend must define it. A grant that
// must be live before its syscall returns uses arch_mpu_apply_now, never apply then commit.
void kickos_arch_mpu_commit(void);

// Program this set into the hardware now, for a grant that must be live before its syscall
// returns (kos_mem_self_grant). It must not become the image a pended switch commits: a
// deferred backend keeps one stash cell, and the switch epilogue would program the caller's
// descriptors onto the incoming thread. Arguments as arch_mpu_apply. Every backend must define
// it; where apply already programs the hardware this is apply. It reaches the calling core's unit
// alone: no kernel runs two cores with an MPU (asserted in arch/common/arch_mpu_stash.cc).
void arch_mpu_apply_now(struct arch_mpu_region const* regions, size_t n,
                        struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack);

#if ARCH_USER_STORE_CHECKED
// Whether a privileged store into [base, base + n) passes the regions this core has loaded now.
bool arch_mpu_loaded_writable(uintptr_t base, size_t n);
#endif

// Nontranslating protection regions; translating ports use arch_aspace_*.

// Smallest enforceable MPU region: zero for no MPU, otherwise a power of two.
// arch_ram_region_size uses this value for rounding; zero keeps byte granularity.
size_t arch_mpu_min_region(void);

// Region encoding, queried only when arch_mpu_min_region() is nonzero:
// 1 requires power-of-two size and natural alignment; 0 allows base/limit
// in multiples of the minimum region size. Both come from the chip file's
// protection unit (<kickos/chip_limits.h>) on every target but the sim.
int arch_mpu_region_pow2(void);

// Whether one MPU descriptor covers (base, size) exactly. Do not round MMIO
// grants into neighboring registers. Sim returns false: mprotect maps no MMIO.
bool arch_mpu_region_encodable(uintptr_t base, size_t size);

// Round want to the size covered by one descriptor. Allocation and descriptor
// creation must use this same size. The rounded size is backing storage,
// not additional usable capacity.
static inline size_t arch_ram_region_size(size_t want)
{
    size_t min = arch_mpu_min_region();
    if (min == 0)
    {
        size_t const rounded = (want + 15u) & ~static_cast<size_t>(15u);
        if (rounded < want) // size_t overflow: unroundable, hand back the raw request
        {
            return want;
        }
        return rounded;
    }
    if (want < min)
    {
        want = min;
    }
    if (arch_mpu_region_pow2() == 0)
    {
        size_t const rounded = (want + (min - 1u)) & ~(min - 1u);
        if (rounded < want) // size_t overflow: unroundable, hand back the raw request
        {
            return want;
        }
        return rounded;
    }
    size_t p = 1;
    while (p < want)
    {
        size_t next = p << 1;
        if (next < p) // size_t overflow: unroundable, hand back the raw request
        {
            return want;
        }
        p = next;
    }
    return p;
}

// Required block alignment; equal to region size in power-of-two mode.
static inline size_t arch_ram_region_align(size_t want)
{
    size_t const min = arch_mpu_min_region();
    size_t geometry = 16u;
    if (min != 0)
    {
        geometry = min;
        if (arch_mpu_region_pow2() != 0)
        {
            geometry = arch_ram_region_size(want);
        }
    }
    return geometry;
}

// The bytes a task's range of a `want`-byte budget holds: whole units of a region, never more than
// the budget, so blocks within it always count the same in both.
static inline size_t arch_ram_range_size(size_t want)
{
    size_t unit = arch_mpu_min_region();
    if (unit == 0)
    {
        unit = 16u;
    }
    return want & ~(unit - 1u);
}

// The alignment of a range of `size` bytes: in power-of-two mode the largest power of two it holds,
// on which every split of it into blocks placed from the top down fits, whatever their order.
static inline size_t arch_ram_range_align(size_t size)
{
    size_t const min = arch_mpu_min_region();
    size_t align = 16u;
    if (min != 0)
    {
        align = min;
        if (arch_mpu_region_pow2() != 0)
        {
            while (align <= size / 2u)
            {
                align = align << 1;
            }
        }
    }
    return align;
}

// True iff a RAM block at (base,size) is nameable by one descriptor. The RAM test;
// arch_mpu_region_encodable is the MMIO one.
static inline bool arch_ram_region_admissible(uintptr_t base, size_t size)
{
    if (size == 0)
    {
        return false;
    }
    size_t const min = arch_mpu_min_region();
    if (min == 0)
    {
        return (base & 15u) == 0 and (size & 15u) == 0;
    }
    if (size < min)
    {
        return false;
    }
    if (arch_mpu_region_pow2() == 0)
    {
        return (base & (min - 1u)) == 0 and (size & (min - 1u)) == 0;
    }
    if ((size & (size - 1u)) != 0)
    {
        return false;
    }
    return (base & (size - 1u)) == 0;
}

// User RAM for domain data and unprivileged stacks: an mmap arena on sim,
// a linker region on MCUs. Allocate with arch_ram_region_size/align so one
// MPU region covers the block. Return null for size zero or exhaustion.
uintptr_t arch_ram_base(void);
size_t arch_ram_size(void);
void* arch_ram_alloc(size_t size);
// `size` bytes on `align`, a power of two, off the top of that arena for the life of the system:
// arch_ram_alloc ends below them from here on. Null, and nothing taken, where they do not fit above
// its blocks. For the boot, on a backend that does not translate.
void* arch_ram_carve(size_t size, size_t align);

// The bus master behind the device window at `device` was given [base, base + size) as its DMA memory, for the
// life of the system. A chip with a unit that can hold it there does so, at once and for good: from then on the
// device reads and writes nothing else. Any other does nothing, the fallback too. For the boot, once per
// device, on a backend that does not translate.
void arch_dma_confine(uintptr_t device, uintptr_t base, size_t size);

// Fill up to max shared application regions: code RX and image `image`'s static data RW/NX.
// Return their count, or zero if none are modeled. The kernel prepends these
// to each unprivileged thread's domain and stack regions, `image` the thread's task's.
size_t arch_domain_static_regions(struct arch_mpu_region* out, size_t max, size_t image);

// Readable application memory outside the running thread's MPU regions.
// Called only after the region check fails. Enforcing backends return false.
// Nonenforcing backends admit mapped linker code/rodata and static RAM below
// the arena. Sim admits host-image ranges outside the arena. Arena access
// always requires the region check.
bool arch_user_text_readable(uintptr_t ptr, size_t len);

// Writable application static memory outside the running thread's MPU regions.
// Called after the region check fails. Enforcing backends return false.
// Nonenforcing backends admit static RAM below the arena; sim admits host-image
// ranges outside it. Arena access always requires the region check.
bool arch_user_data_writable(uintptr_t ptr, size_t len);

// Opaque translating address spaces, selected instead of MPU regions.
// Backends own translation tags and manage them in activate/destroy.
struct arch_aspace;

// The access a mapping grants the UNPRIVILEGED level. At least one bit is required; a guard page
// is an unmapped page.
enum
{
    ARCH_MAP_R = 1u << 0,
    ARCH_MAP_W = 1u << 1,
    ARCH_MAP_X = 1u << 2
};

// Physical address width is independent of virtual pointer width.
typedef uint64_t arch_phys_addr_t;

// A memory type, never the bits a backend encodes it to.
enum arch_map_memtype
{
    ARCH_MAP_NORMAL = 0,  // cacheable, write-back
    ARCH_MAP_NOCACHE = 1, // Normal, outer and inner non-cacheable
    ARCH_MAP_DEVICE = 2   // device / MMIO
};

// Whether this backend maps `type` at all. Never silently downgrade a type: a
// DMA buffer must not become cacheable.
bool arch_aspace_memtype_support(enum arch_map_memtype type);

// Whether a page entry carries the memory type. Where it carries none (RISC-V
// without Svpbmt) the physical address's platform attribute is the type, so the
// kernel admits a type per address (kickos::grant_memtype_at). The chip answers
// where the entry format leaves the type to the platform.
bool arch_aspace_entry_memtype(void);

// A failed map must leave no partially installed mapping.
enum arch_aspace_result
{
    ARCH_ASPACE_OK = 0,
    // No frame for a table the backend needed. Freeing frames and retrying can succeed.
    ARCH_ASPACE_ENOMEM = 1,
    // The backend's structure cannot hold the mapping with frames still available, so
    // retrying is futile.
    ARCH_ASPACE_ECAPACITY = 2,
    // Not expressible: a misaligned or empty range, a right or type this backend refuses,
    // or an unmap of a range not wholly mapped.
    ARCH_ASPACE_EINVAL = 3
};

// The mapping granule in bytes, a power of two, and the unit `va`, `pa` and `pages` are counted
// in.
size_t arch_aspace_granule(void);

// Create an empty user space with the fixed kernel range mapped, or return
// null on allocation failure or where no residency row is free. Later
// kernel-range edits must reach every space.
struct arch_aspace* arch_aspace_create(void);

// Free the root, child tables and owned mapped frames. Invalidate before
// reusing the root or tag. Null is a no-op. Activate another space first if
// this one is running. Unmap borrowed frames before destroy to avoid double-free.
void arch_aspace_destroy(struct arch_aspace* space);

// The frames the space's own tables take, its root included: what a destroy gives back besides
// the frames they map. O(the live spaces). Null is 0.
size_t arch_aspace_table_pages(struct arch_aspace* space);

// The frames arch_aspace_create takes for a new space.
size_t arch_aspace_create_pages(void);

// The table frames arch_aspace_map of [va, va + pages) would add to `space`: 0 for a range
// already mapped, or one the map refuses. O(the range's tables).
size_t arch_aspace_map_tables(struct arch_aspace* space, uintptr_t va, size_t pages);

// The table frames a map of [va, va + pages) can add to any space, whatever it holds already:
// an upper bound of arch_aspace_map_tables over every space. 0 for a range the map refuses.
size_t arch_aspace_range_tables(uintptr_t va, size_t pages);

// The table frames a map of `pages` granules can add to any space at any address: an upper
// bound of arch_aspace_range_tables over every va.
size_t arch_aspace_run_tables(size_t pages);

// Map pages granules from va to pa, or unmap them. Changes, including maps
// into empty slots, must be visible locally on return. The active space may
// be edited. Wait for peers on multicore; remote unmap maintenance may be
// deferred until frame reuse, but revocation must complete immediately.
// Peer handlers must not take the kernel lock.
// Removing, replacing or rolling back executable leaves also requires peer
// instruction synchronization where the ISA's translation invalidate leaves
// fetched instructions live (armv8a: ISB). Capture peers before editing.
// Reject partially mapped ranges with ARCH_ASPACE_EINVAL before editing;
// wholly mapped ranges may be remapped. Rollback of a new map removes its
// installed leaves and must complete the same maintenance as unmap.
enum arch_aspace_result arch_aspace_map(struct arch_aspace* space, uintptr_t va,
                                        arch_phys_addr_t pa, size_t pages,
                                        uint32_t rights, enum arch_map_memtype type);
enum arch_aspace_result arch_aspace_unmap(struct arch_aspace* space, uintptr_t va,
                                          size_t pages);

// Activate the incoming task's space. Infallible on every backend; the
// architecture defines ordering when both root and translation tag change.
void arch_aspace_activate(struct arch_aspace* space);

// The access a kernel pointer from arch_aspace_acquire is taken for.
enum arch_aspace_access
{
    ARCH_ASPACE_READ = 0,
    ARCH_ASPACE_WRITE = 1
};

// Acquire a kernel pointer to the page containing va, preserving its byte
// offset. Return null for unmapped pages or addresses outside the user range,
// for a page the leaf maps ARCH_MAP_DEVICE, and for an ARCH_ASPACE_WRITE where
// the leaf does not grant the user write; those two still name `frame`.
// Callers split ranges at page boundaries; adjacent virtual pages need not
// be physically adjacent. Each core must support ARCH_ASPACE_ACQUIRE_MIN
// outstanding holds. Repeated acquisition of one page also counts as separate
// holds unless the backend reference-counts them.
// Release only successful acquisitions. Ignore releases outside the valid
// address range without counting a hold or a mispairing.
// On success a non-null `uncached` receives whether the leaf maps the page ARCH_MAP_NOCACHE
// where the returned pointer may reach it cacheably: the caller then maintains the data cache
// around its access. Always false where the two views take one type.
// A non-null `frame` receives what arch_aspace_frame_at answers for va, from the same walk, and
// also where the acquire answers null: 0 for an unmapped page, the frame for one it cannot reach.
// ep_copy holds one page of each end at once, the deepest holder in the kernel.
#define ARCH_ASPACE_ACQUIRE_MIN 2u
void* arch_aspace_acquire(struct arch_aspace* space, uintptr_t va,
                          enum arch_aspace_access access, bool* uncached,
                          arch_phys_addr_t* frame);
void arch_aspace_release(struct arch_aspace* space, uintptr_t va);

#if KICKOS_ARCH_UGUARD
// The mechanism that makes a privileged access to a user page fault on every core of this
// boot, for the banner. Valid once arch_init has returned.
char const* arch_uaccess_guard(void);
#endif

#if defined(KICKOS_WITNESS_UACCESS) && KICKOS_WITNESS_UACCESS
// The uaccess witness's timer arm: 1 where the context the timer interrupt being serviced
// interrupted held the flag that lifts this arch's guard (x86_64: RFLAGS.AC), 0 where it did
// not, -1 on an arch with no such flag. Only from the timer interrupt's own handling.
int arch_witness_irq_lift_flag(void);
#endif

#if defined(KICKOS_WITNESS_AMP_GATE) && KICKOS_WITNESS_AMP_GATE
// The partition gate witness's: a kernel object's physical address, and a kernel store to any, by a
// kernel whose translation has gone wrong. What refuses that store is not the page table.
arch_phys_addr_t arch_witness_phys(void const* object);
void arch_witness_wild_store(arch_phys_addr_t pa, uint32_t value);
// Two ends no panic of the kernel sees: a trap taken on the trap stack, and one that no delegation
// gives to the kernel.
void arch_witness_trap_on_trap_stack(void);
void arch_witness_machine_trap(void);
#endif

// Return the granule-aligned physical frame containing va; discard its page
// offset. Return zero for unmapped or invalid addresses, so user mappings
// must not use physical frame zero. Large-leaf backends must include the
// granule offset within that leaf. This uses no acquire hold or frame data.
// Do not infer frame identity from acquire-pointer differences: windowed
// backends may map unrelated frames into adjacent slots.
arch_phys_addr_t arch_aspace_frame_at(struct arch_aspace* space, uintptr_t va);

// The boot address-space handle. Switch to it before destroying the running
// process space so the translation register cannot point at a freed root.
// Where ring 0 is kept out of user pages, it maps nothing ring 0 could reach in the low half.
struct arch_aspace* arch_aspace_boot(void);

// The user offset: a task reaches a frame the kernel hands it, and the app window, at the
// physical address plus this constant. Zero where the user half can hold physical addresses;
// nonzero where the kernel's own mapping occupies them (x86_64, whose firmware identity map
// is kernel half). Fixed from the first space's creation on.
uintptr_t arch_aspace_user_offset(void);

#if KICKOS_HAVE_ASPACE
// Make the thread enter its entry with `value` as the second argument. Only on a context
// arch_context_init has just built for an unprivileged thread, before its first switch-in.
void arch_context_second_arg(struct arch_context* ctx, uintptr_t value);
#endif

// The part of the user half the kernel places a task's windows in, clear of the app window and of
// every address a frame the kernel hands a task can take. Page-aligned; fixed once the first
// space exists.
void arch_aspace_window_area(uintptr_t* base, size_t* size);

// Cache maintenance for noncoherent observers over [addr, addr + bytes).
// Use a kernel pointer; callers split user ranges into pages. Backends round
// to cache-line boundaries. Invalidate also cleans to preserve neighboring
// bytes on partial lines. Flush may leave lines valid. No fallback is provided.
void arch_dcache_flush(void const* addr, size_t bytes);
void arch_dcache_invalidate(void* addr, size_t bytes);

// The reserved blocks. Empty is valid. A chip whose headers are generated is served from its
// chip_tables.h; any other chip with KICKOS_MEMORY_ENFORCED, MMU chips included, defines this.
struct arch_reserved_span arch_reserved_blocks(void);

// The physical apertures a user DEVICE window may lie in on every enforcing backend: device space
// holding no RAM and no firmware, arch_reserved_blocks still carving the kernel's own devices
// out of it. Empty admits no window. A chip whose headers are generated is served from its
// chip_tables.h; any other enforcing chip defines this.
struct arch_reserved_span arch_window_apertures(void);

// The windows of the grantable devices that master the bus: a window over one reaches memory by
// physical address past every unit, translating or region.
struct arch_reserved_span arch_bus_master_apertures(void);

// Where the arch defines KICKOS_ARCH_HAS_PORTS: the I/O port ranges a user port window may name,
// as base and count; the chip's own ports are in none.
struct arch_reserved_span arch_port_apertures(void);

// Where the arch defines KICKOS_ARCH_HAS_PORTS: write `value` to `port` if the chip keeps that
// port for the kernel's write and the value is inside the port's mask. 0, or -KOS_EINVAL for a
// port the chip does not list or a bit its mask withholds. The caller checks possession.
int arch_port_reg_write(uint16_t port, uint8_t value);

// Where the arch defines KICKOS_ARCH_HAS_PORTS: a task's port set changed. Before it returns, each
// core has opened exactly the ports of the thread it runs. The caller holds the kernel lock.
void arch_ports_reload(void);

// Whether Cortex-M bit-band aliases exist. If set, device grants reject both alias windows, but
// for a window in the peripherals' that is one of arch_window_apertures whole. The default returns
// zero; a chip with aliases defines it by the macro below, which also states the fact to the link's
// check of declared devices (image_rules.def).
int arch_bitband_present(void);
#define KICKOS_ARCH_BITBAND_PRESENT()                                                              \
    __asm__(".globl __kickos_bitband_present\n.set __kickos_bitband_present, 1");                  \
    int arch_bitband_present(void)                                                                 \
    {                                                                                              \
        return 1;                                                                                  \
    }

// Whether the chip's bus gate lets this node reach all of [base, base + size) the way a device
// window would: 0 refuses the window. A chip whose generated `chip_limits.h` states no silent bus
// gate is served from arch_chip_tables.cc, which opens everything, but where KICKOS_ARCH_NODE_GATE says
// the arch answers; a chip whose gate refuses
// without a fault defines this, or its image fails to link.
int arch_window_gate_open(uintptr_t base, size_t size);

// Syscall trap. Run syscall_dispatch in privileged thread context on the
// caller's continuation, with arch_in_isr() false. Blocking calls resume
// inline after a context switch. Split 64-bit arguments into uintptr_t
// halves as defined in sys/abi.h. Preserve the ABI's 64-bit return registers:
// arch_syscall reads the low half; arch_syscall64 reads both.
uintptr_t arch_syscall(uintptr_t nr,
                       uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4);
uint64_t arch_syscall64(uintptr_t nr,
                        uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4);

// Register IPC trap, enabled by KICKOS_ARCH_HAS_IPC_FASTPATH.
// io has KOS_CALL_REG_WORDS + 3 words:
// input: io[0]=nr, io[1]=ep_cap, io[2]=packed lengths, io[3..]=request
// output: io[1..]=reply; the return value is the call result.
// Preserve the io pointer across the trap. KOS_CALL_REG_FALLBACK requires
// reissuing through KOS_SYS_CALL.
#if KICKOS_ARCH_HAS_IPC_FASTPATH
int32_t arch_syscall_reg(uint32_t* io);

// Set the result in a saved, nonlive context for a thread parked by the
// fastpath without a kernel continuation. Use the slot restored as the
// syscall return register. On a checked-store arch the result is deferred to the switch-in
// when the frame is read-only under the map loaded; elsewhere it is written at once.
void arch_ctx_set_syscall_result(struct arch_context* ctx, uint32_t result);
#endif

// Interrupt delivery control. All lines start masked. Raises while masked
// are latched and coalesced, then delivered through the ISR after unmasking.
// The generic ISR masks a device line until its driver acknowledges it.
// Mask, unmask, inject and clear_pending protect their own state with local
// interrupt masking; callers need no IrqLock.
// Portable code may unmask at most one line with pending redelivery per
// IrqLock region: backends with one shared doorbell identity would overwrite
// the first request. This applies even on backends with a pending bitmap.
void arch_irq_mask(int line);

// Unmask a line and deliver any latched raise through kickos_isr_irq,
// never by notifying the driver directly from unmask.
// A device write the caller made before the call is ordered ahead of the store that enables
// the line, by what the architecture needs for that: a barrier where stores to two peripherals
// are not ordered by themselves (Arm DDI 0487 M.b B2.10.2.2 and B2.4.1; RISC-V Unprivileged
// ISA 20260120 A.4.2), nothing where they are (Intel SDM volume 3A, 11.2.2). The time the
// device then takes to drop its line is not covered: a level line can fire once more.
void arch_irq_unmask(int line);

// Discard a pending raise where hardware allows it; native PLIC lines may
// ignore this. Used at first registration and for level-triggered rearming.
// Above one kernel core, run on the line's routed core, it discards every
// raise of the line that core holds, a peer's post not yet taken included.
void arch_irq_clear_pending(int line);

// Raise a line through the ISR path. False where this controller cannot raise
// it from software, or where it is banked (one copy per core, as the GIC's SGIs
// and PPIs, so a raise would land on the calling core whatever the route).
bool arch_irq_inject(int irq);

// Route a global line to core, named by this kernel's own core index: the
// claimer's at claim, KICKOS_IRQ_ROUTE_NONE at the last release. The line
// is masked across the call; the release masks it on the core the old route
// names before it drops the route. After a route every raise of the line,
// arch_irq_inject's from any core included, is taken on that core.
// KICKOS_IRQ_ROUTE_NONE returns the line to its unrouted state, so a later
// claim routes afresh instead of inheriting the last owner. A backend whose
// lines are not routable, or which routes by a mechanism the kernel is not
// told about, does nothing.
#define KICKOS_IRQ_ROUTE_NONE (0xFFFFFFFFu)
void arch_irq_route(int line, uint32_t core);

// Return the core whose logical-line gating state holds line; only that
// core may access it. KICKOS_IRQ_LINE_CORE_NONE where that state is global.
// A backend that pins a routed line's state to its route answers the core
// arch_irq_route named.
#define KICKOS_IRQ_LINE_CORE_NONE (-1)
int arch_irq_line_core(int line);

// Whether line uses a private kernel vector instead of kickos_isr_irq, for a
// line no chip-file device carries: a device line the kernel owns is already
// in KICKOS_KERNEL_LINES. The fallback returns false.
bool arch_irq_line_kernel_owned(int line);

// Console output. The kernel queues its lines in the console ring (console_tx.h).
// Bounded, polled output for panic, faults and startup, safe without scheduling or IRQs. It
// answers false once the channel stalled, so more bytes would stall too, having dropped what it
// could not send.
bool arch_console_write_sync(char const* buf, size_t n);

// Restore the console UART for panic output after user access. Handover
// backends must rewrite the full register setup idempotently; default is a no-op.
void arch_console_reclaim(void);

// Return the register window written by arch_console_reclaim. The address
// comes from the backend, never userspace. A size of zero means no window.
void arch_console_reclaim_window(uintptr_t* base, size_t* size);

// Optional diagnostic LED, driven only at the terminal panic: its pin is an ordinary GPIO a task
// may hold until then. `led` is the one of the image's composition, never KICKOS_LED_NONE. The init
// takes the pin back from whatever state a task left it in (clock gate, mux, direction) and writes
// no other pin's bits; it runs with interrupts masked, under no lock, possibly while another core
// runs. Set the lit state with on != 0. Both default to no-op.
struct kickos_led;
void arch_diag_led_init(struct kickos_led const* led);
void arch_diag_led_set(struct kickos_led const* led, int on);

// Optional chip-specific fault details after the CPU frame and status dump.
// Defaults to no-op.
void arch_fault_report_extra(void);

// The address of a fault a bus-side unit latched outside the core's fault registers, read and
// cleared, for a thread's fault record, and that unit's name, which the record prints. nullptr
// where nothing is latched. Defaults to nullptr.
char const* arch_fault_chip_addr(uintptr_t* addr);

// Whether the fault occurred in unprivileged thread mode, using CPU privilege
// at fault time. Syscall dispatch is privileged. Defaults to false (panic).
// The frame is backend-specific. Before reading a frame on the thread stack,
// validate it with kickos_fault_frame_trusted; a wild SP may name arbitrary
// memory. Register-sourced privilege, cause and status remain valid.
bool arch_fault_is_user_thread(void* frame);

// After arch_fault_is_user_thread returns true, redirect exception return to
// kickos_thread_fault_exit in privileged thread mode at kickos_fault_stack_top.
// Record fault details with kickos_fault_record. Dying registers need not be
// preserved. The fallback does nothing.
void arch_fault_redirect_to_exit(void* frame);

// --- Idle -------------------------------------------------------------------
// Block until the next interrupt.
void arch_idle_wait(void);

// --- Provided by the kernel for the arch backend ---------------------------
// Next-event timer expired (tickless deadline or, if enabled, periodic tick).
void kickos_isr_timer(void);
// Device interrupt line `irq` fired.
void kickos_isr_irq(int irq);
// A KICKOS_ARCH_SWITCH_LANDS_LATER arch installed `landed`, after committing its regions and
// before the return into it, at every point that installs a booked context. Interrupts masked.
// This call runs on a kernel or interrupt stack, never on `landed`'s own, which may be user
// memory; the commit and the trace hooks beside it carry no such promise.
void kickos_switch_landed(struct arch_context const* landed);
// A thread's entry function returned; the arch trampoline routes here.
void kickos_thread_return(void) __attribute__((noreturn));
// Dispatch syscalls. Sign-extend negative errno results; zero-extend other
// results. A 32-bit caller reads the low half.
uint64_t syscall_dispatch(uintptr_t nr,
                          uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4);
// A memory-protection violation was caught.
void kickos_isr_fault(uintptr_t addr, int is_write);

#if KICKOS_KERNEL_CORES > 1
// Release the kernel lock inside the physical swap, after saving the outgoing
// context and moving to the incoming stack. This prevents peers from choosing
// a thread whose saved state is stale. Also raises this core's own doorbell for
// pending work; a deferred ISR switch leaves this release to the swap, and one booked back onto
// the interrupted context still ends the lock span here, whether or not the backend skips the
// swap.
void kickos_switch_unlock(void);

// Whether this core's control block is published and holds a thread to run. An acquire: a
// nonzero result makes every initialization write visible.
int kickos_kernel_core_startable(void);

// Publish that this core committed to its own scheduler, then start it. Requires startable;
// never returns.
void kickos_kernel_core_start(void) __attribute__((noreturn));

// Consume this core's reschedule requests and, if any stood, enter the scheduler. From the
// doorbell's interrupt dispatch only, outside the service body: it takes the kernel lock.
void kickos_kernel_core_resched_if_owed(void);

// Whether this core has a pending reschedule, without consuming it.
int kickos_kernel_core_resched_owed(void);
#endif

#if KICKOS_AMP_NODE
// Drain the AMP node's inbox from its doorbell service body after sending
// acknowledgements, so payload processing cannot delay rendezvous. Uses only
// local interrupt masking; takes no kernel lock or kernel-built state.
void kickos_amp_node_service(void);

// Return the machine core assigned to node in the partition map.
uint32_t kickos_amp_node_core(uint32_t node);

// Node `node` has been stopped for good: every far send and call to it fails with -KOS_EPIPE, at
// once if it is to come, and if parked at the next kickos_amp_node_service, once it has delivered
// what the inbound ring already holds. The caller runs that service; this raises nothing.
// A node whose own kernel stops says so itself, in the window: this call is for a chip that stops
// another node.
void kickos_amp_node_stopped(uint32_t node);

#if KICKOS_AMP_OWN_IMAGE
// Node `node` was never loaded: on every node it counts as stopped from the start. For
// arch_amp_release_peers, before it releases any node: a node released earlier may miss it.
void kickos_amp_node_absent(uint32_t node);

// Nonzero while a peer's kernel has started and has not said that it stopped. For an arch_shutdown
// that ends more than its own node, an emulator's, and for a wait on a peer with interrupts masked:
// what a peer that stopped was writing to a device has arrived.
int kickos_amp_peer_runs(void);

// Tell every peer that this node's kernel has stopped. For an arch path that ends the node without the
// kernel's own panic. Interrupts masked; takes no lock.
void kickos_amp_stop_tell(void);
#endif
#endif

// Allocate/free a physical frame for translation tables through the kernel
// allocator, the calling thread's armed reserve first (kickos/aspace.h,
// presync_tables_arm). Frames are granule-sized and aligned; contents are undefined.
// Zero means exhaustion (ARCH_ASPACE_ENOMEM). Backends must not keep separate
// frame pools. Available with KICKOS_HAVE_ASPACE.
// kickos_frame_free takes a table frame only: the kernel counts tables by these two calls
// (KOS_MEM_TABLES_HELD). A frame a leaf names goes back through kickos_leaf_free, which
// ignores one the pool does not own, such as a device page.
arch_phys_addr_t kickos_frame_alloc(void);
void kickos_frame_free(arch_phys_addr_t frame);
void kickos_leaf_free(arch_phys_addr_t frame);

// The frame pool's kernel addresses, [*base, *top). The default reads the chip linker
// script's carve (__kickos_frame_pool_start/_end); a chip whose pool is known only at boot
// answers it itself. Read once, by frame_pool_init.
void arch_frame_pool_bounds(uintptr_t* base, uintptr_t* top);

// Try fault isolation before printing. True means the handler must return
// through the redirected frame to kickos_thread_fault_exit; false means panic.
bool kickos_fault_kill_thread(void* frame);

// Call on a terminal fault before its report. A fault inside the report re-enters the
// handler, and the re-entry ends the system here instead of reporting again.
void kickos_fault_report_begin(void);

// Check that [frame, frame + bytes) lies in the running thread's stack.
// Return false for no current thread, idle, or no recorded stack. Always
// perform this check in addition to architecture-specific guards.
bool kickos_fault_frame_trusted(void const* frame, size_t bytes);

// An address in the caller's own frame. The stack pointer's builtin is GCC 14's, and the compiler of
// the PC the sim runs on may be older.
#ifdef __has_builtin
#if __has_builtin(__builtin_stack_address)
#define KICKOS_STACK_HERE() __builtin_stack_address()
#endif
#endif
#ifndef KICKOS_STACK_HERE
#define KICKOS_STACK_HERE() __builtin_frame_address(0)
#endif

#if KICKOS_KERNEL_STACKS
// Check that the frame lies in the running thread's kernel stack block.
// Return false for no current thread, idle, or ctx.kernel_sp == 0. Available
// only on backends with kernel stack blocks.
bool kickos_fault_frame_on_kernel_stack(void const* frame, size_t bytes);
#endif

// Return the top of the running thread's kernel block where one is seated, else
// of its own stack, or zero for no thread, idle or no recorded stack.
uintptr_t kickos_fault_stack_top(void);

// Record fault details for printing later in thread context. Do not print
// in the handler: kpanic_enter permanently masks IRQs and reclaims the console.
// status_name labels the 64-bit status value. Read addr only when addr_valid.
void kickos_fault_record(char const* status_name, uint64_t status,
                         uintptr_t pc, uintptr_t addr, int addr_valid);

// The same, for an asynchronous error: `pc` is where the thread was when it arrived, which need
// not be the access that raised it.
void kickos_fault_record_unverified_pc(char const* status_name, uint64_t status, uintptr_t pc,
                                       uintptr_t addr, int addr_valid);

// The same, for a fault whose frame cannot be trusted, so no PC is known.
void kickos_fault_record_no_pc(char const* status_name, uint64_t status,
                               uintptr_t addr, int addr_valid);

// After either: `unit`, not the core, latched the record's address.
void kickos_fault_record_addr_unit(char const* unit);

// After either: the kill dropped an SVCall the thread left pending.
void kickos_fault_record_svc_dropped(void);

// After either: the fault was taken at the entry of `exception`, which the thread's own access
// raised before that entry ran.
void kickos_fault_record_at_entry(uint32_t exception);

// In place of kickos_fault_kill_thread, for a fault taken inside an exception entry the running
// thread caused, which must finish: owe the thread's slay claim, whose exit is the fault exit.
// False for no thread, idle or a dying thread. Takes the kernel lock.
bool kickos_fault_defer_kill(void);

// Fire the claim kickos_fault_defer_kill owes `victim`, whose context the switcher has just
// saved: the context to resume, `victim` rebuilt for its exit where it was still current, or
// null where its claim is not owed or `current` is not `victim`, which leaves the claim to its
// next switch in. Takes the kernel lock. Call with this core's IRQs masked and keep them masked
// until the result is seated.
struct arch_context* kickos_thread_claim_deferred(struct arch_context* victim);

// Where arch_fault_redirect_to_exit points the faulting thread. Runs privileged, in thread
// mode, on that thread's own stack.
void kickos_thread_fault_exit(void) __attribute__((noreturn));

// Contain the thread whose live SP trap entry rejected. offender must name
// the physically executing context, not scheduler current, which may already
// name an incoming thread before a deferred switch. Raise CANCEL_SLAY and
// return the context to resume, possibly the offender rebuilt for exit.
// On success, write the name to nonnull slain_name; leave it untouched on
// failure. Use that name on the caller's trap stack, not the bounded exit stack.
// Return null for no owner, idle, a privileged thread, failed slay or no
// runnable context. Takes the kernel lock. Call with this core's IRQs masked and keep them
// masked until the result is seated: a switch an interrupt books in between is lost.
struct arch_context* kickos_thread_contain_wild_stack(struct arch_context* offender,
                                                      char const** slain_name);

// kickos_thread_contain_wild_stack, printing nothing: the slain thread's own exit prints
// `banner`, then its name and `sp_name`=`sp`, and ends its task as any other fault does.
struct arch_context* kickos_fault_contain_wild_stack(struct arch_context* offender,
                                                     char const* banner, char const* sp_name,
                                                     uintptr_t sp);

// kickos_fault_contain_wild_stack for an M-profile PSP guard, naming the PSP: the exit also
// prints `why`, the guarded `site`, the bytes it needed and the stack's bounds.
struct arch_context* kickos_fault_contain_wild_psp(struct arch_context* offender,
                                                   char const* banner, char const* why,
                                                   char const* site, uint32_t psp, uint32_t need,
                                                   uint32_t lo, uint32_t hi);

// Exit stub for arch_ctx_redirect: privileged thread mode at the stack top.
// A thread that owes a fault, a refused stack pointer included, goes on to
// kickos_thread_fault_exit. arg is always null and matches the context entry signature.
void kickos_thread_slay_exit(void* arg) __attribute__((noreturn));

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
// Emit SWITCH at the physical swap, using IDs from the two contexts, never
// shared scheduler state. from_tid is 0xFFFF on the first switch. RESCAN group.
void kickos_trace_switch_done(uint16_t from_tid, uint16_t to_tid);

// Emit the final SESSION record before arch_shutdown drains the ring.
// Include records_attempted and the second clock anchor for decoder resync.
void kickos_trace_final_session(void);

// Print attempted/dropped telemetry counts at shutdown for CI validation.
void kickos_trace_report_counters(void);
#endif

} // extern "C"

#endif
