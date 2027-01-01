// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Buffered console TX: a byte ring fed one whole line at a time by console_tx_insert_line,
// drained by the TX-empty ISR on a backend that has one and in the producer's own context on
// a backend that does not (irq_line < 0). Panic and pre-arm output bypasses it for the
// synchronous writer (arch_console_write_sync); see console.cc.

#ifndef KICKOS_CONSOLE_TX_H
#define KICKOS_CONSOLE_TX_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/diag.h>

#ifdef __cplusplus
// THE LINE IS THE INDEPENDENT VARIABLE AND THE RING IS DERIVED FROM IT. A ring that did not
// hold a whole line would make console_tx_insert_line refuse every one, which prints the same
// through the locked writer and moves nothing a run reports.
//
// One '\n' can become two bytes, kfmt_vsnprintf terminates so at most KICKOS_DIAG_LINE_MAX-1
// characters arrive, and one slot stays reserved so head == tail means empty. The indices
// reduce mod size by masking, hence the power of two.
constexpr uint32_t kickos_console_tx_pow2(uint32_t need)
{
    uint32_t size = 1u;
    while (size < need)
    {
        size = size << 1;
    }
    return size;
}

constexpr uint32_t KICKOS_CONSOLE_TX_SIZE =
    kickos_console_tx_pow2(2u * (KICKOS_DIAG_LINE_MAX - 1u) + 1u);

namespace kickos
{
    template <typename T>
    struct InstanceLocal;
}

using console_tx_storage_t = kickos::InstanceLocal<char[KICKOS_CONSOLE_TX_SIZE]>;

// The kernel's ring storage, which a backend names: an image whose chip has none links none.
extern console_tx_storage_t kickos_console_tx_storage;
#endif

#ifdef __cplusplus
extern "C"
{
#endif

// The per-chip TX edge. slot_free/push touch one data register; irq_enable/
// irq_disable gate the TX-empty/transmit-buffer interrupt AT THE PERIPHERAL (the
// NVIC line stays enabled once armed), and are empty bodies on a chip whose console has no
// TX interrupt. None may block or reschedule.
struct console_tx_backend
{
    int (*slot_free)(void);    // nonzero if the TX data register can take a byte now
    void (*push)(uint8_t b);   // write one byte to the TX data register
    void (*irq_enable)(void);  // enable the TX-empty / transmit-buffer interrupt
    void (*irq_disable)(void); // disable it
#ifdef __cplusplus
    console_tx_storage_t* storage; // &kickos_console_tx_storage
#else
    void* storage;
#endif
};

// Arm the buffered path. `size` MUST be a power of two (index masking); usable
// capacity is size-1. Call once, after irq_init has seeded the dispatch table.
// Until then, writes route to the synchronous path.
// `irq_line` is the line console_tx_deinit detaches, or negative on a chip with no TX
// interrupt, where the producer drains.
void console_tx_init(struct console_tx_backend const* be, char* storage, uint32_t size,
                     int irq_line);

// Nonzero while the ring is armed.
int console_tx_armed(void);

// One line, indivisibly, or nothing: returns n or 0. NEVER WAITS UNDER THE MASK, so it is safe
// from ISR and fault context. On a backend with no TX interrupt it returns once every byte queued
// up to its line has left, whatever context sent them, which a wedged device bounds.
// crlf nonzero expands '\n' to CR+LF during the copy.
//
// A LINE THAT DOES NOT FIT IS REFUSED WHOLE AND DOES NOT GO OUT. The caller owes it NO
// fallback and must not write it at the device: the drain is already a writer there, and the
// two interleave mid-line. The kernel console is a debug facility, so a kernel line lost to
// pressure is lost; the console syscall and a fault record's line wait for room instead
// (console_room_wait).
int console_tx_insert_line(char const* buf, size_t n, int crlf);

// Caller holds IrqLock. The whole line into an armed ring, or 0: an unarmed ring and a full one
// refuse it. Nothing waits on the device: where no TX interrupt drains the ring, the bytes that find
// a slot free go out, and the rest ahead of the next line a producer writes.
int console_tx_insert_isr(char const* buf, size_t n, int crlf);

// The ring bytes a line takes once crlf expands each '\n' to CR+LF.
uint32_t console_tx_line_needed(char const* buf, size_t n, int crlf);

// A writer the ring refused, making room for a line of `needed` ring bytes. On a backend with no
// TX interrupt it sends queued bytes itself, unmasked, until the line fits, never more than the
// line needs, and answers 0; so does a ring with room or none armed. 1 on a backend whose TX
// interrupt drains it: the writer waits for that drain (console_tx_room_want). Caller holds no
// lock.
int console_tx_make_room(uint32_t needed);

// Nonzero where the ring lacks room for `needed` bytes now, a writer then waiting until the
// drain frees it (console_tx_room_freed). Caller holds IrqLock.
int console_tx_room_want(uint32_t needed);

// The bytes that have left the ring since it was armed, modulo 2^32; 0 while it is not armed.
uint32_t console_tx_sent(void);

// The drain freed the room a waiting writer asked for, in console.cc: prints the line of a stopped
// AMP peer the ring refused, then wakes every writer waiting on the console.
void console_tx_room_freed(void);

// The synchronous line writer, in console.cc. Takes RAW bytes and expands '\n' to CR+LF
// itself where the build asks for it, under one IrqLock held across the device writes.
void console_write_line_sync(char const* buf, size_t n);

// The same line for a writer the console serves without its ring, each wire byte its own masked
// span: n, or 0 where another context is mid-line. A stalled channel drops the rest.
int console_write_line_owned(char const* buf, size_t n);

// Consumer (ISR context). Push ring bytes while a slot is free; disable the TX
// IRQ once the ring empties, and wake the writers waiting for room once it has it. Bound to
// the TX line via irq_attach; MUST NOT block.
void console_tx_isr(void);

// Poll-drain whatever is queued (TX IRQ disabled first so the ISR cannot race the
// drain). Panic uses this to flush queued bytes before printing, preserving order.
void console_tx_flush_sync(void);

// From here on an insert writes its line with console_write_line_sync. Caller holds IrqLock
// across the flush before it, or a line inserted between the two is never sent; the unlocked
// panic entry calls it alone, and what the ring holds is then never sent.
void console_tx_disarm(void);

// The drain turned back on where the ring holds bytes, after the device was reprogrammed under
// it: its TX interrupt enabled and a free slot given the next byte. Caller holds IrqLock.
void console_tx_reprime(void);

// Arch seam: the chip's TX edge, and in irq_line the line console_tx_init takes. The fallback TU
// returns null, which leaves the console on the synchronous path.
struct console_tx_backend const* arch_console_tx_backend(int* irq_line);

// Relinquish the buffered TX path so a userspace driver can take the UART. Idempotent.
// Caller holds IrqLock, with the ownership state held at HANDING_OFF across it.
void console_tx_deinit(void);

// Kernel records held for a published console's driver, in the disarmed ring's storage. Every
// call runs under IrqLock. Records may be open at once, each under the key of the thread
// writing it; a reader sees one only once committed, in the order of the commits.
//
// append: holds a line in `key`'s record, opening it on the first; 0 where it is not held: the
// ring armed, storageless or too full to open one, or the line dropped. A line that does not fit,
// or would take the record past `max` bytes, is dropped, and so is every later line of that
// record.
// commit: nonzero where `key` had a record open. Its masked cost is at most L + 6 passes over the
// ring's storage, L the lines of that record. abandon: drops it.
// write_sync: writes what is held with console_write_line_sync and changes nothing: the committed
// records from the first byte the reader has not written, then each open record's lines.
// Nothing where this core was changing the store. clear: empties the store, unless this core was
// changing it. any: nonzero while a write_sync has something to write.
// ready: the committed bytes not yet taken, contiguous from data(), never more than one record's; 0
// while the reader has bytes it has not written. take: hands `n` of them to the reader. written: the
// reader has written what it was handed, which frees it; until then a write_sync writes it.
int console_held_append(uint32_t key, char const* buf, uint32_t n, uint32_t max);
int console_held_commit(uint32_t key);
void console_held_abandon(uint32_t key);
void console_held_write_sync(void);
void console_held_clear(void);
int console_held_any(void);
uint32_t console_held_ready(void);
char const* console_held_data(void);
void console_held_take(uint32_t n);
void console_held_written(void);

// Console device-ownership seam (state in console.cc). A kernel chip write is counted from
// console_emit's state read to its leave, or a console create cannot drain it before handing
// the UART over.
int console_owner_is_kernel(void);   // nonzero while the kernel owns the UART (KERNEL_OWNED)
int console_users_admitted(void);    // nonzero while a user write goes to the kernel console: the kernel
                                     // has the device, a reclaimed one included, and no panic took it
void console_chip_writer_leave(void);
int console_chip_writers(void);      // in-flight kernel chip writers (console_publish_drain)

// The console handover, in the two halves the drain has to sit between.
//
// begin: refuse every NEW kernel chip writer and relinquish the ring, leaving the UART
// kernel-owned, and retire any pending death note, which named the console being replaced.
// set_user: hand it to the driver, or reclaim it where the task this publish named died since;
// nothing where a panic took the device during the drain.
//
// Between them the caller MUST drain console_chip_writers() to zero (console_publish_drain). A
// writer already counted when begin ran can still be mid-message with no buffered path left; it
// finishes synchronously on the still-kernel-owned UART, and set_user before that drain would
// put it on the driver's device. The drain ends only because begin refuses new writers, so
// nothing may increment the count outside a bracket.
int console_handover_refused(void); // nonzero during a hand-off and after a panic
void console_handover_begin(void);
void console_owner_set_user(void);
// The line the kernel's buffered drain is attached to, which begin detaches; -1 for none.
int console_tx_line(void);

// Driver-death reclaim, split in two so a REFUSAL survives the call that made it.
//
// Only RECORDS that the published console's task ended. Sticky across a refused reclaim:
// cleared by a reclaim that goes through, and by a re-publish, which retires a note naming the
// console it replaced.
void console_note_driver_death(void);

#ifdef __cplusplus
}
#endif

#endif
