/**
 * @test @b neon_v82_isa_mut_32reg
 * @parblock
 * Mutated ARMv8.2-A/Kunpeng 920 NEON SDC torture:
 *   - Saturates 24 live NEON 128-bit vector accumulators concurrently
 *     alternating FMA (vfmaq_f32) and separate FMUL+FADD chains, plus FPCR rounding modes.
 *   - Exercises ARMv8.2+ ISA units uncovered by existing suite:
 *       * FCMA (vcmlaq_f32 + rot90/180/270)
 *       * ASIMDDP (vdotq_s32 int8->int32 dot product)
 *       * ASIMDRDM (vqrdmlahq_s32)
 *       * ASIMDHP (vfmaq_f16) & ASIMDFHM (vfmlalq_low_f16)
 *   - Bit-exact verification throughout; -O neon_v82_isa_mut_32reg.inject=1 self-test.
 * @endparblock
 */

#include <sandstone.h>
#include <cmath>
#include <cstdint>
#include <cinttypes>
#include <cstring>

#ifdef __aarch64__
#include <arm_neon.h>
#include <sys/auxv.h>
#include <asm/hwcap.h>
#endif

struct NeonV82MutData {
    int inject;
    unsigned long hwcap;
};

static int neon_v82_mut_init(struct test *test)
{
#ifdef __aarch64__
    unsigned long hw = getauxval(AT_HWCAP);
    if (!(hw & HWCAP_ASIMD)) {
        log_skip(CpuNotSupportedSkipCategory, "neon_v82_isa_mut_32reg: ASIMD absent");
        return EXIT_SKIP;
    }
    auto *d = static_cast<NeonV82MutData *>(malloc(sizeof(NeonV82MutData)));
    if (!d)
        return EXIT_FAILURE;
    d->inject = (int)get_testspecific_knob_value_int(test, "inject", 0);
    d->hwcap = hw;
    test->data = d;
    return EXIT_SUCCESS;
#else
    (void)test;
    return EXIT_SKIP;
#endif
}

static int neon_v82_mut_cleanup(struct test *test)
{
    free(test->data);
    test->data = nullptr;
    return EXIT_SUCCESS;
}

#ifdef __aarch64__

static inline uint32_t fbits(float x) { uint32_t u; std::memcpy(&u, &x, 4); return u; }

static inline float scalar_fmadd_hw(float a, float b, float acc)
{
    float res;
    __asm__ volatile("fmadd %s0, %s1, %s2, %s3" : "=w"(res) : "w"(a), "w"(b), "w"(acc));
    return res;
}

static inline float scalar_muladd_hw(float a, float b, float c)
{
    float prod, res;
    __asm__ volatile("fmul %s0, %s1, %s2\n\tfadd %s0, %s0, %s3" : "=&w"(prod) : "w"(a), "w"(b), "w"(c));
    res = prod;
    return res;
}

__attribute__((target("arch=armv8.3-a"), noinline))
static float32x4_t hw_fcmla_rot0(float32x4_t fcr, float32x4_t x1, float32x4_t x2)
{
    return vcmlaq_f32(fcr, x1, x2);
}

__attribute__((target("arch=armv8.3-a"), noinline))
static float32x4_t hw_fcmla_4rot(float32x4_t fcr, float32x4_t x1, float32x4_t x2)
{
    float32x4_t v = vcmlaq_f32(fcr, x1, x2);
    __asm__ volatile("" : "+w"(v));
    v = vcmlaq_rot90_f32(v, x1, x2);
    v = vcmlaq_rot180_f32(v, x1, x2);
    v = vcmlaq_rot270_f32(v, x1, x2);
    return v;
}

static int neon_v82_mut_run(struct test *test, int cpu)
{
    (void)cpu;
    const auto *d = static_cast<const NeonV82MutData *>(test->data);

    uint64_t saved_fpcr = 0;
    __asm__ volatile("mrs %0, fpcr" : "=r"(saved_fpcr));

    static const float a_vals[4] = { 1.125f, -0.875f, 1.375f, -0.625f };
    static const float b_vals[4] = { 0.5f, -0.75f, 0.25f, -0.5f };
    static const float c_vals[4] = { 0.0625f, -0.125f, 0.1875f, -0.25f };
    static const int8_t s8_a[16] = { 127, -128, 85, -85, 51, -51, 15, -15, 99, -99, 63, -64, 42, -43, 17, -18 };
    static const int8_t s8_b[16] = { -127, 127, -85, 85, 102, -102, -31, 31, 77, -77, 111, -111, -29, 29, -12, 13 };

    TEST_LOOP(test, 1 << 7) {
        uint64_t fpcr_modes[4] = {
            saved_fpcr & ~(3ULL << 22),
            (saved_fpcr & ~(3ULL << 22)) | (1ULL << 22),
            (saved_fpcr & ~(3ULL << 22)) | (2ULL << 22),
            (saved_fpcr & ~(3ULL << 22)) | (3ULL << 22),
        };
        uint64_t mode = fpcr_modes[random32() & 3];
        __asm__ volatile("msr fpcr, %0; isb" : : "r"(mode) : "memory");

        float32x4_t acc[24];
        float sc[24][4];
        for (int r = 0; r < 24; ++r) {
            float base[4];
            for (int l = 0; l < 4; ++l) {
                base[l] = c_vals[(r + l) & 3] * (1.0f + 0.03125f * r);
                sc[r][l] = base[l];
            }
            acc[r] = vld1q_f32(base);
        }
        float32x4_t va = vld1q_f32(a_vals);
        float32x4_t vb = vld1q_f32(b_vals);
        float32x4_t vc = vld1q_f32(c_vals);
        for (int step = 0; step < 32; ++step) {
            if ((step & 1) == 0) {
                for (int r = 0; r < 24; ++r) {
                    acc[r] = vfmaq_f32(acc[r], va, vb);
                    __asm__ volatile("" : "+w"(acc[r]));
                }
            } else {
                for (int r = 0; r < 24; ++r) {
                    acc[r] = vaddq_f32(vmulq_f32(acc[r], vb), vc);
                    __asm__ volatile("" : "+w"(acc[r]));
                }
            }
            for (int r = 0; r < 24; ++r) {
                for (int l = 0; l < 4; ++l) {
                    if ((step & 1) == 0)
                        sc[r][l] = scalar_fmadd_hw(a_vals[l], b_vals[l], sc[r][l]);
                    else
                        sc[r][l] = scalar_muladd_hw(sc[r][l], b_vals[l], c_vals[l]);
                }
            }
        }
        if (d->inject) {
            uint32x4_t m = {1u, 0u, 0u, 0u};
            acc[0] = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(acc[0]), m));
        }
        for (int r = 0; r < 24; ++r) {
            float got[4];
            vst1q_f32(got, acc[r]);
            for (int l = 0; l < 4; ++l) {
                if (fbits(got[l]) != fbits(sc[r][l])) {
                    __asm__ volatile("msr fpcr, %0; isb" : : "r"(saved_fpcr) : "memory");
                    report_fail_msg("neon_v82_isa_mut_32reg: 24-reg FMA/FMUL mismatch r=%d l=%d got=0x%08x want=0x%08x",
                                    r, l, fbits(got[l]), fbits(sc[r][l]));
                }
            }
        }

        __asm__ volatile("msr fpcr, %0; isb" : : "r"(saved_fpcr) : "memory");

        if (d->hwcap & HWCAP_FCMA) {
            static const float cr[4] = { 0.5f, -0.25f, 1.0f, -0.5f };
            static const float ca[4] = { 1.25f, 0.75f, -1.5f, 0.5f };
            static const float cb[4] = { -0.5f, 1.5f, 0.25f, -1.25f };
            float32x4_t fcr = vld1q_f32(cr), x1 = vld1q_f32(ca), x2 = vld1q_f32(cb);
            float32x4_t v0 = hw_fcmla_4rot(fcr, x1, x2);
            float32x4_t vref = hw_fcmla_4rot(fcr, x1, x2);
            float32x4_t v0_step = hw_fcmla_rot0(fcr, x1, x2);
            float g0[4], gr[4], gs0[4];
            vst1q_f32(g0, v0);
            vst1q_f32(gr, vref);
            vst1q_f32(gs0, v0_step);
            for (int k = 0; k < 2; ++k) {
                float e_even = scalar_fmadd_hw(ca[2 * k], cb[2 * k], cr[2 * k]);
                float e_odd  = scalar_fmadd_hw(ca[2 * k], cb[2 * k + 1], cr[2 * k + 1]);
                if (fbits(gs0[2 * k]) != fbits(e_even) || fbits(gs0[2 * k + 1]) != fbits(e_odd)) {
                    report_fail_msg("neon_v82_isa_mut_32reg: FCMLA rot0 mismatch k=%d got=(0x%08x,0x%08x) want=(0x%08x,0x%08x)",
                                    k, fbits(gs0[2*k]), fbits(gs0[2*k+1]), fbits(e_even), fbits(e_odd));
                }
            }
            for (int l = 0; l < 4; ++l) {
                if (fbits(g0[l]) != fbits(gr[l])) {
                    report_fail_msg("neon_v82_isa_mut_32reg: FCMLA 4-rot dual mismatch l=%d got=0x%08x ref=0x%08x",
                                    l, fbits(g0[l]), fbits(gr[l]));
                }
            }
        }

#ifdef __ARM_FEATURE_DOTPROD
        if (d->hwcap & HWCAP_ASIMDDP) {
            int8x16_t va8 = vld1q_s8(s8_a), vb8 = vld1q_s8(s8_b);
            int32_t initv[4] = { 1000, -2000, 3000, -4000 };
            int32x4_t vacc = vld1q_s32(initv);
            for (int rep = 0; rep < 64; ++rep) {
                vacc = vdotq_s32(vacc, va8, vb8);
                va8 = vreinterpretq_s8_u8(veorq_u8(vreinterpretq_u8_s8(va8), vdupq_n_u8((uint8_t)(rep & 0x55))));
            }
            int32_t gotd[4], expd[4];
            vst1q_s32(gotd, vacc);
            int8_t sa[16];
            std::memcpy(sa, s8_a, 16);
            for (int i = 0; i < 4; ++i) expd[i] = initv[i];
            for (int rep = 0; rep < 64; ++rep) {
                for (int lane = 0; lane < 4; ++lane) {
                    int32_t sum = 0;
                    for (int k = 0; k < 4; ++k) sum += (int32_t)sa[lane * 4 + k] * (int32_t)s8_b[lane * 4 + k];
                    expd[lane] += sum;
                }
                for (int j = 0; j < 16; ++j) sa[j] = (int8_t)((uint8_t)sa[j] ^ (uint8_t)(rep & 0x55));
            }
            for (int l = 0; l < 4; ++l) {
                if (gotd[l] != expd[l]) {
                    report_fail_msg("neon_v82_isa_mut_32reg: SDOT mismatch l=%d got=%d want=%d", l, gotd[l], expd[l]);
                }
            }
        }
#endif

#ifdef __ARM_FEATURE_FP16_FML
        if ((d->hwcap & HWCAP_ASIMDHP) && (d->hwcap & HWCAP_ASIMDFHM)) {
            float16_t ha[8] = {
                (float16_t)1.5f, (float16_t)-2.25f, (float16_t)0.75f, (float16_t)-1.25f,
                (float16_t)3.5f, (float16_t)-0.5f, (float16_t)2.25f, (float16_t)-3.0f
            };
            float16_t hb[8] = {
                (float16_t)0.5f, (float16_t)1.5f, (float16_t)-2.0f, (float16_t)0.25f,
                (float16_t)-1.5f, (float16_t)4.0f, (float16_t)-0.5f, (float16_t)0.75f
            };
            float16x8_t vha = vld1q_f16(ha), vhb = vld1q_f16(hb);
            float16x8_t hacc1 = vdupq_n_f16((float16_t)0.25f);
            float16x8_t hacc2 = vdupq_n_f16((float16_t)0.25f);
            float32x4_t fml1 = vdupq_n_f32(1.0f), fml2 = vdupq_n_f32(1.0f);
            for (int rep = 0; rep < 32; ++rep) {
                hacc1 = vfmaq_f16(hacc1, vha, vhb);
                __asm__ volatile("" : "+w"(hacc1));
                hacc2 = vfmaq_f16(hacc2, vha, vhb);
                fml1 = vfmlalq_low_f16(fml1, vha, vhb);
                __asm__ volatile("" : "+w"(fml1));
                fml2 = vfmlalq_low_f16(fml2, vha, vhb);
            }
            uint16_t gh1[8], gh2[8];
            vst1q_u16(gh1, vreinterpretq_u16_f16(hacc1));
            vst1q_u16(gh2, vreinterpretq_u16_f16(hacc2));
            for (int l = 0; l < 8; ++l) {
                if (gh1[l] != gh2[l]) {
                    report_fail_msg("neon_v82_isa_mut_32reg: FP16 vfmaq dual mismatch l=%d h1=0x%04x h2=0x%04x",
                                    l, (unsigned)gh1[l], (unsigned)gh2[l]);
                }
            }
            float g1[4], g2[4];
            vst1q_f32(g1, fml1); vst1q_f32(g2, fml2);
            for (int l = 0; l < 4; ++l) {
                float ref = 1.0f;
                for (int rep = 0; rep < 32; ++rep) ref = scalar_fmadd_hw((float)ha[l], (float)hb[l], ref);
                if (fbits(g1[l]) != fbits(ref) || fbits(g2[l]) != fbits(ref)) {
                    report_fail_msg("neon_v82_isa_mut_32reg: FMLAL mismatch l=%d g1=0x%08x g2=0x%08x want=0x%08x",
                                    l, fbits(g1[l]), fbits(g2[l]), fbits(ref));
                }
            }
        }
#endif
#ifdef __ARM_FEATURE_QRDMX
        if (d->hwcap & HWCAP_ASIMDRDM) {
            int32_t r0[4] = { 0x12345678, -0x23456789, 0x3456789a, -0x456789ab };
            int32_t ra[4] = { 0x01020304, -0x02030405, 0x04050607, -0x05060708 };
            int32_t rb[4] = { 0x11111111, 0x22222222, -0x33333333, 0x44444444 };
            int32x4_t q1 = vld1q_s32(r0), q2 = vld1q_s32(r0);
            int32x4_t qa = vld1q_s32(ra), qb = vld1q_s32(rb);
            for (int rep = 0; rep < 64; ++rep) {
                q1 = vqrdmlahq_s32(q1, qa, qb);
                __asm__ volatile("" : "+w"(q1));
                q2 = vqrdmlahq_s32(q2, qa, qb);
            }
            int32_t gr1[4], gr2[4];
            vst1q_s32(gr1, q1); vst1q_s32(gr2, q2);
            for (int l = 0; l < 4; ++l) {
                if (gr1[l] != gr2[l]) {
                    report_fail_msg("neon_v82_isa_mut_32reg: VQRDMLAH dual mismatch l=%d gr1=0x%08x gr2=0x%08x",
                                    l, gr1[l], gr2[l]);
                }
            }
        }
#endif
    }

    __asm__ volatile("msr fpcr, %0; isb" : : "r"(saved_fpcr) : "memory");
    return EXIT_SUCCESS;
}

#else
static int neon_v82_mut_run(struct test *test, int cpu) { (void)test; (void)cpu; return EXIT_SKIP; }
#endif

DECLARE_TEST(neon_v82_isa_mut_32reg, "Mutated ARMv8.2-A NEON 24-32 reg saturation, FPCR modes, FCMLA, SDOT, FMLAL, SQRDMLAH bit-exact stress")
    .test_init = neon_v82_mut_init,
    .test_run = neon_v82_mut_run,
    .test_cleanup = neon_v82_mut_cleanup,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
