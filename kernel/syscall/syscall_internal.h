// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Cross-TU seam for the syscall implementation. Declares ONLY what crosses a TU boundary;
// TU-private helpers belong in their own TU's anonymous namespace and must not appear here.

#ifndef KICKOS_KERNEL_SYSCALL_SYSCALL_INTERNAL_H
#define KICKOS_KERNEL_SYSCALL_SYSCALL_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/aspace.h>    // the kaccess byte-access seam
#include <kickos/cap.h>       // KCAP_INVALID (the minting out-parameter's failure value)
#include <kickos/thread.h>    // the IPC state reply_wait_seat writes
#include <kickos/sys/abi.h>   // kos_thread_params (thread_create_call parameter)
#include <kickos/sys/call_lens.h>
#include <kickos/sys/witness.h>
#include <kickos/sys/errno.h>

namespace kickos
{
    // --- User-memory access funnel (syscall_mem.cc) ----------------------------
    // The confused-deputy floor. EVERY kernel-side dereference of a user pointer must
    // funnel through these, and callers MUST validate (user_*_ok) before accessing
    // (kaccess_* / ep_copy): the access functions are the COPY, never the check.
    // See syscall_mem.cc for the full per-function invariants.

    // A range lies within one region the current thread is granted with `need`
    // access. len==0 passes.
    bool user_range_ok(uintptr_t ptr, size_t len, uint32_t need);

#if not KICKOS_HAVE_ASPACE
    // Whether a region of the caller's task, so of each of its threads, no stack asked, describes
    // this range with exactly `need`, memory type included. False for len==0.
    bool task_range_typed_ok(uintptr_t ptr, size_t len, uint32_t need);
    // Whether one of them reads and writes it all, whatever its memory type.
    bool task_range_writable_ok(uintptr_t ptr, size_t len);
    // Whether one of them is exactly [base, base + extent), of another memory type than `attr`'s.
    bool task_block_retypes(uintptr_t base, size_t extent, uint32_t attr);
#endif

    // A user READ buffer (name / console text): granted-region OR the app's
    // readable code/data extent (arch_user_text_readable).
    bool user_readable_ok(uintptr_t ptr, size_t len);

    // A user WRITE buffer / out-pointer: granted WRITE region OR the app's writable
    // static-data extent (arch_user_data_writable), which is what the backends modelling
    // no static-data region rely on.
    bool user_writable_ok(uintptr_t ptr, size_t len);
    // The same, for thread `c` rather than the caller.
    bool thread_writable_ok(Thread const* c, uintptr_t ptr, size_t len);

    // The caller's text at `s` as a kernel record prints it, its length in `*len`: cut to `cap`
    // with its NUL, and '?' for a control byte, which would let the caller start lines that read
    // as kernel output. False where it stops being readable first.
    bool user_text_in(char* buf, size_t cap, uintptr_t s, size_t* len);
#if KICKOS_HAVE_ASPACE
    // The same, with `found` what c's range list answers for [ptr, ptr + len), null for none.
    bool thread_writable_found(Thread const* c, uintptr_t ptr, size_t len,
                               VirtualRange const* found);
#else
    // What c's region set answers for the aligned word at va, in one walk of the set. Past a
    // device region nothing else is asked: `writable` and `uncached` are then false.
    struct WordReach
    {
        bool device = false;
        // thread_writable_ok(c, va, sizeof(uint32_t)).
        bool writable = false;
        bool uncached = false;
    };
    WordReach thread_word_reach(Thread const* c, uintptr_t va);
#endif

    // Readable across `read_len` AND writable across `write_len`, from one base.
    bool user_readable_and_writable_ok(uintptr_t ptr, size_t read_len, size_t write_len);

    // --- Device windows by place (syscall_mem.cc) -------------------------------
    // The device region at `place` of the current task's window list, its base the block's
    // physical one on every backend, or null. The whole authorisation of the peripheral calls;
    // no authority bit gates them. Caller holds IrqLock.
    arch_mpu_region const* caller_device_window(uint32_t place);

    // KOS_SYS_WINDOW_GET: writes to `out` the index-th window of the caller's task, its
    // base where the caller reaches it. 0, or -KOS_EFAULT (`out`), -KOS_EBADF (no window there).
    int window_get_call(uint32_t index, uintptr_t out);

    // The window at `index` of c's task in *w, zeroed by the caller: false past the list, and for one
    // still being mapped or unmapped. Caller holds IrqLock.
    bool thread_window_at(Thread const* c, uint32_t index, kos_window* w);
#if KICKOS_ARCH_HAS_PORTS
    // The port window `t` holds at `place` closed, on every core. Caller holds IrqLock.
    void port_window_drop(Task* t, uint32_t place);
#endif

    // The lowest place of `t`'s window list that holds none, KICKOS_MAX_THREAD_WINDOWS where each
    // does. Caller holds IrqLock.
    uint32_t window_place_free(Task const* t);

#if KICKOS_HAVE_ASPACE
    // Where the window at `place` of `t` is still being mapped or unmapped, 0 where it is whole.
    // Caller holds IrqLock.
    uintptr_t window_pending_at(Task const* t, uint32_t place);
#endif

    // KOS_SYS_WINDOW_TAKE and KOS_SYS_WINDOW_RELEASE (syscall_thread.cc): the refusals and their
    // order are those of kos_window_take and kos_window_release (<kickos/sys.h>).
    int window_take_call(struct kos_window const* from, uint32_t* place);
    int window_release_call(uint32_t index);

    // KOS_SYS_PERIPH_REG_WRITE of KOS_WINDOW_PORTS: one byte to the port at `offset` of the port
    // window at `place`, which the chip keeps for the kernel's write. 0, or -KOS_EINVAL (a value
    // past a byte, or an offset past the window), -KOS_EBADF (no port window there), else the
    // seam's answer, and -KOS_ENOSYS where the arch has no ports.
    int port_reg_write_call(uint32_t place, uint32_t offset, uint32_t value);

    // KOS_SYS_DMA_GET (syscall_dma.cc): maps, or adds to the regions of the caller's task, the DMA
    // memory of the device at `window`, cleared on a task's first call, and writes a struct
    // kos_dma_block to `out`. The refusals and their order are kos_dma_get's (<kickos/sys.h>).
    int dma_get_call(uint32_t window, size_t size, uintptr_t out);
    // Whether the caller's task has the DMA memory of the device window it holds at
    // [base, base + size), or one of its threads is getting it. Caller holds IrqLock.
    bool dma_window_lent(uintptr_t base, size_t size);

#if KICKOS_HAVE_ASPACE
    // --- Frame runs and address spaces (syscall_mem.cc) ------------------------
    // A run of fresh, zeroed frames covering `bytes` in whole pages, charged to the caller's
    // task for its whole life, and a capability naming it in *out_cap. 0, or in this order:
    // -KOS_EINVAL (no space, `bytes` 0 or past a run), -KOS_EAGAIN (the task's run budget),
    // -KOS_ENOMEM (the run pool), -KOS_EMFILE, -KOS_ENOMEM (no run that long, or one not cleared).
    int frame_create_call(uintptr_t bytes, uint32_t* out_cap);

    // A capability naming the caller's own space and holding no reference on it, in *out_cap. 0,
    // or -KOS_EMFILE.
    int aspace_self_call(uint32_t* out_cap);

    // One kos_mem_count_id count, read when the call runs, in *out. 0, or -KOS_EPERM (no
    // AUTH_MEMORY), or -KOS_EINVAL (an unknown id, or RANGES_FREE with no space).
    int mem_count_call(uint32_t which, uint32_t* out);
#endif

    // --- The owner of a user end -----------------------------------------------
    // Every access below names the owner each user end belongs to (UserOwner), and a NULL
    // owner means kernel storage. An owner cannot be recovered from an address once two
    // processes hold different frames at one virtual address, or once two threads hold one
    // block with different region sets, so a site passes what it already holds.
#if KICKOS_HAVE_ASPACE or KICKOS_ARCH_ARENA_DCACHE
    // The owner of a PARKED thread's ipc.buf: its own, EXCEPT under the fastpath's park, whose
    // buffer is the caller's saved trap frame and therefore kernel storage.
    UserOwner ipc_buf_space(Thread const* t);
#else
    inline UserOwner ipc_buf_space(Thread const* t)
    {
        (void)t;
        return nullptr;
    }
#endif

    // The kernel<->user byte-access seam and its user<->user peer are declared in
    // kickos/aspace.h. ep_copy's payloads here are bounded (<= KOS_EP_MSG_MAX) and copied
    // under IrqLock at the copy site.

    // The two halves of struct kos_recv, the first read whole at the entry of a receive, the second
    // written whole. A receiver parks with the address of the second (Thread::ipc.recv_out).
    struct RecvIn
    {
        kos_monotonic_t until;
        kos_cap_t ep;
        kos_event event;
        uint32_t rsv0;
    };
    struct RecvOut
    {
        kos_reply_t reply_to;
        uint32_t badge;
        uint32_t bits;
        uint32_t len;
        uint32_t message;
    };
    constexpr size_t RECV_OUT_AT = offsetof(struct kos_recv, reply_to);
    static_assert(offsetof(RecvIn, until) == offsetof(struct kos_recv, until)
                      and offsetof(RecvIn, ep) == offsetof(struct kos_recv, ep)
                      and offsetof(RecvIn, event) == offsetof(struct kos_recv, event)
                      and offsetof(RecvIn, rsv0) == offsetof(struct kos_recv, rsv0)
                      and sizeof(RecvIn) == RECV_OUT_AT,
                  "RecvIn is the IN half of struct kos_recv");
    static_assert(RECV_OUT_AT + offsetof(RecvOut, badge) == offsetof(struct kos_recv, badge)
                      and RECV_OUT_AT + offsetof(RecvOut, bits) == offsetof(struct kos_recv, bits)
                      and RECV_OUT_AT + offsetof(RecvOut, len) == offsetof(struct kos_recv, len)
                      and RECV_OUT_AT + offsetof(RecvOut, message)
                              == offsetof(struct kos_recv, message)
                      and RECV_OUT_AT + sizeof(RecvOut) == sizeof(struct kos_recv),
                  "RecvOut is the OUT half of struct kos_recv");

    // What a message of `len` bytes tells. Field by field: an armv6m compiler makes a brace initialiser
    // a memset call, on the path of every message.
    inline void recv_out_message(RecvOut* what, kos_reply_t reply_to, uint32_t badge, uint32_t len)
    {
        what->reply_to = reply_to;
        what->badge = badge;
        what->bits = 0u;
        what->len = len;
        what->message = 1u;
    }

    // Write `what` to the receiver's OUT half at `out` in ospace. Return whether the write succeeded.
    // Do not assert on failure: fault reporting uses this path and a panic would
    // re-enter console output. It would also add console stack use to syscall paths.
    [[nodiscard]] bool write_recv_out(UserOwner ospace, uintptr_t out, RecvOut const& what);

    // --- A create's out word ----------------------------------------------------
    // Checked BEFORE the object is created: a create that cannot deliver its handle leaves
    // an object nothing can name. The kernel writes it privileged, so an
    // unprivileged caller must own it. kos_thread_t and kos_task_t are 32-bit too; `width` is
    // a power of two.
    inline int cap_out_check(uintptr_t out, size_t width = sizeof(uint32_t))
    {
        if (out == 0 or (out & (width - 1u)) != 0)
        {
            return -KOS_EINVAL;
        }
        if (not user_writable_ok(out, width))
        {
            return -KOS_EFAULT;
        }
        return 0;
    }

#if KICKOS_WITNESS_UACCESS
    int64_t witness_uaccess(uintptr_t op, uintptr_t uaddr, uintptr_t ns);
#endif
#if KICKOS_WITNESS_REWIND
    int64_t witness_rewinds();
#endif
#if KICKOS_WITNESS_AMP_GATE
    int64_t witness_amp_gate(uintptr_t op, uintptr_t at, uintptr_t value);
#endif

    // Every minting call returns a status and writes its handle out-parameter on every path
    // (KCAP_INVALID on failure): a handle spends all 32 bits, so the dispatch answers it beside
    // the status. A charged create and irq_claim
    // can answer -KOS_ENOMEM the pool, -KOS_EMFILE the task's table, or -KOS_EAGAIN the
    // calling task's ceiling for that pool while the pool still holds slots (task.h).
    //
    // IPC endpoints (syscall_ipc.cc).
    // Call send/call/reply_recv without IrqLock. They lock internally and must
    // release it before the resume barrier; an outer lock would livelock ARM. Each deadline is
    // monotonic, KOS_LIMIT_NONE for none.
    int endpoint_create(uint32_t* out_cap);
    // KOS_SYS_ENDPOINT_BADGE: a SIGNAL copy of `src_cap`, TRANSFER kept where it held it,
    // carrying `badge`. The source must hold SIGNAL and HANDOUT, which no badged copy holds. Takes
    // its own IrqLock.
    int endpoint_badge(Thread* c, uint32_t src_cap, uint32_t badge, uint32_t* out_cap);
    // The badge of the capability `cap` names for `c`. `cap` must have resolved in the
    // same IrqLock hold.
    inline uint32_t sender_badge(Thread* c, uint32_t cap)
    {
        if (cap == KOS_CAP_STDOUT)
        {
            return cap_badge(*cap_lookup(c, cap)); // the entry is the kernel's, in no table
        }
        return cap_badge(*cap_slot(c->task->caps.chunks, cap & KCAP_INDEX_MASK));
    }
#if KICKOS_AMP_NODE
    // An endpoint whose receiver runs in another node's kernel, seated at boot. Caller holds
    // IrqLock.
    int amp_endpoint_mint(Thread* c, uint32_t node, uint32_t port, uint8_t rights, uint32_t* out_cap);
    // This node's threads waiting for a slot of lane `lane` of the call ring toward `node`.
    uint32_t endpoint_far_send_waiting(uint32_t node, uint32_t lane);
#endif
    int32_t endpoint_send(uint32_t cap, uintptr_t buf, size_t len, uint64_t deadline);
    // The deadline bounds BOTH call phases: the send-side park and the reply-side park.
    int32_t endpoint_call(uint32_t cap, uintptr_t buf, size_t send_len, size_t recv_cap,
                          uint64_t deadline);
    int endpoint_reply(kos_reply_t reply_to, uintptr_t buf, size_t len);
    // KOS_SYS_REPLY_RECV. `lens` is kos_call_lens_pack(reply_len, recv_cap) and `recv` names a
    // struct kos_recv; the dispatch answers a null one with endpoint_reply, so it never arrives here.
    int32_t endpoint_reply_recv(kos_reply_t reply_to, uintptr_t buf, uintptr_t lens,
                                uintptr_t recv);

    constexpr size_t ipc_len_min(size_t a, size_t b)
    {
        if (b < a)
        {
            return b;
        }
        return a;
    }

    // What sends a receiver back through its own receive, a parked one's wait_result included; never
    // returned to user. Distinct from RECV_NOTIFIED (kickos/notify.h).
    constexpr int32_t RECV_AGAIN = INT32_MIN + 2;

    // Whether `w`, parked receiving on `e`, may take a message. A dying receiver takes none, and
    // neither does one of a published console whose task ended: either would die with the line.
    inline bool endpoint_takes_to(Endpoint const* e, Thread const* w)
    {
        return w != nullptr and not w->dying and (e->console & EP_CONSOLE_SHUT) == 0;
    }

    inline void reply_wait_seat(Thread* t, uintptr_t buf, size_t recv_cap)
    {
        t->ipc.buf = buf;
        t->ipc.len = recv_cap;
        t->call_rx_cap = static_cast<uint16_t>(recv_cap);
        t->call_state = CALL_REPLY_WAIT;
    }

    // kos_mem_flags -> the ARCH_MPU_* memory-type bits, ORed into *attr. False on an
    // undefined bit: refused (-KOS_EINVAL), never masked off.
    inline bool mem_flags_to_attr(uintptr_t flags, uint32_t* attr)
    {
        if ((flags & ~static_cast<uintptr_t>(KOS_MEM_FLAGS_ALL)) != 0)
        {
            return false;
        }
        if ((flags & static_cast<uintptr_t>(KOS_MEM_NOCACHE)) != 0)
        {
            *attr |= ARCH_MPU_NOCACHE;
        }
        return true;
    }

    // --- Thread lifecycle (syscall_thread.cc) ----------------------------------
    // The new thread's handle goes to the caller's word at `out`, which cap_out_check
    // admitted, before the thread can run; a refused write refuses the spawn with -KOS_EFAULT.
    // Nothing is written on failure.
    int thread_create_call(kos_thread_params const* p, uintptr_t out);
    // Creates declaration `decl`'s task from the caller's struct kos_task_params at `params` and
    // starts its entry thread; never waits. `args` and `lens` are KOS_SYS_TASK_CREATE's own. The
    // task's handle goes to `out` as thread_create_call's does. Takes its own IrqLock.
    int task_create_call(uint32_t decl, uintptr_t params, uintptr_t out, uintptr_t args,
                         uint32_t lens);
    // Hands the console over on endpoint capability `ep`, ahead of the create of the task that
    // serves it, or with KOS_CAP_NONE undoes the caller's hand-over. Returns once no kernel writer
    // is on the device and the console's line is free. Takes its own IrqLock.
    int console_publish_call(uint32_t ep);

#if KICKOS_HAVE_ASPACE
    // An interrupt window between two rounds or passes of a call, and its cancelled caller's
    // death point.
    void presync_yield();
    // Takes back what the calling thread's map left under way, and the page tables it did not use,
    // a locked pass at a time with a window between.
    void presync_map_settle();
    // The passes left of the calling thread's unmap, whose first one is done.
    void presync_unmap_finish();
    // Under the kernel lock, on a task create's first round: its parameters and window list into the
    // caller's record, which every round's plan and locked pass then read.
    void task_spawn_presync_enter(uintptr_t params);
    // Under the kernel lock: what a create of declaration `decl` will owe a sync and stage, for a
    // call it would not refuse at once (aspace.h, presync_begin).
    void task_spawn_presync_plan(uint32_t decl);
#endif

    // Both BLOCK, so like the endpoint calls they must be reached with no caller-held
    // IrqLock: each takes its own for the gate and the park, then releases it before the
    // resume barrier and the wait_result read.
    //
    // Waits for a thread of the caller's task to be gone, until the monotonic `deadline`. Returns 0
    // with the thread's exit status in *status (a target that had already exited included),
    // -KOS_ETIMEDOUT, -KOS_EBUSY, -KOS_ECANCELED, -KOS_EBADF, -KOS_EPERM or -KOS_EDEADLK.
    int thread_join(kos_thread_t thread, uint64_t deadline, int32_t* status);

    // Cancels a thread of the caller's task with `kind`, a CancelKind, and answers once the
    // cancel is raised: CANCEL_ASK breaks whatever park it is in with -KOS_ECANCELED so it reaches its
    // own death point, a slay also claims its next resume, so it executes no further unprivileged
    // instruction.
    int thread_cancel_call(kos_thread_t thread, uint8_t kind);
#if KICKOS_KERNEL_CORES > 1
    // Placement, and the task's core read: each answers a mask, which cannot reach bit 31, or
    // -KOS_E*. The thread call sets the mask it answers, or reads it for KOS_AFFINITY_QUERY,
    // over a thread of the caller's task; the task read reaches a task the caller's owns,
    // KOS_TASK_NONE naming the caller's own task.
    int thread_affinity_call(kos_thread_t thread, uint32_t core_mask);
    int task_cores(kos_task_t task);
#endif
    // The base priority of a thread of the caller's task. Wider than the library's uint8_t, so a
    // value that would truncate into range is refused rather than read.
    int thread_set_priority(kos_thread_t thread, uint32_t priority);
    // The kos_policy and the quantum of a thread of the caller's task.
    int thread_set_policy(kos_thread_t thread, uint32_t policy, int64_t quantum_ns);
    // Cancels a task's whole group and drops the owner's hold, gated on the owner being the
    // caller's task. Never waits.
    int task_kill(kos_task_t task);
}

#endif
