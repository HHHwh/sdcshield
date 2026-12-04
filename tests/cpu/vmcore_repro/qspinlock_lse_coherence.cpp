/**
 * @copyright
 * Copyright 2026 SDCShield Contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * @test @b qspinlock_lse_coherence
 * @parblock
 * Kernel-isomorphic ARMv8.1 LSE qspinlock coherence probe.
 *
 * Targets the Kunpeng 920 production failure modes observed in qiling-vmcore:
 *   1. Case 13 (atlas900_qspin, 5.10 64KB): 16-bit swpalh xchg_tail write-side
 *      lost while read-side returns non-zero old tail -> orphan MCS waiter
 *      spinning on node->locked==0 while lock word returned to 0x0.
 *   2. Cases 2 & 3 (hard_lockup_20261022zh, hard_lockup_zygz): 8-bit stlrb
 *      unlock write lost / stale locked byte -> ghost lock (locked=1, tail
 *      advancing, zero holder in critical section).
 *
 * Differential arm vs qspinlock_llsc_coherence (isolates LSE far-atomic
 * execution from LL/SC exclusive monitor execution).
 *
 * Knobs:
 *   -O qspinlock_lse_coherence.selftest=off|tail_loss|unlock_loss|magic
 *   -O qspinlock_lse_coherence.hold_iters=0
 *   -O qspinlock_lse_coherence.stall_ms=5000
 *   -O qspinlock_lse_coherence.orphan_ms=200
 * @endparblock
 */

#include "qspinlock_coherence_common.h"

static int qspinlock_lse_coherence_init(struct test *test)
{
#ifdef __aarch64__
    return vmcore_qspin::common_init<vmcore_qspin::AtomicsMode::Lse>(
        test, "qspinlock_lse_coherence");
#else
    (void)test;
    return EXIT_SKIP;
#endif
}

static int qspinlock_lse_coherence_run(struct test *test, int cpu)
{
#ifdef __aarch64__
    return vmcore_qspin::common_run<vmcore_qspin::AtomicsMode::Lse>(test, cpu);
#else
    (void)test;
    (void)cpu;
    return EXIT_SKIP;
#endif
}

static int qspinlock_lse_coherence_cleanup(struct test *test)
{
#ifdef __aarch64__
    return vmcore_qspin::common_cleanup(test);
#else
    (void)test;
    return EXIT_SUCCESS;
#endif
}

DECLARE_TEST(qspinlock_lse_coherence,
             "ARMv8.1 LSE qspinlock mixed-width (1B/2B/4B) + MCS qnode probe: "
             "detects Case 13 orphan MCS waiters (lost swpalh tail write) and "
             "Case 2/3 ghost locks (lost stlrb unlock write)")
    .test_init = qspinlock_lse_coherence_init,
    .test_run = qspinlock_lse_coherence_run,
    .test_cleanup = qspinlock_lse_coherence_cleanup,
    .fracture_loop_count = -1,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
