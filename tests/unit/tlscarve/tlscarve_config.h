// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The forced TLS configuration shared by the shim that compiles kernel/thread/tls.cc and
// the cases that read its results. Split out so what the shim compiles against and
// what the cases expect cannot drift apart.

#ifndef KICKOS_TESTS_UNIT_TLSCARVE_TLSCARVE_CONFIG_H
#define KICKOS_TESTS_UNIT_TLSCARVE_TLSCARVE_CONFIG_H

// A stack wider than any block the fabricated sections below can produce.
#define TLSCARVE_STACK 2048u

// The armv6m/armv7m/xtensa value: a variant 1 arch reserves this much BELOW the thread
// pointer. Picking the non-zero one keeps the reserve inside every arithmetic check.
#ifndef TLSCARVE_TCB
#define TLSCARVE_TCB 8u
#endif

// What a variant 2 arch keeps above its thread_locals; 0 is a variant 1's.
#ifndef TLSCARVE_ABOVE
#define TLSCARVE_ABOVE 0u
#endif

// 1 where the thread pointer is a register, whose arch carves idle too.
#ifndef TLSCARVE_REGISTER
#define TLSCARVE_REGISTER 0
#endif

// The libc state a pool thread's stack gives below its TLS block.
#ifndef TLSCARVE_REENT_CARVE
#define TLSCARVE_REENT_CARVE 0u
#endif

#endif
