// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A driver of a virtio block device over virtio-mmio (VIRTIO 1.2, 4.2.2, 2.7 and 5.2) that is killed
// with a read under way: `arm` asks for one, which the device answers a period later, and makes no
// other call to it. `look` reads its DMA memory alone. Both stop the device before they ask for that
// memory.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

#include "report.h"

namespace
{
    constexpr uint32_t MAGIC = 0x74726976u;
    constexpr uint32_t DEVICE_BLOCK = 2u;
    constexpr uint32_t SLOT_BYTES = 0x200u;
    constexpr uint32_t REG_MAGIC = 0x000u / 4u;
    constexpr uint32_t REG_DEVICE_ID = 0x008u / 4u;
    constexpr uint32_t REG_DRIVER_FEATURES = 0x020u / 4u;
    constexpr uint32_t REG_DRIVER_FEATURES_SEL = 0x024u / 4u;
    constexpr uint32_t REG_QUEUE_SEL = 0x030u / 4u;
    constexpr uint32_t REG_QUEUE_NUM = 0x038u / 4u;
    constexpr uint32_t REG_QUEUE_READY = 0x044u / 4u;
    constexpr uint32_t REG_QUEUE_NOTIFY = 0x050u / 4u;
    constexpr uint32_t REG_INTERRUPT_STATUS = 0x060u / 4u;
    constexpr uint32_t REG_STATUS = 0x070u / 4u;
    constexpr uint32_t REG_QUEUE_DESC = 0x080u / 4u;
    constexpr uint32_t REG_QUEUE_DRIVER = 0x090u / 4u;
    constexpr uint32_t REG_QUEUE_DEVICE = 0x0A0u / 4u;

    constexpr uint32_t STATUS_ACKNOWLEDGE = 1u;
    constexpr uint32_t STATUS_DRIVER = 2u;
    constexpr uint32_t STATUS_DRIVER_OK = 4u;
    constexpr uint32_t STATUS_FEATURES_OK = 8u;
    constexpr uint32_t FEATURE_VERSION_1_HIGH = 1u; // bit 32
    constexpr uint16_t DESC_NEXT = 1u;
    constexpr uint16_t DESC_WRITE = 2u;
    constexpr uint32_t REQUEST_IN = 0u;

    constexpr uint16_t QUEUE = 8u;
    constexpr uint32_t DATA_BYTES = 4096u;

    struct Desc
    {
        uint64_t addr;
        uint32_t len;
        uint16_t flags;
        uint16_t next;
    };

    struct Rings
    {
        alignas(16) Desc desc[QUEUE];
        struct
        {
            uint16_t flags;
            uint16_t idx;
            uint16_t ring[QUEUE];
        } avail;
        alignas(4) struct
        {
            uint16_t flags;
            uint16_t idx;
            struct
            {
                uint32_t id;
                uint32_t len;
            } ring[QUEUE];
        } used;
        struct
        {
            uint32_t type;
            uint32_t reserved;
            uint64_t sector;
        } request;
        uint8_t status;
    };

    // The block device among the transports of the window, or null.
    volatile uint32_t* find(kos_window const& w)
    {
        for (uint32_t at = 0; at < w.size; at += SLOT_BYTES)
        {
            volatile uint32_t* const r = reinterpret_cast<volatile uint32_t*>(reinterpret_cast<uintptr_t>(w.address) + at);
            if (r[REG_MAGIC] == MAGIC and r[REG_DEVICE_ID] == DEVICE_BLOCK)
            {
                return r;
            }
        }
        return nullptr;
    }

    void address(volatile uint32_t* r, uint32_t reg, uint64_t at)
    {
        r[reg] = static_cast<uint32_t>(at);
        r[reg + 1u] = static_cast<uint32_t>(at >> 32);
    }

    void queue_up(volatile uint32_t* r, uint64_t rings)
    {
        r[REG_STATUS] = STATUS_ACKNOWLEDGE;
        r[REG_STATUS] = STATUS_ACKNOWLEDGE | STATUS_DRIVER;
        r[REG_DRIVER_FEATURES_SEL] = 1u;
        r[REG_DRIVER_FEATURES] = FEATURE_VERSION_1_HIGH;
        r[REG_DRIVER_FEATURES_SEL] = 0u;
        r[REG_DRIVER_FEATURES] = 0u;
        r[REG_STATUS] = STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_FEATURES_OK;
        r[REG_QUEUE_SEL] = 0u;
        r[REG_QUEUE_NUM] = QUEUE;
        address(r, REG_QUEUE_DESC, rings + offsetof(Rings, desc));
        address(r, REG_QUEUE_DRIVER, rings + offsetof(Rings, avail));
        address(r, REG_QUEUE_DEVICE, rings + offsetof(Rings, used));
        r[REG_QUEUE_READY] = 1u;
        r[REG_STATUS] = STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_FEATURES_OK | STATUS_DRIVER_OK;
    }

    void describe(volatile Rings* q, uint16_t k, uint64_t at, uint32_t len, uint16_t flags)
    {
        q->desc[k].addr = at;
        q->desc[k].len = len;
        q->desc[k].flags = flags;
        q->desc[k].next = static_cast<uint16_t>(k + 1u);
    }

    // One read of the device's first sectors into `data`.
    void ask(volatile uint32_t* r, volatile Rings* q, uint64_t rings, uint64_t data)
    {
        q->request.type = REQUEST_IN;
        describe(q, 0u, rings + offsetof(Rings, request), sizeof(q->request), DESC_NEXT);
        describe(q, 1u, data, DATA_BYTES, DESC_NEXT | DESC_WRITE);
        describe(q, 2u, rings + offsetof(Rings, status), 1u, DESC_WRITE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        q->avail.idx = 1u;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        r[REG_QUEUE_NOTIFY] = 0u;
    }

    int run(dmawit::Report* report, bool arm)
    {
        kos_window w = {};
        int rc = kos_window_get(dmawit::DEVICE_PLACE, &w);
        if (rc != 0)
        {
            return rc;
        }
        volatile uint32_t* const r = find(w);
        if (r == nullptr)
        {
            return -KOS_ENXIO;
        }
        report->late = r[REG_INTERRUPT_STATUS] & 1u;
        r[REG_STATUS] = 0u;

        kos_dma_block block = {};
        rc = kos_dma_get(dmawit::DEVICE_PLACE, sizeof(Rings), &block);
        if (rc != 0)
        {
            return rc;
        }
        report->device = block.device;
        report->size = block.size;
        for (size_t i = 0; i < block.size; i++)
        {
            if (static_cast<volatile uint8_t const*>(block.at)[i] != 0u)
            {
                report->dirty = report->dirty + 1u;
            }
        }
        if (not arm)
        {
            // For the next task to find cleared.
            for (size_t i = 0; i < block.size; i++)
            {
                static_cast<volatile uint8_t*>(block.at)[i] = 0xA5u;
            }
            return 0;
        }

        volatile Rings* const q = static_cast<volatile Rings*>(block.at);
        queue_up(r, block.device);
        report->asked_ns = kos_monotonic_now().ns;
        // Halfway into the block: were its frames free, the small pieces the next task's image and page
        // tables take would leave this one for its pattern.
        ask(r, q, block.device, block.device + block.size / 2u);
        if (q->used.idx != 0u)
        {
            return -KOS_EALREADY;
        }
        return 0;
    }
}

int main(int argc, char** argv)
{
    kos_window w = {};
    if (kos_window_get(dmawit::DEVICE_PLACE + 1u, &w) != 0)
    {
        return 2;
    }
    dmawit::Report* const report = dmawit::report_of(w.address);
    report->rc = run(report, argc > 1 and argv[1][0] == 'a');
    dmawit::finish(report);
    while (true)
    {
        kos::sleep_for(std::chrono::seconds{60});
    }
}
