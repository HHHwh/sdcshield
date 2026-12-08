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

enum WorkerStage { Shard, Futex, Eventfd, Migration, Proc, InjectedStall };

static const char *stage_name(WorkerStage stage)
{
    switch (stage) {
    case Shard: return "shard";
    case Futex: return "futex";
    case Eventfd: return "eventfd";
    case Migration: return "migration";
    case Proc: return "proc";
    case InjectedStall: return "injected-stall";
    }
    return "unknown";
}

struct alignas(64) WorkerTrack {
    std::atomic<uint64_t> heartbeat_ns;
    std::atomic<uint64_t> ops;
    std::atomic<WorkerStage> stage;
    std::atomic<int> tid;
    std::atomic<int> active;
    uint64_t commits[KREPRO_SHARDS];
    uint64_t proc_self_reads;
    uint64_t proc_peer_reads;
    uint64_t proc_peer_exits;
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
    bool expect_cross_node;
    std::vector<std::vector<int>> migration_targets;
    std::atomic<int> abort_flag;
    std::atomic<int> inject_armed;
    std::atomic<bool> injection_detected;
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
                                   char *err, size_t err_len)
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
    if (!state || !std::strchr("RSDTtWXZPI", state)) {
        std::snprintf(err, err_len, "unexpected task state '%c' (0x%02x)",
                      std::isprint(static_cast<unsigned char>(state)) ? state : '?',
                      static_cast<unsigned int>(static_cast<unsigned char>(state)));
        return false;
    }

    /* Field #3 is state, #39 is last executed CPU (36 space-separated integers after state) */
    ++p;
    long last_cpu = -1;
    for (int field = 4; field <= 39; ++field) {
        while (*p == ' ')
            ++p;
        char *next = nullptr;
        long value = std::strtol(p, &next, 10);
        if (next == p || (*next && *next != ' ' && *next != '\n')) {
            std::snprintf(err, err_len, "invalid/truncated /proc stat at field %d", field);
            return false;
        }
        if (field == 39)
            last_cpu = value;
        p = next;
    }
    for (int i = 0; i < device_count(); ++i)
        if (device_info[i].cpu_number == last_cpu)
            return true;
    std::snprintf(err, err_len, "processor cpu=%ld outside selected slice", last_cpu);
    return false;
}

struct StallObservation {
    uint64_t heartbeat;
    uint64_t first_seen;
};

static void check_peer_watchdogs(KernelReproState *st, int cpu, uint64_t now_ns,
                                 uint64_t observer_gap, StallObservation (&observations)[4])
{
    const uint64_t limit_ns = static_cast<uint64_t>(st->stall_ms) * 1000000ULL;
    for (int offset = 1; offset <= 4 && offset < st->nthreads; ++offset) {
        int peer = (cpu + offset) % st->nthreads;
        auto &worker = st->workers[peer];
        auto &sample = observations[offset - 1];
        uint64_t heartbeat = worker.heartbeat_ns.load(std::memory_order_acquire);
        if (!worker.active.load(std::memory_order_acquire) || !heartbeat || observer_gap >= limit_ns ||
            now_ns <= heartbeat || now_ns - heartbeat <= limit_ns) {
            sample = {};
            continue;
        }
        if (sample.heartbeat != heartbeat) {
            sample = {heartbeat, now_ns};
            continue;
        }
        if (now_ns - sample.first_seen < 50000000ULL)
            continue;
        auto stage = worker.stage.load(std::memory_order_relaxed);
        auto ops = worker.ops.load(std::memory_order_relaxed);
        if (worker.heartbeat_ns.load(std::memory_order_acquire) != heartbeat ||
            !worker.active.load(std::memory_order_acquire))
            continue;
        if (st->selftest == SELFTEST_STALL && peer == 0 && stage == InjectedStall)
            st->injection_detected.store(true, std::memory_order_release);
        st->abort_flag.store(1, std::memory_order_release);
        report_fail_msg("%s: worker %d detected peer %d (tid=%d) stalled for %" PRIu64
                        " ms (limit=%d ms, stage=%s, ops=%" PRIu64 ", observer_gap_ms=%" PRIu64
                        ", confirmed_ms=%" PRIu64 "); scheduler or syscall delays require kernel evidence",
                        st->test_name, cpu, peer, worker.tid.load(), uint64_t((now_ns - heartbeat) / 1000000),
                        st->stall_ms, stage_name(stage), ops, uint64_t(observer_gap / 1000000),
                        uint64_t((now_ns - sample.first_seen) / 1000000));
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

    auto stall_knob = get_testspecific_knob_value_int(test, "stall_ms", 8000);
    int stall_ms = static_cast<int>(std::clamp<int64_t>(stall_knob, 500, INT32_MAX - 2000));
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
    st->migration_targets.resize(device_count());
    for (int i = 0; i < device_count(); ++i) {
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
        int rc = pthread_mutex_init(&st->shards[i].mtx, nullptr);
        if (rc != 0) {
            log_skip(OSResourceIssueSkipCategory, "%s: mutex init unavailable: %s", st->test_name, std::strerror(rc));
            for (int j = 0; j < i; ++j)
                pthread_mutex_destroy(&st->shards[j].mtx);
            free(st->shards);
            free(st->workers);
            delete st;
            return EXIT_SKIP;
        }
        st->shards[i].seq = 0;
        st->shards[i].checksum = 0;
        st->shards[i].magic = KREPRO_MAGIC;
        st->shards[i].futex_word.store(0U, std::memory_order_relaxed);
    }

    test->data = st;
    return EXIT_SUCCESS;
}

// All calls in this helper operate on the worker's private eventfd.
static void check_eventfd(KernelReproState *st, int efd, int epfd)
{
    const uint64_t one = 1;
    ssize_t written;
    do {
        written = write(efd, &one, sizeof(one));
    } while (written < 0 && errno == EINTR);
    if (written != sizeof(one)) {
        st->abort_flag.store(1);
        report_fail_msg("%s: eventfd write returned %zd (%s)", st->test_name, written,
                        written < 0 ? std::strerror(errno) : "short write");
    }
    epoll_event out{};
    int ready;
    do {
        ready = epoll_wait(epfd, &out, 1, 0);
    } while (ready < 0 && errno == EINTR);
    if (ready != 1 || out.events != EPOLLIN || out.data.fd != efd) {
        st->abort_flag.store(1);
        report_fail_msg("%s: epoll ready=%d events=%#x fd=%d expected_fd=%d (%s)", st->test_name,
                        ready, out.events, out.data.fd, efd, ready < 0 ? std::strerror(errno) : "readiness mismatch");
    }
    uint64_t drained = 0;
    ssize_t bytes;
    do {
        bytes = read(efd, &drained, sizeof(drained));
    } while (bytes < 0 && errno == EINTR);
    if (bytes != sizeof(one) || std::memcmp(&drained, &one, sizeof(one)) != 0) {
        st->abort_flag.store(1);
        report_fail_msg("%s: eventfd read bytes=%zd value=%#" PRIx64 " expected=1 (%s)",
                        st->test_name, bytes, drained, bytes < 0 ? std::strerror(errno) : "data mismatch");
    }
}

static void read_task_stat(KernelReproState *st, int cpu, int target)
{
    auto &wk = st->workers[cpu];
    int tid = st->workers[target].tid.load(std::memory_order_relaxed);
    char path[96];
    std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
    int fd;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    auto_fd file(fd);
    char buf[1024];
    ssize_t bytes = -1;
    if (fd >= 0) {
        do {
            bytes = read(fd, buf, sizeof(buf) - 1);
        } while (bytes < 0 && errno == EINTR);
    }
    if (bytes <= 0) {
        int error = bytes < 0 ? errno : 0;
        if (target != cpu && (bytes == 0 || error == ENOENT || error == ESRCH) &&
            !st->workers[target].active.load(std::memory_order_acquire)) {
            ++wk.proc_peer_exits;
            return;
        }
        st->abort_flag.store(1);
        report_fail_msg("%s: procfs sample unavailable tid=%d during %s (%s)", st->test_name,
                        tid, fd < 0 ? "open" : "read", bytes == 0 ? "empty read" : std::strerror(error));
    }
    buf[bytes] = '\0';
    char err[160];
    if (!validate_proc_stat_buf(buf, static_cast<size_t>(bytes), tid, err, sizeof(err))) {
        st->abort_flag.store(1);
        report_fail_msg("%s: invalid /proc stat for tid %d on cpu %d: %s", st->test_name, tid, cpu, err);
    }
    if (target == cpu)
        ++wk.proc_self_reads;
    else
        ++wk.proc_peer_reads;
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
    uint64_t last_watch = mono_ns();
    wk.heartbeat_ns.store(last_watch, std::memory_order_release);
    wk.active.store(1, std::memory_order_release);
    StallObservation observations[4]{};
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
            wk.stage.store(InjectedStall, std::memory_order_release);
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

            wk.stage.store(Shard, std::memory_order_relaxed);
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
                if (st->selftest == SELFTEST_DATA && got_magic == (KREPRO_MAGIC ^ 1ULL))
                    st->injection_detected.store(true, std::memory_order_release);
                report_fail_msg("%s: kernel-contended shard %d corrupted on cpu %d "
                                "(magic=0x%016lX seq=%lu sum=0x%016lX)",
                                st->test_name, shard_idx, cpu,
                                static_cast<unsigned long>(got_magic),
                                static_cast<unsigned long>(got_seq),
                                static_cast<unsigned long>(got_sum));
            }
            sh->seq++;
            sh->checksum = sh->seq * 0x9E3779B97F4A7C15ULL;
            mrc = pthread_mutex_unlock(&sh->mtx);
            if (mrc != 0) {
                st->abort_flag.store(1);
                report_fail_msg("%s: pthread_mutex_unlock failed on worker %d: %s",
                                st->test_name, cpu, std::strerror(mrc));
            }
            ++wk.commits[shard_idx];

            wk.stage.store(Futex, std::memory_order_relaxed);
            /* 2. Futex wait/wake triggering kernel futex_wait_queue + __schedule + ttwu */
            sh->futex_word.store(0U, std::memory_order_release);
            if (syscall(SYS_futex, reinterpret_cast<uint32_t *>(&sh->futex_word), FUTEX_WAKE_PRIVATE,
                        1, nullptr, nullptr, 0) < 0) {
                st->abort_flag.store(1);
                report_fail_msg("%s: SYS_futex WAKE failed: %s", st->test_name, std::strerror(errno));
            }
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

            wk.stage.store(Eventfd, std::memory_order_relaxed);
            check_eventfd(st, efd, epfd);

            if (device_count() > 1 && (b & 3ULL) == 0ULL) {
                wk.stage.store(Migration, std::memory_order_relaxed);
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

            if ((b & 15ULL) == 0ULL) {
                wk.stage.store(Proc, std::memory_order_relaxed);
                int target = cpu;
                if ((b & 16ULL) && st->nthreads > 1) {
                    int peer = (cpu + 1 + random32() % (st->nthreads - 1)) % st->nthreads;
                    if (st->workers[peer].active.load(std::memory_order_acquire))
                        target = peer;
                }
                read_task_stat(st, cpu, target);
            }

            wk.ops.store(++ops, std::memory_order_relaxed);
            wk.heartbeat_ns.store(mono_ns(), std::memory_order_release);
        }

        uint64_t now = mono_ns();
        if (!st->abort_flag.load(std::memory_order_acquire))
            check_peer_watchdogs(st, cpu, now, now - last_watch, observations);
        last_watch = now;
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

    if (st->selftest != SELFTEST_OFF && !st->injection_detected.load()) {
        log_error("%s: SELFTEST_INCOMPLETE: %s injection %s; workers stopped before the expected diagnostic "
                  "(duration or loop budget exhausted, or worker error)", st->test_name,
                  st->selftest == SELFTEST_STALL ? "stall" : "data",
                  st->inject_armed.load() ? "was not reached" : "was applied");
        ret = EXIT_FAILURE;
    }
    if (st->abort_flag.load(std::memory_order_relaxed) == 0 && ret == EXIT_SUCCESS) {
        uint64_t expected[KREPRO_SHARDS]{};
        uint64_t requested = 0, succeeded = 0, cross_node = 0;
        uint64_t self_reads = 0, peer_reads = 0, peer_exits = 0, ops = 0, waits = 0;
        for (int cpu = 0; cpu < st->nthreads; ++cpu) {
            auto &wk = st->workers[cpu];
            for (int i = 0; i < KREPRO_SHARDS; ++i)
                expected[i] += wk.commits[i];
            if (!wk.proc_self_reads) {
                log_error("%s: no valid self procfs samples on worker %d", st->test_name, cpu);
                ret = EXIT_FAILURE;
            }
            requested += wk.migrations_requested;
            succeeded += wk.migrations_succeeded;
            cross_node += wk.cross_node_observed;
            self_reads += wk.proc_self_reads;
            peer_reads += wk.proc_peer_reads;
            peer_exits += wk.proc_peer_exits;
            ops += wk.ops.load();
            waits += wk.futex_waits;
        }
        log_info("%s: ops=%" PRIu64 " futex_waits=%" PRIu64 " migration_requests=%" PRIu64
                 " migration_successes=%" PRIu64 " observed_cross_node=%" PRIu64
                 " self_proc_reads=%" PRIu64 " peer_proc_reads=%" PRIu64 " exited_peers=%" PRIu64,
                 st->test_name, ops, waits, requested, succeeded, cross_node, self_reads, peer_reads, peer_exits);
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
