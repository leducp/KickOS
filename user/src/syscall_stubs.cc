// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Userspace syscall stubs. Identical source across arches; only arch_syscall() differs.

#include <kickos/sys.h>
#include <kickos/sys/call_lens.h>
#include <kickos/libc/string.h>
#include <kickos/arch/arch.h>
#include <kickos/lock_id.h>
#include <kickos/reent.h>

#if KICKOS_CLOCK_USER and KICKOS_ARCH_SIM
#include <kickos/arch/host.h>
#elif KICKOS_CLOCK_USER and defined(__riscv)
#include <kickos/chip_limits.h>
#elif KICKOS_CLOCK_USER and defined(__x86_64__)
#include <kickos/sys/init.h>
#endif

extern "C"
{

// The byte-count returns are pinned at 4 bytes on every target (see sys.h). sizeof on a call
// expression is unevaluated, so these pin the DECLARED return type without emitting a trap.
static_assert(sizeof(kos_kconsole_write(nullptr, 0, 0)) == 4, "must be exactly 4 bytes");
static_assert(sizeof(kos_send(0, nullptr, 0, KOS_NEVER)) == 4, "must be exactly 4 bytes");
static_assert(sizeof(kos_call(0, nullptr, 0, 0, KOS_NEVER)) == 4, "must be exactly 4 bytes");
static_assert(sizeof(kos_call_generic(0, nullptr, 0, 0, KOS_NEVER)) == 4,
              "must be exactly 4 bytes");

// arch_syscall returns at REGISTER width, so the narrowing casts below truncate. They are
// exact: a transferred count is bounded by KOS_EP_MSG_MAX / the kernel's 4096-byte console
// clamp, and a refusal is a small negated errno whose sign extension survives.
int32_t kos_kconsole_write(void const* buf, size_t len, uint32_t flags)
{
    return static_cast<int32_t>(arch_syscall(KOS_SYS_KCONSOLE_WRITE,
                                             reinterpret_cast<uintptr_t>(buf),
                                             static_cast<uintptr_t>(len),
                                             static_cast<uintptr_t>(flags), 0, 0));
}

void kos_yield(void)
{
    arch_syscall(KOS_SYS_YIELD, 0, 0, 0, 0, 0);
}

static void sleep_limit(int64_t ns, uint32_t kind)
{
    uint64_t const limit = kos_limit_word(ns);
    arch_syscall(KOS_SYS_SLEEP, kos_u64_lo(limit), kos_u64_hi(limit), kind, 0, 0);
}

void kos_sleep_for(kos_duration_t d)
{
    sleep_limit(d.ns, KOS_LIMIT_RELATIVE);
}

void kos_sleep_until(kos_monotonic_t until)
{
    sleep_limit(until.ns, KOS_LIMIT_MONOTONIC);
}

static bool out_word_ok(void const* out)
{
    return out != nullptr
           and (reinterpret_cast<uintptr_t>(out) & (alignof(uint32_t) - 1u)) == 0;
}

// A call that answers a VALUE (<kickos/sys/abi.h>): its status, and the value in *out on a 0.
static int value_call(uint32_t* out, uintptr_t nr, uintptr_t a0, uintptr_t a1 = 0,
                      uintptr_t a2 = 0, uintptr_t a3 = 0)
{
    if (not out_word_ok(out))
    {
        return -KOS_EINVAL;
    }
    uint64_t const r = arch_syscall64(nr, a0, a1, a2, a3, 0);
    int const rc = static_cast<int32_t>(kos_u64_lo(r));
    if (rc == 0)
    {
        *out = kos_u64_hi(r);
    }
    return rc;
}

// The same for a call that mints, which leaves KOS_CAP_NONE in an aligned word on a refusal. The
// word is written BEFORE the trap: one the caller cannot write faults it there, with nothing minted.
static int mint_call(kos_cap_t* out_cap, uintptr_t nr, uintptr_t a0 = 0, uintptr_t a1 = 0,
                     uintptr_t a2 = 0, uintptr_t a3 = 0)
{
    if (out_word_ok(out_cap))
    {
        *out_cap = KOS_CAP_NONE;
    }
    return value_call(out_cap, nr, a0, a1, a2, a3);
}

int kos_endpoint_create(kos_cap_t* out_cap)
{
    return mint_call(out_cap, KOS_SYS_ENDPOINT_CREATE);
}

#if KICKOS_AMP_NODE
int kos_amp_count(uint32_t node, uint32_t which, uint32_t* out)
{
    return value_call(out, KOS_SYS_AMP_COUNT, node, which);
}
#endif

int32_t kos_send(kos_cap_t ep, void const* buf, size_t len, kos_monotonic_t until)
{
    uint64_t const limit = kos_limit_word(until.ns);
    return static_cast<int32_t>(arch_syscall(KOS_SYS_SEND,
                                             static_cast<uintptr_t>(ep),
                                             reinterpret_cast<uintptr_t>(buf),
                                             static_cast<uintptr_t>(len), kos_u64_lo(limit),
                                             kos_u64_hi(limit)));
}

int32_t kos_call(kos_cap_t ep, void* buf, size_t send_len, size_t recv_cap,
                 kos_monotonic_t until)
{
#if KICKOS_ARCH_HAS_IPC_FASTPATH
    // The caller-side selection is the deadline and the SIZE only; the kernel's refusals are
    // about STATE and live in the fastpath.
    if (kos_limit_word(until.ns) == KOS_LIMIT_NONE and send_len <= (size_t)KOS_CALL_REG_BYTES
        and recv_cap <= (size_t)KOS_CALL_REG_BYTES)
    {
        // The kernel reads send_len bytes of the payload, so the words past them stay unset.
        uint32_t io[KOS_CALL_REG_WORDS + 3];
        memcpy(&io[3], buf, send_len);
        io[0] = static_cast<uint32_t>(KOS_SYS_CALL_REG);
        io[1] = static_cast<uint32_t>(ep);
        io[2] = static_cast<uint32_t>(kos_call_lens_pack(send_len, recv_cap));
        int32_t const rc = arch_syscall_reg(io);
        if (rc != KOS_CALL_REG_FALLBACK)
        {
            if (rc > 0)
            {
                memcpy(buf, &io[1], static_cast<size_t>(rc));
            }
            return rc;
        }
    }
#endif
    return kos_call_generic(ep, buf, send_len, recv_cap, until);
}

int32_t kos_call_generic(kos_cap_t ep, void* buf, size_t send_len, size_t recv_cap,
                         kos_monotonic_t until)
{
    uint64_t const limit = kos_limit_word(until.ns);
    return static_cast<int32_t>(arch_syscall(KOS_SYS_CALL,
                                             static_cast<uintptr_t>(ep),
                                             reinterpret_cast<uintptr_t>(buf),
                                             kos_call_lens_pack(send_len, recv_cap),
                                             kos_u64_lo(limit), kos_u64_hi(limit)));
}

int kos_reply(kos_reply_t reply_to, void const* buf, size_t len)
{
    if (len > KOS_EP_MSG_MAX)
    {
        return -KOS_EINVAL;
    }
    return static_cast<int>(arch_syscall(KOS_SYS_REPLY_RECV, kos_u64_lo(reply_to),
                                         reinterpret_cast<uintptr_t>(buf),
                                         kos_call_lens_pack(len, 0), 0, kos_u64_hi(reply_to)));
}

int kos_thread_cancel(kos_thread_t thread)
{
    return static_cast<int>(
        arch_syscall(KOS_SYS_THREAD_CANCEL, static_cast<uintptr_t>(thread), 0, 0, 0, 0));
}

int kos_thread_kill(kos_thread_t thread)
{
    return static_cast<int>(
        arch_syscall(KOS_SYS_THREAD_KILL, static_cast<uintptr_t>(thread), 0, 0, 0, 0));
}

int kos_thread_affinity(kos_thread_t thread, uint32_t core_mask)
{
#if KICKOS_KERNEL_CORES > 1
    return static_cast<int>(arch_syscall(KOS_SYS_THREAD_AFFINITY,
                                         static_cast<uintptr_t>(thread),
                                         static_cast<uintptr_t>(core_mask), 0, 0, 0));
#else
    (void)thread;
    (void)core_mask;
    return -KOS_ENOSYS;
#endif
}

// The kernel seats each core's index where these read it, once at bring-up.
int kos_core_current(void)
{
#if KICKOS_KERNEL_CORES > 1 and defined(__aarch64__) and not KICKOS_ARCH_SIM
    uint64_t core = 0;
    __asm volatile("mrs %0, tpidrro_el0" : "=r"(core));
    return static_cast<int>(core);
#elif KICKOS_KERNEL_CORES > 1 and defined(__x86_64__) and not KICKOS_ARCH_SIM
    uint32_t lo = 0;
    uint32_t hi = 0;
    uint32_t core = 0;
    __asm volatile("rdtscp" : "=a"(lo), "=d"(hi), "=c"(core));
    return static_cast<int>(core);
#elif KICKOS_KERNEL_CORES > 1
    return static_cast<int>(arch_syscall(KOS_SYS_CORE_CURRENT, 0, 0, 0, 0, 0));
#else
    return 0;
#endif
}

int kos_task_cores(kos_task_t task)
{
#if KICKOS_KERNEL_CORES > 1
    return static_cast<int>(arch_syscall(KOS_SYS_TASK_CORES, static_cast<uintptr_t>(task), 0,
                                         0, 0, 0));
#else
    (void)task;
    return -KOS_ENOSYS;
#endif
}

kos_thread_t kos_thread_self(void)
{
    return kickos::lock_id_handle(kickos_self_lock_id());
}

int kos_thread_set_priority(kos_thread_t thread, uint8_t priority)
{
    return static_cast<int>(arch_syscall(KOS_SYS_THREAD_SET_PRIORITY,
                                         static_cast<uintptr_t>(thread),
                                         static_cast<uintptr_t>(priority), 0, 0, 0));
}

int kos_thread_set_policy(kos_thread_t thread, enum kos_policy policy, kos_duration_t quantum)
{
    uint64_t const ns = static_cast<uint64_t>(quantum.ns);
    return static_cast<int>(arch_syscall(KOS_SYS_THREAD_SET_POLICY,
                                         static_cast<uintptr_t>(thread),
                                         static_cast<uintptr_t>(policy), kos_u64_lo(ns),
                                         kos_u64_hi(ns), 0));
}

int kos_watch(enum kos_watch_kind kind, uint32_t events, uintptr_t source, kos_cap_t notify_cap,
              kos_cap_t* out_watch)
{
    if (out_word_ok(out_watch))
    {
        *out_watch = KOS_CAP_NONE;
    }
    uint32_t const spec = (static_cast<uint32_t>(kind) << KOS_WATCH_KIND_SHIFT) | events;
    if ((spec >> KOS_WATCH_KIND_SHIFT) != static_cast<uint32_t>(kind)
        or (events & ~KOS_WATCH_EVENTS_MASK) != 0u)
    {
        return -KOS_EINVAL;
    }
    if (kind != KOS_WATCH_INSTANCE)
    {
        return static_cast<int>(arch_syscall(KOS_SYS_WATCH, spec, source, notify_cap, 0, 0));
    }
    return value_call(out_watch, KOS_SYS_WATCH, spec, source, notify_cap);
}

int kos_console_publish(kos_cap_t ep)
{
    return static_cast<int>(arch_syscall(KOS_SYS_CONSOLE_PUBLISH, ep, 0, 0, 0, 0));
}

int kos_task_state(kos_task_t task, int* status)
{
    if (status != nullptr and not out_word_ok(status))
    {
        return -KOS_EINVAL;
    }
    uint64_t const r = arch_syscall64(KOS_SYS_TASK_STATE, task, 0, 0, 0, 0);
    int const state = static_cast<int32_t>(kos_u64_lo(r));
    if (status != nullptr and state >= 0 and (state & KOS_TASK_ENDED) != 0)
    {
        *status = static_cast<int32_t>(kos_u64_hi(r));
    }
    return state;
}

int kos_window_get(uint32_t index, struct kos_window* out)
{
    return static_cast<int>(arch_syscall(KOS_SYS_WINDOW_GET, index,
                                         reinterpret_cast<uintptr_t>(out), 0, 0, 0));
}

int kos_window_take(struct kos_window const* window, uint32_t* out_index)
{
    return mint_call(out_index, KOS_SYS_WINDOW_TAKE, reinterpret_cast<uintptr_t>(window));
}

int kos_window_release(uint32_t index)
{
    return static_cast<int>(arch_syscall(KOS_SYS_WINDOW_RELEASE, index, 0, 0, 0, 0));
}

int kos_dma_get(uint32_t window, size_t size, struct kos_dma_block* out)
{
    return static_cast<int>(arch_syscall(KOS_SYS_DMA_GET, window, size,
                                         reinterpret_cast<uintptr_t>(out), 0, 0));
}

int kos_port_reg_write(uint32_t window, uint16_t offset, uint8_t value)
{
    return static_cast<int>(arch_syscall(KOS_SYS_PERIPH_REG_WRITE, window, offset, value,
                                         KOS_WINDOW_PORTS, 0));
}

int kos_task_kill(kos_task_t task)
{
    return static_cast<int>(arch_syscall(KOS_SYS_TASK_KILL, static_cast<uintptr_t>(task), 0, 0, 0, 0));
}

int kos_thread_join(kos_thread_t thread, int* status, kos_monotonic_t until)
{
    if (status != nullptr and not out_word_ok(status))
    {
        return -KOS_EINVAL;
    }
    uint64_t const limit = kos_limit_word(until.ns);
    uint64_t const r = arch_syscall64(KOS_SYS_THREAD_JOIN, static_cast<uintptr_t>(thread),
                                      kos_u64_lo(limit), kos_u64_hi(limit), 0, 0);
    int const rc = static_cast<int32_t>(kos_u64_lo(r));
    if (status != nullptr and rc == 0)
    {
        *status = static_cast<int32_t>(kos_u64_hi(r));
    }
    return rc;
}

int kos_cap_narrow(kos_cap_t cap, uint32_t mask)
{
    return static_cast<int>(arch_syscall(KOS_SYS_CAP_NARROW,
                                         static_cast<uintptr_t>(cap),
                                         static_cast<uintptr_t>(mask), 0, 0, 0));
}

int kos_pinmux_set(kos_pin_t pin, uint32_t word)
{
    return static_cast<int>(arch_syscall(KOS_SYS_PINMUX_SET,
                                         static_cast<uintptr_t>(pin),
                                         static_cast<uintptr_t>(word), 0, 0, 0));
}

int kos_pin_trigger_set(kos_pin_t pin, uint32_t trigger)
{
    return static_cast<int>(arch_syscall(KOS_SYS_PIN_TRIGGER_SET,
                                         static_cast<uintptr_t>(pin),
                                         static_cast<uintptr_t>(trigger), 0, 0, 0));
}

int kos_handle_close(kos_cap_t cap)
{
    return static_cast<int>(arch_syscall(KOS_SYS_HANDLE_CLOSE,
                                         static_cast<uintptr_t>(cap), 0, 0, 0, 0));
}

int kos_thread_create(struct kos_thread_params const* params, kos_thread_t* out_thread)
{
    if (out_thread != nullptr)
    {
        *out_thread = KOS_THREAD_NONE; // defined on the paths the kernel never reaches
    }
    return static_cast<int>(arch_syscall(KOS_SYS_THREAD_CREATE,
                                         reinterpret_cast<uintptr_t>(params),
                                         reinterpret_cast<uintptr_t>(out_thread), 0, 0, 0));
}

void kos_thread_exit(int code)
{
    kickos_thread_dtors_run();
    kickos_keys_thread_end();
    kickos_reent_release();
    arch_syscall(KOS_SYS_EXIT, static_cast<uintptr_t>(code), KOS_EXIT_THREAD, 0, 0, 0);
    __builtin_unreachable();
}

int kos_shutdown(int status, enum kos_shutdown_outcome outcome)
{
    return static_cast<int>(arch_syscall(KOS_SYS_SHUTDOWN, static_cast<uintptr_t>(status),
                                         static_cast<uintptr_t>(outcome), 0, 0, 0));
}

int kos_terminal_outcome(enum kos_shutdown_outcome outcome)
{
    return static_cast<int>(
        arch_syscall(KOS_SYS_TERMINAL_OUTCOME, static_cast<uintptr_t>(outcome), 0, 0, 0, 0));
}

void kos_panic(char const* msg)
{
    arch_syscall(KOS_SYS_PANIC, reinterpret_cast<uintptr_t>(msg), 0, 0, 0, 0);
    __builtin_unreachable();
}

// Planted by the arch as the return address of a thread's entry: the thread reaches the kernel
// exit path through the syscall trap, never by calling kernel text.
void kickos_user_thread_return(void)
{
    kos_thread_exit(0);
    __builtin_unreachable();
}

int kos_irq_claim(int line, unsigned int flags, kos_cap_t* out_cap)
{
    return mint_call(out_cap, KOS_SYS_IRQ_CLAIM, static_cast<uintptr_t>(line), flags);
}

int kos_reply_recv(kos_reply_t reply_to, void* buf, size_t reply_len, size_t recv_cap,
                   struct kos_recv* r)
{
    if (reply_len > KOS_EP_MSG_MAX or recv_cap > KOS_EP_MSG_MAX)
    {
        return -KOS_EINVAL;
    }
    return static_cast<int>(
        arch_syscall(KOS_SYS_REPLY_RECV, kos_u64_lo(reply_to),
                     reinterpret_cast<uintptr_t>(buf), kos_call_lens_pack(reply_len, recv_cap),
                     reinterpret_cast<uintptr_t>(r), kos_u64_hi(reply_to)));
}

int kos_notify_create(kos_cap_t* out_cap)
{
    return mint_call(out_cap, KOS_SYS_NOTIFY_CREATE);
}

int kos_endpoint_badge(kos_cap_t source_cap, uint32_t badge, kos_cap_t* out_cap)
{
    return mint_call(out_cap, KOS_SYS_ENDPOINT_BADGE, source_cap, badge);
}

int kos_notify_badge(kos_cap_t source_cap, uint32_t bit, kos_cap_t* out_cap)
{
    return mint_call(out_cap, KOS_SYS_NOTIFY_BADGE, source_cap, bit);
}

int kos_notify(kos_cap_t notify_cap)
{
    return static_cast<int>(
        arch_syscall(KOS_SYS_NOTIFY, static_cast<uintptr_t>(notify_cap), 0, 0, 0, 0));
}

int kos_notify_wait(kos_cap_t notify_cap, uint32_t mask, kos_monotonic_t until, uint32_t* out_bits)
{
    uint64_t const limit = kos_limit_word(until.ns);
    uint64_t const r = arch_syscall64(KOS_SYS_NOTIFY_WAIT, static_cast<uintptr_t>(notify_cap),
                                      static_cast<uintptr_t>(mask), kos_u64_lo(limit),
                                      kos_u64_hi(limit), 0);
    int const rc = static_cast<int32_t>(kos_u64_lo(r));
    if (out_bits != nullptr)
    {
        uint32_t bits = 0;
        if (rc == 0)
        {
            bits = kos_u64_hi(r);
        }
        *out_bits = bits;
    }
    return rc;
}

int kos_irq_ack(kos_cap_t irq_cap)
{
    return static_cast<int>(
        arch_syscall(KOS_SYS_IRQ_ACK, static_cast<uintptr_t>(irq_cap), 0, 0, 0, 0));
}

int kos_irq_discard(kos_cap_t irq_cap)
{
    return static_cast<int>(
        arch_syscall(KOS_SYS_IRQ_DISCARD, static_cast<uintptr_t>(irq_cap), 0, 0, 0, 0));
}

int kos_irq_raise(kos_cap_t irq_cap)
{
    return static_cast<int>(
        arch_syscall(KOS_SYS_IRQ_RAISE, static_cast<uintptr_t>(irq_cap), 0, 0, 0, 0));
}

#if KICKOS_CLOCK_USER
static constexpr uint64_t CLOCK_NS_PER_SEC = 1000000000ull;
#endif

#if KICKOS_CLOCK_USER and defined(__riscv)
static_assert(CLOCK_NS_PER_SEC % KICKOS_CHIP_TIMEBASE_HZ == 0,
              "the kernel's clock scales the time CSR by a whole tick");
static constexpr uint64_t CLOCK_NS_PER_TICK = CLOCK_NS_PER_SEC / KICKOS_CHIP_TIMEBASE_HZ;
#endif

#if KICKOS_CLOCK_USER and not KICKOS_ARCH_SIM and defined(__x86_64__)
// The timestamp counter's rate. Zero until kickos_task_start seats it, and a read before that
// divides by zero.
static uint64_t s_clock_hz = 0;

void kickos_clock_seat(void)
{
    s_clock_hz = arch_syscall64(KOS_SYS_CPU_CLOCK_HZ, 0, 0, 0, 0, 0);
}
#endif

// Each read below computes what the kernel's arch_clock_now computes from the same counter.
static uint64_t clock_now(void)
{
#if not KICKOS_CLOCK_USER
    return arch_syscall64(KOS_SYS_MONOTONIC_NOW, 0, 0, 0, 0, 0);
#elif KICKOS_ARCH_SIM
    return kickos_host_clock();
#elif defined(__aarch64__)
    uint64_t ticks = 0;
    uint64_t hz = 0;
    __asm volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks));
    __asm volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    return ticks * (CLOCK_NS_PER_SEC / hz);
#elif defined(__riscv) and __riscv_xlen == 64
    uint64_t ticks = 0;
    __asm volatile("csrr %0, time" : "=r"(ticks));
    return ticks * CLOCK_NS_PER_TICK;
#elif defined(__riscv) and __riscv_xlen == 32
    uint32_t hi = 0;
    uint32_t lo = 0;
    while (true)
    {
        uint32_t again = 0;
        __asm volatile("rdtimeh %0" : "=r"(hi));
        __asm volatile("rdtime %0" : "=r"(lo));
        __asm volatile("rdtimeh %0" : "=r"(again));
        if (again == hi)
        {
            break;
        }
    }
    return ((static_cast<uint64_t>(hi) << 32) | lo) * CLOCK_NS_PER_TICK;
#elif defined(__x86_64__)
    uint32_t lo = 0;
    uint32_t hi = 0;
    __asm volatile("lfence\n\trdtsc" : "=a"(lo), "=d"(hi)::"memory");
    uint64_t const tsc = (static_cast<uint64_t>(hi) << 32) | lo;
    uint64_t const whole = tsc / s_clock_hz;
    uint64_t const rest = tsc - (whole * s_clock_hz);
    return (whole * CLOCK_NS_PER_SEC) + ((rest * CLOCK_NS_PER_SEC) / s_clock_hz);
#else
#error "KICKOS_CLOCK_USER is set on an arch with no user clock read"
#endif
}

int64_t kickos_monotonic_now(void)
{
    return static_cast<int64_t>(clock_now());
}

int64_t kickos_realtime_now(void)
{
    return static_cast<int64_t>(arch_syscall64(KOS_SYS_REALTIME_NOW, 0, 0, 0, 0, 0));
}

int kos_realtime_set(kos_realtime_t t)
{
    uint64_t const ns = static_cast<uint64_t>(t.ns);
    return static_cast<int>(
        arch_syscall(KOS_SYS_REALTIME_SET, kos_u64_lo(ns), kos_u64_hi(ns), 0, 0, 0));
}

uint64_t kos_cpu_clock_hz(void)
{
    return arch_syscall64(KOS_SYS_CPU_CLOCK_HZ, 0, 0, 0, 0, 0);
}

uint32_t kos_periph_clock_hz(uint32_t window)
{
    return static_cast<uint32_t>(
        arch_syscall(KOS_SYS_PERIPH_CLOCK_HZ, window, 0, 0, 0, 0));
}

int kos_periph_enable(uint32_t window)
{
    return static_cast<int>(arch_syscall(KOS_SYS_PERIPH_ENABLE, window, 0, 0, 0, 0));
}

int kos_periph_disable(uint32_t window)
{
    return static_cast<int>(arch_syscall(KOS_SYS_PERIPH_DISABLE, window, 0, 0, 0, 0));
}

int kos_periph_reg_write(uint32_t window, uint32_t offset, uint32_t value)
{
    return static_cast<int>(arch_syscall(KOS_SYS_PERIPH_REG_WRITE, window, offset,
                                         static_cast<uintptr_t>(value), KOS_WINDOW_DEVICE, 0));
}

uint64_t kos_cpu_clock_set(kos_pstate_t pstate)
{
    return arch_syscall64(KOS_SYS_CPU_CLOCK_SET, static_cast<uintptr_t>(pstate), 0, 0, 0, 0);
}

void* kos_ram_alloc(size_t size)
{
    return reinterpret_cast<void*>(
        arch_syscall(KOS_SYS_RAM_ALLOC, static_cast<uintptr_t>(size), 0, 0, 0, 0));
}

int kos_mem_self_grant(void* base, size_t size, uint32_t flags)
{
    return static_cast<int>(
        arch_syscall(KOS_SYS_MEM_SELF_GRANT, reinterpret_cast<uintptr_t>(base),
                     static_cast<uintptr_t>(size), static_cast<uintptr_t>(flags), 0, 0));
}

#if KICKOS_HAVE_ASPACE
int kos_frame_create(size_t bytes, kos_cap_t* out_frame)
{
    return mint_call(out_frame, KOS_SYS_FRAME_CREATE, bytes);
}

int kos_aspace_self(kos_cap_t* out_space)
{
    return mint_call(out_space, KOS_SYS_ASPACE_SELF);
}

int kos_frame_map(kos_cap_t frame, kos_cap_t space, uintptr_t* va, uint32_t flags)
{
    return static_cast<int>(arch_syscall(KOS_SYS_FRAME_MAP, static_cast<uintptr_t>(frame),
                                         static_cast<uintptr_t>(space),
                                         reinterpret_cast<uintptr_t>(va),
                                         static_cast<uintptr_t>(flags), 0));
}

int kos_frame_unmap(kos_cap_t frame, kos_cap_t space, uintptr_t va)
{
    return static_cast<int>(arch_syscall(KOS_SYS_FRAME_UNMAP, static_cast<uintptr_t>(frame),
                                         static_cast<uintptr_t>(space), va, 0, 0));
}

int kos_mem_count(uint32_t which, uint32_t* out)
{
    return value_call(out, KOS_SYS_MEM_COUNT, which);
}
#endif

}
