/**
 * @copyright
 * Copyright 2026 SDCShield Contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * @test @b sched_rq_curr_coherence
 * @parblock
 * Kernel-isomorphic ARM64 runqueue `rq->curr` & cgroup `sched_entity` coherence probe.
 *
 * Reproduces the dominant Kunpeng 920 production panic class in qiling-vmcore:
 *   - Cases 1, 6, 7, 8, 11 (check_preempt_wakeup -> find_matching_se NULL+0x158/0x168):
 *     In `__schedule()`, CPU c writes `rq->curr = next/idle` (8-byte STR) under
 *     `rq->lock` before switching `prev->on_cpu = 0`. When that 8B store is lost
 *     or reads back stale across caches while `prev` sleeps and migrates to CPU d,
 *     the next `try_to_wake_up()` -> `check_preempt_wakeup()` observes `rq[c]->curr`
 *     still pointing to `prev`, whose `on_rq==0`, `cpu==d!=c`, or `se->cfs_rq` root
 *     no longer matches CPU c's `cfs_rq` hierarchy.
 *   - Case 10 (!se->on_rq & kernel pointer bit-63 flip 0x7fffffffffffffff):
 *     Checks full 3-level `SimSchedEntity` `on_rq` chain consistency and upper-bit
 *     address integrity on `rq->curr`, `se->parent`, and `se->cfs_rq`.
 *
 * Knobs:
 *   -O sched_rq_curr_coherence.selftest=off|curr_loss|magic|se_off_rq
 *   -O sched_rq_curr_coherence.cross_numa=1
 * @endparblock
 */

#include "sandstone.h"
#include "sandstone_p.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <unistd.h>

namespace {

constexpr int RQ_MAX_CPUS = 1024;
constexpr int RQ_MAX_SIM = 1024;
constexpr int RQ_DEPTH = 3;
constexpr int RQ_QUEUE_CAP = 16;

constexpr uint8_t SIM_TASK_RUNNING = 0;
constexpr uint8_t SIM_TASK_SLEEPING = 1;

constexpr uint64_t RQ_MAGIC = 0x5251435552523932ULL;   /* "RQCURR92" */
constexpr uint64_t CFS_MAGIC = 0x4346535251393230ULL;  /* "CFSRQ920" */
constexpr uint64_t SE_MAGIC = 0x5345454E54393230ULL;   /* "SEENT920" */
constexpr uint64_t TASK_MAGIC = 0x5441534B39323030ULL; /* "TASK9200" */

enum RqSelftestMode {
    SELFTEST_OFF = 0,
    SELFTEST_CURR_LOSS = 1,
    SELFTEST_MAGIC = 2,
    SELFTEST_SE_OFF_RQ = 3,
};

struct alignas(64) SimCfsRq {
    uint64_t magic;
    uint32_t owner_cpu;
    uint32_t depth;
    SimCfsRq *parent_cfs;
    uint64_t pad[5];
};
static_assert(sizeof(SimCfsRq) == 64, "SimCfsRq must be 1 cacheline");

struct alignas(64) SimSchedEntity {
    SimCfsRq * volatile cfs_rq;
    SimSchedEntity * volatile parent;
    volatile uint32_t on_rq;
    uint32_t level;
    uint64_t vruntime;
    uint64_t magic;
    uint64_t pad[3];
};
static_assert(sizeof(SimSchedEntity) == 64, "SimSchedEntity must be 1 cacheline");

struct SimTask;

struct alignas(64) SimTask {
    std::atomic<uint8_t> claimed;
    volatile uint8_t on_cpu;
    volatile uint8_t on_rq;
    volatile uint8_t state;
    volatile uint32_t cpu;
    int32_t last_cpu;
    uint32_t flags;
    uint64_t tid;
    uint64_t wake_seq;
    uint64_t magic;
    uint64_t canary[3];
    SimSchedEntity se[RQ_DEPTH];
};
static_assert(offsetof(SimTask, se) == 64, "SimTask header must be 1 cacheline");

struct alignas(64) SimRq {
    std::atomic<uint32_t> lock;
    uint32_t cpu_id;
    uint32_t nr_running;
    uint32_t seq;
    SimTask * volatile curr;
    SimTask *idle;
    uint64_t magic;
    uint64_t nr_switches;
    uint32_t q_head;
    uint32_t q_tail;
    uint32_t q_count;
    uint32_t pad32;
    uint64_t pad64;
    SimCfsRq cfs[RQ_DEPTH];
    SimTask *runnable[RQ_QUEUE_CAP];
    SimTask idle_task;
};

struct alignas(64) SchedShared {
    const char *test_name;
    int nthreads;
    int num_rqs;
    int num_tasks;
    int cross_numa;
    int selftest;
    std::atomic<int> abort_flag;
    std::atomic<int> inject_armed;
    uintptr_t expected_hi_bits;
    SimRq *rqs;
    SimTask *tasks;
    uint64_t *local_ops;
};

static inline void arm64_dmb_ish()
{
#ifdef __aarch64__
    __asm__ volatile("dmb ish" ::: "memory");
#else
    std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
}

template <typename T>
static inline void raw_str_ptr(T * volatile *addr, T *val)
{
#ifdef __aarch64__
    __asm__ volatile("str %x[v], [%x[a]]"
                     :
                     : [v] "r"(val), [a] "r"(addr)
                     : "memory");
#else
    __atomic_store_n(addr, val, __ATOMIC_RELAXED);
#endif
}

template <typename T>
static inline T *raw_ldr_ptr(T * volatile const *addr)
{
    T *v;
#ifdef __aarch64__
    __asm__ volatile("ldr %x[v], [%x[a]]"
                     : [v] "=r"(v)
                     : [a] "r"(addr)
                     : "memory");
#else
    v = __atomic_load_n(addr, __ATOMIC_RELAXED);
#endif
    return v;
}

static inline uint64_t xorshift64(uint64_t *s)
{
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static void dump_rq_line(const SchedShared *st, const SimRq *rq, int reporter_cpu,
                         const char *reason, const SimTask *bad_task)
{
    uint8_t raw[64];
    std::memcpy(raw, rq, sizeof(raw));
    fprintf(stderr,
            "=== %s FAULT: %s on worker=%d rq_cpu=%u (nthreads=%d num_rqs=%d) ===\n"
            "  rq=%p curr=%p idle=%p nr_running=%u q_count=%u seq=%u switches=%lu\n",
            st->test_name, reason, reporter_cpu, rq->cpu_id, st->nthreads, st->num_rqs,
            static_cast<const void *>(rq), static_cast<const void *>(rq->curr),
            static_cast<const void *>(rq->idle), rq->nr_running, rq->q_count,
            rq->seq, static_cast<unsigned long>(rq->nr_switches));
    fprintf(stderr, "  rq 64B line:");
    for (int i = 0; i < 64; ++i) {
        if ((i % 16) == 0)
            fprintf(stderr, "\n    [%02d]:", i);
        fprintf(stderr, " %02x", raw[i]);
    }
    fprintf(stderr, "\n");
    if (bad_task) {
        fprintf(stderr,
                "  task=%p tid=%lu cpu=%u last_cpu=%d on_cpu=%u on_rq=%u state=%u magic=0x%016lX\n",
                static_cast<const void *>(bad_task), static_cast<unsigned long>(bad_task->tid),
                bad_task->cpu, bad_task->last_cpu, bad_task->on_cpu, bad_task->on_rq,
                bad_task->state, static_cast<unsigned long>(bad_task->magic));
    }
    std::fflush(stderr);
}

[[noreturn]] static void fail_with_rq(SchedShared *st, SimRq *rq, int reporter_cpu,
                                      bool unlock_after, const char *reason,
                                      const SimTask *bad_task, const char *detail)
{
    st->abort_flag.store(1, std::memory_order_release);
    dump_rq_line(st, rq, reporter_cpu, reason, bad_task);
    if (unlock_after)
        rq->lock.store(0U, std::memory_order_release);
    report_fail_msg("%s: %s (worker=%d rq=%u): %s",
                    st->test_name, reason, reporter_cpu, rq->cpu_id, detail);
}

static bool rq_lock(SchedShared *st, SimRq *rq)
{
    uint32_t spins = 0;
    while (rq->lock.exchange(1U, std::memory_order_acquire) != 0U) {
        if (st->abort_flag.load(std::memory_order_relaxed) != 0)
            return false;
        if ((++spins & 0x3FFU) == 0U)
            __asm__ volatile("yield");
    }
    return true;
}

static inline void rq_unlock(SimRq *rq)
{
#ifdef __aarch64__
    /* Match Linux queued_spin_unlock() 8-bit stlrb release semantics */
    volatile auto *lp = reinterpret_cast<volatile uint8_t *>(&rq->lock);
    __asm__ volatile("stlrb wzr, [%x[p]]" : : [p] "r"(lp) : "memory");
#else
    rq->lock.store(0U, std::memory_order_release);
#endif
}

static bool ptr_is_valid_range(const SchedShared *st, const void *p, const void *lo, const void *hi)
{
    if (!p)
        return false;
    uintptr_t u = reinterpret_cast<uintptr_t>(p);
    if ((u & 7ULL) != 0ULL)
        return false;
    if ((u >> 48) != st->expected_hi_bits)
        return false;
    uintptr_t ulo = reinterpret_cast<uintptr_t>(lo);
    uintptr_t uhi = reinterpret_cast<uintptr_t>(hi);
    return u >= ulo && u < uhi;
}

static void check_se_chain_locked(SchedShared *st, SimRq *rq, int reporter_cpu,
                                  const SimTask *t, const char *phase)
{
    const void *cfs_lo = &rq->cfs[0];
    const void *cfs_hi = &rq->cfs[RQ_DEPTH];
    const void *se_lo = &t->se[0];
    const void *se_hi = &t->se[RQ_DEPTH];

    for (int lvl = 0; lvl < RQ_DEPTH; ++lvl) {
        const SimSchedEntity *se = &t->se[lvl];
        if (se->magic != SE_MAGIC) {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "%s task=%lu se[%d].magic=0x%016lX",
                          phase, static_cast<unsigned long>(t->tid), lvl,
                          static_cast<unsigned long>(se->magic));
            fail_with_rq(st, rq, reporter_cpu, true, "SE_MAGIC_CORRUPTED", t, msg);
        }
        if (se->on_rq != 1U) {
            char msg[160];
            std::snprintf(msg, sizeof(msg),
                          "%s !se->on_rq on task=%lu se[%d] (Case 10 signature: on_rq=%u)",
                          phase, static_cast<unsigned long>(t->tid), lvl, se->on_rq);
            fail_with_rq(st, rq, reporter_cpu, true, "SE_NOT_ON_RQ", t, msg);
        }
        SimCfsRq *cfs = raw_ldr_ptr(&se->cfs_rq);
        if (!ptr_is_valid_range(st, cfs, st->rqs, st->rqs + st->num_rqs)) {
            char msg[192];
            std::snprintf(msg, sizeof(msg),
                          "%s bad se[%d].cfs_rq=%p (hi_bits=0x%lX expected=0x%lX)",
                          phase, lvl, static_cast<void *>(cfs),
                          static_cast<unsigned long>(reinterpret_cast<uintptr_t>(cfs) >> 48),
                          static_cast<unsigned long>(st->expected_hi_bits));
            fail_with_rq(st, rq, reporter_cpu, true, "SE_BAD_CFSRQ_PTR", t, msg);
        }
        if (!ptr_is_valid_range(st, cfs, cfs_lo, cfs_hi) || cfs->magic != CFS_MAGIC ||
            cfs->owner_cpu != rq->cpu_id) {
            char msg[192];
            std::snprintf(msg, sizeof(msg),
                          "%s se[%d].cfs_rq=%p belongs to cpu %u (expected rq_cpu=%u)",
                          phase, lvl, static_cast<void *>(cfs), cfs->owner_cpu, rq->cpu_id);
            fail_with_rq(st, rq, reporter_cpu, true, "SE_CROSS_RQ_MISMATCH", t, msg);
        }
        if (lvl + 1 < RQ_DEPTH) {
            SimSchedEntity *par = raw_ldr_ptr(&se->parent);
            if (!ptr_is_valid_range(st, par, se_lo, se_hi) || par != &t->se[lvl + 1]) {
                char msg[160];
                std::snprintf(msg, sizeof(msg), "%s se[%d].parent=%p != expected %p",
                              phase, lvl, static_cast<void *>(par),
                              static_cast<const void *>(&t->se[lvl + 1]));
                fail_with_rq(st, rq, reporter_cpu, true, "SE_PARENT_BROKEN", t, msg);
            }
        }
    }
}

/* Kernel-isomorphic check_preempt_wakeup -> find_matching_se(se, pse) */
static void check_find_matching_se_locked(SchedShared *st, SimRq *rq, int reporter_cpu,
                                          const SimTask *cur, const SimTask *waking)
{
    const SimSchedEntity *se = &cur->se[0];
    const SimSchedEntity *pse = &waking->se[0];
    int steps = 0;

    while (se && pse && se->cfs_rq != pse->cfs_rq) {
        se = raw_ldr_ptr(&se->parent);
        pse = raw_ldr_ptr(&pse->parent);
        if (++steps > RQ_DEPTH)
            break;
    }

    if (!se || !pse || se->cfs_rq != pse->cfs_rq) {
        char msg[192];
        std::snprintf(msg, sizeof(msg),
                      "find_matching_se root mismatch (Cases 1/6/7/8/11 NULL+0x158/0x168): "
                      "cur=%p (cpu=%u on_rq=%u) waking=%p (cpu=%u)",
                      static_cast<const void *>(cur), cur->cpu, cur->on_rq,
                      static_cast<const void *>(waking), waking->cpu);
        fail_with_rq(st, rq, reporter_cpu, true, "FIND_MATCHING_SE_ROOT_MISMATCH", cur, msg);
    }
}

static void validate_rq_locked(SchedShared *st, SimRq *rq, int reporter_cpu,
                               const SimTask *waking_task, const char *phase)
{
    if (rq->magic != RQ_MAGIC || rq->cpu_id >= static_cast<uint32_t>(st->num_rqs)) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "%s corrupted rq header magic=0x%016lX cpu_id=%u",
                      phase, static_cast<unsigned long>(rq->magic), rq->cpu_id);
        fail_with_rq(st, rq, reporter_cpu, true, "RQ_HEADER_CORRUPTED", nullptr, msg);
    }

    SimTask *cur = raw_ldr_ptr(&rq->curr);
    if (cur == rq->idle) {
        if (cur->magic != TASK_MAGIC) {
            fail_with_rq(st, rq, reporter_cpu, true, "IDLE_TASK_MAGIC_CORRUPTED", cur, phase);
        }
        if (rq->nr_running != rq->q_count) {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "%s curr==idle but nr_running=%u != q_count=%u",
                          phase, rq->nr_running, rq->q_count);
            fail_with_rq(st, rq, reporter_cpu, true, "NR_RUNNING_CURR_DESYNC", cur, msg);
        }
        return;
    }

    const void *t_lo = st->tasks;
    const void *t_hi = st->tasks + st->num_tasks;
    if (!ptr_is_valid_range(st, cur, t_lo, t_hi)) {
        char msg[192];
        std::snprintf(msg, sizeof(msg),
                      "%s rq->curr=%p invalid/corrupted pointer (hi_bits=0x%lX expected=0x%lX)",
                      phase, static_cast<void *>(cur),
                      static_cast<unsigned long>(reinterpret_cast<uintptr_t>(cur) >> 48),
                      static_cast<unsigned long>(st->expected_hi_bits));
        fail_with_rq(st, rq, reporter_cpu, true, "RQ_CURR_BAD_PTR", nullptr, msg);
    }

    if (cur->magic != TASK_MAGIC) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "%s rq->curr->magic=0x%016lX",
                      phase, static_cast<unsigned long>(cur->magic));
        fail_with_rq(st, rq, reporter_cpu, true, "CURR_MAGIC_CORRUPTED", cur, msg);
    }

    if (cur->on_rq != 1U || cur->on_cpu != 1U || cur->state != SIM_TASK_RUNNING ||
        cur->cpu != rq->cpu_id || rq->nr_running != rq->q_count + 1U) {
        char msg[224];
        std::snprintf(msg, sizeof(msg),
                      "%s stale rq->curr=%p: on_rq=%u on_cpu=%u state=%u task_cpu=%u "
                      "rq_cpu=%u nr_running=%u q_count=%u",
                      phase, static_cast<void *>(cur), cur->on_rq, cur->on_cpu,
                      cur->state, cur->cpu, rq->cpu_id, rq->nr_running, rq->q_count);
        fail_with_rq(st, rq, reporter_cpu, true, "STALE_RQ_CURR", cur, msg);
    }

    check_se_chain_locked(st, rq, reporter_cpu, cur, phase);
    if (waking_task)
        check_find_matching_se_locked(st, rq, reporter_cpu, cur, waking_task);
}

static int parse_selftest(const char *s, const char *name)
{
    if (std::strcmp(s, "off") == 0 || std::strcmp(s, "0") == 0)
        return SELFTEST_OFF;
    if (std::strcmp(s, "curr_loss") == 0 || std::strcmp(s, "1") == 0)
        return SELFTEST_CURR_LOSS;
    if (std::strcmp(s, "magic") == 0 || std::strcmp(s, "2") == 0)
        return SELFTEST_MAGIC;
    if (std::strcmp(s, "se_off_rq") == 0 || std::strcmp(s, "3") == 0)
        return SELFTEST_SE_OFF_RQ;
    log_error("%s: invalid selftest \"%s\" (valid: off|curr_loss|magic|se_off_rq)", name, s);
    return -1;
}

static void init_task_slot(SimTask *t, uint64_t tid)
{
    new (t) SimTask{};
    t->claimed.store(0, std::memory_order_relaxed);
    t->on_cpu = 0;
    t->on_rq = 0;
    t->state = SIM_TASK_SLEEPING;
    t->cpu = 0;
    t->last_cpu = -1;
    t->tid = tid;
    t->wake_seq = 0;
    t->magic = TASK_MAGIC;
    for (int i = 0; i < 3; ++i)
        t->canary[i] = TASK_MAGIC ^ static_cast<uint64_t>(i + 1);
    for (int lvl = 0; lvl < RQ_DEPTH; ++lvl) {
        t->se[lvl].cfs_rq = nullptr;
        t->se[lvl].parent = (lvl + 1 < RQ_DEPTH) ? &t->se[lvl + 1] : nullptr;
        t->se[lvl].on_rq = 0;
        t->se[lvl].level = static_cast<uint32_t>(lvl);
        t->se[lvl].vruntime = tid * 100ULL;
        t->se[lvl].magic = SE_MAGIC;
    }
}

static bool schedule_step(SchedShared *st, int worker_cpu, int rq_idx, uint64_t *ops)
{
    SimRq *rq = &st->rqs[rq_idx];
    if (!rq_lock(st, rq))
        return false;

    validate_rq_locked(st, rq, worker_cpu, nullptr, "schedule_pre");

    SimTask *prev = raw_ldr_ptr(&rq->curr);
    SimTask *next = rq->idle;
    if (rq->q_count > 0) {
        next = rq->runnable[rq->q_head];
        rq->runnable[rq->q_head] = nullptr;
        rq->q_head = (rq->q_head + 1U) % RQ_QUEUE_CAP;
        rq->q_count--;

        if (!ptr_is_valid_range(st, next, st->tasks, st->tasks + st->num_tasks) ||
            next->magic != TASK_MAGIC || next->on_rq != 1U || next->on_cpu != 0U) {
            fail_with_rq(st, rq, worker_cpu, true, "CORRUPT_QUEUED_NEXT", next, "pick_next_task");
        }
        check_se_chain_locked(st, rq, worker_cpu, next, "pick_next_task");
    }

    if (prev == rq->idle && next == rq->idle) {
        rq_unlock(rq);
        return true;
    }

    bool drop_curr_store = false;
    if (prev != rq->idle && st->selftest == SELFTEST_CURR_LOSS && next == rq->idle &&
        st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
        /* Exact Kunpeng 920 fault injection: lose 8B STR writing rq->curr = idle */
        drop_curr_store = true;
    }

    if (prev != rq->idle) {
        prev->on_rq = 0;
        prev->state = SIM_TASK_SLEEPING;
        prev->last_cpu = rq_idx;
        for (int lvl = 0; lvl < RQ_DEPTH; ++lvl)
            prev->se[lvl].on_rq = 0;
        rq->nr_running--;
    }

    if (next != rq->idle) {
        next->on_cpu = 1;
    }

    if (!drop_curr_store) {
        raw_str_ptr(&rq->curr, next);
        arm64_dmb_ish();
    }

    if (st->selftest == SELFTEST_MAGIC && prev != rq->idle &&
        st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
        /* Fault injection: simulate Case 10 kernel pointer bit-63 flip on curr */
        auto flipped = reinterpret_cast<SimTask *>(
            reinterpret_cast<uintptr_t>(raw_ldr_ptr(&rq->curr)) ^ (1ULL << 63));
        raw_str_ptr(&rq->curr, flipped);
    }

    rq->seq++;
    rq->nr_switches++;
    (*ops)++;

    rq_unlock(rq);

    /* Linux finish_task(prev): clear prev->on_cpu strictly after rq_unlock */
    if (prev != rq->idle) {
        __atomic_store_n(&prev->on_cpu, static_cast<uint8_t>(0U), __ATOMIC_RELEASE);
        prev->claimed.store(0U, std::memory_order_release);
    }
    return true;
}

static bool wakeup_migrate_step(SchedShared *st, int worker_cpu, int dst_cpu,
                                uint64_t *rng, uint64_t *ops)
{
    SimTask *cand = nullptr;
    const int base = static_cast<int>(xorshift64(rng) % static_cast<uint64_t>(st->num_tasks));
    for (int probe = 0; probe < st->num_tasks; ++probe) {
        SimTask *t = &st->tasks[(base + probe) % st->num_tasks];
        if (t->claimed.load(std::memory_order_relaxed) == 0U &&
            t->claimed.exchange(1U, std::memory_order_acq_rel) == 0U) {
            cand = t;
            break;
        }
    }
    if (!cand)
        return true;

    /* Immediate coherence check against previous rq->curr before migration mutates T */
    if (cand->last_cpu >= 0 && cand->last_cpu < st->num_rqs) {
        SimRq *prev_rq = &st->rqs[cand->last_cpu];
        if (raw_ldr_ptr(&prev_rq->curr) == cand) {
            if (rq_lock(st, prev_rq)) {
                if (raw_ldr_ptr(&prev_rq->curr) == cand) {
                    fail_with_rq(st, prev_rq, worker_cpu, true,
                                 "STALE_PREV_RQ_CURR_AFTER_SLEEP", cand,
                                 "previous cpu rq->curr still aliases claimed sleeping task");
                }
                rq_unlock(prev_rq);
            }
        }
    }

    if (cand->on_cpu != 0U || cand->on_rq != 0U || cand->state != SIM_TASK_SLEEPING ||
        cand->magic != TASK_MAGIC) {
        SimRq *err_rq = &st->rqs[dst_cpu];
        if (rq_lock(st, err_rq)) {
            fail_with_rq(st, err_rq, worker_cpu, true,
                         "WAKE_TASK_STATE_CORRUPTED", cand, "claimed task inconsistent");
        }
        cand->claimed.store(0U, std::memory_order_release);
        return false;
    }

    /* Migrate task to dst_cpu and bind its 3-level cgroup SE hierarchy */
    SimRq *dst_rq = &st->rqs[dst_cpu];
    cand->cpu = static_cast<uint32_t>(dst_cpu);
    cand->wake_seq++;
    for (int lvl = 0; lvl < RQ_DEPTH; ++lvl) {
        SimCfsRq *cfs = &dst_rq->cfs[RQ_DEPTH - 1 - lvl];
        raw_str_ptr(&cand->se[lvl].cfs_rq, cfs);
        raw_str_ptr(&cand->se[lvl].parent, (lvl + 1 < RQ_DEPTH) ? &cand->se[lvl + 1] : nullptr);
    }
    arm64_dmb_ish();

    if (!rq_lock(st, dst_rq)) {
        cand->claimed.store(0U, std::memory_order_release);
        return false;
    }

    validate_rq_locked(st, dst_rq, worker_cpu, cand, "ttwu_check_preempt_wakeup");

    SimTask *cur = raw_ldr_ptr(&dst_rq->curr);
    if (cur != dst_rq->idle && dst_rq->q_count >= RQ_QUEUE_CAP) {
        rq_unlock(dst_rq);
        cand->claimed.store(0U, std::memory_order_release);
        return true;
    }

    cand->on_rq = 1;
    cand->state = SIM_TASK_RUNNING;
    for (int lvl = 0; lvl < RQ_DEPTH; ++lvl) {
        cand->se[lvl].on_rq = 1U;
        cand->se[lvl].vruntime++;
    }
    if (st->selftest == SELFTEST_SE_OFF_RQ &&
        st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
        /* Fault injection: Case 10 incomplete cgroup entity on_rq flag */
        cand->se[1].on_rq = 0U;
    }

    dst_rq->nr_running++;
    if (cur == dst_rq->idle) {
        cand->on_cpu = 1;
        raw_str_ptr(&dst_rq->curr, cand);
        arm64_dmb_ish();
    } else {
        dst_rq->runnable[dst_rq->q_tail] = cand;
        dst_rq->q_tail = (dst_rq->q_tail + 1U) % RQ_QUEUE_CAP;
        dst_rq->q_count++;
    }
    dst_rq->seq++;
    (*ops)++;

    rq_unlock(dst_rq);
    return true;
}

static int sched_rq_curr_init(struct test *test)
{
    const int nth = thread_count();
    if (nth <= 0 || nth > RQ_MAX_CPUS) {
        log_error("sched_rq_curr_coherence: unsupported thread_count=%d", nth);
        return EXIT_FAILURE;
    }

    const char *st_str = get_testspecific_knob_value_string(test, "selftest", "off");
    const int st_mode = parse_selftest(st_str, "sched_rq_curr_coherence");
    if (st_mode < 0)
        return EXIT_FAILURE;

    const int cross_numa = static_cast<int>(get_testspecific_knob_value_int(test, "cross_numa", 1));

    auto *st = new SchedShared{};
    if (!st)
        return EXIT_FAILURE;

    st->test_name = "sched_rq_curr_coherence";
    st->nthreads = nth;
    st->num_rqs = (nth == 1) ? 4 : nth;
    st->num_tasks = st->num_rqs * 3;
    st->cross_numa = (cross_numa != 0) ? 1 : 0;
    st->selftest = st_mode;
    st->abort_flag.store(0, std::memory_order_relaxed);
    st->inject_armed.store(st_mode != SELFTEST_OFF ? 1 : 0, std::memory_order_relaxed);

    st->rqs = static_cast<SimRq *>(
        aligned_alloc_safe(64, static_cast<size_t>(st->num_rqs) * sizeof(SimRq)));
    st->tasks = static_cast<SimTask *>(
        aligned_alloc_safe(64, static_cast<size_t>(st->num_tasks) * sizeof(SimTask)));
    st->local_ops = static_cast<uint64_t *>(
        aligned_alloc_safe(64, static_cast<size_t>(nth) * 64));

    if (!st->rqs || !st->tasks || !st->local_ops) {
        free(st->rqs);
        free(st->tasks);
        free(st->local_ops);
        delete st;
        return EXIT_FAILURE;
    }

    for (int c = 0; c < st->num_rqs; ++c)
        new (&st->rqs[c]) SimRq{};
    std::memset(st->local_ops, 0, static_cast<size_t>(nth) * 64);

    st->expected_hi_bits = reinterpret_cast<uintptr_t>(st->rqs) >> 48;

    for (int c = 0; c < st->num_rqs; ++c) {
        SimRq *rq = &st->rqs[c];
        rq->lock.store(0U, std::memory_order_relaxed);
        rq->cpu_id = static_cast<uint32_t>(c);
        rq->nr_running = 0;
        rq->seq = 0;
        rq->idle = &rq->idle_task;
        rq->curr = rq->idle;
        rq->magic = RQ_MAGIC;
        init_task_slot(&rq->idle_task, static_cast<uint64_t>(0x100000 + c));
        rq->idle_task.on_cpu = 1;
        rq->idle_task.cpu = static_cast<uint32_t>(c);
        for (int lvl = 0; lvl < RQ_DEPTH; ++lvl) {
            rq->cfs[lvl].magic = CFS_MAGIC;
            rq->cfs[lvl].owner_cpu = static_cast<uint32_t>(c);
            rq->cfs[lvl].depth = static_cast<uint32_t>(lvl);
            rq->cfs[lvl].parent_cfs = (lvl > 0) ? &rq->cfs[lvl - 1] : nullptr;
        }
    }

    for (int i = 0; i < st->num_tasks; ++i)
        init_task_slot(&st->tasks[i], static_cast<uint64_t>(i + 1));

    test->data = st;
    return EXIT_SUCCESS;
}

static int sched_rq_curr_run(struct test *test, int cpu)
{
    auto *st = static_cast<SchedShared *>(test->data);
    if (!st)
        return EXIT_FAILURE;

    uint64_t ops = 0;
    uint64_t rng = 0x9E3779B97F4A7C15ULL ^ (static_cast<uint64_t>(cpu + 1) * 0xBF58476D1CE4E5B9ULL);
    const int numa_stride = std::max(1, st->num_rqs / 4);
    const uint64_t batch_limit = 512ULL;

    do {
        for (uint64_t b = 0; b < batch_limit; ++b) {
            if (st->abort_flag.load(std::memory_order_relaxed) != 0)
                break;

            if (st->nthreads == 1) {
                int c = static_cast<int>(b & 3U);
                int dst = (c + 1 + static_cast<int>(xorshift64(&rng) % 3U)) % st->num_rqs;
                if (!wakeup_migrate_step(st, cpu, dst, &rng, &ops))
                    break;
                if (!schedule_step(st, cpu, c, &ops))
                    break;
                if (!schedule_step(st, cpu, dst, &ops))
                    break;
            } else {
                int dst;
                if (st->cross_numa) {
                    int hop = static_cast<int>(1U + (xorshift64(&rng) % 3U));
                    int jitter = static_cast<int>(xorshift64(&rng) % static_cast<uint64_t>(numa_stride));
                    dst = (cpu + hop * numa_stride + jitter) % st->num_rqs;
                } else {
                    dst = static_cast<int>(xorshift64(&rng) % static_cast<uint64_t>(st->num_rqs));
                }
                if (!wakeup_migrate_step(st, cpu, dst, &rng, &ops))
                    break;
                if (!schedule_step(st, cpu, cpu, &ops))
                    break;
            }
        }
    } while (st->abort_flag.load(std::memory_order_relaxed) == 0 && test_time_condition(test));

    st->local_ops[static_cast<size_t>(cpu) * 8ULL] = ops;
    return EXIT_SUCCESS;
}

static int sched_rq_curr_cleanup(struct test *test)
{
    auto *st = static_cast<SchedShared *>(test->data);
    int ret = EXIT_SUCCESS;
    if (!st)
        return ret;

    if (st->abort_flag.load(std::memory_order_relaxed) == 0) {
        /* Quiesce all remaining queued tasks and audit every rq->curr/nr_running */
        for (int c = 0; c < st->num_rqs; ++c) {
            SimRq *rq = &st->rqs[c];
            if (rq->magic != RQ_MAGIC) {
                log_error("%s: cleanup found corrupted rq[%d] magic=0x%016lX",
                          st->test_name, c, static_cast<unsigned long>(rq->magic));
                ret = EXIT_FAILURE;
                break;
            }
            SimTask *cur = rq->curr;
            if (cur != rq->idle) {
                uintptr_t hi = reinterpret_cast<uintptr_t>(cur) >> 48;
                if (hi != st->expected_hi_bits || cur < st->tasks ||
                    cur >= st->tasks + st->num_tasks || cur->magic != TASK_MAGIC ||
                    cur->on_rq != 1U || cur->on_cpu != 1U || cur->cpu != static_cast<uint32_t>(c) ||
                    rq->nr_running != rq->q_count + 1U) {
                    log_error("%s: cleanup detected stale rq[%d]->curr=%p "
                              "(nr_running=%u q_count=%u on_rq=%u on_cpu=%u)",
                              st->test_name, c, static_cast<void *>(cur), rq->nr_running,
                              rq->q_count, cur ? cur->on_rq : 0U, cur ? cur->on_cpu : 0U);
                    ret = EXIT_FAILURE;
                    break;
                }
            } else if (rq->nr_running != rq->q_count) {
                log_error("%s: cleanup rq[%d] curr==idle but nr_running=%u != q_count=%u",
                          st->test_name, c, rq->nr_running, rq->q_count);
                ret = EXIT_FAILURE;
                break;
            }
        }
    }

    free(st->rqs);
    free(st->tasks);
    free(st->local_ops);
    delete st;
    test->data = nullptr;
    return ret;
}

} // namespace

DECLARE_TEST(sched_rq_curr_coherence,
             "ARM64 runqueue rq->curr & 3-level cgroup sched_entity coherence probe: "
             "reproduces Cases 1/6/7/8/11 stale curr pointer + find_matching_se root "
             "mismatch and Case 10 !se->on_rq / bit-63 flip")
    .test_init = sched_rq_curr_init,
    .test_run = sched_rq_curr_run,
    .test_cleanup = sched_rq_curr_cleanup,
    .fracture_loop_count = -1,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
