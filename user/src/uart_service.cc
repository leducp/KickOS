// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Buffered-UART service over the raw UART class. The contract for each function is stated at
// its declaration in <kickos/sys/uart_service.h>; the request bodies are the shared ones of
// <kickos/sys/console_service.h>, and the bodies that call the raw UART class are in
// uart_service_dev.cc.

#include <kickos/sys/uart_service.h>

namespace kickos::uart
{

void shared_init(Shared* s)
{
    console::shared_init<Transport>(s);
}

int ctx_init(Ctx* ctx, struct kos_driver_instance const* in, uint32_t fallback_baud,
             char const* announce)
{
    shared_init(&ctx->sh);
    ctx->window = in->window;
    ctx->device = in->device;
    ctx->announce = announce;
    ctx->ucfg.stats = &ctx->sh.stats;
    ctx->ucfg.baud = fallback_baud;
    ctx->ucfg.data_bits = 8;
    ctx->ucfg.parity = KOS_UART_PARITY_NONE;
    ctx->ucfg.stop_bits = 1;
    ctx->ucfg.rsv = 0;
    ctx->ucfg.line_index = 0;
    if (in->line_count != 0u)
    {
        ctx->ucfg.line_index = in->lines[0].index;
    }
    return 0;
}

void announce(Shared* sh, char const* s)
{
    uint32_t n = 0;
    while (s[n] != '\0')
    {
        n++;
    }
    if (n == 0u)
    {
        return;
    }
    (void)console::write_console(&sh->tx, &sh->stats, reinterpret_cast<uint8_t const*>(s), n,
                                 KOS_UART_F_NONBLOCK);
}

int32_t flush(Shared* sh)
{
    if (console::flush(&sh->tx, nullptr) != 0u)
    {
        return -KOS_EBUSY;
    }
    uint32_t const req = sh->flush_req + 1u;
    sh->flush_req = req;
    for (uint32_t i = 0; i < console::KOS_CONSOLE_FLUSH_MAX; i++)
    {
        if (sh->flush_ack == req)
        {
            return 0;
        }
        (void)kos_notify(KOS_UART_CAP_DOORBELL);
        kos::sleep_for(console::KOS_CONSOLE_FLUSH_SLEEP);
    }
    if (sh->flush_ack == req)
    {
        return 0;
    }
    return -KOS_EBUSY;
}

void console_thread(void* arg)
{
    Ctx* const ctx = static_cast<Ctx*>(arg);
    announce(&ctx->sh, ctx->announce);
    (void)console::console_serve_loop<Transport>(&ctx->sh);
    // Not the entry thread: its exit would end it alone and leave the task alive.
    driver::trap();
}

}
