// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an app on a node of an AMP partition holds, and how it names it.
//
// The partition states its crossings ONCE, in CONFIG_KICKOS_AMP_PORTS, as node:port pairs.
// Every node's image reads that same list and derives BOTH of its own sets from its own
// index: an entry naming this node is a port bound to a local endpoint this app receives on,
// an entry naming another node is a far endpoint this app calls. Node 0 and node 1 read the
// same string and get opposite roles.
//
// The kernel seats those capabilities into root before its first instruction, in list order,
// so an entry's POSITION in the list is its handle in ROOT'S table. Only the init uses
// KOS_AMP_PORT_CAP and kos_amp_port as capabilities; a composed task holds the crossings its
// composition names at slots of its own, and asks kos_amp_port only whether the partition names
// one. Nothing below is a syscall: every value here is decided at build time.
//
// A crossing the partition does not name has no capability: kos_amp_port answers KOS_CAP_NONE,
// which every send, call and receive refuses with -KOS_EBADF.
//
// A NODE THAT SERVES MUST NOT RETURN FROM main. Returning ends that node's kernel
// (<kickos/sys/init.h>). The other nodes run on, and every call to it fails with -KOS_EPIPE until the
// chip resets. A node that only calls may return as any app does.

#ifndef KICKOS_AMP_H
#define KICKOS_AMP_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/config/amp_ports.h>
#include <kickos/sys/abi.h>
#include <kickos/sys/cap_index.h>

// Crossings the partition names, over the whole partition and not just this node's share.
#define KOS_AMP_PORT_COUNT KICKOS_AMP_PORT_COUNT

// This image's own node index.
#define KOS_AMP_SELF_NODE KICKOS_AMP_SELF_NODE

// The partition's user share: the top of the region every node writes, which the kernel seats
// in root as a reservation on every node before root's first instruction, at this address on
// each. Root maps it as it maps a block it reserved: a memory window it hands a child names any
// part of it on whole granules, a part granule refused with -KOS_EINVAL on a translating node,
// and kos_mem_self_grant on a translating node maps the WHOLE share whatever part it names, as
// it does any reservation. No other task can name it. A size of zero: the partition states
// none.
#define KOS_AMP_SHARE_BASE ((uintptr_t)KICKOS_AMP_USER_SHARE_ADDR)
#define KOS_AMP_SHARE_SIZE ((size_t)KICKOS_AMP_USER_SHARE_SIZE)

// The share's one memory type, which every mapping of it carries: a window or a self-grant
// asking the other is refused with -KOS_EBUSY. The flags below are what each must pass. The build
// derives it from the chip file: uncached where the nodes' cores are not coherent.
//
// Between nodes, use loads, stores and fences alone. A read-modify-write on the share, a C11
// atomic_fetch_add or a compare and exchange, is not atomic against another node.
#define KOS_AMP_SHARE_UNCACHED KICKOS_AMP_WINDOW_UNCACHED
#if KICKOS_AMP_WINDOW_UNCACHED
#define KOS_AMP_SHARE_MEM_FLAGS KOS_MEM_NOCACHE
#define KOS_AMP_SHARE_WINDOW_FLAGS KOS_WINDOW_UNCACHED
#else
#define KOS_AMP_SHARE_MEM_FLAGS 0u
#define KOS_AMP_SHARE_WINDOW_FLAGS 0u
#endif

#if KICKOS_AMP_PORT_COUNT > 0

#ifdef __cplusplus
extern "C"
{
#endif

// Where entry `i` of the list was seated in root's table. The kernel's seating is the first
// dynamic install into root's run and it runs in list order; it panics at boot rather than let
// either stop being true.
#define KOS_AMP_PORT_CAP(i) ((kos_cap_t)(KOS_CAP_FIRST_DYNAMIC + (i)))

// Entry `i` of the list. Out of range answers KOS_AMP_NO_ENTRY.
#define KOS_AMP_NO_ENTRY 0xFFFFFFFFu

static inline uint32_t kos_amp_entry_node(uint32_t i)
{
    static const uint8_t k_node[KOS_AMP_PORT_COUNT] = {KICKOS_AMP_PORT_NODE_LIST};
    if (i >= KOS_AMP_PORT_COUNT)
    {
        return KOS_AMP_NO_ENTRY;
    }
    return k_node[i];
}

static inline uint32_t kos_amp_entry_port(uint32_t i)
{
    static const uint8_t k_port[KOS_AMP_PORT_COUNT] = {KICKOS_AMP_PORT_PORT_LIST};
    if (i >= KOS_AMP_PORT_COUNT)
    {
        return KOS_AMP_NO_ENTRY;
    }
    return k_port[i];
}

// Root's capability for `port` of `node`, or KOS_CAP_NONE where the partition names no such
// crossing.
//
// A LOCAL entry answers an endpoint to RECEIVE on (kos_reply_recv with KOS_REPLY_NONE); a far
// entry answers one to CALL (kos_send / kos_call). kos_amp_port_is_local says which, and a caller
// that does not care need not ask.
static inline kos_cap_t kos_amp_port(uint32_t node, uint32_t port)
{
    static const uint8_t k_node[KOS_AMP_PORT_COUNT] = {KICKOS_AMP_PORT_NODE_LIST};
    static const uint8_t k_port[KOS_AMP_PORT_COUNT] = {KICKOS_AMP_PORT_PORT_LIST};
    uint32_t i;
    for (i = 0; i < KOS_AMP_PORT_COUNT; i++)
    {
        if (k_node[i] == node)
        {
            if (k_port[i] == port)
            {
                return KOS_AMP_PORT_CAP(i);
            }
        }
    }
    return KOS_CAP_NONE;
}

// 1 where `port` of `node` is served BY THIS IMAGE, so its capability is a local endpoint to
// receive on; 0 where it is a far endpoint to call, and 0 for a crossing the partition does
// not name at all. Ask kos_amp_port first: KOS_CAP_NONE is the only answer that means absent.
static inline int kos_amp_port_is_local(uint32_t node, uint32_t port)
{
    if (node != KOS_AMP_SELF_NODE)
    {
        return 0;
    }
    if (kos_amp_port(node, port) == KOS_CAP_NONE)
    {
        return 0;
    }
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif

#endif
