/**
 * @copyright
 * Copyright 2026 SDCShield Contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * @test @b kernel_sched_qspin_repro
 * @parblock
 * Live Linux kernel scheduler + qspinlock + /proc coherence stress reproducer.
 *
 * Unlike purely userspace coherence probes, this test drives real kernel paths
 * implicated across all Kunpeng 920 production vmcores in qiling-vmcore:
 *   1. Cross-NUMA task migration via `sched_setaffinity` + `sched_yield`
 *      (`try_to_wake_up -> select_task_rq_fair -> migrate_task_rq_fair -> rq->lock`).
 *   2. Kernel futex hash-bucket spinlock + sleep/wakeup schedule transitions
 *      (`FUTEX_WAIT_PRIVATE` / `FUTEX_WAKE_PRIVATE` -> `__schedule -> rq->curr`).
 *   3. `eventfd` + `epoll_wait` waitqueue spinlocks (`ep_poll_callback`).
 *   4. Cross-thread `/proc/self/task/<tid>/stat` reads concurrently probing
 *      live `rq` / `task_struct` state while targets migrate across CPUs.
 *   5. Sharded `pthread_mutex` critical sections checking monotonic counter
 *      conservation & magic sentinel integrity, plus a peer stall watchdog.
 *
 * Saves and restores each worker thread's original CPU affinity mask cleanly
 * on exit so subsequent tests in the same Sandstone invocation remain pinned.
 *
 * Knobs:
 *   -O kernel_sched_qspin_repro.selftest=off|data|stall
 *   -O kernel_sched_qspin_repro.stall_ms=8000
 *   -O kernel_sched_qspin_repro.cross_numa=1
 * @endparblock
 */

#include "sandstone.h"
#include "sandstone_p.h"
#include "sandstone_utils.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

namespace {

constexpr int KREPRO_MAX_CPUS = 1024;
constexpr int KREPRO_SHARDS = 4;
constexpr uint64_t KREPRO_MAGIC = 0x4B524550524F3932ULL; /* "KREPRO92" */

enum KernelSelftestMode {
    SELFTEST_OFF = 0,
    SELFTEST_DATA = 1,
    SELFTEST_STALL = 2,
};

struct alignas(64) KernelShard {
    pthread_mutex_t mtx;
    uint64_t seq;
    uint64_t checksum;
    uint64_t magic;
    std::atomic<uint32_t> futex_word;
    uint32_t pad32;
};

struct alignas(64) WorkerTrack {
    std::atomic<uint64_t> heartbeat_ns;
    uint64_t ops;
    std::atomic<int> tid;
    std::atomic<int> active;
    uint64_t commits[KREPRO_SHARDS];
    uint64_t proc_reads;
    uint64_t futex_waits;
    uint64_t migrations_requested;
    uint64_t migrations_succeeded;
    uint64_t cross_node_observed;
};

struct alignas(64) KernelReproState {
    const char *test_name;
    int nthreads;
    int selftest;
    int stall_ms;
    int max_sys_cpu;
    bool expect_cross_node;
    std::vector<std::vector<int>> migration_targets;
    std::atomic<int> abort_flag;
    std::atomic<int> inject_armed;
    KernelShard *shards;
    WorkerTrack *workers;
};

static inline uint64_t mono_ns()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

static int parse_selftest(const char *s, const char *name)
{
    if (std::strcmp(s, "off") == 0 || std::strcmp(s, "0") == 0)
        return SELFTEST_OFF;
    if (std::strcmp(s, "data") == 0 || std::strcmp(s, "1") == 0)
        return SELFTEST_DATA;
    if (std::strcmp(s, "stall") == 0 || std::strcmp(s, "2") == 0)
        return SELFTEST_STALL;
    log_error("%s: invalid selftest \"%s\" (valid: off|data|stall)", name, s);
    return -1;
}

static bool validate_proc_stat_buf(const char *buf, size_t len, int expected_tid,
                                   int max_sys_cpu, char *err, size_t err_len)
{
    if (len == 0 || buf[len] != '\0') {
        std::snprintf(err, err_len, "empty/unterminated /proc stat");
        return false;
    }

    char *endp = nullptr;
    long parsed_tid = std::strtol(buf, &endp, 10);
    if (endp == buf || parsed_tid != static_cast<long>(expected_tid)) {
        std::snprintf(err, err_len, "tid mismatch got=%ld want=%d", parsed_tid, expected_tid);
        return false;
    }

    const char *lparen = std::strchr(endp, '(');
    const char *rparen = std::strrchr(buf, ')');
    if (!lparen || !rparen || rparen <= lparen) {
        std::snprintf(err, err_len, "malformed comm parens in /proc stat");
        return false;
    }

    const char *p = rparen + 1;
    while (*p == ' ')
        ++p;
    const char state = *p;
    if (!std::strchr("RSDTtWXZPI", state)) {
        std::snprintf(err, err_len, "unexpected task state '%c' (0x%02x)",
                      std::isprint(static_cast<unsigned char>(state)) ? state : '?',
                      static_cast<unsigned int>(static_cast<unsigned char>(state)));
        return false;
    }

    /* Field #3 is state, #39 is last executed CPU (36 space-separated integers after state) */
    ++p;
    long fields[40];
    int nfields = 0;
    while (*p && nfields < 40) {
        while (*p == ' ')
            ++p;
        if (!*p || *p == '\n')
            break;
        char *next = nullptr;
        fields[nfields++] = std::strtol(p, &next, 10);
        if (next == p)
            break;
        p = next;
    }
    if (nfields < 37) {
        std::snprintf(err, err_len, "truncated /proc stat (%d fields after state)", nfields);
        return false;
    }
    long last_cpu = fields[35]; /* field #39 (1-based: 1=pid,2=comm,3=state -> +36th -> index 35) */
    if (last_cpu < 0 || last_cpu > static_cast<long>(max_sys_cpu + 64)) {
        std::snprintf(err, err_len, "invalid processor cpu=%ld in /proc stat", last_cpu);
        return false;
    }
    return true;
}

static void check_peer_watchdogs(KernelReproState *st, int cpu, uint64_t now_ns)
{
    if (st->nthreads < 2)
        return;
    const uint64_t limit_ns = static_cast<uint64_t>(st->stall_ms) * 1000000ULL;
    for (int offset = 1; offset <= 4 && offset < st->nthreads; ++offset) {
        int peer = (cpu + offset) % st->nthreads;
        if (st->workers[peer].active.load(std::memory_order_acquire) == 0)
            continue;
        uint64_t hb = st->workers[peer].heartbeat_ns.load(std::memory_order_acquire);
        if (hb != 0ULL && now_ns > hb && (now_ns - hb) > limit_ns) {
            st->abort_flag.store(1, std::memory_order_release);
            report_fail_msg("%s: worker %d detected peer %d (tid=%d) stalled for %lu ms "
                            "(limit=%d ms, ops=%lu)",
                            st->test_name, cpu, peer,
                            st->workers[peer].tid.load(std::memory_order_relaxed),
                            static_cast<unsigned long>((now_ns - hb) / 1000000ULL),
                            st->stall_ms,
                            static_cast<unsigned long>(st->workers[peer].ops));
        }
    }
}

static int kernel_repro_init(struct test *test)
{
    const int nth = thread_count();
    if (nth <= 0 || nth > KREPRO_MAX_CPUS) {
        log_error("kernel_sched_qspin_repro: unsupported thread_count=%d", nth);
        return EXIT_FAILURE;
    }

    const char *st_str = get_testspecific_knob_value_string(test, "selftest", "off");
    const int st_mode = parse_selftest(st_str, "kernel_sched_qspin_repro");
    if (st_mode < 0)
        return EXIT_FAILURE;

    if (st_mode == SELFTEST_STALL && nth < 2) {
        log_error("kernel_sched_qspin_repro: selftest=stall requires >=2 threads (got %d) "
                  "so a peer detects the kernel stall", nth);
        return EXIT_FAILURE;
    }

    int stall_ms = static_cast<int>(get_testspecific_knob_value_int(test, "stall_ms", 8000));
    if (stall_ms < 500)
        stall_ms = 500;
    bool cross_numa = get_testspecific_knob_value_int(test, "cross_numa", 1) != 0;

    if (st_mode == SELFTEST_STALL &&
        sApp->current_test_duration < std::chrono::milliseconds(stall_ms + 2000)) {
        log_error("kernel_sched_qspin_repro: selftest=stall needs -t >= %dms (stall_ms=%d)",
                  stall_ms + 2000, stall_ms);
        return EXIT_FAILURE;
    }

    auto *st = new KernelReproState{};
    st->test_name = "kernel_sched_qspin_repro";
    st->nthreads = nth;
    st->selftest = st_mode;
    st->stall_ms = stall_ms;
    st->inject_armed.store(st_mode != SELFTEST_OFF, std::memory_order_relaxed);
    // device_info is restricted to this child slice. test_init itself is pinned to one CPU.
    st->max_sys_cpu = std::max(0L, sysconf(_SC_NPROCESSORS_CONF));
    st->migration_targets.resize(device_count());
    for (int i = 0; i < device_count(); ++i) {
        st->max_sys_cpu = std::max(st->max_sys_cpu, int(device_info[i].cpu_number));
        auto &targets = st->migration_targets[i];
        if (cross_numa && device_info[i].numa_id >= 0) {
            for (int j = 0; j < device_count(); ++j)
                if (device_info[j].numa_id >= 0 && device_info[j].numa_id != device_info[i].numa_id)
                    targets.push_back(j);
        }
        if (!targets.empty()) {
            st->expect_cross_node = true;
        } else {
            for (int j = 0; j < device_count(); ++j)
                if (j != i)
                    targets.push_back(j);
        }
    }

    st->shards = static_cast<KernelShard *>(
        aligned_alloc_safe(64, KREPRO_SHARDS * sizeof(KernelShard)));
    st->workers = static_cast<WorkerTrack *>(
        aligned_alloc_safe(64, static_cast<size_t>(nth) * sizeof(WorkerTrack)));

    if (!st->shards || !st->workers) {
        free(st->shards);
        free(st->workers);
        delete st;
        return EXIT_FAILURE;
    }

    for (int i = 0; i < KREPRO_SHARDS; ++i)
        new (&st->shards[i]) KernelShard{};
    for (int i = 0; i < nth; ++i)
        new (&st->workers[i]) WorkerTrack{};

    for (int i = 0; i < KREPRO_SHARDS; ++i) {
        pthread_mutex_init(&st->shards[i].mtx, nullptr);
        st->shards[i].seq = 0;
        st->shards[i].checksum = 0;
        st->shards[i].magic = KREPRO_MAGIC;
        st->shards[i].futex_word.store(0U, std::memory_order_relaxed);
    }

    test->data = st;
    return EXIT_SUCCESS;
}

static int kernel_repro_run(struct test *test, int cpu)
{
    auto *st = static_cast<KernelReproState *>(test->data);
    auto &wk = st->workers[cpu];
    // Linux may require a kernel cpumask wider than libc's fixed cpu_set_t.
    std::vector<cpu_set_t> original(1);
    while (sched_getaffinity(0, original.size() * sizeof(cpu_set_t), original.data()) != 0) {
        if (errno != EINVAL) {
            st->abort_flag.store(1);
            report_fail_msg("%s: affinity snapshot unavailable: %s", st->test_name, std::strerror(errno));
        }
        original.resize(original.size() * 2);
    }
    const size_t mask_bytes = original.size() * sizeof(cpu_set_t);
    std::vector<cpu_set_t> target_mask(original.size());
    auto cleanup = scopeExit([&] {
        wk.active.store(0, std::memory_order_release);
        if (sched_setaffinity(0, mask_bytes, original.data()) != 0) {
            st->abort_flag.store(1);
            log_error("%s: failed to restore worker affinity: %s", st->test_name, std::strerror(errno));
        }
    });
    auto_fd efd(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
    if (efd < 0) {
        st->abort_flag.store(1);
        report_fail_msg("%s: eventfd setup unavailable on worker %d: %s", st->test_name, cpu, std::strerror(errno));
    }
    auto_fd epfd(epoll_create1(EPOLL_CLOEXEC));
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = efd;
    if (epfd < 0 || epoll_ctl(epfd, EPOLL_CTL_ADD, efd, &ev) != 0) {
        st->abort_flag.store(1);
        report_fail_msg("%s: eventfd/epoll setup unavailable on worker %d: %s",
                        st->test_name, cpu, std::strerror(errno));
    }

    wk.tid.store(static_cast<int>(syscall(SYS_gettid)), std::memory_order_relaxed);
    wk.heartbeat_ns.store(mono_ns(), std::memory_order_release);
    wk.active.store(1, std::memory_order_release);
    int cpu_cursor = cpu;
    unsigned observed_cpu, observed_node;
    if (syscall(SYS_getcpu, &observed_cpu, &observed_node, nullptr) < 0 ||
        static_cast<int>(observed_cpu) != device_info[cpu].cpu_number) {
        st->abort_flag.store(1);
        report_fail_msg("%s: unable to observe initial worker pin on CPU %d",
                        st->test_name, device_info[cpu].cpu_number);
    }
    unsigned start_node = observed_node;
    uint64_t ops = 0;
    const uint64_t batch_limit = 64ULL;

    do {
        if (st->selftest == SELFTEST_STALL && cpu == 0 &&
            st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {

            /* Intentional freeze while active==1 so peer worker catches stall */
            while (st->abort_flag.load(std::memory_order_relaxed) == 0 &&
                   test_time_condition(test)) {
                struct timespec st_ts = {0, 20000000L}; /* 20ms */
                nanosleep(&st_ts, nullptr);
            }
            break;
        }

        for (uint64_t b = 0; b < batch_limit; ++b) {
            if (st->abort_flag.load(std::memory_order_relaxed) != 0)
                break;

            /* 1. Kernel futex / mutex shard contention */
            const int shard_idx = static_cast<int>((static_cast<uint64_t>(cpu) + b) % KREPRO_SHARDS);
            KernelShard *sh = &st->shards[shard_idx];

            int mrc = pthread_mutex_lock(&sh->mtx);
            if (mrc != 0) {
                st->abort_flag.store(1, std::memory_order_release);
                report_fail_msg("%s: pthread_mutex_lock failed on cpu %d: %d",
                                st->test_name, cpu, mrc);
            }

            if (st->selftest == SELFTEST_DATA &&
                st->inject_armed.exchange(0, std::memory_order_acq_rel) == 1) {
                sh->magic ^= 1ULL;
            }

            if (sh->magic != KREPRO_MAGIC || sh->checksum != (sh->seq * 0x9E3779B97F4A7C15ULL)) {
                uint64_t got_magic = sh->magic;
                uint64_t got_seq = sh->seq;
                uint64_t got_sum = sh->checksum;
                pthread_mutex_unlock(&sh->mtx);
                st->abort_flag.store(1, std::memory_order_release);
                report_fail_msg("%s: kernel-contended shard %d corrupted on cpu %d "
                                "(magic=0x%016lX seq=%lu sum=0x%016lX)",
                                st->test_name, shard_idx, cpu,
                                static_cast<unsigned long>(got_magic),
                                static_cast<unsigned long>(got_seq),
                                static_cast<unsigned long>(got_sum));
            }
            sh->seq++;
            sh->checksum = sh->seq * 0x9E3779B97F4A7C15ULL;
            pthread_mutex_unlock(&sh->mtx);
            ++wk.commits[shard_idx];

            /* 2. Futex wait/wake triggering kernel futex_wait_queue + __schedule + ttwu */
            sh->futex_word.store(0U, std::memory_order_release);
            syscall(SYS_futex, reinterpret_cast<uint32_t *>(&sh->futex_word), FUTEX_WAKE_PRIVATE,
                    1, nullptr, nullptr, 0);
            if ((b & 7ULL) == 0ULL) {
                uint32_t expected = 1U;
                sh->futex_word.store(expected, std::memory_order_release);
                struct timespec wait_ts = {0, 20000L}; /* 20us bounded kernel wait */
                long frc = syscall(SYS_futex, reinterpret_cast<uint32_t *>(&sh->futex_word),
                                   FUTEX_WAIT_PRIVATE, expected, &wait_ts, nullptr, 0);
                if (frc != 0 && errno != EAGAIN && errno != ETIMEDOUT && errno != EINTR) {
                    st->abort_flag.store(1, std::memory_order_release);
                    report_fail_msg("%s: SYS_futex WAIT error on cpu %d: %s",
                                    st->test_name, cpu, std::strerror(errno));
                }
                sh->futex_word.store(0U, std::memory_order_release);
                ++wk.futex_waits;
            }

            /* 3. eventfd + epoll_wait waitqueue spinlock stress */
            uint64_t val = 1ULL;
            if (write(efd, &val, sizeof(val)) == static_cast<ssize_t>(sizeof(val))) {
                struct epoll_event out_ev;
                int nready = epoll_wait(epfd, &out_ev, 1, 0);
                if (nready < 0 && errno != EINTR) {
                    st->abort_flag.store(1, std::memory_order_release);



                    report_fail_msg("%s: epoll_wait failed on cpu %d: %s",
                                    st->test_name, cpu, std::strerror(errno));
                }
                uint64_t drained = 0;
                ssize_t drain_rc = read(efd, &drained, sizeof(drained));
                if (drain_rc < 0 && errno != EAGAIN && errno != EINTR) {
                    st->abort_flag.store(1, std::memory_order_release);



                    report_fail_msg("%s: eventfd read failed on cpu %d: %s",
                                    st->test_name, cpu, std::strerror(errno));
                }
            }


            if (device_count() > 1 && (b & 3ULL) == 0ULL) {

                const auto &targets = st->migration_targets[cpu_cursor];
                int next = targets[random32() % targets.size()];
                int next_cpu = device_info[next].cpu_number;
                CPU_ZERO_S(mask_bytes, target_mask.data());
                CPU_SET_S(next_cpu, mask_bytes, target_mask.data());
                ++wk.migrations_requested;
                if (sched_setaffinity(0, mask_bytes, target_mask.data()) != 0) {
                    st->abort_flag.store(1);
                    report_fail_msg("%s: migration to CPU %d unavailable: %s", st->test_name,
                                    next_cpu, std::strerror(errno));
                }
                ++wk.migrations_succeeded;
                sched_yield();
                unsigned new_cpu, new_node;
                if (syscall(SYS_getcpu, &new_cpu, &new_node, nullptr) != 0 ||
                    static_cast<int>(new_cpu) != next_cpu) {
                    st->abort_flag.store(1);
                    report_fail_msg("%s: unable to confirm migration to CPU %d", st->test_name, next_cpu);
                }
                wk.cross_node_observed += new_node != observed_node;
                observed_node = new_node;
                cpu_cursor = next;
            }

            /* 5. /proc/self/task/<tid>/stat concurrent kernel task/rq readback */
            if ((b & 15ULL) == 0ULL) {
                int target_tid = wk.tid.load();
                if (st->nthreads >= 2) {
                    int peer = static_cast<int>(random32() % static_cast<uint64_t>(st->nthreads));
                    if (st->workers[peer].active.load(std::memory_order_acquire) != 0) {
                        int ptid = st->workers[peer].tid.load(std::memory_order_relaxed);
                        if (ptid > 0)
                            target_tid = ptid;
                    }
                }
                char path[96];
                std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", target_tid);
                int pfd = open(path, O_RDONLY | O_CLOEXEC);
                if (pfd >= 0) {
                    char pbuf[1024];
                    ssize_t n = read(pfd, pbuf, sizeof(pbuf) - 1);
                    close(pfd);
                    if (n > 0) {
                        pbuf[n] = '\0';
                        char perr[160];
                        if (!validate_proc_stat_buf(pbuf, static_cast<size_t>(n),
                                                    target_tid, st->max_sys_cpu,
                                                    perr, sizeof(perr))) {
                            st->abort_flag.store(1, std::memory_order_release);



                            report_fail_msg("%s: invalid /proc stat for tid %d on cpu %d: %s",
                                            st->test_name, target_tid, cpu, perr);
                        }
                        wk.proc_reads++;
                    }
                }
            }

            ++ops;
        }

        uint64_t now = mono_ns();
        wk.heartbeat_ns.store(now, std::memory_order_release);
        wk.ops = ops;
        check_peer_watchdogs(st, cpu, now);
    } while (st->abort_flag.load(std::memory_order_relaxed) == 0 && test_time_condition(test));

    log_info("%s: worker=%d initial_cpu=%u initial_node=%u last_cpu=%d last_node=%u "
             "ops=%" PRIu64 " requested=%" PRIu64 " succeeded=%" PRIu64 " observed_cross_node=%" PRIu64,
             st->test_name, cpu, observed_cpu, start_node, device_info[cpu_cursor].cpu_number, observed_node,
             ops, wk.migrations_requested, wk.migrations_succeeded, wk.cross_node_observed);
    return EXIT_SUCCESS;
}

static int kernel_repro_cleanup(struct test *test)
{
    auto *st = static_cast<KernelReproState *>(test->data);
    int ret = EXIT_SUCCESS;
    if (!st)
        return ret;

    if (st->abort_flag.load(std::memory_order_relaxed) == 0) {
        uint64_t expected[KREPRO_SHARDS]{};
        uint64_t requested = 0, succeeded = 0, cross_node = 0;
        uint64_t ops = 0, waits = 0;
        for (int cpu = 0; cpu < st->nthreads; ++cpu) {
            auto &wk = st->workers[cpu];
            for (int i = 0; i < KREPRO_SHARDS; ++i)
                expected[i] += wk.commits[i];
            requested += wk.migrations_requested;
            succeeded += wk.migrations_succeeded;
            cross_node += wk.cross_node_observed;
            ops += wk.ops;
            waits += wk.futex_waits;
        }
        log_info("%s: ops=%" PRIu64 " futex_waits=%" PRIu64 " migration_requests=%" PRIu64
                 " migration_successes=%" PRIu64 " observed_cross_node=%" PRIu64,
                 st->test_name, ops, waits, requested, succeeded, cross_node);
        if (requested != succeeded || (device_count() > 1 && !succeeded) ||
            (st->expect_cross_node && !cross_node)) {
            log_error("%s: migration coverage incomplete (selected CPUs=%d, cross-node required=%d)",
                      st->test_name, device_count(), st->expect_cross_node);
            ret = EXIT_FAILURE;
        }
        for (int i = 0; i < KREPRO_SHARDS; ++i) {
            KernelShard *sh = &st->shards[i];
            uint64_t expected_sum = expected[i] * 0x9E3779B97F4A7C15ULL;
            if (sh->magic != KREPRO_MAGIC || std::memcmp(&sh->seq, &expected[i], sizeof(sh->seq)) ||
                std::memcmp(&sh->checksum, &expected_sum, sizeof(sh->checksum))) {
                log_error("%s: cleanup shard %d corrupted (magic=%#" PRIx64 " seq=%" PRIu64
                          " committed=%" PRIu64 " sum=%#" PRIx64 " expected_sum=%#" PRIx64 ")",
                          st->test_name, i, sh->magic, sh->seq, expected[i], sh->checksum, expected_sum);
                ret = EXIT_FAILURE;
                break;
            }
        }
    }

    for (int i = 0; i < KREPRO_SHARDS; ++i)
        pthread_mutex_destroy(&st->shards[i].mtx);

    free(st->shards);
    free(st->workers);
    delete st;
    test->data = nullptr;
    return ret;
}

} // namespace

DECLARE_TEST(kernel_sched_qspin_repro,
             "Live Linux kernel scheduler + qspinlock + futex + epoll + /proc "
             "cross-NUMA stress reproducer targeting Kunpeng 920 production "
             "failure paths")
    .test_init = kernel_repro_init,
    .test_run = kernel_repro_run,
    .test_cleanup = kernel_repro_cleanup,
    .fracture_loop_count = -1,
    .quality_level = TEST_QUALITY_BETA,
END_DECLARE_TEST
