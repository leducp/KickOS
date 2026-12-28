// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A UART with no hardware: what is sent comes back, LOAD bytes at a time, one load each millisecond as a
// transmit interrupt would pace it. A byte received while the ring is full waits on the wire. A zero
// byte is sent and never comes back, and the byte END ends the driver.

#include <kickos/driver/declared/loopuart.h>

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart_service.h>

#include <stdint.h>

namespace drv = kickos::driver;
namespace uart = kickos::uart;

namespace
{
    constexpr uint32_t LOAD = 32u;
    constexpr uint8_t END = 0x18u;

    struct LoopUart
    {
        uart::Shared* sh;

        void service_irq()
        {
            uint8_t b = 0u;
            for (uint32_t i = 0; i < LOAD and kos_byte_ring_peek(&sh->tx, &b, 1u) == 1u; i++)
            {
                if (b == END)
                {
                    kos_exit(1);
                }
                if (b == 0u)
                {
                    kos_byte_ring_drop(&sh->tx, 1u);
                    continue;
                }
                if (kos_byte_ring_push(&sh->rx, &b, 1u) == 0u)
                {
                    return;
                }
                kos_byte_ring_drop(&sh->tx, 1u);
                kos_counter_increment(&sh->stats.rx_bytes, 1u);
            }
        }
    };

    int irq_wait(LoopUart& dev)
    {
        if (kos_byte_ring_used(&dev.sh->tx) == 0u)
        {
            return kos::notify_wait(uart::KOS_UART_ACCEPT);
        }
        int const rc = kos_notify_wait(uart::KOS_UART_ACCEPT, kos::after(std::chrono::milliseconds{1}), nullptr);
        if (rc == -KOS_ETIMEDOUT)
        {
            return 0;
        }
        return rc;
    }

    void irq_entry(void* arg)
    {
        uart::Shared* const sh = &static_cast<uart::Ctx*>(arg)->sh;
        LoopUart dev{sh};
        sh->rate = static_cast<int32_t>(sh->ucfg.baud);
        kos_uart_stats_measure(&sh->stats, KOS_UART_STAT_RX_BYTES);
        uart::irq_loop(dev, sh);
    }

    int block_init(void* blk, struct kos_driver_instance const* in)
    {
        return uart::ctx_init(static_cast<uart::Ctx*>(blk), in, uart::KOS_UART_DEFAULT_BAUD, nullptr);
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;
}

extern "C" int loopuart_start(struct kos_driver_start const* start)
{
    return drv::bring_up<k_desc>(start);
}
