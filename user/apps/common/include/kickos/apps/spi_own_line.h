// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The bus config of a task that drives its SPI controller itself: the line its composition names
// `irq`, raised on a notification of its own.

#ifndef KICKOS_APPS_SPI_OWN_LINE_H
#define KICKOS_APPS_SPI_OWN_LINE_H

#include <kickos/driver/spi.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

namespace kickos::apps
{
    // 0, or the refusal.
    inline int32_t spi_own_line(struct kos_spi_bus_config* out)
    {
        kos_line_t const line = kos_grant_irq("irq");
        if (line.cap == KOS_CAP_NONE)
        {
            return -KOS_EACCES;
        }
        kos_cap_t note = KOS_CAP_NONE;
        int rc = kos_notify_create(&note);
        if (rc == 0)
        {
            rc = kos_notify_bind(note);
        }
        if (rc == 0)
        {
            rc = kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, line.cap, note, nullptr);
        }
        out->irq = line.cap;
        out->notify = note;
        out->notify_bit = 0u;
        out->irq_index = line.index;
        return rc;
    }
}

#endif
