/**
 * @copyright
 * Copyright 2026 SDCShield Contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * @test @b cfs_rbtree_list_coherence
 * @parblock
 * Kernel-isomorphic ARM64 CFS intrusive RB-tree (`rb_root_cached`) + `cfs_tasks`
 * doubly-linked list coherence probe under `double_rq_lock` cross-CPU migration.
 *
 * Reproduces the Kunpeng 920 production crash classes in qiling-vmcore:
 *   - Cases 4, 5, 20261103rbcx (`set_next_entity+0x20` NULL+0x40):
 *     `cfs_rq->nr_running >= 1` while `rb_root.rb_node == NULL` and
 *     `rb_leftmost == NULL` (torn counter vs pointer store on enqueue/dequeue).
 *   - Case 9 (`cfs_tasks` half-updated list pointers):
 *     forward `next` modified without symmetric `prev` update or list count
 *     mismatch against `nr_running`.
 *   - Case `sanxia` (`can_migrate_task+40` NULL+0x138):
 *     cross-runqueue list splice where `rq(A)->cfs_tasks.prev` points to
 *     `&rq(B)->cfs_tasks` across `double_rq_lock` migration.
 *
 * Knobs:
 *   -O cfs_rbtree_list_coherence.selftest=off|rb_loss|list_half|cross_rq_link|magic
 *   -O cfs_rbtree_list_coherence.entities_per_cpu=8
 * @endparblock
 */

#include "sandstone.h"
#include "sandstone_p.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <unistd.h>
#include <vector>

namespace {

constexpr int CFS_MAX_CPUS = 1024;
constexpr int CFS_DEFAULT_ENTITIES = 8;
constexpr int CFS_MAX_ENTITIES_PER_CPU = 32;
constexpr uint8_t RB_RED = 0;
constexpr uint8_t RB_BLACK = 1;

constexpr uint64_t CFS_RQ_MAGIC = 0x4346535251393231ULL;   /* "CFSRQ921" */
constexpr uint64_t CFS_NODE_MAGIC = 0x4346534E44393230ULL; /* "CFSND920" */

enum CfsSelftestMode {
    SELFTEST_OFF = 0,
    SELFTEST_RB_LOSS = 1,
    SELFTEST_LIST_HALF = 2,
    SELFTEST_CROSS_RQ_LINK = 3,
    SELFTEST_MAGIC = 4,
};

struct SimListHead {
    SimListHead * volatile next;
    SimListHead * volatile prev;
};

struct SimRbNode {
    SimRbNode * volatile parent;
    SimRbNode * volatile left;
    SimRbNode * volatile right;
    volatile uint8_t color;
    uint8_t pad[7];
};

struct alignas(64) SimCfsNode {
    SimRbNode rb;          /* 32B */
    SimListHead cfs_node;  /* 16B */
    uint64_t vruntime;     /* 8B */
    uint64_t node_id;      /* 8B -> first 64B cacheline */
    uint32_t owner_cpu;
    volatile uint32_t queued;
    uint64_t seen_epoch;
    uint64_t magic;
    uint64_t pad[5];
};
static_assert(sizeof(SimCfsNode) == 128, "SimCfsNode must be 2 cachelines");

struct alignas(64) SimCfsRq {
    std::atomic<uint32_t> lock;
    uint32_t cpu_id;
    uint32_t nr_running;
    uint32_t migrations;
    SimRbNode * volatile rb_root;
    SimRbNode * volatile rb_leftmost;
    SimListHead cfs_tasks;
    uint64_t magic;
    uint64_t verify_epoch;
};
static_assert(sizeof(SimCfsRq) == 64, "SimCfsRq hot header must fit in 1 cacheline");

struct alignas(64) CfsSharedState {
    const char *test_name;
    int nthreads;
    int num_rqs;
    int entities_per_cpu;
    int total_nodes;
    int selftest;
    std::atomic<int> abort_flag;
    std::atomic<int> inject_armed;
    SimCfsRq *rqs;
    SimCfsNode *nodes;
    // Indexed by physical slot and protected by the same rq locks as the node.
    std::vector<uint64_t> expected_vruntime;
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

static inline SimCfsNode *rb_to_node(SimRbNode *r)
{
    return reinterpret_cast<SimCfsNode *>(
        reinterpret_cast<char *>(r) - offsetof(SimCfsNode, rb));
}

static inline SimCfsNode *list_to_node(SimListHead *lh)
{
    return reinterpret_cast<SimCfsNode *>(
        reinterpret_cast<uintptr_t>(lh) - offsetof(SimCfsNode, cfs_node));
}

static inline bool node_less(const SimCfsNode *a, const SimCfsNode *b)
{
    if (a->vruntime != b->vruntime)
        return a->vruntime < b->vruntime;
    return a->node_id < b->node_id;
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

static void dump_cfs_rq(const CfsSharedState *st, const SimCfsRq *rq, int reporter_cpu,
                        const char *reason)
{
    uint8_t raw[64];
    std::memcpy(raw, rq, sizeof(raw));
    fprintf(stderr,
            "=== %s FAULT: %s on worker=%d rq_cpu=%u (nthreads=%d num_rqs=%d) ===\n"
            "  rq=%p nr_running=%u rb_root=%p rb_leftmost=%p cfs_tasks={next=%p, prev=%p} mig=%lu\n",
            st->test_name, reason, reporter_cpu, rq->cpu_id, st->nthreads, st->num_rqs,
            static_cast<const void *>(rq), rq->nr_running,
            static_cast<void *>(rq->rb_root), static_cast<void *>(rq->rb_leftmost),
            static_cast<void *>(rq->cfs_tasks.next), static_cast<void *>(rq->cfs_tasks.prev),
            static_cast<unsigned long>(rq->migrations));
    fprintf(stderr, "  cfs_rq 64B line:");
    for (int i = 0; i < 64; ++i) {
        if ((i % 16) == 0)
            fprintf(stderr, "\n    [%02d]:", i);
        fprintf(stderr, " %02x", raw[i]);
    }
    fprintf(stderr, "\n");
    std::fflush(stderr);
}

[[noreturn]] static void fail_cfs(CfsSharedState *st, SimCfsRq *rq1, SimCfsRq *rq2,
                                  int reporter_cpu, const char *reason, const char *detail)
{
    st->abort_flag.store(1, std::memory_order_release);
    if (rq1)
        dump_cfs_rq(st, rq1, reporter_cpu, reason);
    if (rq2 && rq2 != rq1)
        dump_cfs_rq(st, rq2, reporter_cpu, reason);
    if (rq2 && rq2 != rq1)
        rq2->lock.store(0U, std::memory_order_release);
    if (rq1)
        rq1->lock.store(0U, std::memory_order_release);
    report_fail_msg("%s: %s (worker=%d rq=%u): %s",
                    st->test_name, reason, reporter_cpu, rq1 ? rq1->cpu_id : 0U, detail);
}

static bool cfs_lock_one(CfsSharedState *st, SimCfsRq *rq)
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

static inline void cfs_unlock_one(SimCfsRq *rq)
{
#ifdef __aarch64__
    /* The store clears the FIRST byte of the 32-bit lock word — only the
     * little-endian byte lane holds the 0/1 mutex state. */
    static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
                  "stlrb unlock targets the little-endian mutex byte");
    volatile auto *lp = reinterpret_cast<volatile uint8_t *>(&rq->lock);
    __asm__ volatile("stlrb wzr, [%x[p]]" : : [p] "r"(lp) : "memory");
#else
    rq->lock.store(0U, std::memory_order_release);
#endif
}

static bool double_rq_lock(CfsSharedState *st, SimCfsRq *a, SimCfsRq *b)
{
    SimCfsRq *first = (a < b) ? a : b;
    SimCfsRq *second = (a < b) ? b : a;
    if (!cfs_lock_one(st, first))
        return false;
    if (second != first && !cfs_lock_one(st, second)) {
        cfs_unlock_one(first);
        return false;
    }
    return true;
}

static void double_rq_unlock(SimCfsRq *a, SimCfsRq *b)
{
    SimCfsRq *first = (a < b) ? a : b;
    SimCfsRq *second = (a < b) ? b : a;
    if (second != first)
        cfs_unlock_one(second);
    cfs_unlock_one(first);
}

static bool is_valid_node_ptr(const CfsSharedState *st, const SimCfsNode *n)
{
    if (!n)
        return false;
    uintptr_t u = reinterpret_cast<uintptr_t>(n);
    uintptr_t lo = reinterpret_cast<uintptr_t>(st->nodes);
    uintptr_t hi = reinterpret_cast<uintptr_t>(st->nodes + st->total_nodes);
    if (u < lo || u >= hi)
        return false;
    return ((u - lo) % sizeof(SimCfsNode)) == 0ULL;
}

static bool is_valid_rb_ptr(const CfsSharedState *st, const SimRbNode *r)
{
    if (!r)
        return false;
    uintptr_t u = reinterpret_cast<uintptr_t>(r);
    return is_valid_node_ptr(st, reinterpret_cast<const SimCfsNode *>(u - offsetof(SimCfsNode, rb)));
}

/* Check whether pointer aliases ANY SimCfsRq::cfs_tasks sentinel (catches sanxia cross-rq splice) */
static int find_sentinel_rq_idx(const CfsSharedState *st, const SimListHead *lh)
{
    uintptr_t u = reinterpret_cast<uintptr_t>(lh);
    uintptr_t base = reinterpret_cast<uintptr_t>(&st->rqs[0].cfs_tasks);
    if (u < base)
        return -1;
    uintptr_t diff = u - base;
    if ((diff % sizeof(SimCfsRq)) == 0ULL) {
        size_t idx = diff / sizeof(SimCfsRq);
        if (idx < static_cast<size_t>(st->num_rqs))
            return static_cast<int>(idx);
    }
    return -1;
}

static void rb_rotate_left(SimCfsRq *rq, SimRbNode *x)
{
    SimRbNode *y = x->right;
    x->right = y->left;
    if (y->left)
        y->left->parent = x;
    y->parent = x->parent;
    if (!x->parent)
        raw_str_ptr(&rq->rb_root, y);
    else if (x == x->parent->left)
        raw_str_ptr(&x->parent->left, y);
    else
        raw_str_ptr(&x->parent->right, y);
    y->left = x;
    x->parent = y;
}

static void rb_rotate_right(SimCfsRq *rq, SimRbNode *x)
{
    SimRbNode *y = x->left;
    x->left = y->right;
    if (y->right)
        y->right->parent = x;
    y->parent = x->parent;
    if (!x->parent)
        raw_str_ptr(&rq->rb_root, y);
    else if (x == x->parent->right)
        raw_str_ptr(&x->parent->right, y);
    else
        raw_str_ptr(&x->parent->left, y);
    y->right = x;
    x->parent = y;
}

static void rb_insert_cached(SimCfsRq *rq, SimCfsNode *node, bool skip_rb_store)
{
    SimRbNode *z = &node->rb;
    z->left = nullptr;
    z->right = nullptr;
    z->color = RB_RED;

    SimRbNode *y = nullptr;
    SimRbNode *x = raw_ldr_ptr(&rq->rb_root);
    bool leftmost = true;

    while (x) {
        y = x;
        if (node_less(node, rb_to_node(x))) {
            x = x->left;
        } else {
            x = x->right;
            leftmost = false;
        }
    }

    z->parent = y;
    if (skip_rb_store) {
        /* Fault injection: Case 4/5/20261103rbcx exact torn update (nr_running increments without RB root) */
        if (y)
            raw_str_ptr(&y->left, z);
        return;
    }

    if (!y)
        raw_str_ptr(&rq->rb_root, z);
    else if (node_less(node, rb_to_node(y)))
        raw_str_ptr(&y->left, z);
    else
        raw_str_ptr(&y->right, z);

    if (leftmost)
        raw_str_ptr(&rq->rb_leftmost, z);

    while (z->parent && z->parent->color == RB_RED) {
        SimRbNode *gp = z->parent->parent;
        if (!gp)
            break;
        if (z->parent == gp->left) {
            SimRbNode *u = gp->right;
            if (u && u->color == RB_RED) {
                z->parent->color = RB_BLACK;
                u->color = RB_BLACK;
                gp->color = RB_RED;
                z = gp;
            } else {
                if (z == z->parent->right) {
                    z = z->parent;
                    rb_rotate_left(rq, z);
                }
                z->parent->color = RB_BLACK;
                if (z->parent->parent) {
                    z->parent->parent->color = RB_RED;
                    rb_rotate_right(rq, z->parent->parent);
                }
            }
        } else {
            SimRbNode *u = gp->left;
            if (u && u->color == RB_RED) {
                z->parent->color = RB_BLACK;
                u->color = RB_BLACK;
                gp->color = RB_RED;
                z = gp;
            } else {
                if (z == z->parent->left) {
                    z = z->parent;
                    rb_rotate_right(rq, z);
                }
                z->parent->color = RB_BLACK;
                if (z->parent->parent) {
                    z->parent->parent->color = RB_RED;
                    rb_rotate_left(rq, z->parent->parent);
                }
            }
        }
    }
    SimRbNode *root = raw_ldr_ptr(&rq->rb_root);
    if (root)
        root->color = RB_BLACK;
}

static SimRbNode *rb_min(SimRbNode *n)
{
    while (n && n->left)
        n = n->left;
    return n;
}

static SimRbNode *rb_next_node(SimRbNode *n)
{
    if (!n)
        return nullptr;
    if (n->right)
        return rb_min(n->right);
    SimRbNode *p = n->parent;
    while (p && n == p->right) {
        n = p;
        p = p->parent;
    }
    return p;
}

static void rb_transplant(SimCfsRq *rq, SimRbNode *u, SimRbNode *v, SimRbNode **v_parent)
{
    if (!u->parent)
        raw_str_ptr(&rq->rb_root, v);
    else if (u == u->parent->left)
        raw_str_ptr(&u->parent->left, v);
    else
        raw_str_ptr(&u->parent->right, v);
    if (v)
        v->parent = u->parent;
    *v_parent = u->parent;
}

static inline bool rb_is_black(const SimRbNode *n)
{
    return !n || n->color == RB_BLACK;
}

static void rb_erase_fixup(SimCfsRq *rq, SimRbNode *x, SimRbNode *xp)
{
    while (x != raw_ldr_ptr(&rq->rb_root) && rb_is_black(x)) {
        if (!xp)
            break;
        if (x == xp->left) {
            SimRbNode *w = xp->right;
            if (!w) {
                x = xp;
                xp = x->parent;
                continue;
            }
            if (w->color == RB_RED) {
                w->color = RB_BLACK;
                xp->color = RB_RED;
                rb_rotate_left(rq, xp);
                w = xp->right;
            }
            if (!w || (rb_is_black(w->left) && rb_is_black(w->right))) {
                if (w)
                    w->color = RB_RED;
                x = xp;
                xp = x->parent;
            } else {
                if (rb_is_black(w->right)) {
                    if (w->left)
                        w->left->color = RB_BLACK;
                    w->color = RB_RED;
                    rb_rotate_right(rq, w);
                    w = xp->right;
                }
                if (w) {
                    w->color = xp->color;
                    if (w->right)
                        w->right->color = RB_BLACK;
                }
                xp->color = RB_BLACK;
                rb_rotate_left(rq, xp);
                x = raw_ldr_ptr(&rq->rb_root);
                break;
            }
        } else {
            SimRbNode *w = xp->left;
            if (!w) {
                x = xp;
                xp = x->parent;
                continue;
            }
            if (w->color == RB_RED) {
                w->color = RB_BLACK;
                xp->color = RB_RED;
                rb_rotate_right(rq, xp);
                w = xp->left;
            }
            if (!w || (rb_is_black(w->right) && rb_is_black(w->left))) {
                if (w)
                    w->color = RB_RED;
                x = xp;
                xp = x->parent;
            } else {
                if (rb_is_black(w->left)) {
                    if (w->right)
                        w->right->color = RB_BLACK;
                    w->color = RB_RED;
                    rb_rotate_left(rq, w);
                    w = xp->left;
                }
                if (w) {
                    w->color = xp->color;
                    if (w->left)
                        w->left->color = RB_BLACK;
                }
                xp->color = RB_BLACK;
                rb_rotate_right(rq, xp);
                x = raw_ldr_ptr(&rq->rb_root);
                break;
            }
        }
    }
    if (x)
        x->color = RB_BLACK;
}

static void rb_erase_cached(SimCfsRq *rq, SimCfsNode *node)
{
    SimRbNode *z = &node->rb;
    if (raw_ldr_ptr(&rq->rb_leftmost) == z)
        raw_str_ptr(&rq->rb_leftmost, rb_next_node(z));

    SimRbNode *y = z;
    uint8_t y_orig_color = y->color;
    SimRbNode *x = nullptr;
    SimRbNode *xp = nullptr;

    if (!z->left) {
        x = z->right;
        rb_transplant(rq, z, z->right, &xp);
    } else if (!z->right) {
        x = z->left;
        rb_transplant(rq, z, z->left, &xp);
    } else {
        y = rb_min(z->right);
        y_orig_color = y->color;
        x = y->right;
        if (y->parent == z) {
            xp = y;
        } else {
            SimRbNode *unused_p = nullptr;
            rb_transplant(rq, y, y->right, &unused_p);
            xp = y->parent;
            if (unused_p != y->parent)
                xp = unused_p;
            y->right = z->right;
            y->right->parent = y;
        }
        SimRbNode *unused2 = nullptr;
        rb_transplant(rq, z, y, &unused2);
        y->left = z->left;
        y->left->parent = y;
        y->color = z->color;
    }

    if (y_orig_color == RB_BLACK)
        rb_erase_fixup(rq, x, xp);

    z->parent = nullptr;
    z->left = nullptr;
    z->right = nullptr;
}

static inline void list_add_head(SimListHead *n, SimListHead *head, bool half_only)
{
    SimListHead *first = raw_ldr_ptr(&head->next);
    raw_str_ptr(&n->next, first);
    raw_str_ptr(&n->prev, head);
    raw_str_ptr(&head->next, n);
    if (!half_only)
        raw_str_ptr(&first->prev, n);
}

static inline void list_del_init(SimListHead *entry)
{
    SimListHead *prev = raw_ldr_ptr(&entry->prev);
    SimListHead *next = raw_ldr_ptr(&entry->next);
    raw_str_ptr(&next->prev, prev);
    raw_str_ptr(&prev->next, next);
    raw_str_ptr(&entry->next, entry);
    raw_str_ptr(&entry->prev, entry);
}

/* Full structural invariant validator for CFS RB-tree + cfs_tasks list */
static bool validate_cfs_rq_locked(CfsSharedState *st, SimCfsRq *rq, SimCfsRq *peer_rq,
                                   int reporter_cpu, const char *phase)
{
    auto invalid = [&](const char *reason, const char *detail) {
        if (reporter_cpu >= 0)
            fail_cfs(st, rq, peer_rq, reporter_cpu, reason, detail);
        dump_cfs_rq(st, rq, reporter_cpu, reason);
        log_error("%s: %s rq=%td: %s", st->test_name, reason, rq - st->rqs, detail);
        return false;
    };
    if (rq->magic != CFS_RQ_MAGIC || rq->cpu_id != static_cast<uint32_t>(rq - st->rqs)) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "%s magic=0x%016lX cpu_id=%u",
                      phase, static_cast<unsigned long>(rq->magic), rq->cpu_id);
        return invalid("CFS_RQ_HEADER_CORRUPTED", msg);
    }

    SimRbNode *root = raw_ldr_ptr(&rq->rb_root);
    SimRbNode *leftmost = raw_ldr_ptr(&rq->rb_leftmost);
    const uint32_t nr = rq->nr_running;

    /* Exact Cases 4, 5, 20261103rbcx: nr_running > 0 while rb_root/rb_leftmost is NULL */
    if (nr == 0U && (root != nullptr || leftmost != nullptr)) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "%s nr_running==0 but rb_root=%p rb_leftmost=%p",
                      phase, static_cast<void *>(root), static_cast<void *>(leftmost));
        return invalid("RB_NONNULL_ZERO_NR", msg);
    }
    if (nr > 0U && (root == nullptr || leftmost == nullptr)) {
        char msg[192];
        std::snprintf(msg, sizeof(msg),
                      "%s Mode C (set_next_entity NULL+0x40): nr_running=%u but rb_root=%p rb_leftmost=%p",
                      phase, nr, static_cast<void *>(root), static_cast<void *>(leftmost));
        return invalid("RB_EMPTY_NONZERO_NR_RUNNING", msg);
    }

    // Skip sequence zero on rollover, keeping consecutive epochs distinct.
    constexpr uint64_t sequence_mask = (uint64_t{1} << 48) - 1;
    if ((++rq->verify_epoch & sequence_mask) == 0)
        ++rq->verify_epoch;
    const uint64_t local_seq = rq->verify_epoch & sequence_mask;
    const uint64_t epoch =
        (static_cast<uint64_t>(rq->cpu_id + 1U) << 48) | local_seq;
    uint32_t rb_count = 0;
    SimRbNode *computed_leftmost = nullptr;

    if (root) {
        if (!is_valid_rb_ptr(st, root)) {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "%s corrupted rb_root=%p", phase, static_cast<void *>(root));
            return invalid("RB_ROOT_BAD_PTR", msg);
        }
        if (root->parent != nullptr || root->color != RB_BLACK) {
            return invalid("RB_ROOT_INVARIANT", phase);
        }

        struct Frame {
            SimRbNode *node;
            int black_count;
            const SimCfsNode *lower;
            const SimCfsNode *upper;
        };
        Frame stack[64];
        int sp = 0;
        int ref_bh = -1;
        stack[sp++] = {root, 1, nullptr, nullptr};

        while (sp > 0) {
            Frame f = stack[--sp];
            SimRbNode *n = f.node;
            SimCfsNode *cn = rb_to_node(n);

            const auto index = cn - st->nodes;
            if (cn->node_id != static_cast<uint64_t>(index + 1) ||
                (n->color != RB_RED && n->color != RB_BLACK)) {
                char msg[160];
                std::snprintf(msg, sizeof(msg), "%s slot=%td id=%" PRIu64 " color=%u",
                              phase, index, cn->node_id, n->color);
                return invalid("RB_NODE_ID_OR_COLOR", msg);
            }
            if ((f.lower && !node_less(f.lower, cn)) || (f.upper && !node_less(cn, f.upper))) {
                char msg[160];
                std::snprintf(msg, sizeof(msg), "%s node=%" PRIu64 " key=%" PRIu64,
                              phase, cn->node_id, cn->vruntime);
                return invalid("RB_BST_ANCESTOR_ORDER", msg);
            }
            if (cn->magic != CFS_NODE_MAGIC || cn->queued != 1U ||
                cn->owner_cpu != rq->cpu_id || cn->seen_epoch == epoch) {
                char msg[192];
                std::snprintf(msg, sizeof(msg),
                              "%s node=%p magic=0x%016lX queued=%u owner=%u (want %u) epoch=%lu/%lu",
                              phase, static_cast<void *>(cn), static_cast<unsigned long>(cn->magic),
                              cn->queued, cn->owner_cpu, rq->cpu_id,
                              static_cast<unsigned long>(cn->seen_epoch),
                              static_cast<unsigned long>(epoch));
                return invalid("RB_NODE_INVARIANT", msg);
            }
            const uint64_t expected = st->expected_vruntime[index];
            if (std::memcmp(&cn->vruntime, &expected, sizeof(expected)) != 0) {
                char msg[160];
                std::snprintf(msg, sizeof(msg), "%s node=%" PRIu64 " vruntime=%" PRIu64
                              " expected=%" PRIu64, phase, cn->node_id, cn->vruntime, expected);
                return invalid("CFS_VRUNTIME_MISMATCH", msg);
            }
            cn->seen_epoch = epoch;
            rb_count++;
            if (rb_count > static_cast<uint32_t>(st->total_nodes)) {
                return invalid("RB_TREE_CYCLE_OR_OVERFLOW", phase);
            }

            if (!computed_leftmost || node_less(cn, rb_to_node(computed_leftmost)))
                computed_leftmost = n;

            if (n->left) {
                if (!is_valid_rb_ptr(st, n->left) || n->left->parent != n) {
                    return invalid("RB_LEFT_PARENT_BROKEN", phase);
                }
                if (n->color == RB_RED && n->left->color == RB_RED) {
                    return invalid("RB_RED_RED_VIOLATION", phase);
                }
                if (sp >= 64)
                    return invalid("RB_DEPTH_OVERFLOW", phase);
                stack[sp++] = {n->left, f.black_count + (n->left->color == RB_BLACK ? 1 : 0), f.lower, cn};
            } else {
                int leaf_bh = f.black_count + 1;
                if (ref_bh < 0)
                    ref_bh = leaf_bh;
                else if (leaf_bh != ref_bh)
                    return invalid("RB_BLACK_HEIGHT_MISMATCH", phase);
            }

            if (n->right) {
                if (!is_valid_rb_ptr(st, n->right) || n->right->parent != n) {
                    return invalid("RB_RIGHT_PARENT_BROKEN", phase);
                }
                if (n->color == RB_RED && n->right->color == RB_RED) {
                    return invalid("RB_RED_RED_VIOLATION", phase);
                }
                if (sp >= 64)
                    return invalid("RB_DEPTH_OVERFLOW", phase);
                stack[sp++] = {n->right, f.black_count + (n->right->color == RB_BLACK ? 1 : 0), cn, f.upper};
            } else {
                int leaf_bh = f.black_count + 1;
                if (ref_bh < 0)
                    ref_bh = leaf_bh;
                else if (leaf_bh != ref_bh)
                    return invalid("RB_BLACK_HEIGHT_MISMATCH", phase);
            }
        }
    }

    if (rb_count != nr) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "%s rb_count=%u != nr_running=%u", phase, rb_count, nr);
        return invalid("RB_COUNT_MISMATCH", msg);
    }

    if (leftmost != computed_leftmost) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "%s rb_leftmost=%p != computed_min=%p",
                      phase, static_cast<void *>(leftmost), static_cast<void *>(computed_leftmost));
        return invalid("RB_LEFTMOST_MISMATCH", msg);
    }

    /* Check head->prev first (matches kernel load_balance / detach_tasks backwards scan) */
    SimListHead *head = &rq->cfs_tasks;
    SimListHead *head_prev = raw_ldr_ptr(&head->prev);
    int head_prev_sent = find_sentinel_rq_idx(st, head_prev);
    if (head_prev_sent >= 0 && static_cast<uint32_t>(head_prev_sent) != rq->cpu_id) {
        char msg[224];
        std::snprintf(msg, sizeof(msg),
                      "%s sanxia cross-rq cfs_tasks splice: rq(%u)->prev points to &rq(%d)->cfs_tasks (%p)",
                      phase, rq->cpu_id, head_prev_sent, static_cast<void *>(head_prev));
        return invalid("CROSS_RQ_LIST_SPLICE", msg);
    }

    /* Validate cfs_tasks doubly-linked list + cross-RQ sentinel protection (Case 9 & sanxia) */
    uint32_t list_count = 0;
    SimListHead *cur = head;

    for (int step = 0; step <= st->total_nodes + 1; ++step) {
        SimListHead *nxt = raw_ldr_ptr(&cur->next);
        int sent_rq = find_sentinel_rq_idx(st, nxt);
        if (sent_rq >= 0) {
            if (static_cast<uint32_t>(sent_rq) != rq->cpu_id) {
                char msg[224];
                std::snprintf(msg, sizeof(msg),
                              "%s sanxia cross-rq cfs_tasks splice: rq(%u) links into &rq(%d)->cfs_tasks (%p)",
                              phase, rq->cpu_id, sent_rq, static_cast<void *>(nxt));
                return invalid("CROSS_RQ_LIST_SPLICE", msg);
            }
            if (raw_ldr_ptr(&nxt->prev) != cur) {
                char msg[160];
                std::snprintf(msg, sizeof(msg), "%s list tail prev=%p != cur=%p",
                              phase, static_cast<void *>(nxt->prev), static_cast<void *>(cur));
                return invalid("CFS_LIST_HALF_UPDATE", msg);
            }
            break;
        }

        if (reinterpret_cast<uintptr_t>(nxt) < offsetof(SimCfsNode, cfs_node)) {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "%s corrupted cfs_tasks next=%p", phase, static_cast<void *>(nxt));
            return invalid("CFS_LIST_BAD_PTR", msg);
        }

        SimCfsNode *cn = list_to_node(nxt);
        if (!is_valid_node_ptr(st, cn)) {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "%s list next=%p outside node pool", phase, static_cast<void *>(nxt));
            return invalid("CFS_LIST_OUT_OF_RANGE", msg);
        }
        if (raw_ldr_ptr(&nxt->prev) != cur) {
            char msg[160];
            std::snprintf(msg, sizeof(msg),
                          "%s Case 9 half-updated list: node=%lu next->prev=%p != cur=%p",
                          phase, static_cast<unsigned long>(cn->node_id),
                          static_cast<void *>(nxt->prev), static_cast<void *>(cur));
            return invalid("CFS_LIST_HALF_UPDATE", msg);
        }
        if (cn->magic != CFS_NODE_MAGIC || cn->owner_cpu != rq->cpu_id ||
            cn->queued != 1U || cn->seen_epoch != epoch) {
            char msg[192];
            std::snprintf(msg, sizeof(msg),
                          "%s list/rb desync node=%lu owner=%u (want %u) queued=%u epoch=%lu/%lu",
                          phase, static_cast<unsigned long>(cn->node_id), cn->owner_cpu,
                          rq->cpu_id, cn->queued, static_cast<unsigned long>(cn->seen_epoch),
                          static_cast<unsigned long>(epoch));
            return invalid("CFS_LIST_RB_DESYNC", msg);
        }
        list_count++;
        cur = nxt;
    }

    if (list_count != nr) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "%s cfs_tasks count=%u != nr_running=%u",
                      phase, list_count, nr);
        return invalid("CFS_LIST_COUNT_MISMATCH", msg);
    }
    return true;
}

static bool local_cfs_churn_step(CfsSharedState *st, int worker_cpu, int rq_idx,
                                 uint64_t *rng, uint64_t *ops)
{
    SimCfsRq *rq = &st->rqs[rq_idx];
    if (!cfs_lock_one(st, rq))
        return false;

    validate_cfs_rq_locked(st, rq, nullptr, worker_cpu, "local_pre");

    if (rq->nr_running > 0U) {
        SimRbNode *first_rb = raw_ldr_ptr(&rq->rb_leftmost);
        SimCfsNode *node = rb_to_node(first_rb);

        rb_erase_cached(rq, node);
        list_del_init(&node->cfs_node);
        node->queued = 0;
        rq->nr_running--;

        validate_cfs_rq_locked(st, rq, nullptr, worker_cpu, "local_mid_dequeued");

        const uint64_t delta = 1ULL + (xorshift64(rng) & 7ULL);
        node->vruntime += delta;
        st->expected_vruntime[node - st->nodes] += delta;

        bool skip_rb = false;
        if (rq->nr_running == 0U && st->selftest == SELFTEST_RB_LOSS &&
            st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
            skip_rb = true;
        }
        bool half_list = false;
        if (st->selftest == SELFTEST_LIST_HALF &&
            st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
            half_list = true;
        }

        node->queued = 1U;
        rq->nr_running++;
        rb_insert_cached(rq, node, skip_rb);
        list_add_head(&node->cfs_node, &rq->cfs_tasks, half_list);
        arm64_dmb_ish();

        if (st->selftest == SELFTEST_RB_LOSS &&
            st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
            /* If rq wasn't empty, directly inject Case 4/5 signature: nr_running >= 1 while rb_leftmost == NULL */
            raw_str_ptr(&rq->rb_leftmost, static_cast<SimRbNode *>(nullptr));
        }

        if (st->selftest == SELFTEST_MAGIC &&
            st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
            rq->magic ^= 1ULL;
        }

        validate_cfs_rq_locked(st, rq, nullptr, worker_cpu, "local_post");
        (*ops)++;
    }

    cfs_unlock_one(rq);
    return true;
}

static bool load_balance_migrate_step(CfsSharedState *st, int worker_cpu, int src_idx, int dst_idx,
                                      uint64_t *ops)
{
    if (src_idx == dst_idx)
        return true;

    SimCfsRq *src = &st->rqs[src_idx];
    SimCfsRq *dst = &st->rqs[dst_idx];
    if (!double_rq_lock(st, src, dst))
        return false;

    validate_cfs_rq_locked(st, src, dst, worker_cpu, "lb_src_pre");
    validate_cfs_rq_locked(st, dst, src, worker_cpu, "lb_dst_pre");

    if (src->nr_running > 1U) {
        /* detach_tasks: walk from src->cfs_tasks.prev (list_last_entry) */
        SimListHead *tail = raw_ldr_ptr(&src->cfs_tasks.prev);
        if (find_sentinel_rq_idx(st, tail) >= 0) {
            fail_cfs(st, src, dst, worker_cpu, "DETACH_TAIL_IS_SENTINEL", "nr_running>1 but tail is sentinel");
        }
        SimCfsNode *node = list_to_node(tail);
        if (!is_valid_node_ptr(st, node) || node->owner_cpu != src->cpu_id) {
            fail_cfs(st, src, dst, worker_cpu, "DETACH_FOREIGN_NODE", "load_balance tail invalid");
        }

        rb_erase_cached(src, node);
        list_del_init(&node->cfs_node);
        node->queued = 0;
        node->seen_epoch = 0ULL;
        src->nr_running--;

        node->owner_cpu = dst->cpu_id;
        node->vruntime += 2ULL;
        st->expected_vruntime[node - st->nodes] += 2ULL;
        node->queued = 1U;
        dst->nr_running++;

        if (st->selftest == SELFTEST_CROSS_RQ_LINK &&
            st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
            /* Fault injection: reproduce exact sanxia rq(49)<->rq(58) cross-rq cfs_tasks splice */
            raw_str_ptr(&src->cfs_tasks.prev, &dst->cfs_tasks);
            raw_str_ptr(&dst->cfs_tasks.next, &src->cfs_tasks);
            arm64_dmb_ish();
        } else {
            rb_insert_cached(dst, node, false);
            list_add_head(&node->cfs_node, &dst->cfs_tasks, false);
            dst->migrations++;
            arm64_dmb_ish();
        }

        validate_cfs_rq_locked(st, src, dst, worker_cpu, "lb_src_post");
        validate_cfs_rq_locked(st, dst, src, worker_cpu, "lb_dst_post");
        (*ops)++;
    }

    double_rq_unlock(src, dst);
    return true;
}

static int parse_selftest(const char *s, const char *name)
{
    if (std::strcmp(s, "off") == 0 || std::strcmp(s, "0") == 0)
        return SELFTEST_OFF;
    if (std::strcmp(s, "rb_loss") == 0 || std::strcmp(s, "1") == 0)
        return SELFTEST_RB_LOSS;
    if (std::strcmp(s, "list_half") == 0 || std::strcmp(s, "2") == 0)
        return SELFTEST_LIST_HALF;
    if (std::strcmp(s, "cross_rq_link") == 0 || std::strcmp(s, "3") == 0)
        return SELFTEST_CROSS_RQ_LINK;
    if (std::strcmp(s, "magic") == 0 || std::strcmp(s, "4") == 0)
        return SELFTEST_MAGIC;
    log_error("%s: invalid selftest \"%s\" (valid: off|rb_loss|list_half|cross_rq_link|magic)",
              name, s);
    return -1;
}

static int cfs_rbtree_init(struct test *test)
{
    const int nth = thread_count();
    if (nth <= 0 || nth > CFS_MAX_CPUS) {
        log_error("cfs_rbtree_list_coherence: unsupported thread_count=%d", nth);
        return EXIT_FAILURE;
    }

    const char *st_str = get_testspecific_knob_value_string(test, "selftest", "off");
    const int st_mode = parse_selftest(st_str, "cfs_rbtree_list_coherence");
    if (st_mode < 0)
        return EXIT_FAILURE;

    int epc = static_cast<int>(
        get_testspecific_knob_value_int(test, "entities_per_cpu", CFS_DEFAULT_ENTITIES));
    if (epc < 2)
        epc = 2;
    if (epc > CFS_MAX_ENTITIES_PER_CPU)
        epc = CFS_MAX_ENTITIES_PER_CPU;

    auto *st = new CfsSharedState{};
    if (!st)
        return EXIT_FAILURE;

    st->test_name = "cfs_rbtree_list_coherence";
    st->nthreads = nth;
    st->num_rqs = (nth == 1) ? 4 : nth;
    st->entities_per_cpu = epc;
    st->total_nodes = st->num_rqs * epc;
    st->expected_vruntime.resize(st->total_nodes);
    st->selftest = st_mode;
    st->abort_flag.store(0, std::memory_order_relaxed);
    st->inject_armed.store(st_mode != SELFTEST_OFF ? 1 : 0, std::memory_order_relaxed);

    st->rqs = static_cast<SimCfsRq *>(
        aligned_alloc_safe(64, static_cast<size_t>(st->num_rqs) * sizeof(SimCfsRq)));
    st->nodes = static_cast<SimCfsNode *>(
        aligned_alloc_safe(64, static_cast<size_t>(st->total_nodes) * sizeof(SimCfsNode)));
    st->local_ops = static_cast<uint64_t *>(
        aligned_alloc_safe(64, static_cast<size_t>(nth) * 64));

    if (!st->rqs || !st->nodes || !st->local_ops) {
        free(st->rqs);
        free(st->nodes);
        free(st->local_ops);
        delete st;
        return EXIT_FAILURE;
    }

    for (int c = 0; c < st->num_rqs; ++c)
        new (&st->rqs[c]) SimCfsRq{};
    std::memset(st->nodes, 0, static_cast<size_t>(st->total_nodes) * sizeof(SimCfsNode));
    std::memset(st->local_ops, 0, static_cast<size_t>(nth) * 64);

    for (int c = 0; c < st->num_rqs; ++c) {
        SimCfsRq *rq = &st->rqs[c];
        rq->lock.store(0U, std::memory_order_relaxed);
        rq->cpu_id = static_cast<uint32_t>(c);
        rq->nr_running = 0;
        rq->migrations = 0;
        rq->rb_root = nullptr;
        rq->rb_leftmost = nullptr;
        rq->cfs_tasks.next = &rq->cfs_tasks;
        rq->cfs_tasks.prev = &rq->cfs_tasks;
        rq->magic = CFS_RQ_MAGIC;
        rq->verify_epoch = 0;
    }

    for (int c = 0; c < st->num_rqs; ++c) {
        SimCfsRq *rq = &st->rqs[c];
        for (int j = 0; j < epc; ++j) {
            int idx = c * epc + j;
            SimCfsNode *n = &st->nodes[idx];
            n->node_id = static_cast<uint64_t>(idx + 1);
            n->vruntime = static_cast<uint64_t>(j * 16 + c);
            st->expected_vruntime[idx] = static_cast<uint64_t>(j * 16 + c);
            n->owner_cpu = static_cast<uint32_t>(c);
            n->queued = 1U;
            n->magic = CFS_NODE_MAGIC;
            rq->nr_running++;
            rb_insert_cached(rq, n, false);
            list_add_head(&n->cfs_node, &rq->cfs_tasks, false);
        }
    }

    test->data = st;
    return EXIT_SUCCESS;
}

static int cfs_rbtree_run(struct test *test, int cpu)
{
    auto *st = static_cast<CfsSharedState *>(test->data);
    if (!st)
        return EXIT_FAILURE;

    uint64_t ops = 0;
    uint64_t rng = random64();
    if (rng == 0)
        rng = 1;  // xorshift64 has a fixed point at zero.
    const int numa_stride = std::max(1, st->num_rqs / 4);
    const uint64_t batch_limit = 512ULL;

    do {
        for (uint64_t b = 0; b < batch_limit; ++b) {
            if (st->abort_flag.load(std::memory_order_relaxed) != 0)
                break;

            if (st->nthreads == 1) {
                int c = static_cast<int>(b & 3U);
                int dst = (c + 1 + static_cast<int>(xorshift64(&rng) % 3U)) % st->num_rqs;
                if (!local_cfs_churn_step(st, cpu, c, &rng, &ops))
                    break;
                if (!load_balance_migrate_step(st, cpu, c, dst, &ops))
                    break;
            } else {
                if (!local_cfs_churn_step(st, cpu, cpu, &rng, &ops))
                    break;
                if ((b & 1U) == 0U) {
                    int hop = static_cast<int>(1U + (xorshift64(&rng) % 3U));
                    int peer = (cpu + hop * numa_stride) % st->num_rqs;
                    if (peer == cpu)
                        peer = (cpu + 1) % st->num_rqs;
                    int src = ((b & 2U) == 0U) ? cpu : peer;
                    int dst = (src == cpu) ? peer : cpu;
                    if (!load_balance_migrate_step(st, cpu, src, dst, &ops))
                        break;
                }
            }
        }
    } while (st->abort_flag.load(std::memory_order_relaxed) == 0 && test_time_condition(test));

    st->local_ops[static_cast<size_t>(cpu) * 8ULL] = ops;
    return EXIT_SUCCESS;
}

static int cfs_rbtree_cleanup(struct test *test)
{
    auto *st = static_cast<CfsSharedState *>(test->data);
    int ret = EXIT_SUCCESS;
    if (!st)
        return ret;

    if (st->abort_flag.load(std::memory_order_relaxed) == 0) {
        uint64_t operations = 0;
        uint64_t migrations = 0;
        uint64_t total_nr = 0;
        for (int cpu = 0; cpu < st->nthreads; ++cpu)
            operations += st->local_ops[static_cast<size_t>(cpu) * 8];
        if (st->selftest != SELFTEST_OFF) {
            log_error("%s: selftest %s", st->test_name, st->inject_armed.load() ?
                      "did not trigger" : "fault was injected but not detected");
            ret = EXIT_FAILURE;
        }
        for (int c = 0; c < st->num_rqs; ++c) {
            SimCfsRq *rq = &st->rqs[c];
            if (!validate_cfs_rq_locked(st, rq, nullptr, -1, "cleanup")) {
                ret = EXIT_FAILURE;
                break;
            }
            total_nr += rq->nr_running;
            migrations += rq->migrations;
        }
        log_info("%s: operations=%" PRIu64 " migrations=%" PRIu64, st->test_name, operations, migrations);
        if (ret == EXIT_SUCCESS && total_nr != static_cast<uint64_t>(st->total_nodes)) {
            log_error("%s: cleanup conservation mismatch sum(nr_running)=%lu != total_nodes=%d",
                      st->test_name, static_cast<unsigned long>(total_nr), st->total_nodes);
            ret = EXIT_FAILURE;
        }
    }

    free(st->rqs);
    free(st->nodes);
    free(st->local_ops);
    delete st;
    test->data = nullptr;
    return ret;
}

} // namespace

DECLARE_TEST(cfs_rbtree_list_coherence,
             "ARM64 CFS intrusive rb_root_cached + cfs_tasks list coherence probe "
             "under double_rq_lock migration: catches Cases 4/5/20261103rbcx empty RB "
             "with nr_running>0, Case 9 half-list update, and sanxia cross-rq splice")
    .test_init = cfs_rbtree_init,
    .test_run = cfs_rbtree_run,
    .test_cleanup = cfs_rbtree_cleanup,
    .fracture_loop_count = -1,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
