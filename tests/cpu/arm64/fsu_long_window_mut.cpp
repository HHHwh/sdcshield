/**
 * @test @b fsu_long_window_mut
 * @parblock
 * Mutated delayed-verification long-window coupled IEX+LSU+NEON accumulation:
 *   Executes `window` (default 65536, -O fsu_long_window_mut.window=...)
 *   unbroken alternating high-Hamming integer ALU, scratch forwarding,
 *   GPR<->NEON fmov transfers, and bounded-range NEON f32/f64 FMA steps
 *   before performing bit-exact twin verification.
 *
 * Knobs:
 *   window=65536 (clamp 1024..2097152)
 *   inject=0|1
 * @endparblock
 */

#include <sandstone.h>
#include <sdc_stress_config.h>
#include <cstdint>
#include <cinttypes>
#include <cstring>

#ifdef __aarch64__
#include <arm_neon.h>
#endif

struct FsuLongWinData {
    int window;
    int inject;
};

static int fsu_long_win_init(struct test *test)
{
    auto *d = static_cast<FsuLongWinData *>(malloc(sizeof(FsuLongWinData)));
    if (!d)
        return EXIT_FAILURE;
    d->window = (int)sdc_knob_int_clamped(test, "window", 65536, 1024, 2097152);
    d->inject = (int)get_testspecific_knob_value_int(test, "inject", 0);
    test->data = d;
    return EXIT_SUCCESS;
}

static int fsu_long_win_cleanup(struct test *test)
{
    free(test->data);
    test->data = nullptr;
    return EXIT_SUCCESS;
}

#ifdef __aarch64__

struct AccumState {
    uint64_t x0, x1;
    uint32_t f32_bits[4];
    uint64_t f64_bits[2];
};

static AccumState run_coupled_window(uint64_t seed, int steps, int inject_flip)
{
    alignas(64) uint64_t scratch[8] = {
        seed ^ 0xAAAAAAAAAAAAAAAAULL,
        ~seed ^ 0x5555555555555555ULL,
        seed + 0x9E3779B97F4A7C15ULL,
        seed ^ 0x0F0F0F0F0F0F0F0FULL,
        0, 0, 0, 0
    };

    uint64_t x0 = seed ^ 0xF0F0F0F0F0F0F0F0ULL;
    uint64_t x1 = ~seed ^ 0x0F0F0F0F0F0F0F0FULL;

    const float32x4_t scale32 = { 0.99999f, -0.99998f, 0.99997f, -0.99996f };
    const float64x2_t scale64 = { 0.99999999, -0.99999998 };
    float32x4_t v32 = { 0.5f, -0.5f, 0.25f, -0.25f };
    float64x2_t v64 = { 0.75, -0.75 };

    for (int i = 0; i < steps; ++i) {
        uint64_t mix = (x0 + (x1 << 7) + (x1 >> 57)) ^ (uint64_t)i * 0x9E3779B97F4A7C15ULL;
        uint64_t idx = (mix ^ (mix >> 12)) & 3;
        __asm__ volatile("str %1, [%0]" : : "r"(&scratch[idx]), "r"(mix) : "memory");
        uint64_t fwd;
        __asm__ volatile("ldr %0, [%1]" : "=r"(fwd) : "r"(&scratch[idx]) : "memory");
        x0 = x1 ^ ((fwd << 13) | (fwd >> 51));
        x1 = fwd + (x0 ^ 0x5555555555555555ULL);

        float eps = (float)(fwd & 0x3FF) * (1.0f / 8192.0f);
        float32x4_t ve = vdupq_n_f32((i & 1) ? eps : -eps);
        v32 = vfmaq_f32(ve, v32, scale32);

        double deps = (double)((fwd >> 16) & 0xFFFF) * (1.0 / 524288.0);
        float64x2_t vd = { deps, -deps };
        v64 = vfmaq_f64(vd, v64, scale64);

        if ((i & 7) == 0) {
            uint64_t lane0 = vgetq_lane_u64(vreinterpretq_u64_f64(v64), 0);
            x0 ^= lane0;
        }
    }

    if (inject_flip)
        x0 ^= 1ULL;

    AccumState st;
    st.x0 = x0;
    st.x1 = x1;
    vst1q_u32(st.f32_bits, vreinterpretq_u32_f32(v32));
    vst1q_u64(st.f64_bits, vreinterpretq_u64_f64(v64));
    return st;
}

static int fsu_long_win_run(struct test *test, int cpu)
{
    (void)cpu;
    const auto *d = static_cast<const FsuLongWinData *>(test->data);

    TEST_LOOP(test, 1 << 4) {
        uint64_t seed = random64();
        AccumState a = run_coupled_window(seed, d->window, d->inject);
        AccumState b = run_coupled_window(seed, d->window, 0);
        if (std::memcmp(&a, &b, sizeof(AccumState)) != 0) {
            report_fail_msg("fsu_long_window_mut: %d-step window divergence! "
                            "x0=(0x%016" PRIx64 "/0x%016" PRIx64 ") "
                            "x1=(0x%016" PRIx64 "/0x%016" PRIx64 ") "
                            "f64[0]=(0x%016" PRIx64 "/0x%016" PRIx64 ") "
                            "f32[0]=(0x%08x/0x%08x)",
                            d->window, a.x0, b.x0, a.x1, b.x1,
                            a.f64_bits[0], b.f64_bits[0],
                            a.f32_bits[0], b.f32_bits[0]);
        }
    }
    return EXIT_SUCCESS;
}

#else
static int fsu_long_win_run(struct test *test, int cpu) { (void)test; (void)cpu; return EXIT_SKIP; }
#endif

DECLARE_TEST(fsu_long_window_mut, "Mutated delayed-verification long-window coupled ALU+STLF+NEON(f32/f64)+FMOV digest check (ARM64)")
    .test_init = fsu_long_win_init,
    .test_run = fsu_long_win_run,
    .test_cleanup = fsu_long_win_cleanup,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
