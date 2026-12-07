/**
 * @test @b lsu_neon_xcluster_mut
 * @parblock
 * Mutated cross-socket / cross-cluster NEON FP64 + LSU lockless Seqlock
 * producer-consumer coherency stress.
 * Knobs:
 *   inject=0|1
 * @endparblock
 */

#include <sandstone.h>
#include <cmath>
#include <cstdint>
#include <cinttypes>
#include <cstring>

#ifdef __aarch64__
#include <arm_neon.h>
#endif

struct alignas(128) SharedXSlot {
    uint64_t ver;
    uint64_t pad[7];
    uint64_t payload[8];
};

struct XClusterMutData {
    int nthreads;
    int inject;
    SharedXSlot *slots;
};

static int lsu_neon_xcluster_init(struct test *test)
{
    auto *d = static_cast<XClusterMutData *>(malloc(sizeof(XClusterMutData)));
    if (!d)
        return EXIT_FAILURE;
    d->nthreads = thread_count();
    if (d->nthreads <= 0)
        d->nthreads = 1;
    d->inject = (int)get_testspecific_knob_value_int(test, "inject", 0);
    d->slots = static_cast<SharedXSlot *>(
        aligned_alloc_safe(128, (size_t)d->nthreads * sizeof(SharedXSlot)));
    if (!d->slots) {
        free(d);
        return EXIT_FAILURE;
    }
    std::memset(d->slots, 0, (size_t)d->nthreads * sizeof(SharedXSlot));
    test->data = d;
    return EXIT_SUCCESS;
}

static int lsu_neon_xcluster_cleanup(struct test *test)
{
    auto *d = static_cast<XClusterMutData *>(test->data);
    if (d) {
        free(d->slots);
        free(d);
    }
    test->data = nullptr;
    return EXIT_SUCCESS;
}

#ifdef __aarch64__

static void compute_payload_neon(int owner, uint64_t gen, uint64_t out[8], int inject_flip)
{
    uint64_t base = ((uint64_t)owner * 0x9E3779B97F4A7C15ULL) ^ (gen * 0xBF58476D1CE4E5B9ULL);
    const float64x2_t mul = { 0.9999999, -0.9999997 };
    double initd[8];
    for (int i = 0; i < 8; ++i) {
        uint64_t bits = (base >> (i * 4)) & 0xFFF;
        initd[i] = 0.5 + (double)bits / 4096.0;
    }
    float64x2_t v0 = vld1q_f64(&initd[0]);
    float64x2_t v1 = vld1q_f64(&initd[2]);
    float64x2_t v2 = vld1q_f64(&initd[4]);
    float64x2_t v3 = vld1q_f64(&initd[6]);
    float64x2_t addc = { 0.0625, -0.03125 };
    for (int r = 0; r < 16; ++r) {
        v0 = vfmaq_f64(addc, v0, mul);
        v1 = vfmaq_f64(addc, v1, mul);
        v2 = vfmaq_f64(addc, v2, mul);
        v3 = vfmaq_f64(addc, v3, mul);
    }
    vst1q_u64(&out[0], vreinterpretq_u64_f64(v0));
    vst1q_u64(&out[2], vreinterpretq_u64_f64(v1));
    vst1q_u64(&out[4], vreinterpretq_u64_f64(v2));
    vst1q_u64(&out[6], vreinterpretq_u64_f64(v3));
    if (inject_flip)
        out[0] ^= 1ULL;
}

static int lsu_neon_xcluster_run(struct test *test, int cpu)
{
    auto *d = static_cast<XClusterMutData *>(test->data);
    SharedXSlot *mine = &d->slots[cpu];
    const int partner = (d->nthreads > 1) ? (cpu + d->nthreads / 2) % d->nthreads : cpu;
    SharedXSlot *remote = &d->slots[partner];

    uint64_t my_gen = 0;
    uint64_t last_checked_gen = 0;

    TEST_LOOP(test, 1 << 9) {
        my_gen += 2;
        __atomic_store_n(&mine->ver, my_gen - 1, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);

        uint64_t tmp[8];
        compute_payload_neon(cpu, my_gen, tmp, (d->inject && my_gen == 2) ? 1 : 0);
        for (int q = 0; q < 8; q += 2) {
            uint64x2_t vec = vld1q_u64(&tmp[q]);
            vst1q_u64(&mine->payload[q], vec);
        }

        __atomic_thread_fence(__ATOMIC_RELEASE);
        __atomic_store_n(&mine->ver, my_gen, __ATOMIC_RELEASE);

        uint64_t v1 = __atomic_load_n(&remote->ver, __ATOMIC_ACQUIRE);
        if ((v1 & 1ULL) == 0 && v1 != 0 && v1 != last_checked_gen) {
            uint64_t rcopy[8];
            for (int q = 0; q < 8; q += 2) {
                uint64x2_t rvec = vld1q_u64(&remote->payload[q]);
                vst1q_u64(&rcopy[q], rvec);
            }
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            uint64_t v2 = __atomic_load_n(&remote->ver, __ATOMIC_RELAXED);
            if (v1 == v2) {
                last_checked_gen = v1;
                uint64_t expected[8];
                compute_payload_neon(partner, v1, expected, 0);
                if (std::memcmp(rcopy, expected, 64) != 0) {
                    report_fail_msg("lsu_neon_xcluster_mut: cpu=%d partner=%d gen=%" PRIu64 " coherency/NEON mismatch! "
                                    "got[0]=0x%016" PRIx64 " want[0]=0x%016" PRIx64,
                                    cpu, partner, v1, rcopy[0], expected[0]);
                }
            }
        }
    }

    return EXIT_SUCCESS;
}

#else
static int lsu_neon_xcluster_run(struct test *test, int cpu) { (void)test; (void)cpu; return EXIT_SKIP; }
#endif

DECLARE_TEST(lsu_neon_xcluster_mut, "Mutated cross-socket/cross-cluster lockless seqlock NEON FP64 + coherent 64B payload bounce (ARM64)")
    .test_init = lsu_neon_xcluster_init,
    .test_run = lsu_neon_xcluster_run,
    .test_cleanup = lsu_neon_xcluster_cleanup,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
