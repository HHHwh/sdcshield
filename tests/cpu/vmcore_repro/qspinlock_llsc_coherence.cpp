/**
 * @copyright
 * Copyright 2026 SDCShield Contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * @test @b qspinlock_llsc_coherence
 * @parblock
 * Kernel-isomorphic ARMv8.0 LL/SC qspinlock coherence probe.
 *
 * Differential counterpart to qspinlock_lse_coherence: uses ldaxrh/stlxrh
 * for 16-bit xchg_tail, ldaxr/stlxr for 32-bit CAS, stlrb for 8-bit unlock,
 * and ldxr/wfe for MCS handoff (mirroring 4.19 kernel qspinlock in Cases 2 & 3).
 *
 * Knobs:
 *   -O qspinlock_llsc_coherence.selftest=off|tail_loss|unlock_loss|magic
 *   -O qspinlock_llsc_coherence.hold_iters=0
 *   -O qspinlock_llsc_coherence.stall_ms=5000
 *   -O qspinlock_llsc_coherence.orphan_ms=200
 * @endparblock
 */

#include "qspinlock_coherence_common.h"

static int qspinlock_llsc_coherence_init(struct test *test)
{
#ifdef __aarch64__
    return vmcore_qspin::common_init<vmcore_qspin::AtomicsMode::Llsc>(
        test, "qspinlock_llsc_coherence");
#else
    (void)test;
    return EXIT_SKIP;
#endif
}

static int qspinlock_llsc_coherence_run(struct test *test, int cpu)
{
#ifdef __aarch64__
    return vmcore_qspin::common_run<vmcore_qspin::AtomicsMode::Llsc>(test, cpu);
#else
    (void)test;
    (void)cpu;
    return EXIT_SKIP;
#endif
}

static int qspinlock_llsc_coherence_cleanup(struct test *test)
{
#ifdef __aarch64__
    return vmcore_qspin::common_cleanup(test);
#else
    (void)test;
    return EXIT_SUCCESS;
#endif
}

DECLARE_TEST(qspinlock_llsc_coherence,
             "ARMv8.0 LL/SC qspinlock mixed-width (1B/2B/4B) + MCS qnode probe: "
             "differential counterpart to qspinlock_lse_coherence (ldaxrh/stlxrh "
             "xchg_tail + ldaxr/stlxr CAS + stlrb release)")
    .test_init = qspinlock_llsc_coherence_init,
    .test_run = qspinlock_llsc_coherence_run,
    .test_cleanup = qspinlock_llsc_coherence_cleanup,
    .fracture_loop_count = -1,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
