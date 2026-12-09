/**
 * @test @b neon_subnormal_ftz_mut
 * @parblock
 * Wave 2 escalated ARMv8.2-A NEON FPU/ASIMD subnormal, dynamic FPCR, and
 * bit-exact Error-Free Transformation (TwoProd) mutation targeting node 0105:
 *   1. Exact Veltkamp-Dekker TwoProd via ASIMD vfmaq across f32x4 (12 vector
 *      pairs = 24 live Q-regs) and f64x2 (8 pairs = 16 live Q-regs) plus
 *      AT_HWCAP-gated f16x8 (ASIMDHP): verifies integer-exact algebraic
 *      identity (int64_t)p + (int64_t)e == u * v with 0 ULP slack.
 *   2. Subnormal boundary & FPCR.FZ (bit 24) rapid pipeline switching
 *      (FZ=0 gradual underflow <-> FZ=1 input/output flush preserving sign
 *      of zero) on f32 and f64 NEON multiplies and FMAs, checking bit-exact
 *      IEEE-754 hex patterns to catch stale FPCR forwarding / sticky-bit bugs.
 *   3. Dynamic FPCR.RMode (RN / RP / RM / RZ) switching with asm register
 *      barriers checking directed rounding boundary transitions on 1-ULP ties.
 *
 * Knobs:
 *   inject=0|1 (-O neon_subnormal_ftz_mut.inject=1)
 * @endparblock
 */

#include <sandstone.h>
#include <cinttypes>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#ifdef __aarch64__
#include <arm_neon.h>
#include <sys/auxv.h>
#ifndef HWCAP_ASIMD
#define HWCAP_ASIMD (1 << 1)
#endif
#ifndef HWCAP_FPHP
#define HWCAP_FPHP (1 << 9)
#endif
#ifndef HWCAP_ASIMDHP
#define HWCAP_ASIMDHP (1 << 10)
#endif
#endif

struct SubnormalFtzData {
    int inject;
    unsigned long hwcap;
};

static int neon_subnormal_ftz_init(struct test *test)
{
    auto *d = static_cast<SubnormalFtzData *>(malloc(sizeof(SubnormalFtzData)));
    if (!d)
        return EXIT_FAILURE;

    d->inject = (int)get_testspecific_knob_value_int(test, "inject", 0);
#ifdef __aarch64__
    d->hwcap = getauxval(AT_HWCAP);
    if (!(d->hwcap & HWCAP_ASIMD)) {
        free(d);
        return EXIT_SKIP;
    }
#else
    d->hwcap = 0;
#endif
    test->data = d;
    return EXIT_SUCCESS;
}

static int neon_subnormal_ftz_cleanup(struct test *test)
{
    free(test->data);
    test->data = nullptr;
    return EXIT_SUCCESS;
}

#ifdef __aarch64__

static inline uint64_t xorshift64(uint64_t x)
{
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

static inline void write_fpcr_sync(uint64_t val)
{
    __asm__ volatile("msr fpcr, %0; isb" : : "r"(val) : "memory");
}

struct FpcrGuard {
    uint64_t orig;
    FpcrGuard() : orig(0)
    {
        __asm__ volatile("mrs %0, fpcr" : "=r"(orig));
    }
    ~FpcrGuard()
    {
        write_fpcr_sync(orig);
    }
};

__attribute__((target("arch=armv8.2-a+fp16"), noinline))
static void check_f16_twoprod(uint64_t *rng, int cpu, int step)
{
    /* 6-bit integers [47..63]: product lies in [2209..3969], exceeding 11-bit fp16 precision */
    int16_t uu[8], vv[8];
    for (int i = 0; i < 8; ++i) {
        *rng = xorshift64(*rng);
        int16_t a = static_cast<int16_t>(47 + ((*rng >> 4) & 15));
        int16_t b = static_cast<int16_t>(47 + ((*rng >> 12) & 15));
        if (*rng & 1) a = static_cast<int16_t>(-a);
        if (*rng & 2) b = static_cast<int16_t>(-b);
        uu[i] = a;
        vv[i] = b;
    }
    int16x8_t vu = vld1q_s16(uu);
    int16x8_t vv_s = vld1q_s16(vv);
    float16x8_t fa = vcvtq_f16_s16(vu);
    float16x8_t fb = vcvtq_f16_s16(vv_s);
    __asm__ volatile("" : "+w"(fa), "+w"(fb));
    float16x8_t fp = vmulq_f16(fa, fb);
    float16x8_t fe = vfmaq_f16(vnegq_f16(fp), fa, fb);
    int16_t p_i[8], e_i[8];
    vst1q_s16(p_i, vcvtq_s16_f16(fp));
    vst1q_s16(e_i, vcvtq_s16_f16(fe));
    for (int i = 0; i < 8; ++i) {
        int32_t exact = (int32_t)uu[i] * (int32_t)vv[i];
        int32_t got = (int32_t)p_i[i] + (int32_t)e_i[i];
        if (got != exact) {
            report_fail_msg("neon_subnormal_ftz_mut(f16_twoprod): cpu=%d step=%d lane=%d u=%d v=%d "
                            "p+e=%d != exact=%d",
                            cpu, step, i, (int)uu[i], (int)vv[i], got, exact);
        }
    }
}

__attribute__((noinline))
static void check_f32_twoprod_batch(uint64_t *rng, int cpu, int step, int inject_now)
{
    static constexpr int NVEC = 12; /* 24 live Q-registers (p[0..11], e[0..11]) */
    int32_t iu[NVEC][4];
    int32_t iv[NVEC][4];
    float32x4_t a[NVEC], b[NVEC], p[NVEC], e[NVEC];

    for (int k = 0; k < NVEC; ++k) {
        for (int j = 0; j < 4; ++j) {
            *rng = xorshift64(*rng);
            /* 13-bit odd values in [4097, 8191]: product in 25..26 bits > 24-bit fp32 significand */
            int32_t ua = 4097 + (int32_t)(((*rng >> 3) & 2047) << 1);
            int32_t vb = 4097 + (int32_t)(((*rng >> 18) & 2047) << 1);
            if (*rng & 1) ua = -ua;
            if (*rng & 2) vb = -vb;
            iu[k][j] = ua;
            iv[k][j] = vb;
        }
        a[k] = vcvtq_f32_s32(vld1q_s32(iu[k]));
        b[k] = vcvtq_f32_s32(vld1q_s32(iv[k]));
        __asm__ volatile("" : "+w"(a[k]), "+w"(b[k]));
    }
    for (int k = 0; k < NVEC; ++k) {
        p[k] = vmulq_f32(a[k], b[k]);
        e[k] = vfmaq_f32(vnegq_f32(p[k]), a[k], b[k]);
    }
    for (int k = 0; k < NVEC; ++k) {
        __asm__ volatile("" : "+w"(p[k]), "+w"(e[k]));
        float pa[4], ea[4];
        vst1q_f32(pa, p[k]);
        vst1q_f32(ea, e[k]);
        if (inject_now && k == 0) {
            uint32_t bits;
            std::memcpy(&bits, &pa[0], sizeof(bits));
            bits ^= 1u; /* Flips value by 1 ULP >= 2 at magnitude ~2^25 */
            std::memcpy(&pa[0], &bits, sizeof(bits));
        }
        for (int j = 0; j < 4; ++j) {
            int64_t exact = (int64_t)iu[k][j] * (int64_t)iv[k][j];
            int64_t got = (int64_t)pa[j] + (int64_t)ea[j];
            if (got != exact) {
                report_fail_msg("neon_subnormal_ftz_mut(f32_twoprod): cpu=%d step=%d vec=%d lane=%d "
                                "u=%" PRId32 " v=%" PRId32 " got=%" PRId64 " exact=%" PRId64,
                                cpu, step, k, j, iu[k][j], iv[k][j], got, exact);
            }
        }
    }
}

__attribute__((noinline))
static void check_f64_twoprod_batch(uint64_t *rng, int cpu, int step)
{
    static constexpr int NVEC = 8; /* 16 live Q-regs (p[0..7], e[0..7]) */
    int64_t iu[NVEC][2], iv[NVEC][2];
    float64x2_t a[NVEC], b[NVEC], p[NVEC], e[NVEC];

    for (int k = 0; k < NVEC; ++k) {
        for (int j = 0; j < 2; ++j) {
            *rng = xorshift64(*rng);
            /* 27-bit odd ints in [67108865, 134217727]: product < 2^54 > 53-bit fp64 precision */
            int64_t ua = (1LL << 26) + 1LL + (int64_t)(((*rng >> 4) & ((1ULL << 25) - 1)) << 1);
            int64_t vb = (1LL << 26) + 1LL + (int64_t)(((*rng >> 32) & ((1ULL << 25) - 1)) << 1);
            if (*rng & 1) ua = -ua;
            if (*rng & 2) vb = -vb;
            iu[k][j] = ua;
            iv[k][j] = vb;
        }
        double da[2] = { (double)iu[k][0], (double)iu[k][1] };
        double db[2] = { (double)iv[k][0], (double)iv[k][1] };
        a[k] = vld1q_f64(da);
        b[k] = vld1q_f64(db);
        __asm__ volatile("" : "+w"(a[k]), "+w"(b[k]));
    }
    for (int k = 0; k < NVEC; ++k) {
        p[k] = vmulq_f64(a[k], b[k]);
        e[k] = vfmaq_f64(vnegq_f64(p[k]), a[k], b[k]);
    }
    for (int k = 0; k < NVEC; ++k) {
        __asm__ volatile("" : "+w"(p[k]), "+w"(e[k]));
        double pa[2], ea[2];
        vst1q_f64(pa, p[k]);
        vst1q_f64(ea, e[k]);
        for (int j = 0; j < 2; ++j) {
            int64_t exact = iu[k][j] * iv[k][j];
            int64_t got = (int64_t)pa[j] + (int64_t)ea[j];
            if (got != exact) {
                report_fail_msg("neon_subnormal_ftz_mut(f64_twoprod): cpu=%d step=%d vec=%d lane=%d "
                                "got=%" PRId64 " exact=%" PRId64,
                                cpu, step, k, j, got, exact);
            }
        }
    }
}

static inline uint32_t f32_bits(float f)
{
    uint32_t u;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

static inline uint64_t f64_bits(double d)
{
    uint64_t u;
    std::memcpy(&u, &d, sizeof(u));
    return u;
}

__attribute__((noinline))
static void check_subnormal_ftz_and_rmode(uint64_t rn_fz0, uint64_t rn_fz1,
                                          uint64_t rp_fz0, uint64_t rm_fz0, uint64_t rz_fz0,
                                          int cpu, int step)
{
    const uint32_t u_flt_min = 0x00800000u;
    const uint32_t u_sub_pos = 0x00400001u;
    const uint32_t u_sub_neg = 0x80400001u;
    const uint32_t u_sub_negbase = 0x80400000u;
    float s_min, s_subp, s_subn, s_subnb;
    std::memcpy(&s_min, &u_flt_min, 4);
    std::memcpy(&s_subp, &u_sub_pos, 4);
    std::memcpy(&s_subn, &u_sub_neg, 4);
    std::memcpy(&s_subnb, &u_sub_negbase, 4);

    float32x4_t v_min = vdupq_n_f32(s_min);
    float32x4_t v_subp = vdupq_n_f32(s_subp);
    float32x4_t v_subn = vdupq_n_f32(s_subn);
    float32x4_t v_subnb = vdupq_n_f32(s_subnb);
    float32x4_t v_half = vdupq_n_f32(0.5f);
    float32x4_t v_two = vdupq_n_f32(2.0f);
    float32x4_t v_one = vdupq_n_f32(1.0f);

    const uint64_t d_min_u = 0x0010000000000000ULL;
    const uint64_t d_subp_u = 0x0008000000000001ULL;
    const uint64_t d_subnb_u = 0x8008000000000000ULL;
    double d_min, d_subp, d_subnb;
    std::memcpy(&d_min, &d_min_u, 8);
    std::memcpy(&d_subp, &d_subp_u, 8);
    std::memcpy(&d_subnb, &d_subnb_u, 8);
    float64x2_t vd_min = vdupq_n_f64(d_min);
    float64x2_t vd_subp = vdupq_n_f64(d_subp);
    float64x2_t vd_subnb = vdupq_n_f64(d_subnb);
    float64x2_t vd_half = vdupq_n_f64(0.5);
    float64x2_t vd_two = vdupq_n_f64(2.0);
    float64x2_t vd_one = vdupq_n_f64(1.0);

    /* Phase 1: FZ=0 gradual underflow */
    write_fpcr_sync(rn_fz0);
    __asm__ volatile("" : "+w"(v_min), "+w"(v_subp), "+w"(v_subnb), "+w"(v_half), "+w"(v_two), "+w"(v_one));
    __asm__ volatile("" : "+w"(vd_min), "+w"(vd_subp), "+w"(vd_subnb), "+w"(vd_half), "+w"(vd_two), "+w"(vd_one));

    float32x4_t r_sx2_0 = vmulq_f32(v_subp, v_two);
    float32x4_t r_mh_0 = vmulq_f32(v_min, v_half);
    float32x4_t r_fma_0 = vfmaq_f32(v_subp, v_subnb, v_one);
    float64x2_t rd_mh_0 = vmulq_f64(vd_min, vd_half);
    float64x2_t rd_sx2_0 = vmulq_f64(vd_subp, vd_two);
    float64x2_t rd_fma_0 = vfmaq_f64(vd_subp, vd_subnb, vd_one);

    if (f32_bits(vgetq_lane_f32(r_sx2_0, 0)) != 0x00800002u ||
        f32_bits(vgetq_lane_f32(r_mh_0, 2)) != 0x00400000u ||
        f32_bits(vgetq_lane_f32(r_fma_0, 3)) != 0x00000001u) {
        report_fail_msg("neon_subnormal_ftz_mut(FZ=0-f32): cpu=%d step=%d hex=(0x%08x,0x%08x,0x%08x)",
                        cpu, step, f32_bits(vgetq_lane_f32(r_sx2_0, 0)),
                        f32_bits(vgetq_lane_f32(r_mh_0, 2)), f32_bits(vgetq_lane_f32(r_fma_0, 3)));
    }
    if (f64_bits(vgetq_lane_f64(rd_mh_0, 0)) != 0x0008000000000000ULL ||
        f64_bits(vgetq_lane_f64(rd_sx2_0, 1)) != 0x0010000000000002ULL ||
        f64_bits(vgetq_lane_f64(rd_fma_0, 0)) != 0x0000000000000001ULL) {
        report_fail_msg("neon_subnormal_ftz_mut(FZ=0-f64): cpu=%d step=%d hex=0x%016" PRIx64,
                        cpu, step, f64_bits(vgetq_lane_f64(rd_fma_0, 0)));
    }

    /* Phase 2: Immediately switch FZ=1 (input & output subnormal flush preserving sign) */
    write_fpcr_sync(rn_fz1);
    __asm__ volatile("" : "+w"(v_min), "+w"(v_subp), "+w"(v_subn), "+w"(v_half), "+w"(v_two));
    __asm__ volatile("" : "+w"(vd_min), "+w"(vd_subp), "+w"(vd_half), "+w"(vd_two));

    float32x4_t r_sx2_1 = vmulq_f32(v_subp, v_two);
    float32x4_t r_nsx2_1 = vmulq_f32(v_subn, v_two);
    float32x4_t r_mh_1 = vmulq_f32(v_min, v_half);
    float64x2_t rd_sx2_1 = vmulq_f64(vd_subp, vd_two);
    float64x2_t rd_mh_1 = vmulq_f64(vd_min, vd_half);

    if (f32_bits(vgetq_lane_f32(r_sx2_1, 1)) != 0x00000000u ||
        f32_bits(vgetq_lane_f32(r_nsx2_1, 2)) != 0x80000000u ||
        f32_bits(vgetq_lane_f32(r_mh_1, 3)) != 0x00000000u ||
        f64_bits(vgetq_lane_f64(rd_sx2_1, 0)) != 0x0000000000000000ULL ||
        f64_bits(vgetq_lane_f64(rd_mh_1, 1)) != 0x0000000000000000ULL) {
        report_fail_msg("neon_subnormal_ftz_mut(FZ=1): cpu=%d step=%d f32=(0x%08x,0x%08x,0x%08x) f64=0x%016" PRIx64,
                        cpu, step, f32_bits(vgetq_lane_f32(r_sx2_1, 1)),
                        f32_bits(vgetq_lane_f32(r_nsx2_1, 2)),
                        f32_bits(vgetq_lane_f32(r_mh_1, 3)),
                        f64_bits(vgetq_lane_f64(rd_sx2_1, 0)));
    }

    /* Phase 3: Rapid FPCR.RMode directed rounding check on 1.0 +/- 2^-25 */
    const uint32_t u_eps = 0x33000000u; /* 2^-25 */
    const uint32_t u_neps = 0xb3000000u; /* -2^-25 */
    float f_eps, f_neps;
    std::memcpy(&f_eps, &u_eps, 4);
    std::memcpy(&f_neps, &u_neps, 4);
    float32x4_t v_eps = vdupq_n_f32(f_eps);
    float32x4_t v_neps = vdupq_n_f32(f_neps);
    float32x4_t v_mone = vdupq_n_f32(-1.0f);

    /* RP (+inf): 1.0 + 2^-25 rounds UP to 0x3f800001; 1.0 - 2^-25 rounds UP to 0x3f800000 */
    write_fpcr_sync(rp_fz0);
    __asm__ volatile("" : "+w"(v_one), "+w"(v_eps), "+w"(v_neps));
    float32x4_t rp_plus = vfmaq_f32(v_one, v_eps, v_one);
    float32x4_t rp_minus = vfmaq_f32(v_one, v_neps, v_one);

    /* RM (-inf): 1.0 - 2^-25 rounds DOWN to 0x3f7fffff; -1.0 - 2^-25 rounds DOWN to 0xbf800001 */
    write_fpcr_sync(rm_fz0);
    __asm__ volatile("" : "+w"(v_one), "+w"(v_mone), "+w"(v_eps), "+w"(v_neps));
    float32x4_t rm_minus = vfmaq_f32(v_one, v_neps, v_one);
    float32x4_t rm_neg = vfmaq_f32(v_mone, v_neps, v_one);

    /* RZ (zero): 1.0 - 2^-25 truncates to 0x3f7fffff; -1.0 - 2^-25 truncates to 0xbf800000 */
    write_fpcr_sync(rz_fz0);
    __asm__ volatile("" : "+w"(v_one), "+w"(v_mone), "+w"(v_eps), "+w"(v_neps));
    float32x4_t rz_minus = vfmaq_f32(v_one, v_neps, v_one);
    float32x4_t rz_neg = vfmaq_f32(v_mone, v_neps, v_one);

    write_fpcr_sync(rn_fz0);

    if (f32_bits(vgetq_lane_f32(rp_plus, 0)) != 0x3f800001u ||
        f32_bits(vgetq_lane_f32(rp_minus, 1)) != 0x3f800000u ||
        f32_bits(vgetq_lane_f32(rm_minus, 2)) != 0x3f7fffffu ||
        f32_bits(vgetq_lane_f32(rm_neg, 3)) != 0xbf800001u ||
        f32_bits(vgetq_lane_f32(rz_minus, 0)) != 0x3f7fffffu ||
        f32_bits(vgetq_lane_f32(rz_neg, 1)) != 0xbf800000u) {
        report_fail_msg("neon_subnormal_ftz_mut(RMode): cpu=%d step=%d RP=(0x%08x,0x%08x) RM=(0x%08x,0x%08x) RZ=(0x%08x,0x%08x)",
                        cpu, step,
                        f32_bits(vgetq_lane_f32(rp_plus, 0)), f32_bits(vgetq_lane_f32(rp_minus, 1)),
                        f32_bits(vgetq_lane_f32(rm_minus, 2)), f32_bits(vgetq_lane_f32(rm_neg, 3)),
                        f32_bits(vgetq_lane_f32(rz_minus, 0)), f32_bits(vgetq_lane_f32(rz_neg, 1)));
    }
}

static int neon_subnormal_ftz_run(struct test *test, int cpu)
{
    auto *d = static_cast<SubnormalFtzData *>(test->data);
    FpcrGuard fpcr_guard;

    const uint64_t rn_fz0 = fpcr_guard.orig & ~((3ULL << 22) | (1ULL << 24) | (1ULL << 25));
    const uint64_t rn_fz1 = rn_fz0 | (1ULL << 24);
    const uint64_t rp_fz0 = rn_fz0 | (1ULL << 22);
    const uint64_t rm_fz0 = rn_fz0 | (2ULL << 22);
    const uint64_t rz_fz0 = rn_fz0 | (3ULL << 22);

    uint64_t rng = 0x243f6a8885a308d3ULL ^ ((uint64_t)(cpu + 1) * 0x9e3779b97f4a7c15ULL);
    int step = 0;

    do {
        write_fpcr_sync(rn_fz0);
        int inject_now = (d->inject && cpu == 0 && step == 5) ? 1 : 0;
        check_f32_twoprod_batch(&rng, cpu, step, inject_now);
        check_f64_twoprod_batch(&rng, cpu, step);
        if ((d->hwcap & HWCAP_FPHP) && (d->hwcap & HWCAP_ASIMDHP))
            check_f16_twoprod(&rng, cpu, step);
        check_subnormal_ftz_and_rmode(rn_fz0, rn_fz1, rp_fz0, rm_fz0, rz_fz0, cpu, step);
        ++step;
    } while ((step & 7) != 0 || test_time_condition(test));

    return EXIT_SUCCESS;
}

#else
static int neon_subnormal_ftz_run(struct test *test, int cpu) { (void)test; (void)cpu; return EXIT_SKIP; }
#endif

DECLARE_TEST(neon_subnormal_ftz_mut, "Wave 2 mutated bit-exact NEON TwoProd, subnormal FTZ, and dynamic FPCR.RMode hazard stress (ARM64)")
    .test_init = neon_subnormal_ftz_init,
    .test_run = neon_subnormal_ftz_run,
    .test_cleanup = neon_subnormal_ftz_cleanup,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
