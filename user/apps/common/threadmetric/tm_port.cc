// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2027 Philippe Leduc
//
// The Thread-Metric suite's porting layer (tm_api.h) over KickOS's public calls. Every thread of a
// test is a thread of the one task main runs in.

#include <atomic>
#include <stdint.h>
#include <stdlib.h>

#include <kickos/config/priorities.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/irq_free.h>

#include "tm_api.h"

// In the two interrupt tests the thread that needs the event waits for the line's notification
// itself (1), or a thread above every other runs the suite's handler (0).
#ifndef TM_IRQ_DIRECT
#define TM_IRQ_DIRECT 0
#endif

extern "C"
{
    void tm_main(void);
    int tm_interrupt_wait(void);
    void semaphore_post(unsigned long* message);
    int semaphore_wait(unsigned long* message);
    void notify_raise(unsigned long* message);
    int notify_wait(unsigned long* message);
    void interrupt_raise(unsigned long* message);
    int never(unsigned long* message);
    void queue_send(unsigned long* message);
    int queue_receive(unsigned long* message);
    void ring_send(unsigned long* message);
    int ring_receive(unsigned long* message);
    void tm_interrupt_handler(void) __attribute__((weak));
    void tm_interrupt_preemption_handler(void) __attribute__((weak));
}

namespace
{
    constexpr int THREADS = 6;
    constexpr uint32_t DEPTH = 10;
    constexpr uint32_t RING_DEPTH = 8; // a power of two: the counters wrap
    constexpr size_t BLOCK_BYTES = 128;

    struct Message
    {
        unsigned long word[4];
    };

    void (*g_entry[THREADS])(void);
    kos::Semaphore g_gate[THREADS]; // a suspended thread waits on its own
    kos::Semaphore g_sem{1};

    Message g_ring[DEPTH];
    std::atomic<uint32_t> g_ring_put{0};
    std::atomic<uint32_t> g_ring_get{0};
    uint32_t g_put = 0;
    uint32_t g_get = 0;
    kos::Semaphore g_free{DEPTH};
    kos::Semaphore g_used;
    kos_mutex_t g_ring_lock = KOS_MUTEX_INIT;

    kos_cap_t g_irq = KOS_CAP_NONE;
    kos_cap_t g_note = KOS_CAP_NONE;
    kos_cap_t g_bit = KOS_CAP_NONE; // raises g_note's bit 0, the one the line raises too

    void need(int rc, char const* why)
    {
        if (rc != 0)
        {
            tm_check_fail(why);
        }
    }

    void run_handler()
    {
        if (tm_interrupt_handler != nullptr)
        {
            tm_interrupt_handler();
        }
        else
        {
            tm_interrupt_preemption_handler();
        }
    }

    void take(kos::Semaphore& s)
    {
#if TM_IRQ_DIRECT
        while (not s.try_wait())
        {
            need(tm_interrupt_wait(), "ERROR: interrupt wait\n");
            run_handler();
        }
#else
        s.wait();
#endif
    }

    void thread_start(void* arg)
    {
        intptr_t const id = reinterpret_cast<intptr_t>(arg);
        take(g_gate[id]);
        g_entry[id]();
    }

    [[maybe_unused]] void irq_thread(void*)
    {
        while (tm_interrupt_wait() == TM_SUCCESS)
        {
            run_handler();
        }
    }

    void irq_start()
    {
        need(kos_irq_claim(KICKOS_IRQ_FREE_BASE, KOS_IRQ_EDGE, &g_irq), "ERROR: irq claim\n");
        need(kos_notify_create(&g_note), "ERROR: notification\n");
        need(kos_notify_badge(g_note, 0, &g_bit), "ERROR: badge\n");
        need(kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, g_irq, g_note, nullptr), "ERROR: watch\n");
        // The first arming drops an interrupt raised before it.
        need(kos_irq_ack(g_irq), "ERROR: irq arm\n");
        bool const handler =
            tm_interrupt_handler != nullptr or tm_interrupt_preemption_handler != nullptr;
        if (handler and not TM_IRQ_DIRECT)
        {
            need(kos::thread::create(irq_thread, nullptr, "irq", KICKOS_PRIO_MAX - 1).error(),
                 "ERROR: irq thread\n");
        }
    }
}

extern "C"
{
    void tm_initialize(void (*test_initialization_function)(void))
    {
        need(kos_thread_set_priority(kos_thread_self(), KICKOS_PRIO_MAX), "ERROR: priority\n");
        irq_start();
        test_initialization_function();
        kos_sleep_until(KOS_NEVER);
    }

    // The suite's 1 is its highest priority.
    int tm_thread_create(int id, int priority, void (*entry)(void))
    {
        g_entry[id] = entry;
        uint8_t const prio = static_cast<uint8_t>(KICKOS_PRIO_MAX - 1 - priority);
        void* const arg = reinterpret_cast<void*>(static_cast<intptr_t>(id));
        if (not kos::thread::create(thread_start, arg, "tm", prio).valid())
        {
            return TM_ERROR;
        }
        return TM_SUCCESS;
    }

    int tm_thread_resume(int id)
    {
        g_gate[id].post();
        return TM_SUCCESS;
    }

    // KickOS suspends no other thread; the suite's threads only ever name themselves.
    int tm_thread_suspend(int id)
    {
        take(g_gate[id]);
        return TM_SUCCESS;
    }

    void tm_thread_relinquish(void)
    {
        kos_yield();
    }

    void tm_thread_sleep(int seconds)
    {
        kos_sleep_for(kos_duration_t{seconds * INT64_C(1000000000)});
    }

    int tm_queue_create(int)
    {
        return TM_SUCCESS;
    }

    int tm_queue_send(int, unsigned long* message)
    {
        g_free.wait();
        need(kos_mutex_lock(&g_ring_lock, KOS_NEVER), "ERROR: ring lock\n");
        g_ring[g_put] = *reinterpret_cast<Message*>(message);
        g_put = (g_put + 1) % DEPTH;
        kos_mutex_unlock(&g_ring_lock);
        g_used.post();
        return TM_SUCCESS;
    }

    int tm_queue_receive(int, unsigned long* message)
    {
        g_used.wait();
        need(kos_mutex_lock(&g_ring_lock, KOS_NEVER), "ERROR: ring lock\n");
        *reinterpret_cast<Message*>(message) = g_ring[g_get];
        g_get = (g_get + 1) % DEPTH;
        kos_mutex_unlock(&g_ring_lock);
        g_free.post();
        return TM_SUCCESS;
    }

    int tm_semaphore_create(int)
    {
        return TM_SUCCESS;
    }

    int tm_semaphore_get(int)
    {
        take(g_sem);
        return TM_SUCCESS;
    }

    int tm_semaphore_put(int)
    {
        g_sem.post();
        return TM_SUCCESS;
    }

    int tm_memory_pool_create(int)
    {
        return TM_SUCCESS;
    }

    int tm_memory_pool_allocate(int, unsigned char** block)
    {
        *block = static_cast<unsigned char*>(malloc(BLOCK_BYTES));
        if (*block == nullptr)
        {
            return TM_ERROR;
        }
        return TM_SUCCESS;
    }

    int tm_memory_pool_deallocate(int, unsigned char* block)
    {
        free(block);
        return TM_SUCCESS;
    }

    void tm_cause_interrupt(void)
    {
        (void)kos_irq_raise(g_irq);
    }

    // A real interrupt here too, as in the original suite; tm_api.h allows it.
    void tm_cause_interrupt_sync(void)
    {
        tm_cause_interrupt();
    }

    int tm_interrupt_wait(void)
    {
        if (kos_notify_wait(g_note, 1u, KOS_NEVER, nullptr) != 0)
        {
            return TM_ERROR;
        }
        return TM_SUCCESS;
    }

    // --- pair.c's calls ------------------------------------------------------

    void semaphore_post(unsigned long*)
    {
        g_used.post();
    }

    int semaphore_wait(unsigned long*)
    {
        g_used.wait();
        return TM_SUCCESS;
    }

    void notify_raise(unsigned long*)
    {
        need(kos_notify(g_bit), "ERROR: notify\n");
    }

    int notify_wait(unsigned long*)
    {
        return tm_interrupt_wait();
    }

    void interrupt_raise(unsigned long*)
    {
        tm_cause_interrupt();
    }

    int never(unsigned long*)
    {
        kos_sleep_until(KOS_NEVER);
        return TM_ERROR;
    }

    void queue_send(unsigned long* message)
    {
        (void)tm_queue_send(0, message);
    }

    int queue_receive(unsigned long* message)
    {
        return tm_queue_receive(0, message);
    }

    // One sender and one receiver need no lock: a ring in the task's memory, and a notification
    // that says it is no longer empty.
    void ring_send(unsigned long* message)
    {
        uint32_t const put = g_ring_put.load(std::memory_order_relaxed);
        while (put - g_ring_get.load(std::memory_order_acquire) == RING_DEPTH)
        {
            kos_yield();
        }
        g_ring[put % RING_DEPTH] = *reinterpret_cast<Message*>(message);
        g_ring_put.store(put + 1, std::memory_order_release);
        notify_raise(nullptr);
    }

    int ring_receive(unsigned long* message)
    {
        uint32_t const get = g_ring_get.load(std::memory_order_relaxed);
        while (g_ring_put.load(std::memory_order_acquire) == get)
        {
            if (tm_interrupt_wait() != TM_SUCCESS)
            {
                return TM_ERROR;
            }
        }
        *reinterpret_cast<Message*>(message) = g_ring[get % RING_DEPTH];
        g_ring_get.store(get + 1, std::memory_order_release);
        return TM_SUCCESS;
    }

    void tm_putchar(int c)
    {
        char const s[2] = {static_cast<char>(c), '\0'};
        kos_print(s);
    }
}

int main()
{
    tm_main();
    return 1;
}
