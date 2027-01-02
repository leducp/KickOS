// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Userspace C syscall API. A C++ RAII layer sits on top in <kickos/kos.h>.

#ifndef KICKOS_SYS_H
#define KICKOS_SYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/table.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The byte-count-or-negative-errno returns below must stay int32_t: `long` is 4 bytes on
// the cross toolchains and 8 on the host. One static_assert per name in
// user/src/syscall_stubs.cc holds them at 4, so a name added here needs one there.

// An out word that is null or misaligned answers -KOS_EINVAL. One the caller cannot write may fault
// the caller, in the call's own store, instead of answering an -KOS_EFAULT a list below names for it.
// A call that answers a new capability stores KOS_CAP_NONE there before it enters the kernel, so that
// fault comes with nothing created.

// The kernel console, unbuffered: any thread may write there while the kernel has the console device,
// which is until a console driver is published and again from its death to the next publish. Ordinary
// output is kos_print or stdio, which goes to the driver where there is one.
// Returns the bytes written, as write(2) does, or where none was:
//   -KOS_EBUSY     a console driver has the device, or a panic took it
//   -KOS_EFAULT    a buffer the caller cannot read
//   -KOS_ECANCELED the writer was cancelled while it waited
//   -KOS_EAGAIN    KOS_KCONSOLE_NOWAIT is set in `flags` and the write would wait
//   -KOS_EINVAL    any other flag
// A full transmit ring makes it wait, with no bound, as a pipe's writer waits. The count can be short:
// the write stops at the first byte the console cannot take. A line written while the caller's own task
// holds the console's registers is reported taken and dropped.
int32_t kos_kconsole_write(void const* buf, size_t len, uint32_t flags);

// The whole of s to this thread's stdout, as libc's write(1) sends it (kickos::stdout_write,
// sys/emit.h): to the service KOS_CAP_STDOUT names, else to the kernel console, waiting out a full
// ring. A task that set O_NONBLOCK (fcntl) stops at the
// first byte that would make it wait, and a refusal of either route ends it; the rest is dropped.
void kos_print(char const* s);

void kos_yield(void);
// Sleep for `d`, or until the monotonic clock reads `until`. Zero or less, or a deadline already
// read, yields; neither parks. KOS_FOREVER and KOS_NEVER sleep until cancelled.
void kos_sleep_for(kos_duration_t d);
void kos_sleep_until(kos_monotonic_t until);

// The monotonic clock, nanoseconds since boot, which nothing sets. Where KICKOS_CLOCK_USER is
// set, a counter read in user mode with no kernel entry, and so no death point of a cancel.
int64_t kickos_monotonic_now(void);
static inline __attribute__((always_inline)) kos_monotonic_t kos_monotonic_now(void)
{
    kos_monotonic_t t = {kickos_monotonic_now()};
    return t;
}
// The realtime clock in Unix-epoch nanoseconds: the monotonic clock plus one offset the kernel
// keeps for every task, and on an AMP partition whose nodes read one counter for every node; it
// reads boot-relative until a set. gettimeofday, time and clock_gettime(CLOCK_REALTIME) read it;
// kos_monotonic_now and clock_gettime(CLOCK_MONOTONIC) never move with it.
int64_t kickos_realtime_now(void);
static inline __attribute__((always_inline)) kos_realtime_t kos_realtime_now(void)
{
    kos_realtime_t t = {kickos_realtime_now()};
    return t;
}
// Set the realtime clock to `t`. A realtime deadline already waited on moves with it. 0, or
// -KOS_EPERM (no KOS_AUTH_REALTIME).
int kos_realtime_set(kos_realtime_t t);

// Every wait below takes a deadline on the monotonic clock: KOS_NEVER for none, and one already
// read, KOS_POLL included, is an immediate try that never parks. A try under KOS_POLL that would
// wait answers -KOS_EAGAIN for a semaphore, a notification wait, a send, a call and a receive,
// and -KOS_EBUSY for a mutex and a join; one under any other passed deadline answers
// -KOS_ETIMEDOUT. A plain word wait, and a condition wait through it, answers -KOS_ETIMEDOUT under
// KOS_POLL too, as a futex does, its -KOS_EAGAIN meaning a word that did not hold `expected`. A
// deadline before the clock's origin, one computed negative included, is KOS_POLL. A limited
// wait never ends with -KOS_ETIMEDOUT before kos_monotonic_now reads its deadline; it may end
// later by the counter's resolution, the timer's minimum delta and scheduling.

// Counting semaphore: a kos_sem_t (abi.h) in memory every thread sharing it can write, statically
// KOS_SEM_INIT(n), with no kernel object, capability or create call. An uncontended wait and post
// is a compare-and-swap in user mode, and so no death point of a cancel; the kernel is entered
// only to wait for a unit or to hand one to a waiter, and keeps state only while a thread waits.
// A post hands its unit to the highest waiter, FIFO among equals, and banks it only where none
// waits. A word in memory two address spaces share is one semaphore across them.
//
// 0, or -KOS_EINVAL for an initial count above KOS_SEM_COUNT_MAX. A plain store: no thread may
// wait on the word meanwhile.
int kos_sem_init(kos_sem_t* s, uint32_t initial);
// 0 with a unit taken, waiting until `until` for one (a passed deadline: only a unit already
// banked). -KOS_EAGAIN under KOS_POLL with none banked, -KOS_ETIMEDOUT when none came in time and
// -KOS_ECANCELED when the waiter is cancelled, all holding no unit and leaving the count alone,
// so a post that lost the race to the deadline is banked for the next wait. -KOS_EINVAL /
// -KOS_EFAULT for a word the kernel refuses (kos_word_wait).
int kos_sem_wait(kos_sem_t* s, kos_monotonic_t until);
// 0, or -KOS_EOVERFLOW with no waiter and the count at KOS_SEM_COUNT_MAX, the unit not banked, or
// -KOS_EINVAL / -KOS_EFAULT as above. Never a death point of a cancel.
int kos_sem_post(kos_sem_t* s);

// The kernel's plain word pair, which kos_sem_wait and kos_sem_post are built on. A plain word has
// no owner, so a wait on it lends no priority.
//
// Park while *word holds `expected`. 1 woken with a unit, 0 woken without one, or -KOS_E*: EAGAIN
// (the word is not `expected`, nothing parked), ETIMEDOUT, ECANCELED, EFAULT (a word the caller
// cannot write, or whose memory left its reach while it waited), EINVAL (a misaligned word, one not
// in normal memory or in the AMP partition's share, or one threads wait on as a mutex).
int kos_word_wait(uint32_t* word, uint32_t expected, kos_monotonic_t until);
// Wake the min(n, parked) highest waiters, FIFO among equals, the first min(units, that) handed a
// unit: their wait answers 1. Units no waiter takes are added to bits 30..0 of the word, only once
// no waiter is left, and KOS_WORD_WAITERS is cleared when none is. Returns the waiters woken, or,
// with nothing done, -KOS_EINVAL (units above n, or a word as above), -KOS_EFAULT or -KOS_EOVERFLOW
// (the count would carry out of bit 30). Never a death point of a cancel.
int kos_word_wake(uint32_t* word, uint32_t n, uint32_t units);

// Priority-inheritance mutex: a kos_mutex_t (abi.h) in memory every thread sharing it can write,
// statically KOS_MUTEX_INIT, with no kernel object, capability or create call. An uncontended
// lock and unlock is a compare-and-swap in user mode; the kernel is entered only to wait or to
// hand the lock to a waiter, and keeps state only while a thread waits. A word in memory two
// address spaces share is one mutex across them. A lower-priority holder contended by a
// higher-priority waiter is boosted to the waiter's priority until it unlocks. Not recursive:
// locking a mutex you already hold returns -KOS_EDEADLK. A lock is a death point of
// a cancel only when it enters the kernel, on a word held or left by a dead holder; an
// unlock never is, for a cancel or a kill alike: a holder that reaches it releases first.
//
// Acquire, waiting until `until` for a holder to release it (a passed deadline: a try, which
// lends the holder no priority). ALL error-shaped codes are negative (see
// <kickos/sys/errno.h>):
//   0               acquired, protected state consistent
//   -KOS_EOWNERDEAD acquired and the lock IS HELD, but the previous holder died holding it and
//                   the state may be torn: repair the invariant, then unlock as normal. The
//                   first take after the death answers it, a waiter's or a later lock's or try's,
//                   and only that one, unless it gives the mutex back unrepaired
//                   (kickos_mutex_unlock_dead), as a std::mutex or kos::Mutex lock does
//   -KOS_EBUSY      KOS_POLL found it held, NOT acquired
//   -KOS_ETIMEDOUT  the time ran out, or a try under any other passed deadline found it held,
//                   NOT acquired
//   -KOS_ECANCELED  the waiter was cancelled, NOT acquired
//   -KOS_EDEADLK    a lock the caller holds, or one whose wait would close a cycle of waits none of
//                   which has a deadline, NOT acquired. A wait with one ends the cycle it is in
//   -KOS_EINVAL     a misaligned word, one not in normal cacheable memory or in the AMP
//                   partition's share, one threads wait on with kos_word_wait, or a word whose
//                   bits disagree with the kernel's record of its waiters, NOT acquired
//   -KOS_EFAULT     a word the caller cannot write, or one whose memory left the caller's reach
//                   while it waited, NOT acquired
// A misplaced word may instead fault in the compare-and-swap, before any kernel entry. A
// negative return does NOT uniformly mean "not held": treating every rc < 0 as a failed acquire
// STRANDS the mutex on the -KOS_EOWNERDEAD path.
int kos_mutex_lock(kos_mutex_t* m, kos_monotonic_t until);
// 0, or -KOS_EPERM (the caller is not the holder), or -KOS_EINVAL / -KOS_EFAULT as above. Only
// the holder unlocks.
int kos_mutex_unlock(kos_mutex_t* m);
// Condition variable: a kos_cond_t (abi.h) in memory every thread sharing it can write,
// statically KOS_COND_INIT, with no kernel object, capability or create call, used with a
// kos_mutex_t. A signal or a broadcast with no thread waiting is a compare-and-swap in user mode;
// the kernel is entered only to wait or to wake a waiter. A signal wakes the highest waiter, FIFO
// among equals, and a broadcast every waiter. A word in memory two address spaces share is one
// condition across them.
//
// Release m, which the caller holds, wait for a signal or a broadcast until `until` (a passed
// deadline: release and re-take only), then re-take m however long that takes. A signal sent
// after the release and before the park still ends the wait. A return of 0 does not prove a
// signal: test the predicate again.
//   0               woken, or spuriously, m held
//   -KOS_ETIMEDOUT  the time ran out, m held
//   -KOS_EOWNERDEAD m held, but a holder died holding it meanwhile: as kos_mutex_lock
//   -KOS_EPERM      the caller does not hold m: nothing waited, m untouched
//   -KOS_EINVAL / -KOS_EFAULT  a word the kernel refuses: the condition's with m held, m's
//                   re-take without it
// A wait is a death point of a cancel: a waiter cancelled while parked ends at the re-take's
// kernel entry, so it never takes m on its way out and leaves the condition usable.
int kos_cond_wait(kos_cond_t* c, kos_mutex_t* m, kos_monotonic_t until);
// kos_word_wait, kos_mutex_lock and kos_cond_wait toward a deadline on the realtime clock: the
// wait ends once kos_realtime_now reads it, a set of the clock while it waits moving it as POSIX
// clock_settime asks, and one already read is a try.
int kos_word_wait_realtime(uint32_t* word, uint32_t expected, kos_realtime_t until);
int kos_mutex_lock_realtime(kos_mutex_t* m, kos_realtime_t until);
int kos_cond_wait_realtime(kos_cond_t* c, kos_mutex_t* m, kos_realtime_t until);
// Wake one waiter, or every waiter. 0, or -KOS_EINVAL / -KOS_EFAULT for a word the kernel
// refuses. Never a death point of a cancel. A signal sent without holding the mutex may wake a
// thread that began its wait after the signal, in place of one already waiting.
int kos_cond_signal(kos_cond_t* c);
int kos_cond_broadcast(kos_cond_t* c);

// The C library's locks, in the caller's memory: malloc's, and the one a stream holds. Each is
// a recursive lock over a mutex word, which a caller may try or watch.
struct __sFILE;
kos_mutex_t* kos_libc_malloc_lock(void);
kos_mutex_t* kos_libc_file_lock(struct __sFILE* stream);

// Capability creation returns status and writes out_cap (KOS_CAP_NONE on failure), but stores nothing
// through a null or misaligned one.
// Handles use all 32 bits. A task has one table: a handle is the same in every thread of the task,
// whichever made it, and names nothing in another task, which takes a copy through
// kos_task_params.caps. A capability lasts until any thread closes it or the task ends.
// Creation errors are -KOS_ENOMEM for pool exhaustion, -KOS_EMFILE for a full
// capability table, and -KOS_EAGAIN for the task's pool budget (free one to retry).

// Synchronous IPC endpoint. Create grants
// full rights; send requires SIGNAL and receive requires WAIT. Both block for
// a peer and copy min(sent, capacity) bytes. Truncation is allowed.
// Lengths above KOS_EP_MSG_MAX fail with EINVAL; kos_call alone clamps its receive capacity.
int kos_endpoint_create(kos_cap_t* out_cap); // -> 0, or -KOS_ENOMEM/-KOS_EMFILE/-KOS_EAGAIN/-KOS_EINVAL
// MINT a copy of `source_cap` carrying `badge`, which every message sent through the copy
// delivers in kos_recv.badge, so a server tells its clients apart by what the minter gave
// each. The copy holds the source's KOS_CAP_SIGNAL and KOS_CAP_TRANSFER and nothing else.
// `source_cap` must hold KOS_CAP_SIGNAL and KOS_CAP_HANDOUT (-KOS_EACCES otherwise), which no
// badged copy holds, so a badged holder cannot mint itself another client's badge. Also -KOS_EINVAL
// (badge KOS_BADGE_NONE, or out_cap null or misaligned), -KOS_EBADF, -KOS_EMFILE (the task's cap
// table) or -KOS_EOVERFLOW.
int kos_endpoint_badge(kos_cap_t source_cap, uint32_t badge, kos_cap_t* out_cap);
#if defined(KICKOS_AMP_NODE) && KICKOS_AMP_NODE
// One of `node`'s window counts (enum kos_amp_count_id), as that node last wrote it, into *out: a
// report, each count its own relaxed read. 0, or -KOS_EINVAL (a null or misaligned out, a node
// outside the partition, an unknown id).
int kos_amp_count(uint32_t node, uint32_t which, uint32_t* out);
#endif
// Send `len` bytes: a RENDEZVOUS, waiting for a receiver until `until`. The deadline bounds the
// PARK only: a receiver already waiting rendezvouses regardless of it, and a passed one never
// parks. An endpoint with no receiver waits for one as for a busy one, so long as something can
// still serve it: a holder of KOS_CAP_WAIT or of KOS_CAP_HANDOUT, which seats one. Only an
// endpoint DEAD FOR GOOD, none of either left, refuses it. A far send is a rendezvous too: it
// returns once a receiver on the serving node has taken it, after waiting for a slot of its port's
// share of the peer's call ring while that share is full, and with no deadline for as long as it
// stays full: two nodes' servers that each hold a received call while sending to the other then
// wait until one is cancelled. A thread that must not wait on another node hands the send to a
// thread of its own. Returns bytes transferred or -KOS_E*: EINVAL for len > KOS_EP_MSG_MAX, EFAULT
// for an invalid buffer, EBADF/EACCES for an invalid capability or missing SIGNAL right,
// ECONNREFUSED for an endpoint dead for good, whatever the deadline, EAGAIN for KOS_POLL wherever
// the send would wait, which a far send always does, EPIPE for a far send whose node stopped,
// whatever the deadline and until the chip resets, or whose ring this node cannot believe (a
// receiver may have taken it), ETIMEDOUT for any other deadline that passed before the send
// completed, and ECANCELED for a sender cancelled while it waits. A send within a
// node that answers either of the last two was not received and no bytes crossed. A far send can
// answer either after a receiver on the serving node took it: giving up does not undo a take.
// ECONNREFUSED arrives at once, or on waking when the endpoint a sender is parked on dies for good;
// nothing was sent. A far send that gives up before a receiver took it withdraws it. A zero-length
// message is valid.
//
// For all IPC copies, either buffer may become inaccessible after validation; any bytes already
// copied remain changed. A sender whose buffer it is receives EFAULT alone, and the receiver waits
// on. A receiver whose buffer or struct kos_recv it is receives EFAULT, the sender too, and the
// message is lost.
// See docs/reference/ipc-call-reply.md for partial-copy behavior.
int32_t kos_send(kos_cap_t ep, void const* buf, size_t len, kos_monotonic_t until);
// Receive with kos_recv, below.

// Synchronous call/reply. Delivers `send_len` request bytes and blocks until the server
// replies into the SAME buffer, in place, up to `recv_cap`; the server's struct kos_recv carries
// the call's reply address. The call gives up at `until`, and the deadline bounds the WHOLE
// call, both phases: the wait for a server to take the request AND the wait for its reply. A far
// endpoint's call first waits, within that deadline, for a slot of its port's share of the peer's
// call ring while that share is full, and with no deadline for as long as it stays full, as
// kos_send does; its request is then held by the serving node until its port's next receive.
// A call to an endpoint with no receiver waits for one while the endpoint can still be served, as
// kos_send does. A far call's ECONNREFUSED is the serving node's answer: its port's endpoint was
// dead for good when the request arrived, or died for good while the request was held. A far call
// that gives up before a receiver took its request withdraws it, as a local one does.
// -> reply bytes (>= 0), or a negative -KOS_E*: EINVAL (request > KOS_EP_MSG_MAX), EFAULT (bad
// buffer), EBADF/EACCES (bad cap / no SIGNAL), ECONNREFUSED (the endpoint is dead for good,
// whatever the deadline: nothing sent), EPIPE (the server died holding the request, or its node
// stopped, whatever the deadline and until the chip resets), EAGAIN
// (KOS_POLL, which a call always waits under: nothing sent), ETIMEDOUT (any other deadline passed and
// NO reply was received) or ECANCELED (the caller was cancelled while it waited). A request already taken by a server stays
// taken: its eventual kos_reply gets -KOS_ESRCH and reaches no later call. Nothing is
// retried and no bytes land in the buffer after a timeout returns.
// The reply is in `buf` once the call returns, and is promised there no earlier, whatever kos_reply
// answered the server. Until then `buf` is the call's: another thread that reads it may still see
// the request, and what it stores there may be lost.
// On armv6m, armv7m, rxv3 and rv32imac, a call with KOS_NEVER and both lengths <=
// KOS_CALL_REG_BYTES (20) uses the register form and touches `buf` in the stub: a buffer the
// caller cannot read or write may fault it there instead of answering -KOS_EFAULT.
int32_t kos_call(kos_cap_t ep, void* buf, size_t send_len, size_t recv_cap,
                 kos_monotonic_t until);
// The same call, always through the buffer-carrying trap, never the register form: identical
// arguments, identical result, identical in-place reply. It is the arm kos_call itself falls
// through to.
int32_t kos_call_generic(kos_cap_t ep, void* buf, size_t send_len, size_t recv_cap,
                         kos_monotonic_t until);

// Answer the call `reply_to` names (kos_recv.reply_to): copy `len` reply bytes to the parked
// caller and wake it. Any thread of the task that received the call can answer it, once. A server
// may keep as many addresses as it likes and answer them in any order. The kernel puts no bound on
// them: a server that wants one stops receiving, and later callers wait in the kernel's queue.
// Whoever answers, two things stay with the THREAD that received the call. The caller's
// priority stays lent to it until the call is answered or given up, so a program that hands calls
// to workers gives them a fitting priority itself. And when that thread ends, the caller is answered -KOS_EPIPE.
// To refuse a call, answer it with an error of your own protocol. A request dropped without an
// answer leaves a caller under KOS_NEVER parked until the thread that received it ends.
// 0 does not say the bytes are in the caller's buffer: they are once its kos_call returns, and may
// never be where the caller is killed before that.
// -> 0, or a negative -KOS_E*: EINVAL (len above KOS_EP_MSG_MAX: nothing is done), EFAULT (`buf` is
// out of this caller's own reach; the client is answered -KOS_EFAULT), or
// ESRCH (no call of that address waits for this task: it was answered, timed out or died, another
// task received it, or the number never was an address; nothing is touched). A client
// whose own buffer cannot take the reply is answered -KOS_EFAULT, and this answers 0. A caller on
// another node that gave up is not seen from here: its reply answers 0, and its own node drops it.
int kos_reply(kos_reply_t reply_to, void const* buf, size_t len);
// Answer the call `reply_to` names with buf[0..reply_len), or nobody for KOS_REPLY_NONE, then receive
// into buf[0..recv_cap): one buffer for both. What to receive and what came are in *r (struct
// kos_recv, <kickos/sys/abi.h>).
// -> 0 where a message, accepted bits, or both came: look at r->message and at r->bits. Else -KOS_E*:
// EAGAIN under KOS_POLL with nothing to receive, ETIMEDOUT for any other deadline that passed with
// none, ECANCELED, EINVAL (`r` misaligned, r->rsv0 not 0, or a length above KOS_EP_MSG_MAX: nothing
// is done), EFAULT (`r` or `buf` is out of the caller's own reach), EBADF/EACCES (bad endpoint cap /
// no WAIT, and the same of r->event.notification where r->event.bits is not 0; EBADF also ends the
// wait once the last capability to wait on either goes), or EPERM (r->event accepts a line claimed on
// a core the caller is not pinned to).
// A client never ends a server's receive. One whose own buffer cannot be read or written is
// answered -KOS_EFAULT itself, and the receive goes on, within its deadline: under KOS_POLL it takes
// no other client after such a one, and answers EAGAIN. So it does where the caller `reply_to` names
// has gone, which is not reported: kos_reply tells.
// An error reports no bit and takes none.
// A null `r` is a reply with no receive, answered as kos_reply answers.
int kos_reply_recv(kos_reply_t reply_to, void* buf, size_t reply_len, size_t recv_cap,
                   struct kos_recv* r);
// C++ sees the function hide the constructor of its struct, which -Wshadow reports.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
static inline int kos_recv(void* buf, size_t recv_cap, struct kos_recv* r)
{
    return kos_reply_recv(KOS_REPLY_NONE, buf, 0u, recv_cap, r);
}
#pragma GCC diagnostic pop

// Wait until the service behind this thread's stdout has written every byte sent to it
// before, as far as its device can tell: a KOS_UART_DRAIN call on KOS_CAP_STDOUT, the whole call
// bounded by `until` as kos_call bounds it (docs/reference/console.md). Bytes stdio still
// buffers were never sent: fflush(stdout) first. The uart and usbcon programs set no bound of their
// own, so KOS_NEVER waits for good on a line that never moves, a USB console with no host among
// them. -> 0 once drained, what another driver answers where it gives up first, or the call's
// -KOS_E*: EBADF where stdout is the kernel console, ECONNREFUSED where nobody serves it any more,
// ETIMEDOUT where no answer came in time, EAGAIN for KOS_POLL, EIO for an answer shorter than a reply or
// for bytes a USB host never got.
// A driver that holds too many drains answers one more -KOS_EAGAIN at once: this asks again until `until`.
int32_t kos_console_flush(kos_monotonic_t until);

// Drop a capability of the caller's task, for every thread of it. Type-agnostic and refcounted:
// the underlying object is destroyed only at the LAST close across all holders. The close of the
// last capability to receive on an endpoint ends each wait to receive there with -KOS_EBADF, and
// one that leaves nothing to serve it refuses its senders -KOS_ECONNREFUSED. The close of the last
// capability to wait on a notification ends each wait there with -KOS_EBADF and lets the lines
// attached to it go (KOS_WATCH_IRQ). Any other wait goes on,
// save one the kernel starts again from the handle, which then answers -KOS_EBADF: a send to
// another node waiting for room, and a receive woken to take its message itself.
// Returns 0, -KOS_EBADF (bad/stale cap), or -KOS_EPERM (a reserved index below
// KOS_CAP_FIRST_DYNAMIC, the kernel's seat).
int kos_handle_close(kos_cap_t cap);

// Start a thread in the caller's task, whose capabilities, authority, windows and memory it shares,
// each stack aside, which only its own thread reaches on an MPU. A thread handle
// spends the whole 32-bit word (abi.h, kos_thread_t) and cannot share a return value with an
// errno: this returns 0 and writes the child's handle to `*out_thread`, or a negative -KOS_E* (EINVAL/EFAULT malformed params or out-pointer,
// EPERM ownership or a priority ceiling, EBUSY a task that has ended or a stack held with another
// memory type, ENOMEM thread pool / stack arena, EAGAIN the task at its THREADS or PAGES
// budget, ENOTSUP a stack whose memory type this chip cannot honour).
// Across arguments the first refusal answers, in the order: priority, the stack. A RAM range, a
// stack or a memory window of kos_task_create, answers ENOTSUP for its memory type, then EINVAL
// where no one region descriptor names it, then EPERM, then EBUSY.
// `*out_thread` is ALWAYS written, KOS_THREAD_NONE on every failure, and the out-pointer is
// validated BEFORE the child is created.
int kos_thread_create(struct kos_thread_params const* params, kos_thread_t* out_thread);

// End the CALLING thread with `code`, or the whole system when the caller is root: root's
// exit is a halting kos_shutdown(code), exactly as returning from main is, so plain C exit() and
// abort() from main end the system with children still alive. Root therefore needs
// KOS_AUTH_SYSTEM to call this at all (see <kickos/sys/init.h>) and panics without it. The
// caller's thread_local objects are destroyed first, as when its entry function returns. The C
// library's exit(), _exit() and abort() end the caller's whole TASK instead, from any thread:
// exit() destroys the caller's thread_local objects, then runs the task's atexit handlers and
// flushes its streams in the caller, and abort(), a failed assert() and std::terminate give the
// task status 134.
void kos_thread_exit(int code) __attribute__((noreturn));

// End a thread of the caller's task, whichever thread created it.
//   kos_thread_cancel  asks, as pthread_cancel does: a parked target is woken with -KOS_ECANCELED
//                      where supported, then ends at its next system call, which does nothing: there
//                      are no cleanup handlers. A mutex unlock and a word wake (a semaphore post, a
//                      condition's signal) still do their work, and the thread ends at the call
//                      after. One that makes no call is not reached. A thread may cancel itself
//                      (kos_thread_self()): this returns, and the thread ends at its next call.
//   kos_thread_kill    forces: the target runs no further instruction of its own and gets no
//                      window to clean up a device. It must be scheduled for its teardown.
// Each answers 0 once the end is raised, never waiting, which does not confirm death: the target's
// end is kos_thread_join's. Errors: -KOS_EBADF for an invalid or exited handle, -KOS_EPERM for a
// thread of another task, which kos_task_kill ends whole, and -KOS_EINVAL for a kill of the caller
// (use kos_thread_exit). A task's entry thread dying this way ends its task (kos_task_kill), and
// the init's first thread the init, so the system, with the status KOS_EXIT_CANCELLED.
int kos_thread_cancel(kos_thread_t thread);
int kos_thread_kill(kos_thread_t thread);

// Set the cores a thread of the caller's task may run on, and answer the mask it now runs on;
// another task's thread is refused. A nonzero mask intersects the machine and the task grant and
// may include isolated cores; a single bit pins the thread. Zero selects the task's default set,
// excluding isolated cores. KOS_AFFINITY_QUERY, the mask 0x80000000 (bit 31 alone), sets nothing
// and answers the current mask: no mask names core 31.
// Returns the mask (non-negative) or -KOS_E*: EPERM for no permitted core or another task's
// thread, EINVAL for a nonzero mask with no machine core, EBADF for an invalid or exited handle,
// ENOSYS on one-core kernels.
int kos_thread_affinity(kos_thread_t thread, uint32_t core_mask);
// The kernel core the caller was running on when it was read, as getcpu answers: it may be
// stale on return. 0 on a one-core kernel. Never fails. On armv8a and x86_64, a register read in
// user mode with no kernel entry.
int kos_core_current(void);
// The cores an explicit mask may name and a zero mask never gives: KICKOS_ISOLATED_CORES.
#define KOS_ISOLATED_CORES ((uint32_t)KICKOS_ISOLATED_CORES)
// The caller's own handle, read from memory the kernel seats it in: no kernel entry, and so no
// death point of a cancel.
kos_thread_t kos_thread_self(void);
// The caller's own lock id, the word kos_thread_self derives its handle from.
uint32_t kickos_self_lock_id(void);
// The contended entry of kos_mutex_lock alone, with no compare-and-swap first: a waiter whose
// wait was cancelled asks again here, so the kernel ends it at an entry and it never takes a
// lock freed meanwhile with no entry at all.
// `limit` and `kind` are a kos_limit_word and its enum kos_limit_kind, MONOTONIC or REALTIME alone:
// -KOS_EINVAL for any other.
int kickos_mutex_lock_entry(kos_mutex_t* m, uint64_t limit, uint32_t kind);
// The lock behind std::mutex and kos::Mutex, toward `ns` on the clock `kind` names: kos_mutex_lock
// but for two codes. -KOS_EOWNERDEAD is a mutex NOT held, given back for the next taker to be told
// as well, and a thread cancelled while it waits ends at the kernel's entry instead of returning.
int kickos_mutex_lock(kos_mutex_t* m, int64_t ns, uint32_t kind);
// Give back unrepaired a mutex taken with -KOS_EOWNERDEAD: the next taker, a waiter first, is told
// as the caller was. Answers as kos_mutex_unlock.
int kickos_mutex_unlock_dead(kos_mutex_t* m);
// Set the base priority of a thread of the caller's task, kos_thread_self() for its own, as
// pthread_setschedprio does. Lowering is always allowed; raising is allowed up to the task's
// declared priority ceiling. It counts at once, wherever the thread runs or waits: in the queue it
// waits in, and for the threads it lends its priority to. The one exception is a lowering of one of
// several threads that wait for each other in a ring: it counts once one of those waits ends. A
// thread boosted by priority inheritance keeps the boost: the call moves the base it falls back to
// once the boost ends. A raised thread queues behind the threads already ready at its new priority,
// a lowered one goes ahead of them, and one set to the priority it has keeps its place. So a caller
// that lowers itself keeps the core from its new equals, and kos_yield lets them run. The one
// lowered thread that goes behind them is a KOS_POLICY_RR thread with a quantum that is not inside a
// slice it began at its own priority.
// Where the change leaves a ready thread above the caller, it runs before this returns.
// Returns 0 or -KOS_E*: EINVAL outside KICKOS_PRIO_MIN to KICKOS_PRIO_MAX, EPERM above the
// ceiling or for another task's thread, EBADF for an invalid or exited handle.
int kos_thread_set_priority(kos_thread_t thread, uint8_t priority);
// Set the policy of a thread of the caller's task, kos_thread_self() for its own: how it shares a
// core with the threads of its priority. `quantum` is the slice of KOS_POLICY_RR, in time the
// thread runs, and 0 never slices. A change ends the slice the thread is in: a running thread starts
// a whole one at once, on whichever core it runs, and any other at its next run. Setting what the
// thread already has changes nothing. The thread keeps its place among the threads of its priority.
// Returns 0 or -KOS_E*: EINVAL for an unknown policy, or a quantum below 0 or above UINT32_MAX
// nanoseconds, EPERM for another task's thread, EBADF for an invalid or exited handle.
int kos_thread_set_policy(kos_thread_t thread, enum kos_policy policy, kos_duration_t quantum);

// The core grant of `task`, KOS_TASK_SELF for the caller's own, as its declaration gave it
// (its creator's grant where it declares none). The mask (non-negative), or -KOS_E*:
// EBADF, EPERM (a task the caller's does not own), ENOSYS (one-core kernel).
int kos_task_cores(kos_task_t task);

// Hand the console over ahead of the create of the driver that takes it. From this call on
// standard output is endpoint `ep`, where a sender waits for the driver, and the kernel is off the
// device: no line of its own goes out, but a panic still does. The kernel's interrupt line is free
// for this caller to claim. The driver's own create then ends the hand-over, `ep` its declaration's
// ready endpoint, and only that driver's task is given the console's registers. Until then this
// task writes nothing to standard output: it holds KOS_CAP_WAIT on `ep`, so it would wait on
// itself.
// Once this returns the hand-over is the task's: any thread of it creates the driver or undoes it,
// and the end of this one changes nothing. Until it returns, this thread's death undoes it. It is
// undone by KOS_CAP_NONE in place of `ep`, by a refused kos_task_create of the task that takes the
// console, or by the end of the task. While that create is under way the hand-over is its own, and
// ends with it. The console and standard
// output are then what they were, a live driver's included, but for the kernel's own console, which
// writes polled from then on. A writer that waited on `ep` through its standard output goes where
// that goes: to the endpoint it names again, or awake to write again, its kos_send answering 0.
// `ep` holds KOS_CAP_WAIT and KOS_CAP_HANDOUT after it: drop WAIT (kos_cap_narrow) once the driver
// serves, or a sender never learns of its end.
// Waits for the kernel's writers to leave the device. Returns 0, or the first of: -KOS_EPERM (no
// KOS_AUTH_CONSOLE, or KOS_CAP_NONE, which asks for no authority, from a task with no hand-over
// under way, or whose hand-over a create has taken), -KOS_EBADF (no such
// endpoint), -KOS_EACCES (no KOS_CAP_HANDOUT), -KOS_EBUSY (another hand-over under way, a panic, or
// a live thread, a dying driver's among them, holds the console's registers) or -KOS_EOVERFLOW (the
// endpoint's counts).
int kos_console_publish(kos_cap_t ep);

// The number of the declared task `instance` of `program`, or of the program's first where
// `instance` is NULL, or -KOS_ENOENT: what a KOS_WATCH_INSTANCE watch names. Read from the
// composition's table, which every image holds: no system call. `program` NULL faults the caller, as any bad
// pointer here.
int kos_instance_find(char const* program, char const* instance);

// Create an instance of `program` and start its entry thread at the declared priority, with the
// declaration's ceiling, cores and authority; params->caps go to the task's table and
// params->windows to the task, both for each of its threads. `program` is spelled as the
// composition spells it: the program a task runs, "main" for the executable's own.
// params->instance names the declared task to start; NULL tries each task of the program in table order and starts the first the kernel
// takes, so two creators at once may each get a later one than the first free. Only an instance that
// is itself in the way, live, dying, started for good or not this caller's, sends on to the next: any
// other refusal is the answer, and so is one of an instance that came free meanwhile. The creator holds
// KOS_AUTH_TASKS and every authority bit, the ceiling and the cores the declaration names; only the
// init starts a task declared `start: init`. An instance is live from its create until it is dead.
// A declaration naming a ready endpoint takes it from params->caps, and a KOS_WATCH_TASK watch
// reports a first receive on it even when armed after it. A task that takes the
// console is created by a thread of the task that handed it over (kos_console_publish), on the
// endpoint it was handed over on. Any refusal the kernel gives such a create, -KOS_EAGAIN included,
// undoes the hand-over: the console is handed over again before the task is created again. A refusal
// in the caller (below) undoes nothing: kos_console_publish(KOS_CAP_NONE) then does. Nor does the
// refusal of a task that takes no console, or of a second create of the driver while the first is
// still under way.
// The task runs its declaration's own image, whose statics start from the image at every create,
// and only its own threads add threads to it: kos_thread_create naming it from another task
// answers -KOS_EPERM. A create ends the hold on the dead incarnation, whose handle then answers
// -KOS_EBADF. A declaration with neither `restart` nor `start: on_request` starts once: a create
// of it after its first incarnation started answers -KOS_EPERM.
// params->pins are pins the creator's task holds and lends the new one, which has them until it is
// dead: -KOS_EACCES for one the creator's task does not hold.
// The caller's task owns the new one: any thread of it may read it, watch it, ask its cores and end
// it (kos_task_state, kos_watch, kos_task_cores, kos_task_kill), whichever of them created it. The
// end of the thread that created it ends nothing. The end of the owner, by any cause, ends every
// task it owns, as kos_task_kill does, and so on down. The init's end is so the end of the system.
// Never waits: an instance whose last incarnation has ended and is not yet dead answers -KOS_EAGAIN,
// and a KOS_WATCH_INSTANCE watch reports when it can start again. Once KOS_TASK_DEAD is reported,
// nothing of it is in the way, its frame runs aside: kos_frame_create says how long one is charged,
// and a create its budget of pages has no room for answers -KOS_EAGAIN. A declared line another task
// has just let go of holds the watch back too.
// The params, the names, argv and its strings are read in the caller, and out_task is cleared there: a
// bad pointer among them faults it.
// Returns 0 and out_task, or KOS_TASK_NONE and one of these, or of kos_thread_create's codes, whose
// refusals of the block, the stack, the windows and the capabilities hold here too. The first
// refusal answers, in the order: in the caller, `program` or the params NULL, the params misaligned,
// no such program or instance, argv past its bounds; then in the kernel, out_task, no
// KOS_AUTH_TASKS, the declaration's own rights, an instance in the way, a console not handed over,
// the capabilities, the ready endpoint, the block, the pins, the windows, then as kos_thread_create.
// A region board refuses (-KOS_EINVAL) a task whose data, windows and stack overlap in a way its MPU
// cannot decide as the kernel does: any overlap on ARMv8-M.
//   -KOS_EFAULT  a pointer in the params that the kernel reads: caps, cap_dest, windows or pins.
//   -KOS_EBADF   a grant naming no live capability, or a stdout_cap naming no endpoint.
//   -KOS_EACCES  a grant whose source lacks KOS_CAP_TRANSFER or a right it asks to pass on, which for
//                stdout_cap is KOS_CAP_SIGNAL.
//   -KOS_EOVERFLOW  a delegated object's reference count at its ceiling.
//   -KOS_ENOENT  no such program, or no declared instance of that name.
//   -KOS_EPERM   no KOS_AUTH_TASKS, an `init` instance and a caller other than the init, a declared
//                authority bit, ceiling or core the caller does not hold, a declared device without
//                KOS_AUTH_MEMORY, line without KOS_AUTH_IRQ or console without KOS_AUTH_CONSOLE.
//   -KOS_EBUSY   the named instance is live, a window or a pin the init gives is held, a console
//                driver whose console the caller's task has not handed over, or the block is mapped
//                elsewhere with another memory type.
//   -KOS_ENOMEM  a pool is full.
//   -KOS_EAGAIN  as above, or a budget.
//   -KOS_EACCES  a pin the creator's task does not hold.
//   -KOS_ENOSYS  pins on a chip that numbers none.
//   -KOS_EINVAL  `program`, the params or out_task NULL, one of the last two misaligned, argv past
//                KICKOS_ARGV_MAX bytes or KICKOS_MAX_ARGC strings, or lengthened by another thread
//                as they are copied, the pins misaligned or one the chip has not, a ready endpoint
//                missing from the caps, a console driver's that is not the one handed over, or more
//                windows than KICKOS_MAX_THREAD_WINDOWS.
// With no instance named and every one in the way: -KOS_EAGAIN where one answers it, else the first
// refusal that is not -KOS_EBUSY, which says that every instance answered it.
int kos_task_create(char const* program, struct kos_task_params const* params,
                    kos_task_t* out_task);

// Tie an event source of `kind` to a notification: `notify_cap`'s badge bit is raised on each of
// `events` the source reports. The watch names the notification object, not the capability:
// closing notify_cap does not end it. A non-NULL, aligned `out_watch` is KOS_CAP_NONE unless an
// INSTANCE watch is armed. Returns 0, or the first refusal in this order:
//   -KOS_EINVAL     INSTANCE: `out_watch` null or misaligned.
//   -KOS_EINVAL     an unknown kind, an event the kind does not define, an undefined flag bit in the
//                   raw call, `events` 0 for INSTANCE.
//   -KOS_EBADF      a stale task, or a capability naming nothing of the kind.
//   -KOS_EPERM      TASK: a task the caller's does not own. INSTANCE: no KOS_AUTH_TASKS.
//   -KOS_ENOENT     INSTANCE: no declaration of that number. NODE: no such node in the partition,
//                   as on a build that is no AMP node.
//   -KOS_EINVAL     NODE: this node itself.
//   -KOS_EPERM      INSTANCE: a create of it would be refused the caller, or a declaration that
//                   starts once has started.
//   -KOS_EINVAL     TASK: READY of a task whose declaration names no ready endpoint.
//   -KOS_EACCES     IRQ: the line's capability lacks KOS_CAP_WAIT.
//   -KOS_ENOTSUP    IRQ: a disarm.
//   -KOS_EBUSY      IRQ: the line already signals something.
//   -KOS_EALREADY   INSTANCE: nothing is in the way of a create, and nothing is armed.
//   -KOS_EBADF, -KOS_EACCES  no such notification capability, or it lacks KOS_CAP_SIGNAL, or for
//                   IRQ KOS_CAP_WAIT.
//   -KOS_EPERM      IRQ: the notification carries a line claimed on another core.
//   -KOS_EAGAIN     IRQ: a holding task's notification budget.
//   -KOS_EOVERFLOW  the notification's reference count.
//   -KOS_EMFILE     INSTANCE: the task's capability table.
//   KOS_WATCH_TASK: `source` is a task YOURS owns. KOS_TASK_ENDED is raised at its end,
//     DEAD once nothing of it is left but its status: its threads, capabilities, interrupt lines,
//     windows, pins and memory are gone, and so is every task it owned. Only a frame run that
//     another task has may still be charged to it (kos_frame_create). READY is raised the first time
//     a member waits to receive on the ready endpoint its declaration names. An event reported
//     before the arming is raised at once. One watch per watched task, which the threads of the
//     owner share: the last one armed replaces the one before, whichever thread armed it, events 0
//     takes the watch back and ignores `notify_cap`, and the task's slot being freed ends it, after
//     the DEAD it asks for
//     where a member was still tearing down. An owner's hold keeps the task's slot: release it
//     with kos_task_kill before creating the next instance.
//     `out_watch` may be NULL.
//   KOS_WATCH_IRQ: `source` is a line capability with KOS_CAP_WAIT, the event
//     KOS_IRQ_FIRED. The ISR raises the bit, one signaller among others on the object, so badge
//     the capability first if the object carries more than one source. `notify_cap` needs
//     KOS_CAP_WAIT beside KOS_CAP_SIGNAL: a line wakes the object's waiters at its own rate and
//     ties them to the line's core, so a holder of a signal copy may not attach one. Once
//     per line (-KOS_EBUSY), until the last capability to wait on the notification goes: the line is
//     then masked and attached to nothing, and a holder of it may attach it again. What it raised
//     before the first wait of the new attachment is dropped, save a pin's edge in between, its
//     trigger staying set.
//     `out_watch` may be NULL.
//   KOS_WATCH_INSTANCE: `source` is the number of a declared task (kos_instance_find)
//     which the caller may create, the event KOS_INSTANCE_STARTABLE. Raised
//     ONCE, when nothing is in the way of a create any more: the last incarnation dead, no
//     declared line still in a handler of its last holder's, no create of it under way. Armed on a
//     live instance it waits out that incarnation. The watch, a capability of
//     the calling task holding a reference on the notification, lands in
//     *out_watch; kos_handle_close disarms it, and closes it once raised. The task's end
//     sweeps it unraised. A task holds one
//     watch per instance: arming again replaces it, raised or not, with the new notification and
//     bit under a new handle, and the earlier handle then answers -KOS_EBADF; a refused re-arm
//     leaves the earlier watch as it was but still writes KOS_CAP_NONE to *out_watch: re-arm into a
//     temporary to keep the earlier handle. Each other task's watch is its own. After
//     -KOS_EALREADY the next create reads the state, and a -KOS_EAGAIN it answers then is a
//     budget's. A create that follows the event may still answer -KOS_EBUSY where another starter
//     took the instance first.
//   KOS_WATCH_NODE: `source` is the index of another AMP node of the partition, the event
//     KOS_NODE_STOPPED. Raised ONCE, when that node's kernel has stopped for good, with the end of the
//     calls parked on it (-KOS_EPIPE), or at once where it stopped before the arming or was never loaded. A
//     node that hangs says nothing. -KOS_ENOTSUP where the nodes share one image: the others run no kernel, and none
//     would tell. No authority is asked. The watch is part of the notification and ends with it. A
//     capability arms and, with events 0, disarms its own bit alone. `out_watch` may be NULL.
//   A thread parked in kos_notify_wait, or in kos_reply_recv with the notification open, on a bit
//   a TASK watch asking for KOS_TASK_DEAD or an INSTANCE watch raises lends its priority to the
//   threads of that task, or of that instance's last incarnation, once it has ended, and to those of
//   every task below it as each ends, until they are gone; never to a task that has not ended.
int kos_watch(enum kos_watch_kind kind, uint32_t events, uintptr_t source, kos_cap_t notify_cap,
              kos_cap_t* out_watch);

// The enum kos_task_state bits for the task `task` names, KOS_TASK_SELF for your own, or
// -KOS_EBADF once your task's hold is gone, which for a task it killed is its death (kos_task_kill),
// -KOS_EPERM for a task yours does not own, -KOS_EINVAL for a misaligned `status`.
// ENDED comes first, at the end's cause, with its members stopped and possibly still tearing
// down; DEAD, not the absence of LIVE, is the death: it is set once nothing of the task is left but
// its status (kos_watch), and a watch asking for either is raised at it. Where ENDED is set and
// `status` is not NULL, *status is the status the task ended with: its entry thread's exit code (0 when the
// entry returned), KOS_EXIT_FAULT when a member faulted first, and KOS_EXIT_CANCELLED when the
// entry was cancelled, every member was cancelled, or the end was caused by a thread already
// cancelled.
// The entry is the first thread a non-member seats in the task. *status is written only then,
// for a task that has ended, so one you cannot write goes unnoticed before.
int kos_task_state(kos_task_t task, int* status);

// The window at place `index` of the calling task: the index-th of the list it was created with, or
// one it took (kos_window_take), its size, kind and flags as given, the same in each of its
// threads. A memory window's size is its block's extent: rounded up to the region unit on a region
// board and to whole pages on a translating one. Its address is where the task reaches it: the
// physical base on a region board, the address the kernel chose on a translating one, the first
// port of a port window. Returns 0 with *out set, or -KOS_EFAULT for a null, misaligned or
// unwritable `out`, -KOS_EBADF for an index that holds no window.
int kos_window_get(uint32_t index, struct kos_window* out);

// Takes a device or port window for the calling task, at its lowest free place, which *out_index
// takes: each of its threads reaches the window from the return on, on every core. `window` is an
// entry of a create's window list and is admitted as one, by the task's own authority.
// kos_window_get then answers where the task reaches it. The device is as its last holder left it
// (kos_periph_enable). Memory is not taken here: the task opens its own with kos_mem_self_grant.
// Returns 0, or the first refusal in this order, *out_index then holding no place:
//   -KOS_EINVAL  a null or misaligned pointer.
//   -KOS_EFAULT  a `window` you cannot read.
//   -KOS_ENOTSUP a port window on an arch with no ports.
//   -KOS_EINVAL  a memory window, an unknown kind, no size, a flag, or a port range past the last
//                port.
//   -KOS_EPERM   no KOS_AUTH_MEMORY.
//   -KOS_EINVAL  a range outside the chip's apertures.
//   -KOS_EPERM   a device the kernel keeps.
//   -KOS_ENOTSUP a device the chip cannot map.
//   -KOS_EPERM   a device the bus does not open to this node, or a bus master with no
//                KOS_AUTH_BUS_MASTER.
//   -KOS_EBUSY   a task holds a part of it, yours included, or the published console does.
//   -KOS_ENOMEM  no free place, no region descriptor, or no address range is left for it.
//   -KOS_EAGAIN  on MMU systems, the page tables the map needs pass the task's PAGES budget.
int kos_window_take(struct kos_window const* window, uint32_t* out_index);
// Gives back the device or port window at place `index`, whoever took it, the composition included.
// When it returns no thread of the task reaches the window, on any core: a load or a store there
// faults. The device is off as kos_periph_disable leaves it, any task may be given it, and the
// place is free; the other places keep their numbers. STOP THE DEVICE FIRST: the kernel does not.
// Its interrupt line is a capability of its own: close it too (kos_handle_close), or the next
// holder cannot claim it. A call of another thread that names the place meanwhile finds no window
// there. A lookup by name (kos_find_device) names a place: do not use it once a window taken
// since may sit there.
// Returns 0, or the first refusal in this order:
//   -KOS_EBADF   the place holds no window, or a thread of the task is taking it or giving it back.
//   -KOS_EINVAL  a memory window, which the task keeps to its end.
//   -KOS_EBUSY   the task has the device's DMA memory (kos_dma_get), which it keeps to its end, or
//                one of its threads is getting it; or the window is over the console's registers
//                and the task serves the console, which it does to its end.
int kos_window_release(uint32_t index);

// --- Lookups ------------------------------------------------------------------------------
// What the composition gave the calling task, found by the name the composition writes: "/raw/rtc",
// "/shm/history", "/svc/sensor", or the name the task's `lines` give a line. The whole name: no part of it is
// added or guessed. What a task was given is the task's, so a lookup answers the same in every thread.
//
// Each answers 0 with *out set, or, with *out all zero:
//   -KOS_EINVAL  a null pointer.
//   -KOS_ENOENT  the composition has no such name of that kind.
//   -KOS_EACCES  it has, and this task was not given it, or no longer has a window like it at that place
//                (kos_window_release). A name a task's `lines` give is that task's: -KOS_ENOENT for another.

typedef struct
{
    kos_cap_t cap;
    uint16_t index; // the line within its device
} kos_line_t;

// The declaration of the task the caller runs in, or NULL outside a declared task.
kos_self_t const* kos_self(void);

// Memory of `shared`, as kos_window_get answers it: `flags` says whether the task may write it.
int kos_find_memory(char const* name, struct kos_window* out);
// The registers of a device.
int kos_find_device(char const* name, struct kos_window* out);
// The ports of a device: `address` is the first one's number.
int kos_find_ports(char const* name, struct kos_window* out);
int kos_find_irq(char const* name, kos_line_t* out);
// The endpoint of a path the task uses, to call.
int kos_find_endpoint(char const* path, kos_cap_t* out);
// The endpoint of the path the task serves, to receive on.
int kos_find_served(char const* path, kos_cap_t* out);
// What tells the task of `name`, which its `watches` lists: a task, a path, a device or an AMP node, written as
// `watches` writes it. The event has one bit, for kos_event_wait. "/self/events" is all of them at once.
// -KOS_ENOENT is a name no task watches.
int kos_find_event(char const* name, struct kos_event* out);

// For the program that serves a bus or a device to others:
// The second endpoint of a bus the task serves or uses, on which a transaction runs (<kickos/sys/bus.h>). It exists
// where a use of the path names `chip_selects`.
int kos_find_hold(char const* path, kos_cap_t* out);
// The I2C addresses that the uses of `path`, which the task serves, name between them, *count of them: a
// client's badge has bit d for the d-th (<kickos/sys/rights.h>). One up to 0x7F is a 7-bit address and one past it
// a 10-bit address. 0 with a count of 0 where no use names any.
int kos_find_addresses(char const* path, uint16_t const** out, uint32_t* count);
// The i-th task that watches the endpoint the task serves, for kos_notify: it raises that task's
// bit of /self/events. -KOS_ENOENT past the last. *badge, where `badge` is not NULL, takes the badge that
// task's requests carry, KOS_BADGE_NONE where its use names no right, so the test a server puts to a
// request, kos_badge_grants (<kickos/sys/rights.h>), also says what it may tell the task.
int kos_find_watcher(uint32_t i, kos_cap_t* out, uint32_t* badge);

struct kos_task_status
{
    char const* name;     // in the table
    bool alive;           // running, or a start of it is coming
    uint32_t deaths;      // stops at UINT32_MAX
    uint8_t restarts_left; // KOS_RESTART_ALWAYS (<kickos/sys/table.h>) for `restart: always`, whatever the deaths
};

// The i-th task the caller's declaration watches, the one bit i of /self/events stands for, or the
// task that serves the i-th path it watches, itself for a device it drives, read from record i of its own /self/status. 0, or -KOS_EINVAL (a null `out`, i past the last, or no status window
// held), or -KOS_ENOTSUP where the i-th entry is an AMP node, which is no task, `out` then untouched. A record the init is writing is slept on until the write ends.
// It names a function and its struct, as stat does, which GCC's -Wshadow reads in C++ as the
// function hiding the struct's constructor.
#if defined(__GNUC__)
_Pragma("GCC diagnostic push")
_Pragma("GCC diagnostic ignored \"-Wshadow\"")
#endif
int kos_task_status(uint32_t i, struct kos_task_status* out);
#if defined(__GNUC__)
_Pragma("GCC diagnostic pop")
#endif

// Write `value` through the kernel to the port at `offset` of a port window, for a port the
// window covers but the chip keeps closed to its holder, such as the CMOS index, whose NMI-mask
// bit the chip withholds. `window` is the place of the port window in the task's
// window list, as kos_window_get takes it. Returns 0, -KOS_EBADF (the place holds no
// port window), -KOS_EINVAL (an offset past the window, a port the chip does not keep, or a bit
// it withholds) or -KOS_ENOSYS (an arch with no ports).
int kos_port_reg_write(uint32_t window, uint16_t offset, uint8_t value);

// End a task YOURS owns, as a process is killed: every live member is stopped and runs no
// further instruction of its own, a member that makes no system call included, without a cleanup
// window. A task also ENDS when its entry thread dies by any cause, a return, an exit, a fault,
// or a kos_thread_cancel or kos_thread_kill of it, the entry being the first member a non-member seated,
// or when any member faults: every other member is stopped as here, and it takes no new member.
// Every other member's own death ends that member alone.
// It answers 0 at once: the stop is committed, not every member gone. Your task's hold on it goes
// at its death, the DEAD a KOS_WATCH_TASK watch reports, and at once where it is dead already:
// until then kos_task_state answers ENDED, and a second kill 0; from then on the handle names
// nothing. Errors: EBADF for an invalid task, KOS_TASK_NONE and KOS_TASK_SELF included, EPERM for a
// caller whose task does not own it, a member of the task included. Error codes are negative.
int kos_task_kill(kos_task_t task);

// Wait for a thread of the caller's task, until `until`, for it to be gone by any path: its slot
// and its task's thread budget are free again on return. Returns 0 if exited, including before this
// call, and where `status` is not NULL stores the thread's exit status there: the code it gave
// kos_thread_exit (0 when it returned), or KOS_EXIT_CANCELLED when it was cancelled. A thread that faults,
// panics or calls _exit takes the whole task with it, the joiner included: that status is the
// task's (kos_task_state). Any int is a status, so no answer of this call carries it. Returns
// -KOS_E*, `status` untouched: EBUSY if still running under KOS_POLL, ETIMEDOUT if still running at
// any other deadline, ECANCELED if the caller is cancelled, EBADF for an invalid/reused slot, EPERM
// for a thread of another task, whose end is that task's to tell (KOS_WATCH_TASK, kos_task_state),
// EDEADLK for self, EINVAL for a misaligned `status`. Handles remain valid after exit until the
// slot is reused, and every join until then answers the same status.
int kos_thread_join(kos_thread_t thread, int* status, kos_monotonic_t until);

// End the WHOLE system with `status`, by `outcome`: drain the kernel console, then halt
// (what a returning kickos_init_entry does, see <kickos/sys/init.h>), reset, or reset into the
// chip's bootloader (firmware-download mode). NOT noreturn: -KOS_EPERM to a caller without
// KOS_AUTH_SYSTEM, or without KOS_AUTH_BOOTLOADER for the bootloader, or for a reset on an AMP
// node other than the partition's reset owner; -KOS_ENOSYS, the system still running, for an
// outcome this chip has no entry for; -KOS_EINVAL for an unknown outcome.
// Bytes a console driver still holds are not drained: kos_console_flush first.
int kos_shutdown(int status, enum kos_shutdown_outcome outcome);

// Set what a panic or a fault the system does not survive does: halt (the default), reset, or
// enter the chip's bootloader. The last call stands. An outcome the chip lacks halts; an ordered
// end (kos_shutdown, a returning main, the last thread) does what it asks and reads none of it.
// -> 0, or as kos_shutdown by that outcome: -KOS_EPERM (no KOS_AUTH_SYSTEM, no
// KOS_AUTH_BOOTLOADER for the bootloader, or a reset on an AMP node other than the partition's
// reset owner), -KOS_EINVAL (unknown outcome).
int kos_terminal_outcome(enum kos_shutdown_outcome outcome);

// Panic with `msg`. Does not return. From root, or from a thread holding KOS_AUTH_SYSTEM, it ends
// the system through the kernel's panic path: mask interrupts, force the console back to a polled
// channel, flush, print KERNEL PANIC. The reclaim happens on EVERY posture, not only after a
// console handover. From any other thread it ends the caller's task with KOS_EXIT_PANIC, `msg`
// going out as a fault record, and the system runs on.
//
// `msg` is copied into a bounded kernel buffer (longer messages are truncated) and checked
// byte by byte, so an unreadable pointer costs the text, not the panic.
void kos_panic(char const* msg) __attribute__((noreturn));

// Tier-1 IRQ-as-event. The line IS a capability: claiming it needs KOS_AUTH_IRQ, and the
// resulting cap is delegable to the task of an unprivileged driver. The first-level ISR masks
// the line and raises its bit in the notification it is attached to; the holder waits in thread
// context and unmasks once serviced. Possession of the cap, not an authority bit, authorises
// wait/ack/notify.
// `flags` is a kos_irq_claim_flags set; the trigger type is fixed for the line's life.
// The line of pin n is KICKOS_MAX_IRQ + n, claimed with `flags` 0 by a task that holds the pin, or by a
// holder of KOS_AUTH_PINS while the pin is free: -KOS_EACCES otherwise, -KOS_ENOTSUP for a pin that raises
// no interrupt, and -KOS_EBUSY also where the pin shares its channel with one whose line is claimed.
// Its trigger is kos_pin_trigger_set's.
// Above one kernel core the claimer must be pinned to the core it runs on (-KOS_EPERM
// otherwise), and the line is routed there; every thread that waits on, acks or discards it
// must be pinned to that same core.
// -> 0, or -KOS_E*: EINVAL (a null or misaligned out_cap, asked before anything else), EPERM (also no
// KOS_AUTH_IRQ, or a line the kernel takes on a vector of its own, which no holder ever frees),
// EINVAL (the line or the flags), EBUSY (the line is owned), EAGAIN (this TASK is at its ceiling of
// bindings with the pool still having slots), ENOMEM (binding pool) or EMFILE (the task's cap
// table); the cap lands in *out_cap. Above one kernel core a release ends once every other core has
// left its handlers, and a claim waits for it, with no deadline, where the line, this task's budget
// or the pool is what that release gives back.
int kos_irq_claim(int line, unsigned int flags, kos_cap_t* out_cap);
// Rearm early after servicing the device, allowing IRQs during later work.
// Optional: kos_notify_wait rearms on entry. Repeated acks have no effect.
// The first one arms a line just claimed and watched, as the first wait does, and like it drops what an
// edge line raised before. It takes no bit, so it is how to arm a line ahead of its device.
// -KOS_EINVAL for a line attached to no notification: arming it would open a source whose
// raise lands nowhere. -KOS_EPERM also for a caller not pinned to the line's claim core.
// Unmask the line: 0, -KOS_EBADF/-KOS_EACCES (no KOS_CAP_WAIT)/-KOS_EPERM/-KOS_EINVAL.
int kos_irq_ack(kos_cap_t irq_cap);
// Drop the controller's latched pending for the line. An EDGE binding's rearm deliberately
// KEEPS that latch, and the controller is a reserved block no grant can reach, so this is
// the only way to retire a pending the driver knows is stale. Neither masks nor unmasks: use
// it between a wait return and the ack, where the ISR has already left the line masked.
// Needs KOS_CAP_WAIT, and a caller pinned to the line's claim core.
int kos_irq_discard(kos_cap_t irq_cap); // 0, or -KOS_EBADF/-KOS_EACCES/-KOS_EPERM
// Raise the line `irq_cap` names at its controller, standing in for its device, as a device
// firing would: a masked line latches the raise, and it is taken on the line's claim core from
// any caller core. Needs KOS_CAP_SIGNAL. 0, or -KOS_E*: EBADF (a capability that names no live
// line), EACCES (no KOS_CAP_SIGNAL), ENOTSUP (a line this controller cannot raise from software,
// or a banked line, which only the core that holds it could raise).
int kos_irq_raise(kos_cap_t irq_cap);

// --- Notifications -----------------------------------------------------------------------
// A notification is a word of 32 badge bits that any number of threads may wait on. An IRQ line
// watched with KOS_WATCH_IRQ is one signaller; a holder of a KOS_CAP_SIGNAL copy calling
// kos_notify is another. Nothing here needs an authority bit or a line: a
// notification with no line attached is a complete object, and the badge on a capability is
// what confines its holder to one bit.
//
// A raised bit goes to ONE waiter: the highest-priority thread that waits for it, the first come
// among equals. A bit nobody waits for stays pending until a wait takes it. A bit given to a thread
// that ends before it runs again goes to the next waiter, or back to pending.
//
// Two pieces of advice for a level-triggered line that several threads wait for:
//   - A wait by one thread while another still serves the device reopens the line, and it fires
//     again at once. Use one thread for each line, which hands out the work, or a lock.
//   - The line stays closed until a thread starts a new wait for that bit or acks the line. A thread
//     already asleep on the bit does not reopen it. So the thread that took the event waits again
//     or acks once the device is served, also when it hands the device over or ends.
//
// Create one and install a full-rights capability naming it. 0, or -KOS_E* (ENOMEM pool,
// EMFILE cap table, EAGAIN this TASK's ceiling of notifications, EINVAL out-ptr).
int kos_notify_create(kos_cap_t* out_cap);
// MINT a second name for the same object, badged with `bit` (0..31) and carrying the
// source's rights, so a signal through the new capability raises that bit and no other. The
// badge is set AT THE COPY: an unbadged capability is the unconfined one and a badged copy
// reaches its own bit only, which is why `source_cap` must itself be UNBADGED
// (-KOS_EACCES otherwise). Also -KOS_EBADF, -KOS_EINVAL (bit out of range, or out_cap null or
// misaligned), -KOS_EMFILE (the task's cap table) or -KOS_EOVERFLOW.
int kos_notify_badge(kos_cap_t source_cap, uint32_t bit, kos_cap_t* out_cap);
// Raise this capability's badge bit. Needs KOS_CAP_SIGNAL; touches no controller, so the
// waiter must be idempotent about finding no work. 0, also where the bit was already pending:
// it stays so, and the next wait takes one bit for both raises. Else -KOS_EBADF or -KOS_EACCES.
int kos_notify(kos_cap_t notify_cap);
// Wait on the notification `notify_cap` names (needs KOS_CAP_WAIT) for any bit of `mask`,
// consuming them and returning them in *out_bits where it is not NULL. Every attached line whose
// badge is in `mask` is rearmed on entry, so a driver that never acks still receives every later
// interrupt.
// 0, or -KOS_E*: EINVAL (an empty mask), EBADF (also ends the wait once the last capability to wait
// on the notification goes), EACCES (no KOS_CAP_WAIT), EPERM (the caller's own core mask is not
// exactly the core the attached lines were claimed on), EAGAIN (KOS_POLL with no bit of `mask`
// pending), ETIMEDOUT, ECANCELED. *out_bits reads 0 on every error.
int kos_notify_wait(kos_cap_t notify_cap, uint32_t mask, kos_monotonic_t until, uint32_t* out_bits);
// kos_notify_wait for an event a lookup or a driver handle gave. WAIT ONLY ON BITS YOU WERE GIVEN: a raised bit
// goes to one waiter, so a wide mask takes the wake of a driver that waits in another thread.
static inline int kos_event_wait(struct kos_event event, kos_monotonic_t until, uint32_t* out_bits)
{
    return kos_notify_wait(event.notification, event.bits, until, out_bits);
}

// Running core clock in Hz. 0 if the backend has no silicon core clock (host sim, QEMU virt).
// On x86_64, the timestamp counter's rate.
uint64_t kos_cpu_clock_hz(void);

// The peripheral calls name a block by `window`, the place of a device window in the task's window
// list, as kos_window_get takes it, and act on the block that window covers. None takes an address,
// and the task holding the window is the whole authorisation.

// The branch (peripheral) clock in Hz feeding the block. Returns 0 when the chip does not know
// this block's clock, when the place holds no device window, or on the host sim. The value is a
// snapshot: a later retune of this branch is not signalled.
uint32_t kos_periph_clock_hz(uint32_t window);

// Ungate the block's clock and drop its bus-side supervisor-protect. Call it as the driver's
// first act: where the bus gates the block, earlier reads BusFault or return stale values and
// earlier writes are silently discarded. Idempotent.
// Returns 0, also for a block with nothing to gate; -KOS_EBADF (the place holds no device
// window); -KOS_EBUSY (a block the kernel holds); -KOS_EIO (a block that never left reset);
// -KOS_EPERM (this AMP node does not reach the block's gate); or -KOS_ENOTSUP (a block the chip cannot
// gate, every block on a chip with no backend).
int kos_periph_enable(uint32_t window);

// Undo kos_periph_enable's supervisor-protect drop; the clock stays, except on a chip whose one
// gate is the block's own clock. Where the bus gates the block, it is unreachable from user mode
// afterwards, its holder included, until the next kos_periph_enable. The end of the holder's task
// does the same. Idempotent. Returns 0 (also with nothing to undo), -KOS_EBADF, -KOS_EBUSY, -KOS_EIO (a
// block that would not stop), -KOS_EPERM or -KOS_ENOTSUP, as kos_periph_enable does.
int kos_periph_disable(uint32_t window);

// The DMA memory of the device window the caller's task holds at place `window`: the memory the device may
// read and write by itself. The composition sets it aside (`dma: { /raw/enet1: 32768 }`), and it
// belongs to the device: no other task is given it when a driver dies, and the next task that holds
// the window finds it at the same device address. It is one contiguous run, aligned on 4096, or on its
// size rounded up to a power of two if that is smaller. `size` is what the caller needs; the block
// may be larger, and a program divides it as it likes.
// STOP THE DEVICE FIRST. The kernel stops no DMA: a device still running writes over the zeroes
// this call leaves. The first call of a task clears the block, for every thread of it. A later one
// answers the same block and clears nothing. Interrupts stay open while it clears and maps. The
// task then keeps the block to its end, and the device's window with it (kos_window_release).
// Returns 0, or the first refusal in this order:
//   -KOS_ENOSYS  a chip with no such device a task can hold.
//   -KOS_EFAULT  a null, misaligned or unwritable `out`.
//   -KOS_EBADF   the place holds no device window.
//   -KOS_ENOENT  the composition gives this device no DMA memory.
//   -KOS_EINVAL  `size` is 0, or more than the block.
//   -KOS_EBUSY   another task still maps the block, one that is dying included.
//   -KOS_EAGAIN  another thread of the task is clearing or mapping the block, or on MMU systems, the
//                page tables the map needs pass the task's PAGES budget.
//   -KOS_ENOMEM  no region descriptor, or on MMU systems no address range, is left for it.
int kos_dma_get(uint32_t window, size_t size, struct kos_dma_block* out);

// Write a chip-allowlisted register at `offset` of the window with kernel privilege, for a
// register whose unprivileged writes the bus ignores, such as XMC USIC FDR/BRG/CCR.
// kos_periph_enable comes first: a block still gated or in reset is refused, and nothing written.
// Returns 0, -KOS_EBADF (the place holds no device window), -KOS_EINVAL (a misaligned offset
// whatever the place, a register not whole inside the window, or a window kind other than the two
// the raw call takes), -KOS_EPERM (a register outside the allowlist, or a value with a bit outside
// the entry's mask), -KOS_EIO (a block whose clock is gated or that is held in reset), or
// -KOS_ENOTSUP without a backend.
int kos_periph_reg_write(uint32_t window, uint32_t offset, uint32_t value);

// Irreversibly intersect with mask: the authority word of the caller's task where cap is the
// KOS_CAP_AUTHORITY pseudo-handle, the rights of the capability cap names otherwise, for every
// thread of the task. Zero drops everything; absent bits cannot be added. Only the create of a
// task sets its authority. Dropping KOS_CAP_WAIT from an endpoint cap stops the task being a
// receiver, as its close would, which is how a creator keeps KOS_CAP_HANDOUT alone. Dropping it from
// a notification's does what its close would too.
// Returns 0, -KOS_EBADF if no authority remains or cap names nothing, or -KOS_EPERM for a
// reserved index below KOS_CAP_FIRST_DYNAMIC, the kernel's seat.
int kos_cap_narrow(kos_cap_t cap, uint32_t mask);

// Writes `word`, the chip's own encoding of a pin's function and of its pad's pull, open drain,
// drive and slew, as far as the pad has them, to pin `pin`, which the caller's task holds: its
// composition gave it, by a board device over a raw device the task holds or by name, or its
// creator lent it. On the STM32F411, the XMC4800, the SAM3X8E and both RPs the word also carries a
// GPIO's direction, and an output's level where it states one. What the word does not carry stays as
// the pin's last holder left it: docs/reference/porting.md lists it per chip.
// Returns 0, or the first refusal in this order:
//   -KOS_ENOSYS  a chip that numbers no pin.
//   -KOS_EINVAL  no such pin.
//   -KOS_EACCES  a pin the task does not hold, one it lent on included.
//   -KOS_EINVAL  a function the chip file does not state for the pin, or -KOS_EACCES for one of a
//                device no thread of the task holds the window of.
//   -KOS_EPERM   this AMP node does not reach the pads.
//   -KOS_EINVAL  bits the chip does not define.
int kos_pinmux_set(kos_pin_t pin, uint32_t word);

// Makes pin `pin`, which the caller's task holds, raise its interrupt line on `trigger`, an enum
// kos_pin_trigger. The line is the one a composition binds as `/pin/<pin>`, waited on and
// acknowledged as any line (KOS_WATCH_IRQ, kos_irq_ack), and it raises nothing until this call.
// From a success on, an edge is never lost: one that comes while the line waits for its ack is
// delivered at the ack, several as one. A level that stands at the ack is delivered again. What the
// old trigger had not delivered is dropped, but for a bit it raised already, which stays pending in the
// notification until a wait takes it. kos_pinmux_set leaves the trigger alone.
// The trigger goes with the holding: when the task that holds the pin ends or lends the pin on, it
// is KOS_PIN_TRIGGER_NONE again. A create that is refused lends nothing.
// Returns 0, or the first refusal in this order:
//   -KOS_EINVAL  no such trigger.
//   -KOS_ENOSYS  a chip whose pins raise no interrupt here.
//   -KOS_EINVAL  no such pin.
//   -KOS_EACCES  a pin the task does not hold.
//   -KOS_ENOTSUP a pin or a trigger the chip has no interrupt for.
//   -KOS_EBUSY   the pin shares its interrupt channel with another, whose line is bound.
//   -KOS_ENXIO   no task has the pin's line.
int kos_pin_trigger_set(kos_pin_t pin, uint32_t trigger);

// Retune the core clock to a P-state. Returns the ACTUALLY-LANDED core Hz, which the caller
// must compare against what the requested point implies. Needs KOS_AUTH_PSTATE. Returns 0
// when the chip cannot change its clock or the caller lacks that authority. Returns the
// unchanged rate, moving nothing, while a userspace driver owns the console (a retune would
// garble a baud the kernel cannot relocate).
uint64_t kos_cpu_clock_set(kos_pstate_t pstate);

// Reserve page-aligned user RAM for this task; returns NULL on exhaustion. The task's budget is the
// whole permission: no authority is needed.
// Reservation alone grants no access. Pass it to spawn/task creation or
// use kos_mem_self_grant. Other tasks cannot name this reservation directly.
// On MMU systems the result is an unmapped task address; elsewhere it is
// an owned block of the task's range. Either way its bytes are zero. A memory window
// reaches it at the address kos_window_get answers, which a translating board
// chooses.
// NULL can mean exhausted memory or reservation records, or the task's RAM_BYTES or RAM_BLOCKS
// budget. No call frees one block: every block of a task goes at its end, and its next incarnation
// has the whole budget again. For memory to free, use the heap.
// Without an MMU, RAM_BYTES is RAM set aside for the task at boot, used or not, at one place for
// every incarnation. It is 0 unless the composition states it, and this call then returns NULL: a
// task that calls it takes a line such as `budgets: { ram_bytes: 4096 }`.
// Nothing stops a device's DMA when its driver dies, so it may still write to the block it was
// given. A driver stops its device before its first reservation. A block its creator lent it may
// also be written after the creator's own restart, until the driver is back and has stopped the
// device.
void* kos_ram_alloc(size_t size);

// Grant access to RAM reserved by the caller's task, to every thread of it before the call returns.
// Without an MMU, add a region to the task, rounded to arch_ram_region_size
// on MPU systems; the range so committed must fit one owned reservation. On MMU systems, map
// the whole reservation into the task's shared address space.
// flags selects memory type. A type change must update the descriptor even
// if the range is already accessible; identical grants consume no new entry.
// MPU grants are limited by hardware region capacity. MMU reservations are
// bounded at allocation, and mapped a bounded number of pages at a time with interrupts
// open between: until the call returns 0 the reservation stays as it was to every other
// call, and a grant left unfinished (its caller refused part way or killed) is finished by
// the next one asking for its type. Meanwhile its frames take no mapping of another type.
// Returns 0 or -KOS_E*:
//   EPERM: an unowned/invalid range.
//   ENOTSUP: a memory type this chip cannot honour.
//   EBUSY: the range is mapped elsewhere, a window over it included, or holds a thread's stack, with
//          another type, or a grant of it with another type is unfinished.
//   EINVAL: zero size, wraparound, unknown flags, bad MPU region alignment, or a range overlapping
//           the task's regions or a stack of its threads in a way its MPU cannot decide: on
//           ARMv8-M any overlap, but of a stack that lies whole in the range.
//   ENOMEM: descriptor budget exhausted.
//   EAGAIN: on MMU systems, the page tables the map needs pass the task's PAGES budget.
int kos_mem_self_grant(void* base, size_t size, uint32_t flags);

#if defined(KICKOS_HAVE_ASPACE) && KICKOS_HAVE_ASPACE
// Mint a run of fresh, zeroed frames covering `bytes`, rounded up to whole pages, and a
// capability naming it, carrying KOS_CAP_TRANSFER. The run is charged to the caller's
// declaration, one of its FRAME_RUNS budget and its pages of its PAGES budget, for the run's
// whole life, wherever it is mapped and whoever holds it: past the caller's death too, and then in
// the budgets of its next start, until the last capability to it is closed and the last mapping of it
// is gone.
// 0, or in this order -KOS_E*: EINVAL (a null or misaligned out_frame, a caller with no address space,
// bytes 0, or more pages than a run can name), EAGAIN (the task's FRAME_RUNS or PAGES budget), ENOMEM (the
// run pool), EMFILE (the task's cap table), ENOMEM (no free run that long in the pool, or one the kernel could not clear).
int kos_frame_create(size_t bytes, kos_cap_t* out_frame);
// A capability naming the calling task's address space, carrying KOS_CAP_TRANSFER, for
// kos_frame_map and kos_frame_unmap, which need it and no authority. The capability holds no
// reference: from the instant the task ends it names nothing, and every call that names it answers
// -KOS_EBADF. 0, or -KOS_E*: EINVAL (a null or misaligned out_space), EMFILE.
int kos_aspace_self(kos_cap_t* out_space);
// Map the frame RUN `frame` names into the address space `space` names. *va is where, on a page
// boundary, or 0 for the kernel to choose: the run's own address, which no range the kernel
// placed in any space can hold. On 0, *va is where the run was mapped.
// `flags` is KOS_MEM_*. 0, or -KOS_E*: EINVAL (a null or misaligned va, an address off a page
// boundary, an undefined flag), EFAULT (va), EBADF (a capability that
// does not resolve, a stale space capability, an unfilled run), ENOMEM (the space cannot take the
// range there, the run's own address included), EBUSY (another mapping of the run carries
// another memory type, or a map of it there with another type, or an unmap of it there, is
// unfinished), ENOTSUP (a memory type this chip cannot honour over the run's frames), EAGAIN (the
// page tables the map needs pass the PAGES budget of the space's task). *va is written only on 0.
// The run is mapped a bounded number of pages at a time with interrupts open between, every
// table it can need taken before the first, a bounded number at a time too, so only that taking
// is refused, before anything is mapped. A map whose address cannot be written to *va is taken
// back as a refused one is. An unfinished
// map names nothing; another map of the same run at the same address and type finishes it, and
// both answer 0. A map whose capability is closed between two passes, or whose caller is killed,
// leaves nothing: what it mapped is unmapped, a bounded number of pages at a time, before the
// call answers or as its caller dies.
int kos_frame_map(kos_cap_t frame, kos_cap_t space, uintptr_t* va, uint32_t flags);
// Unmap a range mapped with kos_frame_map, a bounded number of pages at a time from its top with
// interrupts open between. A receive using that range fails with -KOS_EFAULT, as does its sender.
// An unmap that has started finishes, whatever another thread closes and also where its caller is
// killed.
// 0, or -KOS_E*: EBADF (an invalid cap), EINVAL (a space that does not
// translate), EPERM (a range not mapped through kos_frame_map), or EBUSY while a map or another
// unmap of it is unfinished.
int kos_frame_unmap(kos_cap_t frame, kos_cap_t space, uintptr_t va);
// One count, read when the call runs, into *out. Needs KOS_AUTH_MEMORY. KOS_MEM_TABLES_HELD counts,
// machine-wide like KOS_MEM_FRAMES_FREE and in the same frames, every pool frame the kernel holds
// as a translation table of any space, the table reserves of calls in progress included: a frame
// leaves the one count for the other when a map builds a table, and comes back when an unmap or a
// space's end frees it. 0, or in this order
// -KOS_E*: EINVAL (a null or misaligned out), EPERM (no KOS_AUTH_MEMORY), EINVAL (an unknown id, or
// KOS_MEM_RANGES_FREE for a caller with no address space).
int kos_mem_count(uint32_t which, uint32_t* out);
#endif

#ifdef __cplusplus
}
#endif

#endif
