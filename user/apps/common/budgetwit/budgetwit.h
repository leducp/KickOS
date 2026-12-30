// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What budgetwit's main and its peers agree on: the budgets system.yaml states, the roles'
// figures, and the reports a role sends main.

#ifndef KICKOS_USER_APPS_COMMON_BUDGETWIT_BUDGETWIT_H
#define KICKOS_USER_APPS_COMMON_BUDGETWIT_BUDGETWIT_H

#include <stddef.h>
#include <stdint.h>

#include <chrono>

// The budgets of system.yaml.
constexpr int HOG_THREADS = 4;
constexpr int HOG_ENDPOINTS = 3;
constexpr int SIBLING_THREADS = 4;
constexpr size_t RAM_BYTES_BUDGET = 16384;
constexpr int RAM_BLOCKS_BUDGET = 3;
constexpr size_t RELAUNCH_BLOCK = 0x4000;

// The table declaration's `caps`, and what its worker leaves open there: a notification and its
// badged copies.
constexpr uint16_t TABLE_SLOTS = 48;
constexpr int TABLE_LEFT = 4;

// A spawn loop's bound, past every budget and every pool a witness composition sizes.
constexpr int SPAWN_CAP = 64;
constexpr uint8_t PEER_PRIO = 11;
constexpr std::chrono::seconds CALL_BOUND{2};
constexpr int SIBLING_SPAWNS = SIBLING_THREADS - 1;
// The starts of `relaunch`: more bytes than the RAM of an emulated board that does not translate.
constexpr int RELAUNCH_STARTS = 260;
constexpr uint32_t RELAUNCH_MARK = 0x5AC35AC3u;

// The pager's figures: the granule, how far a probe looks, and the run it leaves in main's
// space as it dies.
constexpr size_t PAGE = 4096;
constexpr uint32_t PAGER_PROBE_PAGES = 256;
constexpr uint32_t ELSEWHERE_PAGES = 4;

struct Report
{
    int32_t count;
    int32_t rc;
    int32_t extra;
    int32_t rc2;
    int32_t again;
    int32_t notify;
};

// What the table role saw: its task's free slots, as its entry counts them, as a worker does, once
// that worker ended with TABLE_LEFT handles open, and once the entry closed them; and how many of
// those handles still worked in the entry.
struct TableReport
{
    int32_t entry;
    int32_t worker;
    int32_t left;
    int32_t closed;
    int32_t worked;
};

struct PagesReport
{
    uint32_t largest;
    int32_t over;
    int32_t mapped;
    uint32_t after_map;
    int32_t elsewhere;
    uint32_t won;
};

#endif
