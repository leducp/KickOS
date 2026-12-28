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
    console::events_init(&ctx->sh.events, in);
    ctx->window = in->window;
    ctx->console = in->console != 0u;
    ctx->announce = announce;
    ctx->sh.device = in->device;
    struct kos_uart_config& ucfg = ctx->sh.ucfg;
    ucfg.stats = &ctx->sh.stats;
    ucfg.baud = fallback_baud;
    ucfg.data_bits = 8;
    ucfg.parity = KOS_UART_PARITY_NONE;
    ucfg.stop_bits = 1;
    ucfg.rsv = 0;
    ucfg.line_index = 0;
    if (in->line_count != 0u)
    {
        ucfg.line_index = in->lines[0].index;
    }
    if (not ctx->console)
    {
        ctx->announce = nullptr;
        if (fallback_baud == 0u)
        {
            ucfg.baud = KOS_UART_DEFAULT_BAUD;
        }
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

namespace
{
    // KOS_WORD_WAITERS stays clear: the number comes back in flush_tested, a word the kernel waits on
    // and whose bit 31 a wake clears.
    uint32_t flush_raise(Shared* sh)
    {
        uint32_t const req = (sh->flush_req + 1u) & ~KOS_WORD_WAITERS;
        sh->flush_req = req;
        return req;
    }
}

int32_t flush(Shared* sh)
{
    if (console::flush(&sh->tx, nullptr) != 0u)
    {
        return -KOS_EBUSY;
    }
    uint32_t const req = flush_raise(sh);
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

int32_t drained(Shared* sh)
{
    if (kos_byte_ring_used(&sh->tx) != 0u)
    {
        return -KOS_EBUSY;
    }
    uint32_t const req = flush_raise(sh);
    (void)kos_notify(KOS_UART_CAP_DOORBELL);
    uint32_t tested = sh->flush_tested.load();
    while (tested != req)
    {
        (void)kos_word_wait(reinterpret_cast<uint32_t*>(&sh->flush_tested), tested, KOS_NEVER);
        tested = sh->flush_tested.load();
    }
    if (sh->flush_ack == req)
    {
        return 0;
    }
    return -KOS_EBUSY;
}

int32_t configure(Shared* sh, struct kos_uart_req const& req, bool granted)
{
    sh->ask = sh->ucfg;
    if (req.baud != 0u)
    {
        sh->ask.baud = req.baud;
    }
    sh->ask.data_bits = req.data_bits;
    sh->ask.parity = req.parity;
    sh->ask.stop_bits = req.stop_bits;
    sh->ask.rsv = req.rsv;
    int32_t const bad = kos_uart_cfg_check(&sh->ask);
    if (bad != 0)
    {
        return bad;
    }
    bool const same_rate = sh->ask.baud == sh->ucfg.baud or sh->ask.baud == static_cast<uint32_t>(sh->rate);
    if (same_rate and sh->ask.data_bits == sh->ucfg.data_bits and sh->ask.parity == sh->ucfg.parity
        and sh->ask.stop_bits == sh->ucfg.stop_bits)
    {
        return sh->rate;
    }
    if (not granted)
    {
        return -KOS_EACCES;
    }
    int32_t const left = flush(sh);
    if (left != 0)
    {
        return left;
    }
    uint32_t const before = sh->configure_ack.load();
    sh->configure_req.store(before + 1u);
    (void)kos_notify(KOS_UART_CAP_DOORBELL);
    while (sh->configure_ack.load() == before)
    {
        (void)kos_word_wait(reinterpret_cast<uint32_t*>(&sh->configure_ack), before, KOS_NEVER);
    }
    if (sh->configured >= 0)
    {
        kos_byte_ring_drop(&sh->rx, sh->rx_stale);
    }
    return sh->configured;
}

void console_thread(void* arg)
{
    Ctx* const ctx = static_cast<Ctx*>(arg);
    if (ctx->announce != nullptr)
    {
        announce(&ctx->sh, ctx->announce);
    }
    (void)console::console_serve_loop<Transport>(&ctx->sh, ctx->console);
    // Not the entry thread: its exit would end it alone and leave the task alive.
    driver::trap();
}

}
