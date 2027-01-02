// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2027 Philippe Leduc
//
// Tests the Thread-Metric suite does not have. Thread 0 wakes thread 1, which outranks it, and
// runs again once thread 1 waits again. PAIR_WAKE and PAIR_WAIT are the port's calls for each way.

#include "tm_api.h"

void PAIR_WAKE(unsigned long* message);
int PAIR_WAIT(unsigned long* message);

static volatile unsigned long g_turns;

static void low(void)
{
    unsigned long message[4] = {0, 1, 2, 3};
    while (1)
    {
        PAIR_WAKE(message);
        g_turns++;
    }
}

static void high(void)
{
    unsigned long message[4];
    while (1)
    {
        TM_CHECK(PAIR_WAIT(message));
    }
}

static void report(void)
{
    tm_thread_sleep(tm_test_duration);
    tm_printf("Time Period Total:  %lu\n", g_turns);
    tm_report_finish();
}

static void initialize(void)
{
    TM_CHECK(tm_queue_create(0));
    TM_CHECK(tm_thread_create(0, 10, low));
    TM_CHECK(tm_thread_create(1, 9, high));
    TM_CHECK(tm_thread_create(5, 2, report));
    TM_CHECK(tm_thread_resume(0));
    TM_CHECK(tm_thread_resume(1));
    TM_CHECK(tm_thread_resume(5));
}

void tm_main(void)
{
    tm_initialize(initialize);
}
