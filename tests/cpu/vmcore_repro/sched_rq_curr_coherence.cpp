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

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>
#include <unistd.h>

namespace {

constexpr int RQ_MAX_CPUS = 1024;
constexpr int RQ_DEPTH = 3;
constexpr int RQ_LEAVES = 4;
constexpr int RQ_CFS_COUNT = 2 * RQ_LEAVES - 1;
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
    SimCfsRq cfs[RQ_CFS_COUNT];
    SimTask *runnable[RQ_QUEUE_CAP];
    SimTask idle_task;
};

struct alignas(64) WorkerStats {
    uint64_t ops;
    uint64_t matches[RQ_DEPTH];
    uint64_t migrations;
    uint64_t cross_numa_wakes;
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
    SimRq *rqs;
    SimTask *tasks;
    WorkerStats *stats;
};

static inline void arm64_dmb_ish()
{
#ifdef __aarch64__
    __asm__ volatile("dmb ish" ::: "memory");
#else
    std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
}

/* Spin-loop relaxation hint for every arch this file can compile on
 * (the meson build only selects it on aarch64, but the file keeps its
 * per-arch fallbacks self-consistent). */
static inline void cpu_relax()
{
#if defined(__aarch64__)
    __asm__ volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("pause");
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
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

static int task_slot(const SchedShared *st, const SimTask *task)
{
    uintptr_t distance = reinterpret_cast<uintptr_t>(task) - reinterpret_cast<uintptr_t>(st->tasks);
    if (distance >= sizeof(SimTask) * st->num_tasks || distance % sizeof(SimTask) != 0)
        return -1;
    return static_cast<int>(distance / sizeof(SimTask));
}

static void dump_rq_line(const SchedShared *st, const SimRq *rq, int reporter_cpu,
                         const char *reason, const SimTask *bad_task)
{
    uint8_t raw[64];
    const uint32_t lock = rq->lock.load(std::memory_order_relaxed);
    std::memcpy(raw, &lock, sizeof(lock));
    std::memcpy(raw + sizeof(lock), reinterpret_cast<const uint8_t *>(rq) + sizeof(lock),
                sizeof(raw) - sizeof(lock));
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
    fprintf(stderr, "  observed task pointer=%p q_head=%u q_tail=%u\n",
            static_cast<const void *>(bad_task), rq->q_head, rq->q_tail);
    if (task_slot(st, bad_task) >= 0 || bad_task == &rq->idle_task) {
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
    report_fail_msg("%s: %s (worker=%d rq=%u task=%p): %s",
                    st->test_name, reason, reporter_cpu, rq->cpu_id,
                    static_cast<const void *>(bad_task), detail);
}

static bool rq_lock(SchedShared *st, SimRq *rq)
{
    uint32_t spins = 0;
    while (rq->lock.exchange(1U, std::memory_order_acquire) != 0U) {
        if (st->abort_flag.load(std::memory_order_relaxed) != 0)
            return false;
        if ((++spins & 0x3FFU) == 0U)
            cpu_relax();
    }
    return true;
}

static inline void rq_unlock(SimRq *rq)
{
#ifdef __aarch64__
    /* Match Linux queued_spin_unlock() 8-bit stlrb release semantics.
     * The store clears the FIRST byte of the 32-bit lock word — only the
     * little-endian byte lane holds the 0/1 mutex state. */
    static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
                  "stlrb unlock targets the little-endian mutex byte");
    volatile auto *lp = reinterpret_cast<volatile uint8_t *>(&rq->lock);
    __asm__ volatile("stlrb wzr, [%x[p]]" : : [p] "r"(lp) : "memory");
#else
    rq->lock.store(0U, std::memory_order_release);
#endif
}

// Complete binary tree in breadth-first order: one root, two groups, four leaves.
static int cfs_leaf(int slot)
{
    return RQ_LEAVES - 1 + slot % RQ_LEAVES;
}

struct RqFault {
    const char *reason = nullptr;
    int index = -1;
    uint64_t observed = 0;
    uint64_t expected = 0;
};

static RqFault check_entities(const SimRq *rq, const SimTask *task, int slot,
                              unsigned on_rq, bool bound)
{
    int cfs_index = cfs_leaf(slot);
    for (int lvl = 0; lvl < RQ_DEPTH; ++lvl) {
        const SimSchedEntity &se = task->se[lvl];
        if (se.magic != SE_MAGIC)
            return {"SE_MAGIC_CORRUPTED", lvl, se.magic, SE_MAGIC};
        if (se.level != unsigned(lvl))
            return {"SE_LEVEL_CORRUPTED", lvl, se.level, unsigned(lvl)};
        uint32_t observed_on_rq = se.on_rq;
        if (observed_on_rq != on_rq)
            return {"SE_NOT_ON_RQ", lvl, observed_on_rq, on_rq};
        const SimSchedEntity *parent = raw_ldr_ptr(&se.parent);
        const SimSchedEntity *expected_parent = lvl + 1 < RQ_DEPTH ? &task->se[lvl + 1] : nullptr;
        if (parent != expected_parent)
            return {"SE_PARENT_BROKEN", lvl, uintptr_t(parent), uintptr_t(expected_parent)};
        const SimCfsRq *cfs = raw_ldr_ptr(&se.cfs_rq);
        const SimCfsRq *expected_cfs = bound ? &rq->cfs[cfs_index] : nullptr;
        if (cfs != expected_cfs)
            return {"SE_BAD_CFSRQ_PTR", lvl, uintptr_t(cfs), uintptr_t(expected_cfs)};
        if (bound) {
            if (cfs->magic != CFS_MAGIC)
                return {"CFS_MAGIC_CORRUPTED", lvl, cfs->magic, CFS_MAGIC};
            if (cfs->depth != unsigned(RQ_DEPTH - 1 - lvl))
                return {"CFS_DEPTH_CORRUPTED", lvl, cfs->depth, unsigned(RQ_DEPTH - 1 - lvl)};
            if (cfs->owner_cpu != rq->cpu_id)
                return {"CFS_OWNER_CORRUPTED", lvl, cfs->owner_cpu, rq->cpu_id};
            const SimCfsRq *parent_cfs = cfs_index ? &rq->cfs[(cfs_index - 1) / 2] : nullptr;
            if (cfs->parent_cfs != parent_cfs)
                return {"CFS_PARENT_BROKEN", lvl, uintptr_t(cfs->parent_cfs), uintptr_t(parent_cfs)};
        }
        cfs_index = (cfs_index - 1) / 2;
    }
    return {};
}

static RqFault check_task(const SchedShared *st, const SimRq *rq, const SimTask *task,
                          unsigned on_cpu)
{
    int slot = task_slot(st, task);
    if (slot < 0)
        return {"BAD_TASK_PTR", -1, uintptr_t(task)};
    if (task->magic != TASK_MAGIC)
        return {"CURR_MAGIC_CORRUPTED", slot, task->magic, TASK_MAGIC};
    if (task->tid != uint64_t(slot + 1))
        return {"TASK_ID_CORRUPTED", slot, task->tid, uint64_t(slot + 1)};
    const uint8_t on_rq = task->on_rq, state = task->state, actual_on_cpu = task->on_cpu;
    const uint32_t cpu = task->cpu;
    const uint8_t claimed = task->claimed.load(std::memory_order_relaxed);
    if (on_rq != 1)
        return {"STALE_RQ_CURR", slot, on_rq, 1};
    if (actual_on_cpu != on_cpu)
        return {"TASK_ON_CPU_CORRUPTED", slot, actual_on_cpu, on_cpu};
    if (state != SIM_TASK_RUNNING)
        return {"TASK_STATE_CORRUPTED", slot, state, SIM_TASK_RUNNING};
    if (cpu != rq->cpu_id)
        return {"TASK_CPU_MISMATCH", slot, cpu, rq->cpu_id};
    if (claimed != 1)
        return {"TASK_CLAIM_CORRUPTED", slot, claimed, 1};
    return check_entities(rq, task, slot, 1, true);
}

static RqFault check_rq(const SchedShared *st, const SimRq *rq, const SimTask *cur)
{
    const auto cpu = uint32_t(rq - st->rqs);
    if (rq->magic != RQ_MAGIC)
        return {"RQ_HEADER_CORRUPTED", -1, rq->magic, RQ_MAGIC};
    if (rq->cpu_id != cpu)
        return {"RQ_CPU_ID_CORRUPTED", -1, rq->cpu_id, cpu};
    if (rq->idle != &rq->idle_task)
        return {"RQ_IDLE_BAD_PTR", -1, uintptr_t(rq->idle), uintptr_t(&rq->idle_task)};
    if (rq->q_head >= RQ_QUEUE_CAP)
        return {"RQ_HEAD_OUT_OF_RANGE", -1, rq->q_head, RQ_QUEUE_CAP - 1};
    if (rq->q_count > RQ_QUEUE_CAP)
        return {"RQ_COUNT_OUT_OF_RANGE", -1, rq->q_count, RQ_QUEUE_CAP};
    uint32_t expected_tail = (rq->q_head + rq->q_count) % RQ_QUEUE_CAP;
    if (rq->q_tail != expected_tail)
        return {"RQ_RING_CORRUPTED", -1, rq->q_tail, expected_tail};
    uint32_t running = rq->q_count + (cur != rq->idle);
    if (cur != rq->idle) {
        if (task_slot(st, cur) < 0)
            return {"RQ_CURR_BAD_PTR", -1, uintptr_t(cur)};
        RqFault fault = check_task(st, rq, cur, 1);
        if (fault.reason)
            return fault;
    } else {
        if (cur->magic != TASK_MAGIC)
            return {"IDLE_TASK_MAGIC_CORRUPTED", -1, cur->magic, TASK_MAGIC};
        if (rq->q_count)
            return {"IDLE_WITH_QUEUED_TASKS", -1, rq->q_count, 0};
    }
    if (rq->nr_running != running)
        return {"NR_RUNNING_CURR_DESYNC", -1, rq->nr_running, running};
    return {};
}

static void fail_if_invalid(SchedShared *st, SimRq *rq, int worker, const SimTask *task,
                            RqFault fault, const char *phase)
{
    if (fault.reason) {
        char detail[192];
        std::snprintf(detail, sizeof(detail), "%s index=%d observed=%#" PRIx64 " expected=%#" PRIx64,
                      phase, fault.index, fault.observed, fault.expected);
        fail_with_rq(st, rq, worker, true, fault.reason, task, detail);
    }
}

/* Both chains are checked before following a link returned by a fresh load. */
static void check_find_matching_se_locked(SchedShared *st, SimRq *rq, int worker,
                                          const SimTask *cur, const SimTask *waking)
{
    const SimSchedEntity *se = &cur->se[0], *pse = &waking->se[0];
    for (int level = 0; level < RQ_DEPTH; ++level) {
        if (se != &cur->se[level] || pse != &waking->se[level])
            fail_with_rq(st, rq, worker, true, "SE_PARENT_BROKEN", waking, "find_matching_se");
        if (raw_ldr_ptr(&se->cfs_rq) == raw_ldr_ptr(&pse->cfs_rq)) {
            ++st->stats[worker].matches[level];
            return;
        }
        se = raw_ldr_ptr(&se->parent);
        pse = raw_ldr_ptr(&pse->parent);
    }
    fail_with_rq(st, rq, worker, true, "FIND_MATCHING_SE_ROOT_MISMATCH", cur, "find_matching_se");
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

    SimTask *prev = raw_ldr_ptr(&rq->curr);
    fail_if_invalid(st, rq, worker_cpu, prev, check_rq(st, rq, prev), "schedule_pre");
    SimTask *next = rq->idle;
    if (rq->q_count > 0) {
        next = rq->runnable[rq->q_head];
        fail_if_invalid(st, rq, worker_cpu, next, check_task(st, rq, next, 0), "pick_next_task");
        rq->runnable[rq->q_head] = nullptr;
        rq->q_head = (rq->q_head + 1U) % RQ_QUEUE_CAP;
        rq->q_count--;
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
        SimTask *first = raw_ldr_ptr(&prev_rq->curr);
        if (first == cand && rq_lock(st, prev_rq)) {
            // The claim remains ours throughout. No legal wake can reinstall cand between reads.
            SimTask *locked = raw_ldr_ptr(&prev_rq->curr);
            char detail[192];
            std::snprintf(detail, sizeof(detail), "claimed sleeping task=%p first_curr=%p locked_curr=%p",
                          static_cast<void *>(cand), static_cast<void *>(first), static_cast<void *>(locked));
            fail_with_rq(st, prev_rq, worker_cpu, true,
                         locked == cand ? "STALE_PREV_RQ_CURR_AFTER_SLEEP" : "TRANSIENT_PREV_RQ_CURR_READ",
                         cand, detail);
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
    int cfs_index = cfs_leaf(static_cast<int>(cand - st->tasks));
    cand->cpu = static_cast<uint32_t>(dst_cpu);
    cand->wake_seq++;
    for (int lvl = 0; lvl < RQ_DEPTH; ++lvl) {
        SimCfsRq *cfs = &dst_rq->cfs[cfs_index];
        cfs_index = (cfs_index - 1) / 2;
        raw_str_ptr(&cand->se[lvl].cfs_rq, cfs);
        raw_str_ptr(&cand->se[lvl].parent, (lvl + 1 < RQ_DEPTH) ? &cand->se[lvl + 1] : nullptr);
    }
    arm64_dmb_ish();

    if (!rq_lock(st, dst_rq)) {
        cand->claimed.store(0U, std::memory_order_release);
        return false;
    }

    SimTask *cur = raw_ldr_ptr(&dst_rq->curr);
    fail_if_invalid(st, dst_rq, worker_cpu, cur, check_rq(st, dst_rq, cur), "ttwu_curr");
    fail_if_invalid(st, dst_rq, worker_cpu, cand,
                    check_entities(dst_rq, cand, int(cand - st->tasks), 0, true), "ttwu_waking");
    if (cur != dst_rq->idle)
        check_find_matching_se_locked(st, dst_rq, worker_cpu, cur, cand);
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
    if (cand->last_cpu >= 0 && cand->last_cpu != dst_cpu)
        ++st->stats[worker_cpu].migrations;
    if (st->nthreads > 1 && device_info[worker_cpu].numa_id >= 0 && device_info[dst_cpu].numa_id >= 0 &&
        device_info[worker_cpu].numa_id != device_info[dst_cpu].numa_id)
        ++st->stats[worker_cpu].cross_numa_wakes;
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
    st->stats = static_cast<WorkerStats *>(aligned_alloc_safe(64, nth * sizeof(WorkerStats)));

    if (!st->rqs || !st->tasks || !st->stats) {
        free(st->rqs);
        free(st->tasks);
        free(st->stats);
        delete st;
        return EXIT_FAILURE;
    }

    for (int c = 0; c < st->num_rqs; ++c)
        new (&st->rqs[c]) SimRq{};
    for (int i = 0; i < nth; ++i)
        new (&st->stats[i]) WorkerStats{};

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
        for (int i = 0; i < RQ_CFS_COUNT; ++i) {
            rq->cfs[i].magic = CFS_MAGIC;
            rq->cfs[i].owner_cpu = static_cast<uint32_t>(c);
            rq->cfs[i].depth = i == 0 ? 0 : (i < RQ_LEAVES - 1 ? 1 : 2);
            rq->cfs[i].parent_cfs = i ? &rq->cfs[(i - 1) / 2] : nullptr;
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
    uint64_t rng = random64();
    if (!rng)
        rng = 1;  // xorshift has a zero fixed point
    log_info("worker=%d cpu=%d numa=%d rng_seed=%#" PRIx64, cpu, device_info[cpu].cpu_number,
              device_info[cpu].numa_id, rng);
    std::vector<int> remote;
    if (st->cross_numa && device_info[cpu].numa_id >= 0) {
        for (int dest = 0; dest < st->nthreads; ++dest) {
            if (device_info[dest].numa_id >= 0 && device_info[dest].numa_id != device_info[cpu].numa_id)
                remote.push_back(dest);
        }
    }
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
                if (!wakeup_migrate_step(st, cpu, dst, &rng, &ops))
                    break;
                if (!schedule_step(st, cpu, c, &ops))
                    break;
                if (!schedule_step(st, cpu, dst, &ops))
                    break;
            } else {
                int dst;
                uint64_t choice = xorshift64(&rng);
                if (remote.empty())
                    dst = static_cast<int>(choice % st->num_rqs);
                else
                    dst = remote[choice % remote.size()];
                if (!wakeup_migrate_step(st, cpu, dst, &rng, &ops))
                    break;
                if (!schedule_step(st, cpu, cpu, &ops))
                    break;
            }
        }
    } while (st->abort_flag.load(std::memory_order_relaxed) == 0 && test_time_condition(test));

    st->stats[cpu].ops = ops;
    return EXIT_SUCCESS;
}

static int cleanup_fault(const SchedShared *st, const SimRq *rq, const SimTask *task,
                         int queue_slot, RqFault fault)
{
    dump_rq_line(st, rq, -1, fault.reason, task);
    log_error("%s: %s cleanup rq=%td queue_slot=%d task=%p index=%d observed=%#" PRIx64
              " expected=%#" PRIx64, st->test_name, fault.reason, rq - st->rqs, queue_slot,
              static_cast<const void *>(task), fault.index, fault.observed, fault.expected);
    return EXIT_FAILURE;
}

static int audit_ownership(const SchedShared *st)
{
    std::vector<uint8_t> seen(st->num_tasks);
    for (int c = 0; c < st->num_rqs; ++c) {
        const SimRq *rq = &st->rqs[c];
        SimTask *cur = raw_ldr_ptr(&rq->curr);
        RqFault fault = check_rq(st, rq, cur);
        if (fault.reason)
            return cleanup_fault(st, rq, cur, -1, fault);
        if (cur != rq->idle && seen[task_slot(st, cur)]++)
            return cleanup_fault(st, rq, cur, -1, {"DUPLICATE_TASK"});
        for (unsigned offset = 0; offset < RQ_QUEUE_CAP; ++offset) {
            unsigned pos = (rq->q_head + offset) % RQ_QUEUE_CAP;
            const SimTask *queued = rq->runnable[pos];
            if (offset >= rq->q_count) {
                if (queued)
                    return cleanup_fault(st, rq, queued, pos, {"OCCUPIED_INACTIVE_SLOT"});
                continue;
            }
            fault = check_task(st, rq, queued, 0);
            if (fault.reason)
                return cleanup_fault(st, rq, queued, pos, fault);
            if (seen[task_slot(st, queued)]++)
                return cleanup_fault(st, rq, queued, pos, {"DUPLICATE_TASK"});
        }
    }
    for (int slot = 0; slot < st->num_tasks; ++slot) {
        if (seen[slot])
            continue;
        const SimTask &task = st->tasks[slot];
        if (task.cpu >= unsigned(st->num_rqs) || task.claimed.load(std::memory_order_relaxed) != 0 ||
            task.state != SIM_TASK_SLEEPING || task.on_rq != 0 || task.on_cpu != 0 ||
            task.magic != TASK_MAGIC || task.tid != uint64_t(slot + 1) ||
            task.last_cpu < -1 || task.last_cpu >= st->num_rqs) {
            log_error("%s: SLEEPING_TASK_CORRUPTED slot=%d cpu=%u last_cpu=%d claimed=%u "
                      "state=%u on_rq=%u on_cpu=%u magic=%#" PRIx64 " tid=%" PRIu64,
                      st->test_name, slot, task.cpu, task.last_cpu, unsigned(task.claimed.load()),
                      task.state, task.on_rq, task.on_cpu, task.magic, task.tid);
            return EXIT_FAILURE;
        }
        const SimRq *rq = &st->rqs[task.cpu];
        RqFault fault = check_entities(rq, &task, slot, 0, task.wake_seq != 0);
        if (fault.reason)
            return cleanup_fault(st, rq, &task, -1, fault);
    }
    return EXIT_SUCCESS;
}

static int sched_rq_curr_cleanup(struct test *test)
{
    auto *st = static_cast<SchedShared *>(test->data);
    if (!st)
        return EXIT_SUCCESS;

    int ret = EXIT_FAILURE;
    if (!st->abort_flag.load(std::memory_order_relaxed)) {
        ret = audit_ownership(st);
        if (ret == EXIT_SUCCESS && st->selftest != SELFTEST_OFF) {
            log_error("%s: %s selftest=%d", st->test_name,
                      st->inject_armed.load() ? "SELFTEST_NOT_TRIGGERED" : "SELFTEST_NOT_DETECTED",
                      st->selftest);
            ret = EXIT_FAILURE;
        }
        WorkerStats total{};
        for (int cpu = 0; cpu < st->nthreads; ++cpu) {
            const WorkerStats &worker = st->stats[cpu];
            total.ops += worker.ops;
            total.migrations += worker.migrations;
            total.cross_numa_wakes += worker.cross_numa_wakes;
            for (int level = 0; level < RQ_DEPTH; ++level)
                total.matches[level] += worker.matches[level];
        }
        log_info("%s: ops=%" PRIu64 " task_migrations=%" PRIu64 " cross_numa_wakes=%" PRIu64
                 " match_steps[0,1,2]=[%" PRIu64 ",%" PRIu64 ",%" PRIu64 "]",
                 st->test_name, total.ops, total.migrations, total.cross_numa_wakes,
                 total.matches[0], total.matches[1], total.matches[2]);
    }

    free(st->rqs);
    free(st->tasks);
    free(st->stats);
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
