/**
 * @copyright
 * Copyright 2026 SDCShield Contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Shared kernel-isomorphic ARM64 qspinlock coherence engine for
 * qspinlock_lse_coherence and qspinlock_llsc_coherence.
 *
 * Mirrors production vmcore failures from qiling-vmcore:
 *   - Case 13 (atlas900_qspin): 16-bit xchg_tail atomic write lost while
 *     read returns old non-zero tail -> orphan MCS waiter spinning on
 *     node->locked == 0 while lock word has returned to 0x0.
 *   - Cases 2 & 3 (hard_lockup_20261022zh, hard_lockup_zygz): 8-bit
 *     locked=0 unlock write lost or stale read -> ghost lock with
 *     locked=1 and advancing tail, while zero CPUs hold the critical section.
 */

#ifndef SDCSHIELD_QSPINLOCK_COHERENCE_COMMON_H
#define SDCSHIELD_QSPINLOCK_COHERENCE_COMMON_H

#include "sandstone.h"
#include "sandstone_p.h"

#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <unistd.h>

#ifdef __aarch64__
#include <sys/auxv.h>
#ifndef HWCAP_ATOMICS
#define HWCAP_ATOMICS (1UL << 8)
#endif
#endif

namespace vmcore_qspin {

enum class AtomicsMode {
    Lse,
    Llsc,
};

enum SelftestMode {
    SELFTEST_OFF = 0,
    SELFTEST_TAIL_LOSS = 1,
    SELFTEST_UNLOCK_LOSS = 2,
    SELFTEST_MAGIC = 3,
};

static constexpr int QSPIN_MAX_CPUS = 1024;
static constexpr int QSPIN_MAX_NEST = 4;
static constexpr uint64_t QSPIN_MAGIC = 0x515350494E393230ULL; /* "QSPIN920" */
static constexpr uint64_t QSPIN_NO_HOLDER = UINT64_MAX;

/* Exact Linux kernel qspinlock bitfield layout (32-bit little-endian):
 *   [7:0]   locked  (1 byte)
 *   [15:8]  pending (1 byte)
 *   [31:16] tail    (2 bytes: [17:16]=idx, [31:18]=cpu+1) */
static constexpr uint32_t Q_LOCKED_VAL = 1U;
static constexpr uint32_t Q_LOCKED_MASK = 0x000000FFU;
static constexpr uint32_t Q_PENDING_OFFSET = 8U;
static constexpr uint32_t Q_PENDING_VAL = (1U << Q_PENDING_OFFSET);
static constexpr uint32_t Q_LOCKED_PENDING_MASK = 0x0000FFFFU;
static constexpr uint32_t Q_TAIL_IDX_OFFSET = 16U;
static constexpr uint32_t Q_TAIL_CPU_OFFSET = 18U;
static constexpr uint32_t Q_TAIL_MASK = 0xFFFF0000U;

static inline uint32_t encode_tail(int cpu, int idx)
{
    return ((static_cast<uint32_t>(cpu) + 1U) << Q_TAIL_CPU_OFFSET) |
           ((static_cast<uint32_t>(idx) & 3U) << Q_TAIL_IDX_OFFSET);
}

static inline int decode_tail_cpu(uint32_t tail)
{
    return static_cast<int>(tail >> Q_TAIL_CPU_OFFSET) - 1;
}

static inline int decode_tail_idx(uint32_t tail)
{
    return static_cast<int>((tail >> Q_TAIL_IDX_OFFSET) & 3U);
}

struct alignas(64) QspinCacheline {
    union {
        volatile uint32_t val;
        struct {
            volatile uint8_t locked;
            volatile uint8_t pending;
            volatile uint16_t tail_hi;
        };
        struct {
            volatile uint16_t locked_pending;
            volatile uint16_t tail_hi2;
        };
    };
    uint32_t reserved0;
    volatile uint64_t epoch;
    volatile uint64_t holder_cpu;
    volatile uint64_t magic;
    volatile uint64_t pad[4];
};
static_assert(sizeof(QspinCacheline) == 64, "QspinCacheline must be exactly 64 bytes");

struct alignas(64) QspinMcsNode {
    struct QspinMcsNode *volatile next;
    volatile uint32_t locked;
    volatile uint32_t count;
    volatile uint64_t arrival_epoch;
    volatile uint64_t my_tail;
    uint64_t pad[4];
};
static_assert(sizeof(QspinMcsNode) == 64, "QspinMcsNode must be exactly 64 bytes");

struct QspinSharedState {
    QspinCacheline *line;
    QspinMcsNode *qnodes; /* QSPIN_MAX_CPUS * QSPIN_MAX_NEST */
    uint64_t *shared_counter;
    uint64_t *local_counts;
    int nthreads;
    int selftest;
    int hold_iters;
    int stall_ms;
    int orphan_ms;
    std::atomic<int> abort_flag;
    std::atomic<int> inject_armed;
    std::atomic<int> active_cs;
    std::atomic<int> pacemaker_stop;
    pthread_t pacemaker_thread;
    bool pacemaker_started;
    const char *test_name;
};

static inline uint64_t now_ns()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
}

#ifdef __aarch64__

__attribute__((target("arch=armv8.2-a+lse"), noinline))
static uint32_t lse_casal32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired)
{
    uint32_t old = expected;
    __asm__ volatile("casal %w0, %w2, [%1]"
                     : "+r"(old)
                     : "r"(ptr), "r"(desired)
                     : "memory");
    return old;
}

__attribute__((target("arch=armv8.2-a+lse"), noinline))
static uint16_t lse_swpalh(volatile uint16_t *ptr, uint16_t val)
{
    uint16_t old;
    __asm__ volatile("swpalh %w1, %w0, [%2]"
                     : "=&r"(old)
                     : "r"(val), "r"(ptr)
                     : "memory");
    return old;
}

static inline uint32_t llsc_casal32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired)
{
    uint32_t old;
    uint32_t status;
    __asm__ volatile(
        "1:  ldaxr  %w0, [%2]\n\t"
        "    cmp    %w0, %w3\n\t"
        "    b.ne   2f\n\t"
        "    stlxr  %w1, %w4, [%2]\n\t"
        "    cbnz   %w1, 1b\n\t"
        "2:\n\t"
        : "=&r"(old), "=&r"(status)
        : "r"(ptr), "r"(expected), "r"(desired)
        : "cc", "memory");
    return old;
}

static inline uint16_t llsc_swpalh(volatile uint16_t *ptr, uint16_t val)
{
    uint16_t old;
    uint32_t status;
    __asm__ volatile(
        "1:  ldaxrh %w0, [%2]\n\t"
        "    stlxrh %w1, %w3, [%2]\n\t"
        "    cbnz   %w1, 1b\n\t"
        : "=&r"(old), "=&r"(status)
        : "r"(ptr), "r"(val)
        : "memory");
    return old;
}

static inline void arm64_stlrb(volatile uint8_t *ptr, uint8_t val)
{
    __asm__ volatile("stlrb %w0, [%1]" :: "r"(val), "r"(ptr) : "memory");
}

static inline void arm64_stlrh(volatile uint16_t *ptr, uint16_t val)
{
    __asm__ volatile("stlrh %w0, [%1]" :: "r"(val), "r"(ptr) : "memory");
}

static inline void arm64_strb(volatile uint8_t *ptr, uint8_t val)
{
    __asm__ volatile("strb %w0, [%1]" :: "r"(val), "r"(ptr) : "memory");
}

static inline uint32_t arm64_ldar32(const volatile uint32_t *ptr)
{
    uint32_t v;
    __asm__ volatile("ldar %w0, [%1]" : "=r"(v) : "r"(ptr) : "memory");
    return v;
}

static inline void arm64_sevl()
{
    __asm__ volatile("sevl" ::: "memory");
}

static inline void arm64_sev()
{
    __asm__ volatile("sev" ::: "memory");
}

static inline void arm64_wfe_ldxr(const volatile uint32_t *ptr)
{
    uint32_t tmp;
    __asm__ volatile(
        "ldxr %w0, [%1]\n\t"
        "cbnz %w0, 1f\n\t"
        "wfe\n\t"
        "1:\n\t"
        : "=&r"(tmp)
        : "r"(ptr)
        : "memory");
}

static void *pacemaker_loop(void *arg)
{
    auto *st = static_cast<QspinSharedState *>(arg);
    struct timespec ts = { 0, 5000000L }; /* 5 ms wake pulse for WFE watchdogs */
    while (!st->pacemaker_stop.load(std::memory_order_relaxed)) {
        nanosleep(&ts, nullptr);
        arm64_sev();
    }
    return nullptr;
}

static inline QspinMcsNode *get_qnode(QspinSharedState *st, int cpu, int idx)
{
    return &st->qnodes[cpu * QSPIN_MAX_NEST + idx];
}

template <AtomicsMode Mode>
static inline uint32_t do_cas32(volatile uint32_t *ptr, uint32_t exp, uint32_t des)
{
    if constexpr (Mode == AtomicsMode::Lse)
        return lse_casal32(ptr, exp, des);
    else
        return llsc_casal32(ptr, exp, des);
}

template <AtomicsMode Mode>
static inline uint16_t do_xchg_tail16(volatile uint16_t *ptr, uint16_t new_tail_hi)
{
    if constexpr (Mode == AtomicsMode::Lse)
        return lse_swpalh(ptr, new_tail_hi);
    else
        return llsc_swpalh(ptr, new_tail_hi);
}

static void dump_lock_line(const QspinSharedState *st, int cpu, const char *tag,
                           uint64_t wait_ns, const QspinMcsNode *node)
{
    const volatile uint64_t *raw = reinterpret_cast<const volatile uint64_t *>(st->line);
    uint64_t w[8];
    for (int i = 0; i < 8; ++i)
        w[i] = __atomic_load_n(&raw[i], __ATOMIC_RELAXED);

    uint32_t lval = static_cast<uint32_t>(w[0] & 0xFFFFFFFFULL);
    log_error("%s: %s on cpu=%d wait=%.3fs "
              "lock_val=0x%08X (locked=%u pending=%u tail_cpu=%d tail_idx=%d) "
              "epoch=%lu holder_cpu=%ld active_cs=%d magic=0x%016lX "
              "node={locked=%u next=%p my_tail=0x%08X arrival_epoch=%lu} "
              "line=[0x%016lX,0x%016lX,0x%016lX,0x%016lX,0x%016lX,0x%016lX,0x%016lX,0x%016lX]",
              st->test_name, tag, cpu, static_cast<double>(wait_ns) / 1e9,
              lval, lval & 0xFFU, (lval >> 8) & 0xFFU,
              (lval >> 18) ? decode_tail_cpu(lval & Q_TAIL_MASK) : -1,
              (lval >> 16) ? decode_tail_idx(lval & Q_TAIL_MASK) : 0,
              static_cast<unsigned long>(w[1]),
              w[2] == QSPIN_NO_HOLDER ? -1L : static_cast<long>(w[2]),
              st->active_cs.load(std::memory_order_relaxed),
              static_cast<unsigned long>(w[3]),
              node ? node->locked : 0U,
              node ? static_cast<void *>(node->next) : nullptr,
              node ? static_cast<uint32_t>(node->my_tail) : 0U,
              node ? static_cast<unsigned long>(node->arrival_epoch) : 0UL,
              static_cast<unsigned long>(w[0]), static_cast<unsigned long>(w[1]),
              static_cast<unsigned long>(w[2]), static_cast<unsigned long>(w[3]),
              static_cast<unsigned long>(w[4]), static_cast<unsigned long>(w[5]),
              static_cast<unsigned long>(w[6]), static_cast<unsigned long>(w[7]));
}

static bool check_ghost_or_stall(QspinSharedState *st, int cpu, uint64_t t_entry,
                                 const QspinMcsNode *node, const char *phase)
{
    uint64_t e0 = __atomic_load_n(&st->line->epoch, __ATOMIC_RELAXED);
    uint64_t c0 = now_ns();
    const uint64_t confirm_ns = 1000000000ULL; /* 1s confirm window */

    while (now_ns() - c0 < confirm_ns) {
        if (st->abort_flag.load(std::memory_order_relaxed))
            return false;
        if (__atomic_load_n(&st->line->epoch, __ATOMIC_RELAXED) != e0)
            return true; /* lock is actively progressing -> OS scheduling starvation */
        __asm__ volatile("yield");
    }

    uint64_t wait_ns = now_ns() - t_entry;
    uint32_t lval = arm64_ldar32(&st->line->val);
    uint64_t hcpu = __atomic_load_n(&st->line->holder_cpu, __ATOMIC_RELAXED);
    int act = st->active_cs.load(std::memory_order_relaxed);

    st->abort_flag.store(1, std::memory_order_release);
    arm64_sev();

    if ((lval & Q_LOCKED_MASK) != 0U && hcpu == QSPIN_NO_HOLDER && act == 0) {
        dump_lock_line(st, cpu, "GHOST_LOCK_CONFIRMED", wait_ns, node);
        report_fail_msg("%s: GHOST_LOCK in %s on cpu %d (lock_val=0x%08X locked=1 "
                        "but holder_cpu=NONE active_cs=0 epoch=%lu static >=1s — "
                        "Case 2/3 lost unlock write signature)",
                        st->test_name, phase, cpu, lval,
                        static_cast<unsigned long>(e0));
    } else {
        dump_lock_line(st, cpu, "LOCK_STALL_TIMEOUT", wait_ns, node);
        report_fail_msg("%s: LOCK_STALL in %s on cpu %d for %.2fs "
                        "(lock_val=0x%08X holder_cpu=%ld active_cs=%d epoch=%lu)",
                        st->test_name, phase, cpu, static_cast<double>(wait_ns) / 1e9,
                        lval, hcpu == QSPIN_NO_HOLDER ? -1L : static_cast<long>(hcpu),
                        act, static_cast<unsigned long>(e0));
    }
    return false;
}

template <AtomicsMode Mode>
static bool qspin_acquire(QspinSharedState *st, int cpu)
{
    QspinCacheline *lock = st->line;

    /* Fastpath: uncontended 0 -> 1 */
    if (do_cas32<Mode>(&lock->val, 0U, Q_LOCKED_VAL) == 0U)
        return true;

    const uint64_t t_entry = now_ns();
    const uint64_t stall_ns = static_cast<uint64_t>(st->stall_ms) * 1000000ULL;
    const uint64_t orphan_ns = static_cast<uint64_t>(st->orphan_ms) * 1000000ULL;
    uint64_t t_window = t_entry;
    int resets = 0;

    /* Try pending path if tail == 0 and pending == 0 */
    for (;;) {
        if (st->abort_flag.load(std::memory_order_relaxed))
            return false;

        uint32_t val = arm64_ldar32(&lock->val);
        if (val == 0U) {
            if (do_cas32<Mode>(&lock->val, 0U, Q_LOCKED_VAL) == 0U)
                return true;
            continue;
        }

        if ((val & (Q_PENDING_VAL | Q_TAIL_MASK)) == 0U) {
            /* Lock is held (locked=1), no pending, no tail -> claim pending */
            if (do_cas32<Mode>(&lock->val, Q_LOCKED_VAL,
                               Q_LOCKED_VAL | Q_PENDING_VAL) == Q_LOCKED_VAL) {
                /* Wait for holder to clear locked byte */
                uint32_t spins = 0;
                arm64_sevl();
                while ((arm64_ldar32(&lock->val) & Q_LOCKED_MASK) != 0U) {
                    if (st->abort_flag.load(std::memory_order_relaxed))
                        return false;
                    if ((++spins & 1023U) == 0U && now_ns() - t_window > stall_ns) {
                        if (check_ghost_or_stall(st, cpu, t_entry, nullptr, "pending_wait")) {
                            if (++resets >= 3) {
                                st->abort_flag.store(1, std::memory_order_release);
                                arm64_sev();
                                report_fail_msg("%s: starvation in pending_wait on cpu %d",
                                                st->test_name, cpu);
                            }
                            t_window = now_ns();
                        } else {
                            return false;
                        }
                    }
                    __asm__ volatile("yield");
                }
                /* Clear pending and set locked=1 via 16-bit write on [0..1]
                 * without disturbing any concurrent tail in [2..3] */
                arm64_stlrh(&lock->locked_pending, static_cast<uint16_t>(Q_LOCKED_VAL));
                return true;
            }
            continue;
        }

        /* Otherwise queue in MCS */
        break;
    }

    /* Queue path (MCS): mirrors kernel queued_spin_lock_slowpath */
    const int idx = 0;
    QspinMcsNode *node = get_qnode(st, cpu, idx);
    const uint32_t my_tail = encode_tail(cpu, idx);
    const uint16_t my_tail_hi = static_cast<uint16_t>(my_tail >> 16);

    __atomic_store_n(&node->locked, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&node->next, nullptr, __ATOMIC_RELAXED);
    node->my_tail = my_tail;

    const uint64_t arrival_epoch = __atomic_load_n(&lock->epoch, __ATOMIC_RELAXED);
    node->arrival_epoch = arrival_epoch;
    __asm__ volatile("dmb ish" ::: "memory");

    uint16_t old_tail_hi = 0;
    bool injected_tail_loss = false;
    if (st->selftest == SELFTEST_TAIL_LOSS &&
        st->inject_armed.load(std::memory_order_relaxed) == 1) {
        uint16_t peek = __atomic_load_n(&lock->tail_hi, __ATOMIC_ACQUIRE);
        if (peek != 0U && st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
            /* Fault injection: read-side returns non-zero old tail while
             * write-side never enters global memory (Case 13 exact fault). */
            old_tail_hi = peek;
            injected_tail_loss = true;
        }
    }
    if (!injected_tail_loss)
        old_tail_hi = do_xchg_tail16<Mode>(&lock->tail_hi, my_tail_hi);

    if (old_tail_hi != 0U) {
        uint32_t old_tail = static_cast<uint32_t>(old_tail_hi) << 16;
        int prev_cpu = decode_tail_cpu(old_tail);
        int prev_idx = decode_tail_idx(old_tail);
        if (prev_cpu < 0 || prev_cpu >= st->nthreads || prev_idx >= QSPIN_MAX_NEST) {
            st->abort_flag.store(1, std::memory_order_release);
            arm64_sev();
            dump_lock_line(st, cpu, "CORRUPT_TAIL_DECODE", now_ns() - t_entry, node);
            report_fail_msg("%s: invalid decoded old_tail=0x%08X (cpu=%d idx=%d) on cpu %d",
                            st->test_name, old_tail, prev_cpu, prev_idx, cpu);
            return false;
        }
        QspinMcsNode *prev = get_qnode(st, prev_cpu, prev_idx);
        __atomic_store_n(&prev->next, node, __ATOMIC_RELEASE);
        arm64_sev();

        /* Wait on node->locked (arch_mcs_spin_lock_contended) */
        uint32_t spins = 0;
        arm64_sevl();
        while (__atomic_load_n(&node->locked, __ATOMIC_ACQUIRE) == 0U) {
            if (st->abort_flag.load(std::memory_order_relaxed))
                return false;

            if ((++spins & 255U) == 0U) {
                uint64_t elapsed = now_ns() - t_entry;
                if (elapsed > orphan_ns) {
                    uint32_t cur_val = arm64_ldar32(&lock->val);
                    uint64_t cur_epoch = __atomic_load_n(&lock->epoch, __ATOMIC_RELAXED);
                    if ((cur_val & Q_TAIL_MASK) != my_tail &&
                        cur_epoch > arrival_epoch + static_cast<uint64_t>(st->nthreads) + 4ULL) {
                        uint64_t c0 = now_ns();
                        while (now_ns() - c0 < 100000000ULL) {
                            if (__atomic_load_n(&node->locked, __ATOMIC_ACQUIRE) != 0U)
                                break;
                            if (st->abort_flag.load(std::memory_order_relaxed))
                                return false;
                            __asm__ volatile("yield");
                        }
                        if (__atomic_load_n(&node->locked, __ATOMIC_ACQUIRE) == 0U &&
                            (__atomic_load_n(&lock->val, __ATOMIC_ACQUIRE) & Q_TAIL_MASK) != my_tail) {
                            uint32_t final_val = arm64_ldar32(&lock->val);
                            uint64_t final_epoch = __atomic_load_n(&lock->epoch, __ATOMIC_RELAXED);
                            st->abort_flag.store(1, std::memory_order_release);
                            arm64_sev();
                            dump_lock_line(st, cpu, "ORPHAN_MCS_WAITER", now_ns() - t_entry, node);
                            report_fail_msg("%s: ORPHAN_MCS_WAITER on cpu %d — node->locked==0 "
                                            "while lock_val=0x%08X and epoch advanced %lu->%lu "
                                            "(Case 13 xchg_tail 16-bit write-loss signature)",
                                            st->test_name, cpu, final_val,
                                            static_cast<unsigned long>(arrival_epoch),
                                            static_cast<unsigned long>(final_epoch));
                            return false;
                        }
                    }
                }
                if (now_ns() - t_window > stall_ns) {
                    if (check_ghost_or_stall(st, cpu, t_entry, node, "mcs_wait")) {
                        if (++resets >= 3) {
                            st->abort_flag.store(1, std::memory_order_release);
                            arm64_sev();
                            report_fail_msg("%s: starvation in mcs_wait on cpu %d",
                                            st->test_name, cpu);
                        }
                        t_window = now_ns();
                    } else {
                        return false;
                    }
                }
            }
            arm64_wfe_ldxr(&node->locked);
        }
    }

    /* At queue head: wait for locked/pending bytes to become 0 */
    uint32_t hspins = 0;
    while ((arm64_ldar32(&lock->val) & Q_LOCKED_PENDING_MASK) != 0U) {
        if (st->abort_flag.load(std::memory_order_relaxed))
            return false;
        if ((++hspins & 1023U) == 0U && now_ns() - t_window > stall_ns) {
            if (check_ghost_or_stall(st, cpu, t_entry, node, "head_wait")) {
                if (++resets >= 3) {
                    st->abort_flag.store(1, std::memory_order_release);
                    arm64_sev();
                    report_fail_msg("%s: starvation in head_wait on cpu %d",
                                    st->test_name, cpu);
                }
                t_window = now_ns();
            } else {
                return false;
            }
        }
        __asm__ volatile("yield");
    }

    /* Claim lock word or pass baton to successor */
    uint32_t cur = arm64_ldar32(&lock->val);
    if ((cur & Q_TAIL_MASK) == my_tail) {
        if (do_cas32<Mode>(&lock->val, my_tail, Q_LOCKED_VAL) == my_tail)
            return true;
    }

    /* Successor exists: 8-bit strb sets locked=1, then wait for next ptr */
    arm64_strb(&lock->locked, static_cast<uint8_t>(Q_LOCKED_VAL));
    QspinMcsNode *next = nullptr;
    uint32_t nspins = 0;
    while ((next = __atomic_load_n(&node->next, __ATOMIC_ACQUIRE)) == nullptr) {
        if (st->abort_flag.load(std::memory_order_relaxed))
            return false;
        if ((++nspins & 1023U) == 0U && now_ns() - t_entry > stall_ns) {
            st->abort_flag.store(1, std::memory_order_release);
            arm64_sev();
            dump_lock_line(st, cpu, "MISSING_SUCCESSOR_NEXT", now_ns() - t_entry, node);
            report_fail_msg("%s: MISSING_SUCCESSOR_NEXT on cpu %d (tail changed from 0x%08X "
                            "to 0x%08X but node->next stayed NULL)",
                            st->test_name, cpu, my_tail, arm64_ldar32(&lock->val));
            return false;
        }
        __asm__ volatile("yield");
    }
    __atomic_store_n(&next->locked, 1U, __ATOMIC_RELEASE);
    arm64_sev();
    return true;
}

static inline void qspin_release(QspinSharedState *st, int cpu)
{
    (void)cpu;
    if (st->selftest == SELFTEST_UNLOCK_LOSS &&
        st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
        /* Fault injection: skip 8-bit stlrb unlock write (Case 2/3 exact fault) */
        return;
    }
    arm64_stlrb(&st->line->locked, 0U);
    arm64_sev();
}

template <AtomicsMode Mode>
static void solo_subword_probe(const char *name)
{
    alignas(64) QspinCacheline solo;
    std::memset(&solo, 0, sizeof(solo));
    solo.magic = QSPIN_MAGIC;

    const uint32_t t0 = encode_tail(0, 0);
    const uint32_t t1 = encode_tail(1, 0);
    const uint16_t t0_hi = static_cast<uint16_t>(t0 >> 16);
    const uint16_t t1_hi = static_cast<uint16_t>(t1 >> 16);

    uint16_t r0 = do_xchg_tail16<Mode>(&solo.tail_hi, t0_hi);
    uint32_t v0 = arm64_ldar32(&solo.val);
    if (r0 != 0U || v0 != t0) {
        report_fail_msg("%s: solo subword xchg_tail(0->t0) got r0=0x%04X val=0x%08X want=0x%08X",
                        name, r0, v0, t0);
    }

    uint16_t r1 = do_xchg_tail16<Mode>(&solo.tail_hi, t1_hi);
    uint32_t v1 = arm64_ldar32(&solo.val);
    if (r1 != t0_hi || v1 != t1) {
        report_fail_msg("%s: solo subword xchg_tail(t0->t1) got r1=0x%04X val=0x%08X want=0x%08X",
                        name, r1, v1, t1);
    }

    arm64_strb(&solo.locked, static_cast<uint8_t>(Q_LOCKED_VAL));
    uint32_t v2 = arm64_ldar32(&solo.val);
    if (v2 != (t1 | Q_LOCKED_VAL)) {
        report_fail_msg("%s: solo subword strb locked=1 smeared tail: val=0x%08X want=0x%08X",
                        name, v2, t1 | Q_LOCKED_VAL);
    }

    arm64_stlrh(&solo.locked_pending, static_cast<uint16_t>(Q_LOCKED_VAL | Q_PENDING_VAL));
    uint32_t v3 = arm64_ldar32(&solo.val);
    if (v3 != (t1 | Q_LOCKED_VAL | Q_PENDING_VAL)) {
        report_fail_msg("%s: solo subword stlrh locked_pending smeared tail: val=0x%08X", name, v3);
    }

    arm64_stlrb(&solo.locked, 0U);
    uint32_t v4 = arm64_ldar32(&solo.val);
    if (v4 != (t1 | Q_PENDING_VAL)) {
        report_fail_msg("%s: solo subword stlrb locked=0 corrupted siblings: val=0x%08X want=0x%08X",
                        name, v4, t1 | Q_PENDING_VAL);
    }

    uint32_t r2 = do_cas32<Mode>(&solo.val, t1 | Q_PENDING_VAL, 0U);
    uint32_t v5 = arm64_ldar32(&solo.val);
    if (r2 != (t1 | Q_PENDING_VAL) || v5 != 0U || solo.magic != QSPIN_MAGIC) {
        report_fail_msg("%s: solo subword casal cleanup failed: r2=0x%08X val=0x%08X magic=0x%016lX",
                        name, r2, v5, static_cast<unsigned long>(solo.magic));
    }
}

static int parse_selftest(const char *s, const char *name)
{
    if (std::strcmp(s, "off") == 0 || std::strcmp(s, "0") == 0)
        return SELFTEST_OFF;
    if (std::strcmp(s, "tail_loss") == 0 || std::strcmp(s, "1") == 0)
        return SELFTEST_TAIL_LOSS;
    if (std::strcmp(s, "unlock_loss") == 0 || std::strcmp(s, "2") == 0)
        return SELFTEST_UNLOCK_LOSS;
    if (std::strcmp(s, "magic") == 0 || std::strcmp(s, "3") == 0)
        return SELFTEST_MAGIC;
    log_error("%s: invalid selftest knob \"%s\" (valid: off|tail_loss|unlock_loss|magic)",
              name, s);
    return -1;
}

template <AtomicsMode Mode>
static int common_init(struct test *test, const char *name)
{
#ifdef __aarch64__
    if constexpr (Mode == AtomicsMode::Lse) {
        if ((getauxval(AT_HWCAP) & HWCAP_ATOMICS) == 0UL) {
            log_skip(CpuNotSupportedSkipCategory,
                     "%s requires ARMv8.1 LSE (HWCAP_ATOMICS)", name);
            return EXIT_SKIP;
        }
    }
#else
    (void)test;
    log_skip(CpuNotSupportedSkipCategory, "%s is aarch64-only", name);
    return EXIT_SKIP;
#endif

    const int nth = thread_count();
    if (nth <= 0 || nth > QSPIN_MAX_CPUS) {
        log_error("%s: unsupported thread_count=%d (max %d)", name, nth, QSPIN_MAX_CPUS);
        return EXIT_FAILURE;
    }

    const char *st_str = get_testspecific_knob_value_string(test, "selftest", "off");
    const int st_mode = parse_selftest(st_str, name);
    if (st_mode < 0)
        return EXIT_FAILURE;

    if (st_mode == SELFTEST_TAIL_LOSS && nth < 4) {
        log_error("%s: selftest=tail_loss requires >=4 threads (got %d) so MCS queue "
                  "encounters old_tail != 0 (Case 13 precondition)", name, nth);
        return EXIT_FAILURE;
    }
    if (st_mode == SELFTEST_UNLOCK_LOSS && nth < 2) {
        log_error("%s: selftest=unlock_loss requires >=2 threads (got %d)", name, nth);
        return EXIT_FAILURE;
    }

    auto *st = new QspinSharedState{};
    if (!st)
        return EXIT_FAILURE;

    st->test_name = name;
    st->nthreads = nth;
    st->selftest = st_mode;
    st->hold_iters = static_cast<int>(get_testspecific_knob_value_int(test, "hold_iters", 0));
    st->stall_ms = static_cast<int>(get_testspecific_knob_value_int(test, "stall_ms", 5000));
    st->orphan_ms = static_cast<int>(get_testspecific_knob_value_int(test, "orphan_ms", 200));
    if (st->stall_ms < 500)
        st->stall_ms = 500;
    if (st->orphan_ms < 50)
        st->orphan_ms = 50;

    if (st_mode == SELFTEST_UNLOCK_LOSS &&
        sApp->current_test_duration < std::chrono::milliseconds(st->stall_ms + 2500)) {
        log_error("%s: selftest=unlock_loss needs -t >= %dms (stall_ms=%d + 1s confirm)",
                  name, st->stall_ms + 2500, st->stall_ms);
        delete st;
        return EXIT_FAILURE;
    }

    st->line = static_cast<QspinCacheline *>(aligned_alloc_safe(64, sizeof(QspinCacheline)));
    st->qnodes = static_cast<QspinMcsNode *>(
        aligned_alloc_safe(64, static_cast<size_t>(nth) * QSPIN_MAX_NEST * sizeof(QspinMcsNode)));
    st->shared_counter = static_cast<uint64_t *>(aligned_alloc_safe(64, 64));
    st->local_counts = static_cast<uint64_t *>(
        aligned_alloc_safe(64, static_cast<size_t>(nth) * 64));

    if (!st->line || !st->qnodes || !st->shared_counter || !st->local_counts) {
        free(st->line);
        free(st->qnodes);
        free(st->shared_counter);
        free(st->local_counts);
        delete st;
        return EXIT_FAILURE;
    }

    std::memset(st->line, 0, sizeof(QspinCacheline));
    std::memset(st->qnodes, 0, static_cast<size_t>(nth) * QSPIN_MAX_NEST * sizeof(QspinMcsNode));
    std::memset(st->shared_counter, 0, 64);
    std::memset(st->local_counts, 0, static_cast<size_t>(nth) * 64);

    st->line->holder_cpu = QSPIN_NO_HOLDER;
    st->line->magic = QSPIN_MAGIC;
    for (int i = 0; i < 4; ++i)
        st->line->pad[i] = QSPIN_MAGIC ^ static_cast<uint64_t>(i + 1);

    st->abort_flag.store(0, std::memory_order_relaxed);
    st->inject_armed.store(st_mode != SELFTEST_OFF ? 1 : 0, std::memory_order_relaxed);
    st->active_cs.store(0, std::memory_order_relaxed);
    st->pacemaker_stop.store(0, std::memory_order_relaxed);
    st->pacemaker_started = false;

    if (nth >= 2) {
        if (pthread_create(&st->pacemaker_thread, nullptr, pacemaker_loop, st) == 0)
            st->pacemaker_started = true;
    }

    test->data = st;
    return EXIT_SUCCESS;
}

template <AtomicsMode Mode>
static int common_run(struct test *test, int cpu)
{
    auto *st = static_cast<QspinSharedState *>(test->data);
    if (!st)
        return EXIT_FAILURE;

    uint64_t local_ops = 0;
    const uint64_t batch_limit = 2048ULL;
    const int effective_hold = (st->selftest == SELFTEST_TAIL_LOSS && st->hold_iters == 0)
                                   ? 64
                                   : st->hold_iters;

    do {
        if (st->nthreads == 1)
            solo_subword_probe<Mode>(st->test_name);

        for (uint64_t b = 0; b < batch_limit; ++b) {
            if (st->abort_flag.load(std::memory_order_relaxed))
                break;
            if (!qspin_acquire<Mode>(st, cpu))
                break;

            int act = st->active_cs.fetch_add(1, std::memory_order_acq_rel);
            uint64_t prev_holder = st->line->holder_cpu;
            if (act != 0 || prev_holder != QSPIN_NO_HOLDER) {
                st->active_cs.fetch_sub(1, std::memory_order_acq_rel);
                st->abort_flag.store(1, std::memory_order_release);
                arm64_sev();
                dump_lock_line(st, cpu, "MUTUAL_EXCLUSION_VIOLATED", 0, nullptr);
                qspin_release(st, cpu);
                report_fail_msg("%s: MUTUAL_EXCLUSION_VIOLATED on cpu %d (act=%d prev_holder=%ld)",
                                st->test_name, cpu, act,
                                prev_holder == QSPIN_NO_HOLDER ? -1L : static_cast<long>(prev_holder));
            }

            st->line->holder_cpu = static_cast<uint64_t>(cpu);
            uint64_t ep = st->line->epoch;
            uint64_t sc = st->shared_counter[0];
            if (ep != sc) {
                st->line->holder_cpu = QSPIN_NO_HOLDER;
                st->active_cs.fetch_sub(1, std::memory_order_acq_rel);
                st->abort_flag.store(1, std::memory_order_release);
                arm64_sev();
                dump_lock_line(st, cpu, "EPOCH_COUNTER_MISMATCH", 0, nullptr);
                qspin_release(st, cpu);
                report_fail_msg("%s: epoch %lu != shared_counter %lu on cpu %d",
                                st->test_name, static_cast<unsigned long>(ep),
                                static_cast<unsigned long>(sc), cpu);
            }

            st->shared_counter[0] = sc + 1ULL;
            st->line->epoch = ep + 1ULL;
            local_ops++;

            if (st->selftest == SELFTEST_MAGIC &&
                st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
                st->line->magic ^= 1ULL;
            }

            if (st->line->magic != QSPIN_MAGIC) {
                st->line->holder_cpu = QSPIN_NO_HOLDER;
                st->active_cs.fetch_sub(1, std::memory_order_acq_rel);
                st->abort_flag.store(1, std::memory_order_release);
                arm64_sev();
                dump_lock_line(st, cpu, "MAGIC_CORRUPTED", 0, nullptr);
                qspin_release(st, cpu);
                report_fail_msg("%s: lock cacheline magic corrupted on cpu %d",
                                st->test_name, cpu);
            }

            for (int h = 0; h < effective_hold; ++h)
                __asm__ volatile("yield" ::: "memory");

            st->line->holder_cpu = QSPIN_NO_HOLDER;
            st->active_cs.fetch_sub(1, std::memory_order_acq_rel);
            qspin_release(st, cpu);
        }
    } while (!st->abort_flag.load(std::memory_order_relaxed) && test_time_condition(test));

    st->local_counts[static_cast<size_t>(cpu) * 8ULL] = local_ops;
    return EXIT_SUCCESS;
}

static int common_cleanup(struct test *test)
{
    auto *st = static_cast<QspinSharedState *>(test->data);
    int ret = EXIT_SUCCESS;
    if (!st)
        return ret;

    if (st->pacemaker_started) {
        st->pacemaker_stop.store(1, std::memory_order_release);
        arm64_sev();
        pthread_join(st->pacemaker_thread, nullptr);
    }

    if (st->abort_flag.load(std::memory_order_acquire) == 0) {
        uint64_t total_local = 0;
        for (int i = 0; i < st->nthreads; ++i)
            total_local += st->local_counts[static_cast<size_t>(i) * 8ULL];

        if (st->shared_counter[0] != total_local) {
            log_error("%s: shared_counter=%lu != sum(local_counts)=%lu (lost update!)",
                      st->test_name, static_cast<unsigned long>(st->shared_counter[0]),
                      static_cast<unsigned long>(total_local));
            ret = EXIT_FAILURE;
        }
        if (st->line->epoch != st->shared_counter[0]) {
            log_error("%s: lock->epoch=%lu != shared_counter=%lu",
                      st->test_name, static_cast<unsigned long>(st->line->epoch),
                      static_cast<unsigned long>(st->shared_counter[0]));
            ret = EXIT_FAILURE;
        }
        if (st->line->val != 0U) {
            log_error("%s: lock->val=0x%08X != 0 after quiescent join",
                      st->test_name, st->line->val);
            ret = EXIT_FAILURE;
        }
        if (st->line->magic != QSPIN_MAGIC) {
            log_error("%s: magic corrupted (0x%016lX)",
                      st->test_name, static_cast<unsigned long>(st->line->magic));
            ret = EXIT_FAILURE;
        }
        for (int i = 0; i < 4; ++i) {
            uint64_t want = QSPIN_MAGIC ^ static_cast<uint64_t>(i + 1);
            if (st->line->pad[i] != want) {
                log_error("%s: pad[%d]=0x%016lX != 0x%016lX",
                          st->test_name, i, static_cast<unsigned long>(st->line->pad[i]),
                          static_cast<unsigned long>(want));
                ret = EXIT_FAILURE;
            }
        }
    }

    free(st->line);
    free(st->qnodes);
    free(st->shared_counter);
    free(st->local_counts);
    delete st;
    test->data = nullptr;
    return ret;
}

#endif /* __aarch64__ */

} /* namespace vmcore_qspin */

#endif /* SDCSHIELD_QSPINLOCK_COHERENCE_COMMON_H */
