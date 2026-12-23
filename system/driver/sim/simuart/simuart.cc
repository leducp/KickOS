// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The host sim's LOOPBACK UART on the buffered-UART substrate: the two-thread driver, the shared
// SPSC rings and the TX doorbell, runnable with no board.
//
// The "device" is host fd 1 plus an internal loopback: every byte the driver transmits
// arrives back on RX. Sim-only by construction (host write(2)).
//
// There is no hardware TX-empty interrupt and no asynchronous RX here: the doorbell is
// the ONLY thing that wakes the IRQ thread. Nothing here exercises a TX-empty source that
// raises only on a transition, because a host write cannot fail to raise.


#include <kickos/driver/declared/simuart.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/uart_service.h>

#include <stdint.h>

// The host write(2), declared rather than included: this TU is built freestanding and
// must not pull host headers. fd 1 is "the wire".
extern "C" long write(int, void const*, unsigned long);

namespace drv = kickos::driver;
namespace uart = kickos::uart;

namespace
{
    // Bytes the modelled device accepts on a pass that finds it ready.
    constexpr uint32_t FIFO_DEPTH = 32;

    // The per-chip class, sim edition. Every method here may be entered ONLY from the IRQ
    // thread: on a real chip they touch the granted register window, which has exactly
    // one holder.
    struct LoopUart
    {
        uart::Shared* sh;

        uint32_t configure(uint32_t baud, uint8_t, uint8_t, uint8_t)
        {
            return baud; // no divisor to program: the host wire has no baud
        }

        // Wakes since boot. The readiness model below is a function of this alone, so it
        // stays deterministic on any host: no wall clock, no host scheduling.
        uint32_t pass = 0;

        // A wake is not proof of an event (the doorbell is a pure post), so finding an
        // empty ring must be harmless.
        //
        // Two properties of a real UART are modelled deliberately; without them a host
        // write(2) never blocks, the ring never fills, and back-pressure is never
        // exercised. FIFO_DEPTH bounds the bytes one pass can move, so a pass can end
        // with the ring still non-empty. The alternating not-ready pass stands in for a
        // byte taking ~87 us at 115200 baud against a pass of microseconds: on silicon
        // most wakes find no room and move NOTHING.
        void service_irq()
        {
            pass++;
            if ((pass & 1u) == 0u)
            {
                return; // device busy: this wake moves nothing
            }
            unsigned char b = 0;
            uint32_t budget = FIFO_DEPTH;
            while (budget-- > 0 and kos_byte_ring_pop_one(&sh->tx, &b) == 1)
            {
                (void)write(1, &b, 1);
                // LOOPBACK: the transmitted byte comes back as received. A full RX ring
                // drops the NEWEST byte and counts it. Refusing to read the device
                // instead would turn a counted software overflow into a hardware overrun
                // plus a stuck level interrupt: a storm rather than a loss.
                if (kos_byte_ring_push(&sh->rx, &b, 1) == 0u)
                {
                    kos_counter_increment(&sh->stats.rx_dropped, 1u);
                }
                else
                {
                    kos_counter_increment(&sh->stats.rx_bytes, 1u);
                }
            }
        }
    };

#if defined(KICKOS_SIMUART_READY_WEDGE) && KICKOS_SIMUART_READY_WEDGE
    // The instances started, counted past the context in the ring block, which the init reserves
    // once and no start lays out again.
    constexpr size_t STARTS_AT = (sizeof(uart::Ctx) + 3u) & ~size_t{3u};
    static_assert(STARTS_AT + sizeof(uint32_t) <= uart::KOS_UART_BLOCK_SIZE,
                  "the start count fits the ring block past the context");
#endif

#if defined(KICKOS_SIMUART_READY_LATE) && KICKOS_SIMUART_READY_LATE
    // Well past the receiver's first wait on the latch.
    constexpr std::chrono::milliseconds READY_LATE{50};
#endif

    void uart_irq_thread(void* arg)
    {
        uart::Shared* sh = &static_cast<uart::Ctx*>(arg)->sh;
#if defined(KICKOS_SIMUART_READY_WEDGE) && KICKOS_SIMUART_READY_WEDGE
        uint32_t* const starts = reinterpret_cast<uint32_t*>(static_cast<unsigned char*>(arg) + STARTS_AT);
        *starts = *starts + 1u;
        if (*starts == 1u)
        {
            kos::print("[simuart] wedge: ready never set\n");
            while (true)
            {
                kos::sleep_for(std::chrono::seconds{1});
            }
        }
#endif
#if defined(KICKOS_SIMUART_READY_LATE) && KICKOS_SIMUART_READY_LATE
        kos::sleep_for(READY_LATE);
        if (drv::ready_publish(&sh->ready) == 1)
        {
            kos::print("[simuart] ready woke its parked receiver\n");
        }
#endif
        LoopUart dev;
        dev.sh = sh;
        (void)dev.configure(115200u, 8u, KOS_UART_PARITY_NONE, 1u);
        kos::print("[simuart] UART service up (loopback over fd 1, IRQ-paced by doorbell)\n");
        kos_uart_stats_measure(&sh->stats, KOS_UART_STAT_RX_BYTES);
        uart::irq_loop(dev, sh); // parks in irq_wait; never returns
    }

    int block_init(void* blk, struct kos_driver_instance const*)
    {
        uart::Ctx* const ctx = static_cast<uart::Ctx*>(blk);
        uart::shared_init(&ctx->sh);
        // Nothing, which rings no doorbell either: on a loopback line an up line would come back
        // as a client's input.
        ctx->announce = "";
        return 0;
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;

    static_assert(drv::valid(k_desc), "the simuart descriptor is not a well-formed driver shape");
    static_assert(uart::desc_ok(k_desc), "the simuart cap positions do not match KOS_UART_CAP_*");
}

extern "C"
{

int simuart_start(struct kos_driver_instance* instance)
{
    return drv::bring_up(k_desc, instance);
}

}
