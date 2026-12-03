/**
 * @test @b lsu_l1d_snoop_lse_mut
 * @parblock
 * Wave 2 escalated LSU/L1D coherency + LSE atomic mutation specifically
 * targeting ARMv8.2-A Kunpeng 920 / TaiShan v110 (node 0105):
 *   1. Intra-cluster neighbor false-sharing & coherence snoop invalidation:
 *      Paired threads (tid ^ 1) pound DISJOINT byte slices within the SAME
 *      two 64B cache lines ([0..31] vs [32..63], and [64..95] vs [96..127]):
 *        - Role A (even tid): cross-domain GPR (strh/str w/str x/stp) + NEON
 *          (str q) store-to-load forwarding across 8 same-4K-offset slots
 *          (thrashing 4-way L1D sets & 4K aliasing) + 64B cache-line straddle
 *          forwarding at [188..195].
 *        - Role B (odd tid): continuous ARMv8.1-A LSE atomics (ldaddal, swpal,
 *          casal) + NEON stores on the peer half of those exact same 64B
 *          cache lines, injecting RFO / CleanInvalid snoop traffic directly
 *          into Role A's active store queue and L1D fill buffers.
 *   2. Zero data races (strictly disjoint byte ownership per thread role);
 *      when running with 1 thread (or an unpaired last odd thread), the core
 *      interleaves Role A and Role B on the same 64B lines itself.
 *
 * Knobs:
 *   inject=0|1 (-O lsu_l1d_snoop_lse_mut.inject=1)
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
#ifndef HWCAP_ATOMICS
#define HWCAP_ATOMICS (1 << 8)
#endif
#endif

static constexpr size_t SNOOP_ARENA_PAGES = 8;
static constexpr size_t SNOOP_PAGE_BYTES = 4096;
static constexpr size_t SNOOP_ARENA_BYTES = SNOOP_ARENA_PAGES * SNOOP_PAGE_BYTES;
static constexpr size_t SNOOP_SLOT_OFF = 256;

struct L1dSnoopLseData {
    int nthreads;
    int npairs;
    int inject;
    unsigned long hwcap;
    uint8_t *arena;
};

static int lsu_l1d_snoop_lse_init(struct test *test)
{
    auto *d = static_cast<L1dSnoopLseData *>(malloc(sizeof(L1dSnoopLseData)));
    if (!d)
        return EXIT_FAILURE;

    d->nthreads = thread_count();
    if (d->nthreads <= 0)
        d->nthreads = 1;
    d->npairs = (d->nthreads + 1) / 2;
    d->inject = (int)get_testspecific_knob_value_int(test, "inject", 0);
#ifdef __aarch64__
    d->hwcap = getauxval(AT_HWCAP);
#else
    d->hwcap = 0;
#endif
    d->arena = static_cast<uint8_t *>(
        aligned_alloc_safe(SNOOP_PAGE_BYTES, (size_t)d->npairs * SNOOP_ARENA_BYTES));
    if (!d->arena) {
        free(d);
        return EXIT_FAILURE;
    }
    std::memset(d->arena, 0, (size_t)d->npairs * SNOOP_ARENA_BYTES);
    test->data = d;
    return EXIT_SUCCESS;
}

static int lsu_l1d_snoop_lse_cleanup(struct test *test)
{
    auto *d = static_cast<L1dSnoopLseData *>(test->data);
    if (d) {
        free(d->arena);
        free(d);
        test->data = nullptr;
    }
    return EXIT_SUCCESS;
}

#ifdef __aarch64__

static inline uint64_t splitmix64_step(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

__attribute__((target("arch=armv8.2-a+lse"), noinline))
static uint64_t lse_ldaddal64(volatile uint64_t *ptr, uint64_t val)
{
    uint64_t old;
    __asm__ volatile("ldaddal %1, %0, [%2]"
                     : "=&r"(old)
                     : "r"(val), "r"(ptr)
                     : "memory");
    return old;
}

__attribute__((target("arch=armv8.2-a+lse"), noinline))
static uint64_t lse_swpal64(volatile uint64_t *ptr, uint64_t val)
{
    uint64_t old;
    __asm__ volatile("swpal %1, %0, [%2]"
                     : "=&r"(old)
                     : "r"(val), "r"(ptr)
                     : "memory");
    return old;
}

__attribute__((target("arch=armv8.2-a+lse"), noinline))
static uint64_t lse_casal64(volatile uint64_t *ptr, uint64_t expected, uint64_t desired)
{
    uint64_t cur = expected;
    __asm__ volatile("casal %0, %2, [%1]"
                     : "+r"(cur)
                     : "r"(ptr), "r"(desired)
                     : "memory");
    return cur;
}

__attribute__((noinline))
static void role_a_step(struct test *test, uint8_t *slot, uint64_t s0, uint64_t s1, uint64_t s2,
                        int cpu, int step, int inject_now)
{
    /* Role A exclusively owns bytes [0..31], [64..95], and [128..255] inside this 4K-offset slot */
    alignas(16) uint8_t shadow_a[32];
    alignas(16) uint8_t shadow_b[32];
    uint64_t a0 = s0 ^ 0xa5a55a5a12345678ULL;
    uint64_t a1 = s1 ^ 0x0f1e2d3c4b5a6978ULL;
    uint64_t a2 = s2;
    uint64_t a3 = s0 + s2;
    std::memcpy(shadow_a + 0, &a0, 8);
    std::memcpy(shadow_a + 8, &a1, 8);
    std::memcpy(shadow_a + 16, &a2, 8);
    std::memcpy(shadow_a + 24, &a3, 8);

    uint64_t b0 = ~s1;
    uint64_t b1 = s0 * 3ULL + 7ULL;
    uint64_t b2 = s2 ^ 0xdeadbeefcafebabeULL;
    uint64_t b3 = s1 ^ s2;
    std::memcpy(shadow_b + 0, &b0, 8);
    std::memcpy(shadow_b + 8, &b1, 8);
    std::memcpy(shadow_b + 16, &b2, 8);
    std::memcpy(shadow_b + 24, &b3, 8);

    uint16_t h_ov = static_cast<uint16_t>(s2 >> 8);
    uint32_t w_ov = static_cast<uint32_t>(s0 >> 17);
    uint64_t x_ov = (s1 >> 3) ^ 0x1122334455667788ULL;
    std::memcpy(shadow_a + 4, &h_ov, 2);
    std::memcpy(shadow_a + 8, &w_ov, 4);
    std::memcpy(shadow_a + 16, &x_ov, 8);

    uint8x16_t v0 = vld1q_u8(shadow_a);
    uint8x16_t q_fwd0, q_fwd1;
    __asm__ volatile(
        "str  %q[v0], [%[p]]\n\t"
        "str  %[a2],  [%[p], #16]\n\t"
        "str  %[a3],  [%[p], #24]\n\t"
        "strh %w[hov], [%[p], #4]\n\t"
        "str  %w[wov], [%[p], #8]\n\t"
        "str  %[xov], [%[p], #16]\n\t"
        "ldr  %q[qf0], [%[p]]\n\t"
        "ldr  %q[qf1], [%[p], #16]\n\t"
        : [qf0] "=&w"(q_fwd0), [qf1] "=&w"(q_fwd1)
        : [p] "r"(slot), [v0] "w"(v0), [a2] "r"(a2), [a3] "r"(a3),
          [hov] "r"(h_ov), [wov] "r"(w_ov), [xov] "r"(x_ov)
        : "memory");

    alignas(16) uint8_t got_a[32];
    vst1q_u8(got_a, q_fwd0);
    vst1q_u8(got_a + 16, q_fwd1);
    if (inject_now)
        got_a[0] ^= 0x01;
    if (std::memcmp(got_a, shadow_a, 32) != 0) {
        (void)test;
        uint64_t g0, e0;
        std::memcpy(&g0, got_a, 8);
        std::memcpy(&e0, shadow_a, 8);
        report_fail_msg("lsu_l1d_snoop_lse_mut(RoleA-line0): cpu=%d step=%d STLF/snoop mismatch: "
                        "got[0..7]=0x%016" PRIx64 " vs want=0x%016" PRIx64,
                        cpu, step, g0, e0);
    }

    uint8x16_t q_rdb0, q_rdb1;
    __asm__ volatile(
        "stp %[b0], %[b1], [%[p], #64]\n\t"
        "stp %[b2], %[b3], [%[p], #80]\n\t"
        "ldr %q[qb0], [%[p], #64]\n\t"
        "ldr %q[qb1], [%[p], #80]\n\t"
        : [qb0] "=&w"(q_rdb0), [qb1] "=&w"(q_rdb1)
        : [p] "r"(slot), [b0] "r"(b0), [b1] "r"(b1), [b2] "r"(b2), [b3] "r"(b3)
        : "memory");

    alignas(16) uint8_t got_b[32];
    vst1q_u8(got_b, q_rdb0);
    vst1q_u8(got_b + 16, q_rdb1);
    if (std::memcmp(got_b, shadow_b, 32) != 0) {
        uint64_t g0, e0;
        std::memcpy(&g0, got_b, 8);
        std::memcpy(&e0, shadow_b, 8);
        report_fail_msg("lsu_l1d_snoop_lse_mut(RoleA-line1): cpu=%d step=%d STLF/snoop mismatch: "
                        "got[64..71]=0x%016" PRIx64 " vs want=0x%016" PRIx64,
                        cpu, step, g0, e0);
    }

    /* 64B cacheline straddle across [188..195] (line 2 -> line 3) */
    uint64_t split_w = s0 ^ (s1 << 13) ^ 0x55aa33cc996611eeULL;
    uint64_t split_r = 0;
    __asm__ volatile(
        "str %[sw], [%[p], #188]\n\t"
        "ldr %[sr], [%[p], #188]\n\t"
        : [sr] "=&r"(split_r)
        : [p] "r"(slot), [sw] "r"(split_w)
        : "memory");
    if (split_r != split_w) {
        report_fail_msg("lsu_l1d_snoop_lse_mut(RoleA-64Bsplit): cpu=%d step=%d got=0x%016" PRIx64 " want=0x%016" PRIx64,
                        cpu, step, split_r, split_w);
    }
}

__attribute__((noinline))
static void role_b_step(uint8_t *slot, uint64_t *exp0, uint64_t *exp1, uint64_t *exp2,
                        uint64_t s0, uint64_t s1, unsigned long hwcap, int cpu, int step)
{
    /* Role B exclusively owns bytes [32..63] and [96..127] on the SAME two 64B cache lines */
    auto *p0 = reinterpret_cast<volatile uint64_t *>(slot + 32);
    auto *p1 = reinterpret_cast<volatile uint64_t *>(slot + 40);
    auto *p2 = reinterpret_cast<volatile uint64_t *>(slot + 96);

    uint64_t delta = (s0 | 1ULL);
    uint64_t next1 = s1 ^ 0xfeedfacecafebeefULL;
    uint64_t next2 = (s0 ^ s1) + 0x13579bdf2468ace0ULL;
    uint64_t old0, old1, old2;

    if (hwcap & HWCAP_ATOMICS) {
        old0 = lse_ldaddal64(p0, delta);
        old1 = lse_swpal64(p1, next1);
        old2 = lse_casal64(p2, *exp2, next2);
    } else {
        old0 = __atomic_fetch_add(p0, delta, __ATOMIC_ACQ_REL);
        old1 = __atomic_exchange_n(p1, next1, __ATOMIC_ACQ_REL);
        old2 = *exp2;
        __atomic_compare_exchange_n(p2, &old2, next2, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }

    if (old0 != *exp0) {
        report_fail_msg("lsu_l1d_snoop_lse_mut(RoleB-ldaddal): cpu=%d step=%d got=0x%016" PRIx64 " want=0x%016" PRIx64,
                        cpu, step, old0, *exp0);
    }
    if (old1 != *exp1) {
        report_fail_msg("lsu_l1d_snoop_lse_mut(RoleB-swpal): cpu=%d step=%d got=0x%016" PRIx64 " want=0x%016" PRIx64,
                        cpu, step, old1, *exp1);
    }
    if (old2 != *exp2) {
        report_fail_msg("lsu_l1d_snoop_lse_mut(RoleB-casal): cpu=%d step=%d got=0x%016" PRIx64 " want=0x%016" PRIx64,
                        cpu, step, old2, *exp2);
    }
    *exp0 += delta;
    *exp1 = next1;
    *exp2 = next2;

    /* Partial NEON readback in [48..63] and [112..127] */
    uint64_t qv0[2] = { s0, ~s1 };
    uint64_t qv1[2] = { s1 ^ delta, next1 ^ next2 };
    uint8x16_t nv0 = vld1q_u8(reinterpret_cast<const uint8_t *>(qv0));
    uint8x16_t nv1 = vld1q_u8(reinterpret_cast<const uint8_t *>(qv1));
    uint8x16_t rd0, rd1;
    __asm__ volatile(
        "str %q[nv0], [%[p], #48]\n\t"
        "str %q[nv1], [%[p], #112]\n\t"
        "ldr %q[rd0], [%[p], #48]\n\t"
        "ldr %q[rd1], [%[p], #112]\n\t"
        : [rd0] "=&w"(rd0), [rd1] "=&w"(rd1)
        : [p] "r"(slot), [nv0] "w"(nv0), [nv1] "w"(nv1)
        : "memory");
    uint64_t rg0[2], rg1[2];
    vst1q_u8(reinterpret_cast<uint8_t *>(rg0), rd0);
    vst1q_u8(reinterpret_cast<uint8_t *>(rg1), rd1);
    if (rg0[0] != qv0[0] || rg0[1] != qv0[1] || rg1[0] != qv1[0] || rg1[1] != qv1[1]) {
        report_fail_msg("lsu_l1d_snoop_lse_mut(RoleB-NEON): cpu=%d step=%d line=[0x%016" PRIx64 ",0x%016" PRIx64 "]",
                        cpu, step, rg0[0], rg1[0]);
    }
}

static int lsu_l1d_snoop_lse_run(struct test *test, int cpu)
{
    auto *d = static_cast<L1dSnoopLseData *>(test->data);
    const int pair = cpu / 2;
    const bool solo = ((cpu % 2 == 0) && (cpu + 1 >= d->nthreads));
    const bool do_a = (cpu % 2 == 0);
    const bool do_b = (cpu % 2 == 1) || solo;

    uint8_t *pair_arena = d->arena + (size_t)pair * SNOOP_ARENA_BYTES;
    uint64_t exp0[SNOOP_ARENA_PAGES];
    uint64_t exp1[SNOOP_ARENA_PAGES];
    uint64_t exp2[SNOOP_ARENA_PAGES];

    /* Reset only our own owned slices so --max-test-loop-count=0 re-runs safely */
    if (do_b) {
        for (size_t s = 0; s < SNOOP_ARENA_PAGES; ++s) {
            uint8_t *slot = pair_arena + s * SNOOP_PAGE_BYTES + SNOOP_SLOT_OFF;
            std::memset(slot + 32, 0, 32);
            std::memset(slot + 96, 0, 32);
            exp0[s] = 0;
            exp1[s] = 0;
            exp2[s] = 0;
        }
    }

    uint64_t rng = splitmix64_step(0x5eed11d5ULL ^ (uint64_t)cpu * 0x9e3779b97f4a7c15ULL);
    int step = 0;
    do {
        const size_t s = static_cast<size_t>(step) & (SNOOP_ARENA_PAGES - 1);
        uint8_t *slot = pair_arena + s * SNOOP_PAGE_BYTES + SNOOP_SLOT_OFF;
        uint64_t s0 = rng = splitmix64_step(rng);
        uint64_t s1 = rng = splitmix64_step(rng);
        uint64_t s2 = rng = splitmix64_step(rng);

        if (do_a) {
            int inject_now = (d->inject && cpu == 0 && step == 16) ? 1 : 0;
            role_a_step(test, slot, s0, s1, s2, cpu, step, inject_now);
        }
        if (do_b) {
            role_b_step(slot, &exp0[s], &exp1[s], &exp2[s], s0, s1, d->hwcap, cpu, step);
        }
        ++step;
    } while ((step & 31) != 0 || test_time_condition(test));

    return EXIT_SUCCESS;
}

#else
static int lsu_l1d_snoop_lse_run(struct test *test, int cpu) { (void)test; (void)cpu; return EXIT_SKIP; }
#endif

DECLARE_TEST(lsu_l1d_snoop_lse_mut, "Wave 2 mutated intra-cluster L1D false-sharing snoop + LSE atomic STLF torture (ARM64)")
    .test_init = lsu_l1d_snoop_lse_init,
    .test_run = lsu_l1d_snoop_lse_run,
    .test_cleanup = lsu_l1d_snoop_lse_cleanup,
    .quality_level = TEST_QUALITY_PROD,
END_DECLARE_TEST
