// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DEVICE-TOUCHING bodies of the UART services. Every function here calls the raw
// UART class, whose implementation the LINK chooses, so folding them into uart_service.cc
// would make the ring side undefined on a board with no UART backend. The contract for each
// is stated at its declaration in <kickos/sys/uart_service.h>.

#include <kickos/sys/uart_service.h>

namespace kickos::uart
{

void irq_pass(struct kos_uart* dev, Shared* sh)
{
    uint8_t seg[KOS_UART_IRQ_SEG];

    uint32_t const got = static_cast<uint32_t>(kos_uart_read(dev, seg, KOS_UART_IRQ_SEG));
    uint32_t const kept = kos_byte_ring_push(&sh->rx, seg, got);
    kos_counter_increment(&sh->stats.rx_dropped, got - kept);

    // kos_uart_write disarms the TX source on a call it accepted whole, so a drain that
    // stopped after a full segment would leave the device disarmed with the ring still
    // loaded and nothing to wake it. The have == 0 call is what disarms.
    //
    // Peek then drop, never pop then write: the device may take fewer bytes than it was
    // offered and a popped byte it refused has nowhere to go back to.
    while (true)
    {
        uint32_t const have = kos_byte_ring_peek(&sh->tx, seg, KOS_UART_IRQ_SEG);
        uint32_t const took = static_cast<uint32_t>(kos_uart_write(dev, seg, have));
        kos_byte_ring_drop(&sh->tx, took);
        if (took < have)
        {
            break;
        }
        if (have < KOS_UART_IRQ_SEG)
        {
            break;
        }
    }
}

void dev_shutdown(struct kos_uart* dev)
{
    (void)kos_uart_flush(dev);
    (void)kos_uart_close(dev);
}

int32_t dev_drained(struct kos_uart* dev)
{
    return kos_uart_drained(dev);
}

int32_t dev_configure(struct kos_uart* dev, Shared* sh)
{
    uint16_t const window = dev->window;
    if (kos_uart_close(dev) != 0)
    {
        driver::trap();
    }
    int32_t const rate = kos_uart_open_window(dev, window, sh->device, &sh->ask);
    if (rate >= 0)
    {
        sh->ucfg = sh->ask;
        sh->rate = rate;
        return rate;
    }
    int32_t const back = kos_uart_open_window(dev, window, sh->device, &sh->ucfg);
    if (back < 0)
    {
        driver::trap();
    }
    sh->rate = back;
    return rate;
}

}
