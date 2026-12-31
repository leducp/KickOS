// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The front of the Ethernet class <kickos/driver/eth.h>: the open by name, what every engine refuses the
// same way, and the two calls that copy, over the four that lend.

#include <kickos/driver/eth.h>

#include <kickos/libc/string.h>
#include <kickos/sys/errno.h>

#include "class_name.h"
#include "eth_engine.h"

#include <stdint.h>

namespace
{
    namespace engine = kickos::eth::engine;

    constexpr char CLASS_PREFIX[] = "/dev/eth";

    int32_t cfg_check(struct kos_eth_config const* cfg)
    {
        if (cfg->event.notification != 0u and __builtin_popcount(cfg->event.bits) != 1)
        {
            return -KOS_EINVAL;
        }
        if (cfg->rx_count == 0u or cfg->tx_count == 0u)
        {
            return -KOS_EINVAL;
        }
        if ((cfg->mac[0] & 1u) != 0u or cfg->promiscuous > 1u or cfg->loopback > KOS_ETH_LOOP_PHY)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // 0, or what a call on `e` with an argument that is null or not answers.
    int32_t usable(struct kos_eth const* e, bool argument)
    {
        if (e == nullptr or not argument)
        {
            return -KOS_EINVAL;
        }
        if (e->regs == 0u)
        {
            return -KOS_EBADF;
        }
        return 0;
    }

    int32_t length_check(uint32_t len)
    {
        if (len > KOS_ETH_FRAME_MAX)
        {
            return -KOS_EMSGSIZE;
        }
        if (len < KOS_ETH_FRAME_MIN)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }
}

extern "C"
{

char const* kos_eth_name(uint32_t i)
{
    return kickos::driver::front::name_at(CLASS_PREFIX, i);
}

int32_t kos_eth_open(struct kos_eth* e, char const* name, struct kos_eth_config* cfg)
{
    if (e == nullptr)
    {
        return -KOS_EINVAL;
    }
    *e = {};
    if (name == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    int32_t rc = cfg_check(cfg);
    if (rc != 0)
    {
        return rc;
    }
    kickos::driver::front::Named port;
    rc = kickos::driver::front::resolve(CLASS_PREFIX, name, &port);
    if (rc != 0)
    {
        return rc;
    }
    rc = kickos::driver::front::event_arm(cfg->event, port.device, &e->event);
    if (rc == 0 and e->event.bits == 0u)
    {
        rc = -KOS_EACCES; // the port raises an event for each thing it has nothing of
    }
    if (rc == 0)
    {
        rc = engine::open(e, port.window, name, cfg);
    }
    if (rc != 0)
    {
        *e = {};
    }
    return rc;
}

int32_t kos_eth_rx_take(struct kos_eth* e, void const** frame)
{
    int32_t const bad = usable(e, frame != nullptr);
    if (bad != 0)
    {
        return bad;
    }
    return engine::rx_take(e, frame);
}

int32_t kos_eth_rx_give(struct kos_eth* e, void const* frame)
{
    int32_t const bad = usable(e, frame != nullptr);
    if (bad != 0)
    {
        return bad;
    }
    return engine::rx_give(e, frame);
}

int32_t kos_eth_tx_take(struct kos_eth* e, void** room)
{
    int32_t const bad = usable(e, room != nullptr);
    if (bad != 0)
    {
        return bad;
    }
    return engine::tx_take(e, room);
}

int32_t kos_eth_tx_give(struct kos_eth* e, void* room, uint32_t len)
{
    int32_t bad = usable(e, room != nullptr);
    if (bad == 0 and len != 0u)
    {
        bad = length_check(len);
    }
    if (bad != 0)
    {
        return bad;
    }
    return engine::tx_give(e, room, len);
}

int32_t kos_eth_send(struct kos_eth* e, void const* frame, uint32_t len)
{
    int32_t rc = usable(e, frame != nullptr);
    if (rc == 0)
    {
        rc = length_check(len);
    }
    if (rc != 0)
    {
        return rc;
    }
    void* room = nullptr;
    rc = engine::tx_take(e, &room);
    if (rc < 0)
    {
        return rc;
    }
    memcpy(room, frame, len);
    rc = engine::tx_give(e, room, len);
    if (rc != 0)
    {
        return rc;
    }
    return static_cast<int32_t>(len);
}

int32_t kos_eth_receive(struct kos_eth* e, void* buf, uint32_t cap)
{
    int32_t const bad = usable(e, buf != nullptr or cap == 0u);
    if (bad != 0)
    {
        return bad;
    }
    void const* frame = nullptr;
    int32_t const len = engine::rx_take(e, &frame);
    if (len < 0)
    {
        return len;
    }
    uint32_t copied = static_cast<uint32_t>(len);
    if (copied > cap)
    {
        copied = cap;
    }
    if (copied != 0u)
    {
        memcpy(buf, frame, copied);
    }
    int32_t const rc = engine::rx_give(e, frame);
    if (rc != 0)
    {
        return rc;
    }
    return len;
}

int32_t kos_eth_link(struct kos_eth* e, struct kos_eth_link_state* out)
{
    int32_t const bad = usable(e, out != nullptr);
    if (bad != 0)
    {
        return bad;
    }
    return engine::link(e, out);
}

int32_t kos_eth_mac(struct kos_eth const* e, uint8_t out[KOS_ETH_ADDR_LEN])
{
    int32_t const bad = usable(e, out != nullptr);
    if (bad != 0)
    {
        return bad;
    }
    memcpy(out, e->mac, KOS_ETH_ADDR_LEN);
    return 0;
}

int32_t kos_eth_coalesce_set(struct kos_eth* e, struct kos_eth_coalesce* c)
{
    int32_t const bad = usable(e, c != nullptr);
    if (bad != 0)
    {
        return bad;
    }
    return engine::coalesce_set(e, c);
}

int32_t kos_eth_coalesce_get(struct kos_eth const* e, struct kos_eth_coalesce* out)
{
    int32_t const bad = usable(e, out != nullptr);
    if (bad != 0)
    {
        return bad;
    }
    *out = e->coalesce;
    return 0;
}

int32_t kos_eth_close(struct kos_eth* e)
{
    if (e == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (e->regs == 0u)
    {
        return 0;
    }
    int32_t const rc = engine::close(e);
    if (rc == 0)
    {
        *e = {};
    }
    return rc;
}
}
