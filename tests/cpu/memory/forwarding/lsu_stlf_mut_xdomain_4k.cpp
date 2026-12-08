/**
 * @test @b lsu_stlf_mut_xdomain_4k
 * @parblock
 * Mutated LSU store-to-load forwarding torture specifically for ARM64
 * Kunpeng 920 / TaiShan v110 (node 0105):
 *   1. Cross-domain forwarding: GPR (str/stp) -> NEON Q-reg (ldr), and
 *      NEON 128-bit store (str q) -> scalar GPR (ldrh/ldr w/ldr x).
 *   2. Deep store-queue fill (16 overlapping partial/full stores back-to-back
 *      without per-op verify stalls) before byte-exact digest verification.
 *   3. Cross-4KiB-page split forwarding (offset 4096-15..4096-1).
 *   4. Same-4K-page-offset false-dependency alias stress (addr ^ 0x1000).
 *
 * Knobs:
 *   inject=0|1 (-O lsu_stlf_mut_xdomain_4k.inject=1)
 * @endparblock
 */

#include <sandstone.h>
#include <cstdint>
#include <cinttypes>
#include <cstring>

#ifdef __aarch64__
#include <arm_neon.h>
#endif

static constexpr size_t MUT_PAGE_SIZE = 4096;
static constexpr size_t MUT_BUF_SIZE = MUT_PAGE_SIZE * 3 + 512;

struct LsuStlfMutData {
    int inject;
};

static int lsu_stlf_mut_init(struct test *test)
{
    auto *d = static_cast<LsuStlfMutData *>(malloc(sizeof(LsuStlfMutData)));
    if (!d)
        return EXIT_FAILURE;
    d->inject = (int)get_testspecific_knob_value_int(test, "inject", 0);
    test->data = d;
    return EXIT_SUCCESS;
}

static int lsu_stlf_mut_cleanup(struct test *test)
{
    free(test->data);
    test->data = nullptr;
    return EXIT_SUCCESS;
}

#ifdef __aarch64__

static inline void stlf_str8(void *a, uint8_t v)
{ __asm__ volatile("strb %w1, [%0]" : : "r"(a), "r"((uint32_t)v) : "memory"); }
static inline void stlf_str16(void *a, uint16_t v)
{ __asm__ volatile("strh %w1, [%0]" : : "r"(a), "r"((uint32_t)v) : "memory"); }
static inline uint16_t stlf_ld16(const void *a)
{ uint32_t r; __asm__ volatile("ldrh %w0, [%1]" : "=r"(r) : "r"(a) : "memory"); return (uint16_t)r; }
static inline void stlf_str32(void *a, uint32_t v)
{ __asm__ volatile("str %w1, [%0]" : : "r"(a), "r"(v) : "memory"); }
static inline uint32_t stlf_ld32(const void *a)
{ uint32_t r; __asm__ volatile("ldr %w0, [%1]" : "=r"(r) : "r"(a) : "memory"); return r; }
static inline void stlf_str64(void *a, uint64_t v)
{ __asm__ volatile("str %1, [%0]" : : "r"(a), "r"(v) : "memory"); }
static inline uint64_t stlf_ld64(const void *a)
{ uint64_t r; __asm__ volatile("ldr %0, [%1]" : "=r"(r) : "r"(a) : "memory"); return r; }
static inline void stlf_stp64(void *a, uint64_t v0, uint64_t v1)
{ __asm__ volatile("stp %1, %2, [%0]" : : "r"(a), "r"(v0), "r"(v1) : "memory"); }
static inline void stlf_str128_neon(void *a, uint8x16_t v)
{ __asm__ volatile("str %q1, [%0]" : : "r"(a), "w"(v) : "memory"); }
static inline uint8x16_t stlf_ld128_neon(const void *a)
{ uint8x16_t r; __asm__ volatile("ldr %q0, [%1]" : "=w"(r) : "r"(a) : "memory"); return r; }

static int lsu_stlf_mut_run(struct test *test, int cpu)
{
    (void)cpu;
    const auto *d = static_cast<const LsuStlfMutData *>(test->data);

    uint8_t *buf = static_cast<uint8_t *>(aligned_alloc_safe(MUT_PAGE_SIZE, MUT_BUF_SIZE));
    if (!buf) {
        log_skip(TestResourceIssueSkipCategory, "lsu_stlf_mut_xdomain_4k: alloc failed");
        return EXIT_SKIP;
    }
    uint8_t shadow[128];

    TEST_LOOP(test, 1 << 8) {
        uint64_t seed0 = random64();
        uint64_t seed1 = random64();

        static const size_t xoff[] = {
            0, 1, 3, 7, 56, 61,
            MUT_PAGE_SIZE - 15, MUT_PAGE_SIZE - 8, MUT_PAGE_SIZE - 4, MUT_PAGE_SIZE - 1
        };
        for (size_t idx = 0; idx < sizeof(xoff) / sizeof(xoff[0]); ++idx) {
            size_t off = xoff[idx];
            uint64_t w0 = seed0 ^ (idx * 0x9E3779B97F4A7C15ULL);
            uint64_t w1 = seed1 ^ (idx * 0xBF58476D1CE4E5B9ULL);
            stlf_stp64(buf + off, w0, w1);
            uint8x16_t gotq = stlf_ld128_neon(buf + off);
            if (d->inject && idx == 7) {
                uint8x16_t mask = {0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
                gotq = veorq_u8(gotq, mask);
            }
            uint64x2_t got64 = vreinterpretq_u64_u8(gotq);
            uint64_t glo = vgetq_lane_u64(got64, 0);
            uint64_t ghi = vgetq_lane_u64(got64, 1);
            if (glo != w0 || ghi != w1) {
                free(buf);
                report_fail_msg("lsu_stlf_mut_xdomain_4k: GPR->NEON fwd mismatch at off=%zu: "
                                "got=(0x%016" PRIx64 ",0x%016" PRIx64 ") want=(0x%016" PRIx64 ",0x%016" PRIx64 ")",
                                off, glo, ghi, w0, w1);
            }

            uint64x2_t qv = { w1 ^ 0x5555555555555555ULL, w0 ^ 0xAAAAAAAAAAAAAAAAULL };
            stlf_str128_neon(buf + off, vreinterpretq_u8_u64(qv));
            uint64_t rlo = stlf_ld64(buf + off);
            uint32_t rmid = stlf_ld32(buf + off + 6);
            uint16_t rhi2 = stlf_ld16(buf + off + 13);
            uint8_t expect16[16];
            std::memcpy(expect16, &qv, 16);
            uint64_t elo; uint32_t emid; uint16_t ehi2;
            std::memcpy(&elo, expect16, 8);
            std::memcpy(&emid, expect16 + 6, 4);
            std::memcpy(&ehi2, expect16 + 13, 2);
            if (rlo != elo || rmid != emid || rhi2 != ehi2) {
                free(buf);
                report_fail_msg("lsu_stlf_mut_xdomain_4k: NEON->GPR fwd mismatch at off=%zu: "
                                "rlo=0x%016" PRIx64 "/0x%016" PRIx64 " rmid=0x%08x/0x%08x rhi2=0x%04x/0x%04x",
                                off, rlo, elo, rmid, emid, (unsigned)rhi2, (unsigned)ehi2);
            }
        }

        uint8_t *p = buf + MUT_PAGE_SIZE - 32;             // [4064..4191]
        uint8_t *alias_p = buf + MUT_PAGE_SIZE * 2 - 32;   // [8160..8287]: exact 4K offset alias of p
        std::memset(p, 0xA5, 128);
        std::memset(shadow, 0xA5, 128);

        for (int step = 0; step < 16; ++step) {
            size_t o = (size_t)((step * 5) % 96);
            uint64_t val = seed0 ^ ((uint64_t)step * 0x9E3779B97F4A7C15ULL);
            switch (step & 3) {
                case 0: {
                    uint8_t b = (uint8_t)val;
                    stlf_str8(p + o, b);
                    stlf_str8(alias_p + o, (uint8_t)(~b));
                    shadow[o] = b;
                    break;
                }
                case 1: {
                    uint16_t h = (uint16_t)val;
                    stlf_str16(p + o, h);
                    stlf_str16(alias_p + o, (uint16_t)(~h));
                    std::memcpy(shadow + o, &h, 2);
                    break;
                }
                case 2: {
                    uint32_t w = (uint32_t)val;
                    stlf_str32(p + o, w);
                    stlf_str32(alias_p + o, ~w);
                    std::memcpy(shadow + o, &w, 4);
                    break;
                }
                case 3: {
                    stlf_str64(p + o, val);
                    stlf_str64(alias_p + o, ~val);
                    std::memcpy(shadow + o, &val, 8);
                    break;
                }
            }
            uint64_t aval = seed1 ^ (uint64_t)step;
            stlf_str64(buf + 256, aval);
            stlf_str64(buf + MUT_PAGE_SIZE + 256, ~aval);
            uint64_t rdA = stlf_ld64(buf + 256);
            uint64_t rdB = stlf_ld64(buf + MUT_PAGE_SIZE + 256);
            if (rdA != aval || rdB != ~aval) {
                free(buf);
                report_fail_msg("lsu_stlf_mut_xdomain_4k: 4K alias mismatch step=%d: rdA=0x%016" PRIx64 " vs 0x%016" PRIx64,
                                step, rdA, aval);
            }
        }
        for (size_t k = 0; k < 128; k += 16) {
            uint8x16_t blk = stlf_ld128_neon(p + k);
            uint8_t got[16];
            vst1q_u8(got, blk);
            if (std::memcmp(got, shadow + k, 16) != 0) {
                uint64_t g0, g1, e0, e1;
                std::memcpy(&g0, got, 8); std::memcpy(&g1, got + 8, 8);
                std::memcpy(&e0, shadow + k, 8); std::memcpy(&e1, shadow + k + 8, 8);
                free(buf);
                report_fail_msg("lsu_stlf_mut_xdomain_4k: deep SQ delayed NEON merge mismatch at k=%zu: "
                                "got=(0x%016" PRIx64 ",0x%016" PRIx64 ") want=(0x%016" PRIx64 ",0x%016" PRIx64 ")",
                                k, g0, g1, e0, e1);
            }
        }
    }

    free(buf);
    return EXIT_SUCCESS;
}

#else
static int lsu_stlf_mut_run(struct test *test, int cpu) { (void)test; (void)cpu; return EXIT_SKIP; }
#endif

DECLARE_TEST(lsu_stlf_mut_xdomain_4k, "Mutated LSU cross-domain INT<->NEON, deep SQ fill, 4K page-split and 4K alias forwarding stress (ARM64)")
    .test_init = lsu_stlf_mut_init,
    .test_run = lsu_stlf_mut_run,
    .test_cleanup = lsu_stlf_mut_cleanup,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
