// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Buffered UART service with shared rings and the uart.h protocol.
// Only the IRQ thread may call the raw UART class or access registers. It owns TX
// tail and RX head; the service thread owns TX head and RX tail. Each ring
// index must have one writer to satisfy byte_ring.h's SPSC contract.

#ifndef KICKOS_SYS_UART_SERVICE_H
#define KICKOS_SYS_UART_SERVICE_H

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/uart.h>
#include <kickos/sys/atomic.h>
#include <kickos/sys/byte_ring.h>
#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/console_ring.h>
#include <kickos/sys/console_service.h>
#include <kickos/sys/driver_geometry.h> // KICKOS_UART_BLOCK_SIZE (generated)
#include <kickos/sys/driver_service.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <stdint.h>
#include <stddef.h>

namespace kickos::uart
{

// Child cap indices the two threads read. NOTIFY and EP share an index, and LINE shares one
// with the doorbell, because they are different threads' cap tables.
enum
{
    // Service thread: the request endpoint (WAIT) and the badged notification copy it rings
    // (SIGNAL).
    KOS_UART_CAP_EP = console::KOS_CONSOLE_CAP_EP,
    KOS_UART_CAP_DOORBELL = console::KOS_CONSOLE_CAP_DOORBELL,
    // IRQ thread: the notification it binds and waits on (WAIT), and the line it acks (WAIT).
    KOS_UART_CAP_NOTIFY = KOS_SPAWN_DELEGATED_CAP0,
    KOS_UART_CAP_LINE = KOS_SPAWN_DELEGATED_CAP0 + 1
};

// EVERY bit of the object: the pass services whatever the device has, so a mask naming
// particular bits could only drift from the lines the descriptor claims.
constexpr uint32_t KOS_UART_ACCEPT = 0xFFFFFFFFu;

// The shared block, in ONE power-of-two naturally-aligned allocation: the RAM arm of
// grant_region_admissible requires that of every caller, privileged included.
enum
{
    KOS_UART_TX_SIZE = 512,
    KOS_UART_RX_SIZE = 256,
    KOS_UART_BLOCK_SIZE = KICKOS_UART_BLOCK_SIZE
};

static_assert((KOS_UART_BLOCK_SIZE & (KOS_UART_BLOCK_SIZE - 1)) == 0,
              "the UART shared block is one power-of-two grant");

struct Shared
{
    struct kos_byte_ring tx;
    struct kos_byte_ring rx;
    struct kos_uart_stats stats;
    // Set by the IRQ thread once its own bring-up has run (driver::ready_publish). The service
    // thread waits on it, bounded, before its first receive (driver::ready_wait), and traps on
    // the timeout, which ends the task and with it the console it holds.
    driver::Latch ready;
    // Write policy for the unframed console arm, from kos_uart_flags. The service thread is
    // its only writer. Zero, so BLOCKING: a UART drains whether or not anything is
    // listening. A transport whose consumer may never exist must seat KOS_UART_F_NONBLOCK.
    Atomic<uint32_t, Order::RELAXED> mode;
    console::Events events;
    // The flush handshake: the service thread writes flush_req, the IRQ thread flush_ack.
    // RELAXED suffices because a request is raised only once the ring is empty, and only the
    // IRQ thread empties it.
    Atomic<uint32_t, Order::RELAXED> flush_req;
    Atomic<uint32_t, Order::RELAXED> flush_ack;
    // The last flush_req the IRQ thread tested the device for, drained or not: `drained` parks on it.
    driver::Latch flush_tested;
    // What the IRQ thread opened the device with, and the /raw path of its window, null for none.
    struct kos_uart_config ucfg;
    char const* device;
    // The rate the channel runs at. The IRQ thread writes it ahead of `ready`, then of configure_ack.
    int32_t rate;
    // The configure handshake: the service thread writes `ask` then configure_req, the IRQ thread
    // `configured`, `rx_stale` then configure_ack, on which the service thread parks.
    driver::Latch configure_req;
    driver::Latch configure_ack;
    struct kos_uart_config ask;
    int32_t configured; // the rate, or the refusal
    uint32_t rx_stale;  // the bytes in the RX ring from before the new setting
    uint8_t tx_buf[KOS_UART_TX_SIZE];
    uint8_t rx_buf[KOS_UART_RX_SIZE];
};

static_assert(sizeof(struct Shared) <= KOS_UART_BLOCK_SIZE,
              "the UART shared block must fit its power-of-two grant");

// kos_byte_ring_init REFUSES a non-power-of-two or sub-2 size and leaves the ring reporting
// empty-and-full forever, which a blocking (unbounded) console write would spin on.
static_assert(KOS_UART_TX_SIZE >= 2 and (KOS_UART_TX_SIZE & (KOS_UART_TX_SIZE - 1)) == 0,
              "the TX ring size must be a power of two >= 2 or it never accepts a byte");

// Lay out the block. Not thread-safe: call it before either thread exists.
void shared_init(Shared* s);

// The whole granted block. Every thread reaches it through its thread ARG.
struct Ctx
{
    struct Shared sh;
    uint16_t window;      // the instance's register window, by place in the IRQ thread's list
    bool console;         // the instance takes the console
    char const* announce; // the line the service thread writes first, null for none
};

static_assert(sizeof(Ctx) <= KOS_UART_BLOCK_SIZE,
              "the UART driver context must fit the shared grant");

// The offset a generic bring-up polls the readiness latch through, it being unable to name
// Ctx. Never write the offset as a literal in a descriptor: the latch must be the atomic
// this expression locates.
constexpr uint16_t KOS_UART_READY_OFFSET =
    static_cast<uint16_t>(offsetof(Ctx, sh) + offsetof(Shared, ready));

// The rate of a UART that is not the console until a client configures it, at 8N1.
constexpr uint32_t KOS_UART_DEFAULT_BAUD = 115200u;

// Lay out the block and fill the class config from the instance at `fallback_baud`; 0 there
// means "keep the divisor the boot console left", not "0 baud", and is KOS_UART_DEFAULT_BAUD for an
// instance that does not take the console, which also writes no `announce`: its line belongs to
// whatever is wired there.
int ctx_init(Ctx* ctx, struct kos_driver_instance const* in, uint32_t fallback_baud,
             char const* announce);

// ---------------------------------------------------------------------------------
// Staging segment for one service pass, used first for RX and then for TX. Any size is
// correct: the pass is re-entered on the next wake.
constexpr uint32_t KOS_UART_IRQ_SEG = 64;

// One service pass: fill RX, then drain TX. A wake is not proof of a hardware event
// (kos_notify is a pure raise), so both transfers must tolerate an idle device and both
// rings a zero-length move.
//
// THIS DECLARATION MUST STAY AHEAD OF THE TEMPLATE BELOW: without it a call with a
// `struct kos_uart*` deduces the template and asks for a service_irq() that does not exist.
void irq_pass(struct kos_uart* dev, Shared* sh);

// The arm for a backend that carries a service_irq() method in place of the class API.
template <typename Uart>
void irq_pass(Uart* dev, Shared*)
{
    dev->service_irq();
}

// Give the device back quiet. FLUSH BEFORE CLOSE: on a part whose stop is a mode-disable
// rather than a drain, closing truncates a frame still shifting. Declared ahead of the
// template for the same reason as irq_pass.
void dev_shutdown(struct kos_uart* dev);

// Pairs with the irq_pass arm above: such a backend has no close, so its device is left as
// its own driver set it.
template <typename Uart>
void dev_shutdown(Uart*)
{
}

// Whether the device's transmit path has drained: kos_uart_drained, as strong as its backend
// states. Declared ahead of the template for the same reason as irq_pass.
int32_t dev_drained(struct kos_uart* dev);

// Pairs with the irq_pass arm above: such a backend's pass hands its bytes to the host
// synchronously, so nothing is left in flight once the ring is empty.
template <typename Uart>
int32_t dev_drained(Uart*)
{
    return 0;
}

// Close the device and open it with sh->ask, or with sh->ucfg again where that is refused. Returns
// the rate or the refusal. Declared ahead of the template for the same reason as irq_pass.
int32_t dev_configure(struct kos_uart* dev, Shared* sh);

// Pairs with the irq_pass arm above: such a backend has the one rate and frame.
template <typename Uart>
int32_t dev_configure(Uart*, Shared*)
{
    return -KOS_ENOTSUP;
}

// The IRQ thread's half of the configure handshake. Returns whether a request was pending.
template <typename Uart>
bool configure_answer(Uart& dev, Shared* sh)
{
    uint32_t const req = sh->configure_req.load();
    if (req == sh->configure_ack.load())
    {
        return false;
    }
    sh->configured = dev_configure(&dev, sh);
    sh->rx_stale = kos_byte_ring_used(&sh->rx);
    (void)driver::ready_set(&sh->configure_ack, req);
    return true;
}

// The IRQ thread's half of the flush handshake, run after each pass: one test of the device
// per wake, never a wait on it. A flush rings again until the ack moves. Returns whether a request
// was pending.
template <typename Uart>
bool flush_answer(Uart& dev, Shared* sh)
{
    uint32_t const req = sh->flush_req;
    if (req == sh->flush_ack or kos_byte_ring_used(&sh->tx) != 0u)
    {
        return false;
    }
    if (dev_drained(&dev) == 0)
    {
        sh->flush_ack = req;
    }
    if (sh->flush_tested.load() != req)
    {
        (void)driver::ready_set(&sh->flush_tested, req);
    }
    return true;
}

// A word that moves whenever the receive side took anything off the device, an error latch it
// cleared included. NOT A COUNT: a byte the ring refused is in rx_bytes and in rx_dropped.
inline uint32_t rx_progress(struct kos_uart_stats const* st)
{
    return kos_counter_load(&st->rx_bytes) + kos_counter_load(&st->rx_dropped)
           + kos_counter_load(&st->rx_framing) + kos_counter_load(&st->rx_parity)
           + kos_counter_load(&st->rx_noise);
}

// The IRQ thread's wait: 0 to run a pass, or the refusal that ends it. Declared ahead of a backend's own,
// which paces a device that raises nothing.
template <typename Uart>
int irq_wait(Uart&)
{
    return kos::notify_wait(KOS_UART_ACCEPT);
}

// ---------------------------------------------------------------------------------
// The IRQ thread. It alone touches the device.
template <typename Uart>
void irq_loop(Uart& dev, Shared* sh)
{
    // Bind before signaling readiness and waiting: a raise before the bind is LATCHED in the
    // object and delivered to whoever binds next, so nothing is lost either way.
    // Counted by this thread: its wakes, and the bytes its pass finds no ring room for.
    kos_uart_stats_measure(&sh->stats, KOS_UART_STAT_IRQ_WAKES | KOS_UART_STAT_IRQ_SPURIOUS
                                           | KOS_UART_STAT_RX_DROPPED);
    int bound = kos_notify_bind(KOS_UART_CAP_NOTIFY);
    if (bound != 0)
    {
        dev_shutdown(&dev);
        driver::trap();
    }
    (void)driver::ready_publish(&sh->ready);
    int waited = 0;
    while (true)
    {
        // The FIRST wait is also what arms the line: a claim leaves it masked so no window
        // exists in which it is armed and unowned. One wait covers the lines and the
        // doorbell.
        waited = irq_wait(dev);
        if (waited != 0)
        {
            break; // bound to nothing, or cancelled: this thread has no work
        }
        kos_counter_increment(&sh->stats.irq_wakes, 1u);
        // "Found nothing" is judged from what THIS thread owns: tx_bytes moves under the
        // service thread, so its value says nothing about whether this wake found work. A
        // cleared receive error is work: a wake on an error line may move no byte.
        uint32_t const rx_before = rx_progress(&sh->stats);
        uint32_t const bytes_before = kos_counter_load(&sh->stats.rx_bytes);
        bool const tx_had_work = (kos_byte_ring_used(&sh->tx) != 0u);
        irq_pass(&dev, sh);
        bool const flushed = flush_answer(dev, sh);
        bool const configured = configure_answer(dev, sh);
        console::events_pass(sh, kos_counter_load(&sh->stats.rx_bytes) != bytes_before);
        if (rx_progress(&sh->stats) == rx_before and not tx_had_work and not flushed and not configured)
        {
            // A doorbell with an empty ring, or a stray raise.
            kos_counter_increment(&sh->stats.irq_spurious, 1u);
        }
    }
    dev_shutdown(&dev);
    driver::trap();
}

// NEVER exits on an open failure: the service thread would stay the endpoint's receiver and
// keep accepting stdout into a ring nothing drains. The trap ends the whole task.
template <typename Uart>
void irq_thread(Ctx* ctx)
{
    Uart dev;
    int32_t const opened = kos_uart_open_window(&dev, ctx->window, ctx->sh.device, &ctx->sh.ucfg);
    if (opened < 0)
    {
        driver::trap();
    }
    ctx->sh.rate = opened;
    irq_loop(dev, &ctx->sh); // never returns
}

// The driver's first line, written by the service thread as a client's console write is: queued
// in the TX ring, cut to its room, and the doorbell rung. That raise is what returns the IRQ
// thread's first wait, so the line leaves at bring-up whatever raises the device's own line.
void announce(Shared* sh, char const* s);

// ---------------------------------------------------------------------------------
// The service thread's flush: the ring, then the device's transmit path through the IRQ
// thread, rung at every poll, each stage bounded by the console::flush budget. Returns 0 once
// both drained, -KOS_EBUSY when either budget expired first, the IRQ thread being dead included.
int32_t flush(Shared* sh);

// flush's test taken once: 0 where both have drained, -KOS_EBUSY with bytes still in flight. Waits
// for the IRQ thread's answer and never for the device.
int32_t drained(Shared* sh);

// The service thread's configure. A request for the setting in place answers its rate and touches
// nothing; any other is refused -KOS_EACCES unless `granted`. Then what is queued is sent at the old
// setting (flush), the new one opened by the IRQ thread, and the bytes received before it dropped.
// Returns the rate, or a negative kos_errno with the old setting still in force.
int32_t configure(Shared* sh, struct kos_uart_req const& req, bool granted);

// The UART transport of <kickos/sys/console_service.h>. A UART drains whether or not anything
// is listening, so a blocking write is bounded and no mode bit is required; bytes that left
// the ring sit in the device's FIFO and shifter, which only the IRQ thread can drain; TX loss
// is counted in the ring alone.
struct Transport
{
    static constexpr uint32_t MODE_REQUIRED = 0u;
    static int32_t flush(Shared* sh) { return uart::flush(sh); }
    static int32_t drained(Shared* sh) { return uart::drained(sh); }
    static uint32_t tx_lost(Shared const*) { return 0u; }
    static int32_t configure(Shared* sh, struct kos_uart_req const& req, bool granted)
    {
        return uart::configure(sh, req, granted);
    }
};

// The service thread entry: its ARG is the Ctx the bring-up granted. Replies out of ring state
// and traps once its receive fails.
void console_thread(void* arg);

// ---------------------------------------------------------------------------------
// The class-side half of the descriptor check. The generic validator cannot know that the
// loops above read KOS_UART_CAP_EP == 1, KOS_UART_CAP_DOORBELL == 2 and KOS_UART_CAP_LINE ==
// 1, so a descriptor that grants the right caps in the wrong ORDER passes valid() and stalls
// silently.
//
// valid() only RANGE-checks ready_offset, so a literal there can land on a field already
// non-zero when the poll first reads it, which turns the barrier into a silent no-op.
constexpr bool desc_ok(driver::Descriptor const& d)
{
    return driver::ring_doorbell_shape_ok(d, KOS_UART_READY_OFFSET,
                                          static_cast<uint32_t>(KOS_UART_BLOCK_SIZE));
}

}

#endif
