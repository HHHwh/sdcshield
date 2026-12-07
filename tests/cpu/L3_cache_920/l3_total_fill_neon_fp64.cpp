/*  l3_total_fill_neon_fp64 — L3-total capacity fill (2026-12-03,
 *  replaces the redundant memcpy_l3_cache_size_neon_fp64 copy twin).
 *
 *  The per-cluster L3 tests (llc_randomized_load, llc_uniform_load,
 *  memcpy_l3_cache_size) size themselves to ONE cluster slice, so none
 *  of them ever fills the whole host's L3.  This test sizes its shared
 *  window to the SUM of all unique L3 instances read from sysfs,
 *  deduplicated by cache id (or shared_cpu_list when id is absent) —
 *  the measured lab fleet spans 96 MB (0105/0201/0202, 4x24MB),
 *  128 MB (0101/0103/0203, 4x32MB), 192 MB (0102, 8x24MB) and
 *  224 MB (0104, 4x56MB).  Each thread owns every f64x2 slot congruent
 *  to cpu (mod 512) — one vector per 8 KB band — and roams random
 *  bands, so the working set spreads across every L3 slice; the
 *  delayed full-slot re-verification sweep is the element-exact check.
 *
 *  Probe honesty: the framework's device_info is NOT usable for the
 *  total — inside the child restrict_topology() re-points it to the
 *  selected device range, so under -n 1 it reports one L3 slice
 *  (measured: 24MB instead of the host's 96MB).  The sysfs scan of
 *  every CPU's cache/index3 entry gives the full host picture.  If
 *  sysfs reports no
 *  L3 instance, the test SKIPs instead of silently falling back to an
 *  8 MB per-cluster guess — a "total fill" that is not the total would
 *  be a lie.
 *
 *  Datapath: FP64 f64x2 RMW (+1.0 per visit).  Band visit counts stay
 *  far below 2^53, so the accumulation is exact; the read-back and
 *  the delayed sweep compare the f64 bits (veorq_u64), never a sum.
 */
#include "sandstone.h"
#include <glob.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <arm_neon.h>

static inline float64x2_t ld_vec(const double *a) {
    float64x2_t v;
    __asm__ volatile("ldr %q0, [%1]" : "=w"(v) : "r"(a) : "memory");
    return v;
}
static inline void st_vec(double *a, float64x2_t v) {
    __asm__ volatile("str %q0, [%1]" :: "w"(v), "r"(a) : "memory");
}

static bool read_one_line(const std::string &path, char *buf, size_t bufsz) {
    FILE *f = fopen(path.c_str(), "r");
    if (!f)
        return false;
    bool ok = fgets(buf, static_cast<int>(bufsz), f) != nullptr;
    fclose(f);
    if (ok) {
        char *nl = strchr(buf, '\n');
        if (nl)
            *nl = '\0';
    }
    return ok;
}

static size_t parse_cache_size(const char *s) {
    char *end = nullptr;
    unsigned long long v = strtoull(s, &end, 10);
    if (end && (*end == 'K' || *end == 'k'))
        v *= 1024;
    else if (end && (*end == 'M' || *end == 'm'))
        v *= 1024 * 1024;
    return static_cast<size_t>(v);
}

/* Sum all unique L3 (index3) instances from sysfs.  Every CPU's
 * index3 entry describes the same shared slice, so dedup by the cache
 * id — or by shared_cpu_list when the id file is absent (the same
 * fallback the framework's topology probe uses). */
static size_t l3_total_bytes(size_t *instances) {
    *instances = 0;
    glob_t g;
    if (glob("/sys/devices/system/cpu/cpu[0-9]*/cache/index3/size", 0, nullptr, &g) != 0)
        return 0;

    std::vector<std::string> seen;
    size_t total = 0;
    char buf[128];
    for (size_t i = 0; i < g.gl_pathc; ++i) {
        const std::string size_path = g.gl_pathv[i];
        const std::string dir = size_path.substr(0, size_path.rfind('/'));
        if (!read_one_line(size_path, buf, sizeof buf))
            continue;
        const size_t sz = parse_cache_size(buf);
        if (sz == 0)
            continue;
        std::string key;
        if (read_one_line(dir + "/id", buf, sizeof buf))
            key = buf;
        else if (read_one_line(dir + "/shared_cpu_list", buf, sizeof buf))
            key = buf;
        if (key.empty()) {
            /* No instance key: dedup would collapse every slice into
             * one.  Treat as probe failure (SKIP), never as a total. */
            globfree(&g);
            return 0;
        }
        bool dup = false;
        for (const std::string &k : seen) {
            if (k == key) {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;
        seen.push_back(key);
        total += sz;
        ++*instances;
    }
    globfree(&g);
    return total;
}

static constexpr size_t LLSN_STRIDE_V = 512;   /* f64x2 slots per band */

namespace {
struct L3FillData {
    size_t window;
    size_t instances;
    std::vector<uint8_t> mem;   /* shared window; slots are per-thread */
};
}

static int l3_total_fill_neon_fp64_init(struct test *test) {
    size_t instances = 0;
    size_t window = l3_total_bytes(&instances);
    if (window == 0) {
        log_skip(RuntimeSkipCategory,
                 "l3_total_fill: L3 total size not reported by topology/sysfs");
        return EXIT_SKIP;
    }
    if (window < (1ULL << 20))
        window = 1ULL << 20;
    if (window > (512ULL << 20))
        window = 512ULL << 20;
    log_info("l3_total_fill: window %zu bytes from %zu unique L3 instances",
             window, instances);

    L3FillData *td = nullptr;
    try {
        td = new L3FillData;
        td->window = window;
        td->instances = instances;
        td->mem.resize(window);
    } catch (const std::bad_alloc &) {
        delete td;
        log_skip(RuntimeSkipCategory, "memory: %s %zuMB window",
                 test->id, window >> 20);
        return EXIT_SKIP;
    }
    test->data = td;
    return EXIT_SUCCESS;
}

static int l3_total_fill_neon_fp64_cleanup(struct test *test) {
    delete static_cast<L3FillData *>(test->data);
    test->data = nullptr;
    return EXIT_SUCCESS;
}

static int l3_total_fill_neon_fp64_run(struct test *test, int cpu) {
    auto *td = static_cast<L3FillData *>(test->data);
    if (cpu == 0)
        log_info("l3_total_fill: window %zu bytes from %zu unique L3 instances",
                 td->window, td->instances);
    const size_t bands = td->window / 16 / LLSN_STRIDE_V;
    if (bands == 0) {
        report_fail_msg("l3_total_fill_neon_fp64: window %zu bytes leaves no band",
                        td->window);
        return EXIT_FAILURE;
    }
    const uint64_t sweep_every = 8 * bands;
    double *base = reinterpret_cast<double *>(td->mem.data());

    /* per-band count table: each band's slot holds THAT band's visit
     * count, so the golden must be per-band too (parent structure).
     * Allocate in the run so an OOM degrades to an honest SKIP, not a
     * child abort (plan review-focus 3). */
    std::vector<double> counts;
    try {
        counts.assign(bands * 2, 0.0);
    } catch (const std::bad_alloc &) {
        log_skip(RuntimeSkipCategory,
                 "memory: %s per-thread %zuKB shadow", test->id,
                 (bands * 2 * sizeof(double)) >> 10);
        return EXIT_SKIP;
    }

    do {
        for (uint64_t batch = 0; batch < sweep_every; ++batch) {
            /* random band; our vector slot inside it — full-window
             * roaming, zero same-slot races across threads */
            size_t band = random64() % bands;
            double *slot = base + (band * LLSN_STRIDE_V + (size_t)cpu) * 2;

            /* FP64 16B load-modify-store on the roamed slot; ALL slot
             * accesses via asm (GCC store-transforms an intrinsic
             * vst1q->vld1q pair on the same address — parent's trap). */
            float64x2_t v = ld_vec(slot);
            v = vaddq_f64(v, vdupq_n_f64(1.0));
            st_vec(slot, v);

            /* per-band golden (counts is private verification state —
             * intrinsic access is fine, it is not the path under test) */
            double *cnt = counts.data() + band * 2;
            float64x2_t c = vaddq_f64(vld1q_f64(cnt), vdupq_n_f64(1.0));
            vst1q_f64(cnt, c);

            /* read-back: the slot must hold exactly this band's count
             * (bit-exact: integer-valued f64 lanes) */
            float64x2_t mem_v = ld_vec(slot);
            uint64x2_t diff = veorq_u64(vreinterpretq_u64_f64(mem_v),
                                        vreinterpretq_u64_f64(c));
            if (vmaxvq_u32(vreinterpretq_u32_u64(diff)) != 0) {
                report_fail_msg("l3_total_fill_neon_fp64: slot read-back mismatch "
                                "(band %zu): mem-bits {%016llx,%016llx} vs expected-bits "
                                "{%016llx,%016llx} (lost/corrupted FP64 store)",
                                band,
                                (unsigned long long)vgetq_lane_u64(vreinterpretq_u64_f64(mem_v), 0),
                                (unsigned long long)vgetq_lane_u64(vreinterpretq_u64_f64(mem_v), 1),
                                (unsigned long long)vgetq_lane_u64(vreinterpretq_u64_f64(c), 0),
                                (unsigned long long)vgetq_lane_u64(vreinterpretq_u64_f64(c), 1));
                return EXIT_FAILURE;
            }
        }

        /* L3-total verification sweep: re-read ALL own slots against
         * the per-band counts shadow — delayed by a full interval of
         * random-band roaming, so everything except the just-re-stored
         * tail is L2-evicted and served by L3/DRAM. */
        for (size_t b = 0; b < bands; ++b) {
            double *slot = base + (b * LLSN_STRIDE_V + (size_t)cpu) * 2;
            float64x2_t mem_v = ld_vec(slot);
            float64x2_t c = vld1q_f64(counts.data() + b * 2);
            uint64x2_t diff = veorq_u64(vreinterpretq_u64_f64(mem_v),
                                        vreinterpretq_u64_f64(c));
            if (vmaxvq_u32(vreinterpretq_u32_u64(diff)) != 0) {
                report_fail_msg("l3_total_fill_neon_fp64: delayed re-verification "
                                "mismatch (band %zu): mem-bits {%016llx,%016llx} "
                                "vs expected-bits {%016llx,%016llx} (L3-total "
                                "corruption)", b,
                                (unsigned long long)vgetq_lane_u64(vreinterpretq_u64_f64(mem_v), 0),
                                (unsigned long long)vgetq_lane_u64(vreinterpretq_u64_f64(mem_v), 1),
                                (unsigned long long)vgetq_lane_u64(vreinterpretq_u64_f64(c), 0),
                                (unsigned long long)vgetq_lane_u64(vreinterpretq_u64_f64(c), 1));
                return EXIT_FAILURE;
            }
        }
    } while (test_time_condition(test));

    return EXIT_SUCCESS;
}

DECLARE_TEST(l3_total_fill_neon_fp64,
             "L3-total fill: shared window sized to the sum of all unique L3 instances "
             "(96MB/128MB/192MB/224MB on the lab fleet) with per-thread f64x2 interleave "
             "slots: asm ldr/vaddq_f64/str RMW + immediate bit-exact read-back PLUS "
             "delayed element-exact full-slot re-verification (ARM64)")
    .groups = DECLARE_TEST_GROUPS(&group_math),
    .test_init = l3_total_fill_neon_fp64_init,
    .test_run = l3_total_fill_neon_fp64_run,
    .test_cleanup = l3_total_fill_neon_fp64_cleanup,
    .fracture_loop_count = -1,
    .quality_level = TEST_QUALITY_PROD
END_DECLARE_TEST
