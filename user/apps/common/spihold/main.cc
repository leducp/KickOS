// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a transaction on a served SPI bus survives: its holder's death, its deadline, its misuse, a client
// that sends in the holder's place, and the death of the service. Before it, that each client
// is clocked at its own rate.

#include "spihold.h"

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>

#include <stdlib.h>

namespace
{
    using spihold::in_ms;
    using spihold::MS;
    using spihold::transfer;

    int g_fails = 0;
    int g_arms = 0;
    struct kos_spi_bus g_bus = {};
    struct kos_spi_device g_device = {};
    struct kos_spi_device g_other = {};

    void verdict(char const* what, bool ok, int32_t got)
    {
        char const* word = "ok -";
        if (not ok)
        {
            word = "ERROR:";
            g_fails++;
        }
        g_arms++;
        char m[112];
        ksnprintf(m, sizeof(m), "[spihold] %s %s (%d)\n", word, what, static_cast<int>(got));
        kos::print(m);
    }

    void equal(char const* what, int32_t got, int32_t want)
    {
        verdict(what, got == want, got);
    }

    void order(uint32_t what)
    {
        int32_t const rc = kos_send(kickos::apps::endpoint("/svc/rival"), &what, sizeof(what), in_ms(900));
        if (rc != static_cast<int32_t>(sizeof(what)))
        {
            verdict("the rival takes its order", false, rc);
        }
    }

    // Waits for the rival to be done.
    struct spihold::Outcome outcome()
    {
        union
        {
            uint32_t order;
            struct spihold::Outcome got;
        } msg = {};
        msg.order = spihold::RESULT;
        int32_t const rc =
            kos_call(kickos::apps::endpoint("/svc/rival"), &msg, sizeof(msg.order), sizeof(msg), KOS_NEVER);
        if (rc != static_cast<int32_t>(sizeof(msg.got)))
        {
            verdict("the rival's answer", false, rc);
        }
        return msg.got;
    }

    // `at` is from `from` on and less than `within` ms after it.
    void just_after(char const* what, int64_t at, int64_t from, int64_t within = 50)
    {
        verdict(what, at >= from and at < from + within * MS, static_cast<int32_t>((at - from) / 1000));
    }

    constexpr int32_t ONE = sizeof(struct spihold::Answer); // the bytes of one transfer

    void shared()
    {
        equal("a transfer at main's rate", transfer(&g_device), ONE);
        order(spihold::ALONE);
        equal("the rival's, at its own", outcome().rc, ONE);
        equal("main's again", transfer(&g_device), ONE);
        equal("the other handle of main, at a third", transfer(&g_other), ONE);
    }

    void misuse()
    {
        equal("an end with no begin", kos_spi_end(&g_device), -KOS_EPERM);
        equal("begin", kos_spi_begin(&g_device, in_ms(500)), 0);
        equal("a first transfer", transfer(&g_device), ONE);
        equal("a second begin", kos_spi_begin(&g_device, in_ms(500)), -KOS_EDEADLK);
        equal("a transfer to another device", transfer(&g_other), -KOS_EBUSY);
        struct kos_spi_device d = {};
        equal("a device open", spihold::open(&g_bus, &d, spihold::MAIN_HZ), -KOS_EBUSY);
        equal("a bus close", kos_spi_bus_close(&g_bus), -KOS_EBUSY);
        equal("a second transfer under the same chip select", transfer(&g_device), 2 * ONE);
        equal("end", kos_spi_end(&g_device), 0);
        equal("a transfer after it, under its own", transfer(&g_other), ONE);
        equal("no deadline", kos_spi_begin(&g_device, KOS_NEVER), -KOS_EINVAL);
    }

    void waits_for_the_end()
    {
        equal("begin", kos_spi_begin(&g_device, in_ms(500)), 0);
        equal("a transfer", transfer(&g_device), ONE);
        order(spihold::TAKE);
        kos_sleep_for(kos_ms(60));
        equal("one with a client above main waiting", transfer(&g_device), 2 * ONE);
        int64_t const ended = kos_monotonic_now().ns;
        equal("end", kos_spi_end(&g_device), 0);
        struct spihold::Outcome const rival = outcome();
        equal("the waiting client's transaction", rival.rc, 0);
        just_after("it had the bus after the end", rival.at, ended);
    }

    void deadline_between_transfers()
    {
        kos_monotonic_t const until = in_ms(80);
        equal("begin", kos_spi_begin(&g_device, until), 0);
        equal("a transfer in time", transfer(&g_device), ONE);
        order(spihold::TAKE);
        struct spihold::Outcome const rival = outcome();
        equal("the waiting client's transaction", rival.rc, 0);
        just_after("it had the bus at the deadline", rival.at, until.ns);
        equal("a transfer past the deadline", transfer(&g_device), -KOS_ETIMEDOUT);
        equal("another", transfer(&g_device), -KOS_ETIMEDOUT);
        equal("an end past the deadline", kos_spi_end(&g_device), -KOS_ETIMEDOUT);
        equal("a transfer after it", transfer(&g_device), ONE);
        equal("begin", kos_spi_begin(&g_device, in_ms(20)), 0);
        kos_sleep_for(kos_ms(30));
        equal("an end past the deadline, with no transfer", kos_spi_end(&g_device), -KOS_ETIMEDOUT);
    }

    void deadline_in_a_transfer()
    {
        equal("a long transfer", transfer(&g_device, spihold::LONG), ONE);
        kos_monotonic_t const until = in_ms(50);
        equal("begin", kos_spi_begin(&g_device, until), 0);
        order(spihold::TAKE);
        equal("a transfer that runs over the deadline", transfer(&g_device, spihold::LONG), -KOS_ETIMEDOUT);
        just_after("answered at the deadline", kos_monotonic_now().ns, until.ns);
        struct spihold::Outcome const rival = outcome();
        equal("the waiting client's transaction", rival.rc, 0);
        just_after("it had the bus at the deadline", rival.at, until.ns);
        equal("the rest of the transaction", transfer(&g_device), -KOS_ETIMEDOUT);
        equal("its end", kos_spi_end(&g_device), -KOS_ETIMEDOUT);
        equal("a transfer after it", transfer(&g_device), ONE);
    }

    // The deadline is the transfer's own.
    void deadline_of_a_transfer()
    {
        kos_monotonic_t until = in_ms(50);
        equal("a long transfer alone", transfer(&g_device, spihold::LONG, until), -KOS_ETIMEDOUT);
        just_after("answered at its deadline", kos_monotonic_now().ns, until.ns);
        equal("the next one", transfer(&g_device), ONE);
        just_after("had the bus at once", kos_monotonic_now().ns, until.ns);

        kos_monotonic_t const whole = in_ms(500);
        equal("begin", kos_spi_begin(&g_device, whole), 0);
        order(spihold::TAKE);
        until = in_ms(50);
        equal("a long transfer inside", transfer(&g_device, spihold::LONG, until), -KOS_ETIMEDOUT);
        struct spihold::Outcome const rival = outcome();
        equal("the waiting client's transaction", rival.rc, 0);
        just_after("it had the bus at the deadline of that transfer", rival.at, until.ns);
        equal("the rest of the transaction", transfer(&g_device), -KOS_ETIMEDOUT);
        equal("its end", kos_spi_end(&g_device), -KOS_ETIMEDOUT);
    }

    void limits()
    {
        static uint8_t big[KOS_SPI_SERVED_LEN_MAX + 1] = {};
        equal("a transfer with no deadline", transfer(&g_device, 0u, KOS_NEVER), -KOS_EINVAL);
        equal("one with a deadline too far out",
              transfer(&g_device, 0u, in_ms(KOS_SPI_SERVED_DEADLINE_MAX_MS + 100)), -KOS_EINVAL);
        equal("a byte too many", kos_spi_transfer(&g_device, big, big, sizeof(big), in_ms(900)), -KOS_EMSGSIZE);
        equal("the longest", kos_spi_transfer(&g_device, big, big, sizeof(big) - 1u, in_ms(900)), 0);
        equal("begin", kos_spi_begin(&g_device, in_ms(500)), 0);
        equal("a transfer inside with no deadline of its own", transfer(&g_device, 0u, KOS_NEVER), ONE);
        equal("end", kos_spi_end(&g_device), 0);
    }

    void names()
    {
        uint8_t cs = 0u;
        equal("a chip select by its name", kos_spi_cs_find(&g_bus, "given", &cs), 0);
        equal("its number", cs, KOS_SPI_CS_NONE);
        equal("one not given to main", kos_spi_cs_find(&g_bus, "kept", &cs), -KOS_EACCES);
        equal("a name the board does not have", kos_spi_cs_find(&g_bus, "lost", &cs), -KOS_ENOENT);
        equal("no number", cs, KOS_SPI_CS_NONE);
    }

    void controller_stops_in_a_transfer()
    {
        equal("a transfer whose controller stops", transfer(&g_device, spihold::STALL), -KOS_EIO);
        kos_monotonic_t const until = in_ms(300);
        equal("begin", kos_spi_begin(&g_device, until), 0);
        order(spihold::TAKE);
        equal("one inside", transfer(&g_device, spihold::STALL), -KOS_EIO);
        struct spihold::Outcome const rival = outcome();
        equal("the waiting client's transaction", rival.rc, 0);
        verdict("before the deadline", rival.at < until.ns, static_cast<int32_t>((until.ns - rival.at) / 1000));
        equal("the rest of the transaction", transfer(&g_device), -KOS_EIO);
        equal("its end", kos_spi_end(&g_device), -KOS_EIO);
    }

    void intruder()
    {
        equal("begin", kos_spi_begin(&g_device, in_ms(500)), 0);
        order(spihold::INTRUDE);
        equal("a transfer in the holder's place", outcome().rc, -KOS_EPERM);
        equal("the holder's own", transfer(&g_device), ONE);
        equal("end", kos_spi_end(&g_device), 0);
        order(spihold::INTRUDE);
        equal("one with nobody holding", outcome().rc, -KOS_ETIMEDOUT);
        equal("a transfer after it", transfer(&g_device), ONE);
    }

    // What the victim answered.
    struct spihold::Outcome victim(uint32_t fate)
    {
        union
        {
            uint32_t fate;
            struct spihold::Outcome got;
        } msg = {};
        msg.fate = fate;
        int32_t const rc =
            kos_call(kickos::apps::endpoint("/svc/victim"), &msg, sizeof(msg.fate), sizeof(msg), KOS_NEVER);
        if (rc != static_cast<int32_t>(sizeof(msg.got)))
        {
            verdict("the victim's answer", false, rc);
        }
        return msg.got;
    }

    void holder_dies()
    {
        int64_t const asked = kos_monotonic_now().ns;
        equal("the victim holds the bus and dies", victim(spihold::HOLDING).rc, ONE);
        equal("begin", kos_spi_begin(&g_device, in_ms(900)), 0);
        just_after("the bus was free at the victim's deadline", kos_monotonic_now().ns,
                   asked + spihold::VICTIM_MS * MS);
        equal("a transfer", transfer(&g_device), ONE);
        equal("end", kos_spi_end(&g_device), 0);
    }

    // Its new instance has the badge of the old one, whose transaction still runs.
    void holder_restarts()
    {
        int64_t const asked = kos_monotonic_now().ns;
        equal("the victim holds the bus and dies", victim(spihold::HOLDING).rc, ONE);
        struct spihold::Outcome const again = victim(spihold::LIVING);
        equal("its next instance has a transaction of its own", again.rc, ONE);
        just_after("from the deadline of the old one", again.at, asked + spihold::VICTIM_MS * MS);
        equal("a transfer after it", transfer(&g_device), ONE);
    }

    void holder_dies_queued()
    {
        equal("the victim holds the bus and the service dies", victim(spihold::QUEUED).rc, ONE);
        kos_sleep_for(kos_ms(120));
        equal("begin, the victim dead with a transfer queued", kos_spi_begin(&g_device, in_ms(100)), 0);
        equal("a transfer", transfer(&g_device), ONE);
        equal("a second one", transfer(&g_device), 2 * ONE);
        equal("end", kos_spi_end(&g_device), 0);
    }

    void holder_dies_beginning()
    {
        int64_t const asked = kos_monotonic_now().ns;
        equal("the victim begins and dies unanswered", victim(spihold::BEGINNING).rc, 0);
        kos_sleep_for(kos_ms(20));
        equal("begin", kos_spi_begin(&g_device, in_ms(900)), 0);
        just_after("the bus was free at the deadline the victim asked for", kos_monotonic_now().ns,
                   asked + spihold::VICTIM_MS * MS);
        equal("a transfer", transfer(&g_device), ONE);
        equal("end", kos_spi_end(&g_device), 0);
    }

    // Two handles of one path in one thread, under one badge.
    void two_handles()
    {
        struct kos_spi_bus second = {};
        struct kos_spi_device device = {};
        equal("a second handle of the path", spihold::open(&second, &device, spihold::RIVAL_HZ),
              static_cast<int32_t>(spihold::RIVAL_HZ));
        kos_monotonic_t const until = in_ms(80);
        equal("begin on the first", kos_spi_begin(&g_device, until), 0);
        equal("a transfer on the second", transfer(&device), ONE);
        just_after("it waited for the first's deadline", kos_monotonic_now().ns, until.ns);
        equal("the first's end", kos_spi_end(&g_device), -KOS_ETIMEDOUT);
        equal("begin on the second", kos_spi_begin(&device, in_ms(100)), 0);
        equal("end", kos_spi_end(&device), 0);
        equal("close of the second", kos_spi_bus_close(&second), 0);
        equal("a transfer on the first", transfer(&g_device), ONE);
    }

    void service_dies_and_another_holds()
    {
        kos_monotonic_t const until = in_ms(500);
        equal("begin", kos_spi_begin(&g_device, until), 0);
        equal("a transfer, and the service dies after it", transfer(&g_device, spihold::DOOM), ONE);
        kos_sleep_for(kos_ms(50));
        order(spihold::KEEP);
        kos_sleep_for(kos_ms(30));
        equal("a transfer, the rival holding the bus", transfer(&g_device), -KOS_EPIPE);
        verdict("at once", kos_monotonic_now().ns < until.ns - 200 * MS,
                static_cast<int32_t>((until.ns - kos_monotonic_now().ns) / 1000));
        equal("its end", kos_spi_end(&g_device), -KOS_EPIPE);
        equal("the rival's transaction, whole", outcome().rc, 0);
        equal("a transfer after it", transfer(&g_device), ONE);
    }

    void service_dies_between_transfers()
    {
        kos_monotonic_t const until = in_ms(300);
        equal("begin", kos_spi_begin(&g_device, until), 0);
        equal("a transfer, and the service dies after it", transfer(&g_device, spihold::DOOM), ONE);
        kos_sleep_for(kos_ms(50));
        order(spihold::TAKE);
        struct spihold::Outcome const rival = outcome();
        equal("another client on the restarted service", rival.rc, 0);
        verdict("before the lost transaction's deadline", rival.at < until.ns,
                static_cast<int32_t>((until.ns - rival.at) / 1000));
        equal("the rest of the lost transaction", transfer(&g_device), -KOS_ETIMEDOUT);
        just_after("answered at its deadline", kos_monotonic_now().ns, until.ns);
        equal("its end", kos_spi_end(&g_device), -KOS_ETIMEDOUT);
        equal("a transfer with no new device open", transfer(&g_device), ONE);
    }

    void service_dies_in_a_transfer()
    {
        kos_monotonic_t const until = in_ms(300);
        equal("begin", kos_spi_begin(&g_device, until), 0);
        equal("a transfer the service dies in", transfer(&g_device, spihold::CRASH), -KOS_EPIPE);
        order(spihold::TAKE);
        struct spihold::Outcome const rival = outcome();
        equal("another client on the restarted service, with no new device open", rival.rc, 0);
        verdict("before the lost transaction's deadline", rival.at < until.ns,
                static_cast<int32_t>((until.ns - rival.at) / 1000));
        equal("the rest of the lost transaction", transfer(&g_device), -KOS_EPIPE);
        equal("its end", kos_spi_end(&g_device), -KOS_EPIPE);
        equal("a transfer with no new device open", transfer(&g_device), ONE);
        equal("begin", kos_spi_begin(&g_device, in_ms(500)), 0);
        equal("end", kos_spi_end(&g_device), 0);
    }

    // The second death is the last its restart policy allows.
    void service_dies_for_good()
    {
        equal("a transfer alone the service dies in", transfer(&g_device, spihold::CRASH), -KOS_EPIPE);
        equal("one on the restarted service", transfer(&g_device), ONE);
        equal("a transfer the service dies in for good", transfer(&g_device, spihold::CRASH), -KOS_EPIPE);
        equal("a transfer to a dead service", transfer(&g_device), -KOS_ECONNREFUSED);
        struct kos_spi_device d = {};
        equal("a device open", spihold::open(&g_bus, &d, spihold::MAIN_HZ), -KOS_ECONNREFUSED);
        equal("a begin", kos_spi_begin(&g_device, in_ms(500)), -KOS_ECONNREFUSED);
    }

    void closed()
    {
        equal("bus close", kos_spi_bus_close(&g_bus), 0);
        equal("a transfer on the closed bus", transfer(&g_device), -KOS_EBADF);
        equal("a begin", kos_spi_begin(&g_device, in_ms(500)), -KOS_EBADF);
        equal("an end", kos_spi_end(&g_device), -KOS_EBADF);
        struct kos_spi_device_config const cfg = {};
        equal("a device open", kos_spi_device_open(&g_other, &g_bus, &cfg), -KOS_EBADF);
        equal("a second close", kos_spi_bus_close(&g_bus), 0);
    }
}

int main(int, char**)
{
    int32_t const hz = spihold::open(&g_bus, &g_device, spihold::MAIN_HZ);
    verdict("device open", hz > 0, hz);
    int32_t const other = spihold::open(&g_bus, &g_other, 2000000u);
    verdict("other device open", other > hz, other);
    shared();
    misuse();
    waits_for_the_end();
    deadline_between_transfers();
    deadline_in_a_transfer();
    deadline_of_a_transfer();
    limits();
    names();
    controller_stops_in_a_transfer();
    intruder();
    two_handles();
    holder_dies();
    holder_restarts();
    holder_dies_queued();
    holder_dies_beginning();
    service_dies_between_transfers();
    service_dies_and_another_holds();
    service_dies_in_a_transfer();
    service_dies_for_good();
    closed();
    if (g_fails != 0)
    {
        exit(1);
    }
    char m[48];
    ksnprintf(m, sizeof(m), "[spihold] PASS (%d arms)\n", g_arms);
    kos::print(m);
    return 0;
}
