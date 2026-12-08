// SPDX-License-Identifier: GPL-2.0
/*
 * fp64_rowmajor_ldp_stp.c — neon_rot_ldr_at_top_rowmajor 的 fp64 变体
 * (ldp/stp 内核模块 (ko) 版本)
 *
 * 骨架来自框架测试 tests/cpu/memory/rotation/neon_rot_ldr_at_top_rowmajor(整数 slot
 * add/eor/and/orr + 标量 golden)。本模块是 fp64 变体, 其算术映射
 * (fadd/fsub/fmul/fmaxnm) 为**新写**, 并非对某个「fp64 父测试」的等价改写
 * (仓库中不存在 *_fp64* 族文件)。本变体的检验对象是**访存通路**: 把 ldr q/
 * str q 替换成 ldp/stp 双寄存器对, 并核验两套访存序列逐位一致。
 *
 * 1. 指令替换 — NEON 单寄存器访存改为双寄存器对:
 *        load_vec:  "ldr %q0, [%1]"    (ldr qN, [addr], 16B)
 *        store_vec: vst1q_u64()        (str qN, [addr], 16B)
 *    =>  load_vec:  "ldp %0,%1,[%2]"   (ldp xA,xB, [addr], 8B+8B)
 *        store_vec: "stp %0,%1,[%2]"   (stp xA,xB, [addr], 8B+8B)
 *    语义等价性: 小端 AArch64 下 ldr q 的 v.d[0]/v.d[1] 通道分别对应
 *    16 字节窗口的前/后 8 字节, 与 ldp xA,xB 的装入顺序一一对应;
 *    stp 与 vst1q_u64 同理。
 *
 * 2. 内核化约束:
 *    - NEON/FPSIMD: arm64 内核使用 NEON 必须处于 kernel_neon_begin/end
 *      区间; 所有 V 寄存器操作限制在两个 noinline 函数内
 *      (fp64_golden_init / fp64_run_sweeps), 便于反汇编核验;
 *    - 编译: 内核全局 -mgeneral-regs-only, 通过 CFLAGS_REMOVE 移除
 *      (与内核 lib/xor-neon.o 同一做法, 见 Makefile); 另加 -std=gnu11
 *      (5.10 kbuild 默认 gnu89, 本模块为 C11 风格);
 *    - 内存: __get_free_pages 页对齐分配 (满足原 64B 对齐要求),
 *      GFP_KERNEL|__GFP_ZERO;
 *    - 数据转储: 内核态不直接写文件, 逐 sweep memcmp, 失败时冷路径打印
 *      nbad 与前 2 个差异元素的 A/B/T/G/E/X (格式保留 "miscompare" 关键字
 *      以兼容 grep);
 *    - 验证接口: 与用户态参考 (userspace_ref.c) 共用同一 xorshift64*
 *      种子与 FNV-1a 哈希, 输出 "HASH srcA=.. srcB=.. scratch=..
 *      expected=.. temp=.. dst=.." 供逐位一致性比对。
 *    - golden (issue #373): 标量独立重算 (标量 fadd/fsub/fmul/fmaxnm +
 *      标量 ldr/str), 独立于被测的 ldp/stp 访存通路与 128 位向量数据通路
 *      (高 lane); 但不独立于 ARMv8 上与 NEON 共享的 FP 算术 ALU——标量
 *      fadd d 与向量 fadd v.2d 发往同一条 FP 流水线, 持续型 FP 算术单元
 *      故障仍会让 golden 与 dst 同步出错。该缺陷类在本家族内无任何独立
 *      黄金覆盖: 整数 slot 父测试只执行整数向量 ALU (vaddq_u64/veorq/
 *      vandq/vorrq) 与标量整数重算, 不执行任何 FP64 指令, 对该单元故障
 *      零检出——本模块的独立覆盖面是 ldp/stp 访存通路与向量 lane 通路,
 *      不含共享 FP 算术核心 (家族级盲区, 与 neon_rot_ldp 用例同口径)。
 *    - 激发强度: 默认定时 2s 持续压测 + 每核 (per-CPU) 全核覆盖。
 *
 * 3. 模块参数: seed (ullong), sweeps (uint, 显式次数上限, 0=关),
 *    duration_ms (uint, 每核时间预算, 默认 2000, 0=关)。
 *    用法: insmod fp64_rowmajor_ldp_stp.ko seed=0x12345678DEADBEEF \
 *             [sweeps=N] [duration_ms=M]
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/string.h>
#include <linux/smp.h>
#include <linux/jiffies.h>
#include <linux/workqueue.h>
#include <linux/percpu.h>
#include <linux/cpumask.h>
#include <linux/utsname.h>
#include <asm/neon.h>
/* 内核规范的 NEON 内建函数包装头 (统一 u64/s64 与 arm_neon.h 的类型),
 * 见 arch/arm64/include/asm/neon-intrinsics.h */
#include <asm/neon-intrinsics.h>

#define FP64_COUNT                  1024
#define FP64_BUF_SZ                 (FP64_COUNT * sizeof(uint64x2_t))
#define FP64_DEFAULT_SEED           0x12345678DEADBEEFULL
#define FP64_DEFAULT_DURATION_MS    2000

static u64 seed = FP64_DEFAULT_SEED;
module_param(seed, ullong, 0444);
MODULE_PARM_DESC(seed, "xorshift64* seed for srcA/srcB/scratch (same value as userspace_ref argv[1])");

/* 定时持续压测 (仓库规则: 不得固定迭代次数短跑) — duration_ms 为时间预算,
 * sweeps 为显式次数上限 (verify 用确定性), 两者可叠加 (先到先止); 全 0 回退
 * 到默认 2s。 */
static unsigned int duration_ms = FP64_DEFAULT_DURATION_MS;
module_param(duration_ms, uint, 0444);
MODULE_PARM_DESC(duration_ms, "per-CPU run time budget in ms (0 = disabled, use sweeps)");

static unsigned int sweeps = 0;
module_param(sweeps, uint, 0444);
MODULE_PARM_DESC(sweeps, "per-CPU explicit sweep cap (0 = disabled, use duration_ms)");

struct fp64_ctx {
    uint64x2_t *srcA;
    uint64x2_t *srcB;
    uint64x2_t *scratch;
    uint64x2_t *expected;
};

/* ===== ldp/stp 双寄存器加载存储 (等价替换 ldr q / str q) =====
 * 小端 AArch64: ldp xA,xB,[addr] 依次装入 16 字节的前/后 8 字节,
 * 与 ldr q 的 v.d[0]/v.d[1] 通道一一对应; stp 同理。 */

static inline void store_vec(void *addr, uint64x2_t val)
{
    const u64 lo = vgetq_lane_u64(val, 0);
    const u64 hi = vgetq_lane_u64(val, 1);
    __asm__ volatile ("stp %0, %1, [%2]" : : "r"(lo), "r"(hi), "r"(addr) : "memory");
}

static inline uint64x2_t load_vec(const void *addr)
{
    u64 lo, hi;
    __asm__ volatile ("ldp %0, %1, [%2]" : "=r"(lo), "=r"(hi) : "r"(addr) : "memory");
    return vcombine_u64(vcreate_u64(lo), vcreate_u64(hi));
}

/* FP64 rotation, slot order mirrors the integer parent: 0=fadd 1=fsub
 * 2=fmul 3=fmaxnm. Slot 3 用 FMAXNM (IEEE maxNum, NaN 忽略) 而非 FMAX
 * (NaN 传播): FMAX 的 NaN 传播在标量 C 无对应表达式, 会破坏 issue #373
 * 的标量独立 golden 逐位一致性; FMAXNM 与 C fmax/__builtin_fmax 逐位一致。 */
static inline uint64x2_t fp64_rot(int slot, uint64x2_t a, uint64x2_t b)
{
    const float64x2_t fa = vreinterpretq_f64_u64(a);
    const float64x2_t fb = vreinterpretq_f64_u64(b);
    float64x2_t fres;
    switch (slot) {
    case 0: fres = vaddq_f64(fa, fb); break;
    case 1: fres = vsubq_f64(fa, fb); break;
    case 2: fres = vmulq_f64(fa, fb); break;
    default: fres = vmaxnmq_f64(fa, fb); break;
    }
    return vreinterpretq_u64_f64(fres);
}

/* ===== 与用户态参考完全一致的 xorshift64* 随机源 ===== */

static u64 rng_state;

static void rng_seed_init(u64 s)
{
    rng_state = s ? s : 0x9E3779B97F4A7C15ULL;
}

static u64 rng_next(void)
{
    u64 x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static void memset_random(void *buf, size_t len)
{
    u8 *p = (u8 *)buf;
    size_t off = 0;
    while (off + sizeof(u64) <= len) {
        u64 v = rng_next();
        memcpy(p + off, &v, sizeof(v));
        off += sizeof(v);
    }
    if (off < len) {
        u64 v = rng_next();
        memcpy(p + off, &v, len - off);
    }
}

/* ===== 与用户态参考完全一致的 FNV-1a 64 哈希 ===== */

static u64 fnv1a64(const void *buf, size_t len)
{
    const u8 *p = (const u8 *)buf;
    u64 h = 0xcbf29ce484222325ULL;
    while (len--) {
        h ^= *p++;
        h *= 0x100000001b3ULL;
    }
    return h;
}

/* ===== 缓冲分配: 页对齐 (满足原 64B 对齐要求) ===== */

static void *buf_alloc(void)
{
    return (void *)__get_free_pages(GFP_KERNEL | __GFP_ZERO,
                                    get_order(FP64_BUF_SZ));
}

static void buf_free(void *p)
{
    if (p)
        free_pages((unsigned long)p, get_order(FP64_BUF_SZ));
}

/* ===== 冷路径失败报告 (dmesg, 消息体与原 report_fail_msg 一致) ===== */

static noinline void fp64_miscompare_report(
        const struct fp64_ctx *ctx, const uint64x2_t *temp,
        const uint64x2_t *dst, u64 sweep)
{
    /* cpu is NOT a parameter: fetch it cold — the actual core residency
     * at report time (raw_smp_processor_id: 冷路径允许在可抢占上下文). */
    const int cpu = raw_smp_processor_id();

    int bad[8];
    int nbad = 0;
    int total_bad = 0;
    for (int i = 0; i < FP64_COUNT; i++) {
        if (memcmp(&dst[i], &ctx->expected[i], sizeof(uint64x2_t)) != 0) {
            total_bad++;
            if (nbad < 8)
                bad[nbad++] = i;
        }
    }

    /* compact per-element summary:
     * A/B = feeding sources, T = 1st store, G = dst (got), E = golden,
     * X = G^E per lane. Two elements in the message. */
    char msg[900];
    int off = snprintf(msg, sizeof(msg),
                       "fp64_rowmajor data miscompare: cpu=%d sweep=%lu nbad=%d bad=",
                       cpu, (unsigned long)sweep, total_bad);
    for (int k = 0; k < nbad && k < 2 && off > 0 && off < (int)sizeof(msg) - 260; k++) {
        const int i = bad[k];
        const u64 *A = (const u64 *)&ctx->srcA[i];
        const u64 *B = (const u64 *)&ctx->srcB[i];
        const u64 *T = (const u64 *)&temp[i];
        const u64 *G = (const u64 *)&dst[i];
        const u64 *E = (const u64 *)&ctx->expected[i];
        off += snprintf(msg + off, sizeof(msg) - (size_t)off,
                        " | #%d s=%d A=%016llx,%016llx B=%016llx,%016llx T=%016llx,%016llx G=%016llx,%016llx E=%016llx,%016llx X=%016llx,%016llx",
                        i, i % 4,
                        (unsigned long long)A[0], (unsigned long long)A[1],
                        (unsigned long long)B[0], (unsigned long long)B[1],
                        (unsigned long long)T[0], (unsigned long long)T[1],
                        (unsigned long long)G[0], (unsigned long long)G[1],
                        (unsigned long long)E[0], (unsigned long long)E[1],
                        (unsigned long long)(G[0] ^ E[0]),
                        (unsigned long long)(G[1] ^ E[1]));
    }
    pr_err("%s\n", msg);
}

/* ===== 黄金值计算 (标量独立重算) + 热循环: 所有 FPSIMD 使用限制在
 * 这两个 noinline 函数内 (kernel_neon_begin/end 保护), 便于反汇编核验 ===== */

static inline u64 f64_bits(double d)
{
    u64 v;
    memcpy(&v, &d, sizeof(v));
    return v;
}

static inline double f64_from_bits(u64 v)
{
    double d;
    memcpy(&d, &v, sizeof(d));
    return d;
}

static noinline void fp64_golden_init(struct fp64_ctx *ctx)
{
    /* golden (issue #373): scalar independent recomputation — scalar fp64
     * fadd/fsub/fmul/fmax (d-register) + scalar ldr/str, independent of the
     * ldp/stp pair-instruction memory path under test AND of the 128-bit
     * vector datapath (high lane). NOT independent of the FP arithmetic unit:
     * on ARMv8 scalar fadd d and vector fadd v.2d issue to the SAME FP
     * pipeline, so a persistent FP add/mul/max ALU fault corrupts golden and
     * actual identically. That fault class carries NO independent golden
     * anywhere in the family: the integer-slot parent test executes only
     * integer vector ALUs (vaddq_u64/veorq/vandq/vorrq) with a scalar
     * integer recompute and not one FP64 instruction, so it detects nothing
     * here. This module's independent coverage is the ldp/stp memory path
     * and the vector lanes, not the shared FP arithmetic core. A persistent
     * vector-lane or pair-instruction fault, by contrast, surfaces as a byte
     * difference at the hot-loop memcmp.
     * kernel_neon_begin/end still required for ANY FPSIMD use in kernel
     * context. */
    const u64 *sa = (const u64 *)ctx->srcA;
    const u64 *sb = (const u64 *)ctx->srcB;
    u64 *ex = (u64 *)ctx->expected;

    kernel_neon_begin();
    for (int i = 0; i < FP64_COUNT; i++) {
        for (int l = 0; l < 2; l++) {
            const double a = f64_from_bits(sa[2 * i + l]);
            const double b = f64_from_bits(sb[2 * i + l]);
            double r;
            switch (i % 4) {
            case 0: r = a + b; break;
            case 1: r = a - b; break;
            case 2: r = a * b; break;
            default: r = __builtin_fmax(a, b); break;
            }
            ex[2 * i + l] = f64_bits(r);
        }
    }
    kernel_neon_end();
}

/* 返回失败 sweep 数 (<0 = 错误); 打印 HASH 与 PASS/FAIL 行 */
static noinline int fp64_run_sweeps(struct fp64_ctx *ctx)
{
    uint64x2_t *temp = buf_alloc();
    uint64x2_t *dst = buf_alloc();
    int failing = 0;
    u64 sweep = 0;

    if (!temp || !dst)
        goto nomem;

    /* 定时持续压测: duration_ms 时间预算 + sweeps 显式上限, 先到先止;
     * 全 0 回退到默认时长 (绝不固定 256 次短跑)。 */
    unsigned int budget_ms = duration_ms;
    unsigned int cap = sweeps;
    if (!budget_ms && !cap)
        budget_ms = FP64_DEFAULT_DURATION_MS;
    const unsigned long deadline = budget_ms ? jiffies + msecs_to_jiffies(budget_ms) : 0;

    for (;;) {
        if (cap && sweep >= cap)
            break;
        if (budget_ms && time_after(jiffies, deadline))
            break;

        const bool ascending = (sweep & 1) == 0;

        kernel_neon_begin();
        for (int n = 0; n < FP64_COUNT; n++) {
            const int i = ascending ? n : (FP64_COUNT - 1 - n);

            const uint64x2_t unused_x = load_vec(&ctx->scratch[i]); /* ldp */
            (void)unused_x;

            const uint64x2_t a = load_vec(&ctx->srcA[i]);           /* ldp */
            const uint64x2_t b = load_vec(&ctx->srcB[i]);           /* ldp */
            const uint64x2_t res = fp64_rot(i % 4, a, b);

            store_vec(&temp[i], res);                               /* stp */
            store_vec(&dst[i], res);                                /* stp */
        }
        kernel_neon_end();
        sweep++;

        if (memcmp(dst, ctx->expected, FP64_BUF_SZ) != 0) {
            /* ---- COLD failure branch ONLY: all report work lives in
             * the out-of-line helper above. ---- */
            fp64_miscompare_report(ctx, temp, dst, sweep);
            failing++;
        }
    }

    pr_info("HASH srcA=%016llx srcB=%016llx scratch=%016llx expected=%016llx temp=%016llx dst=%016llx\n",
            (unsigned long long)fnv1a64(ctx->srcA, FP64_BUF_SZ),
            (unsigned long long)fnv1a64(ctx->srcB, FP64_BUF_SZ),
            (unsigned long long)fnv1a64(ctx->scratch, FP64_BUF_SZ),
            (unsigned long long)fnv1a64(ctx->expected, FP64_BUF_SZ),
            (unsigned long long)fnv1a64(temp, FP64_BUF_SZ),
            (unsigned long long)fnv1a64(dst, FP64_BUF_SZ));
    pr_info("%s cpu=%d sweeps=%llu seed=0x%016llx\n",
            failing ? "FAIL" : "PASS", raw_smp_processor_id(),
            (unsigned long long)sweep, (unsigned long long)seed);

    buf_free(temp);
    buf_free(dst);
    return failing;

nomem:
    buf_free(temp);
    buf_free(dst);
    return -ENOMEM;
}

/* per-CPU 结果聚合: 每个在线 CPU 各自跑主循环并把失败 sweep 数写回自己的槽位。
 * 5.10 的 schedule_on_each_cpu 未 EXPORT 且只接受 work_func_t (无数据参数),
 * 故用模块全局指针传 ctx + 每核一个 work_struct 经 queue_work_on 派发。
 * fp64_active_ctx 在 flush 等待返回前只读、不会并发修改。 */
static DEFINE_PER_CPU(int, fp64_sweep_fail);
static DEFINE_PER_CPU(struct work_struct, fp64_sweep_work_item);
static struct fp64_ctx *fp64_active_ctx;

static void fp64_sweep_work(struct work_struct *work)
{
    (void)work;
    int failing = fp64_run_sweeps(fp64_active_ctx);
    int cpu = get_cpu();
    per_cpu(fp64_sweep_fail, cpu) = failing;
    put_cpu();
}

static int __init fp64_rowmajor_ldp_stp_init(void)
{
    struct fp64_ctx ctx = { NULL, NULL, NULL, NULL };
    int ret;

    rng_seed_init(seed);
    pr_info("init: kernel=%s cpu=%d count=%d sweeps=%u duration_ms=%u seed=0x%016llx\n",
            init_utsname()->release, raw_smp_processor_id(),
            FP64_COUNT, sweeps, duration_ms, (unsigned long long)seed);

    ctx.srcA     = buf_alloc();
    ctx.srcB     = buf_alloc();
    ctx.scratch  = buf_alloc();
    ctx.expected = buf_alloc();
    if (!ctx.srcA || !ctx.srcB || !ctx.scratch || !ctx.expected) {
        ret = -ENOMEM;
        goto out;
    }

    memset_random(ctx.srcA, FP64_BUF_SZ);
    memset_random(ctx.srcB, FP64_BUF_SZ);
    memset_random(ctx.scratch, FP64_BUF_SZ);

    fp64_golden_init(&ctx);

    /* per-CPU 覆盖: 在每个在线 CPU 上各跑一遍主循环 (per-cpu workqueue 的
     * kworker 进程上下文 — kernel_neon_begin/end 安全), 任一 CPU 分配失败则
     * 整个加载失败, 否则聚合所有 CPU 的 miscompare 数。 */
    {
        int cpu, total_fail = 0;
        ret = 0;
        fp64_active_ctx = &ctx;
        for_each_online_cpu(cpu) {
            struct work_struct *w = per_cpu_ptr(&fp64_sweep_work_item, cpu);
            INIT_WORK(w, fp64_sweep_work);
            queue_work_on(cpu, system_wq, w);
        }
        /* 只等本模块自己的 per-CPU work (逐项 flush), 不等 system_wq 上其它
         * 子系统排队的无关 work (flush_workqueue(system_wq) 会把 insmod
         * 耗时耦合到全系统无关负载)。 */
        for_each_online_cpu(cpu)
            flush_work(per_cpu_ptr(&fp64_sweep_work_item, cpu));
        fp64_active_ctx = NULL;
        for_each_online_cpu(cpu) {
            int r = per_cpu(fp64_sweep_fail, cpu);
            if (r < 0) {
                ret = r;
                break;
            }
            total_fail += r;
        }
        if (ret == 0)
            ret = total_fail;
    }

out:
    buf_free(ctx.srcA);
    buf_free(ctx.srcB);
    buf_free(ctx.scratch);
    buf_free(ctx.expected);

    /* 透传 SDC 检出结果: failing>0 (已发现数据损坏) 必须让 insmod 失败,
     * 否则以 insmod 退出码作门禁的自动化会把失效硬件当通过。 */
    if (ret > 0) {
        pr_err("SDC miscompare detected in %d sweep(s) — failing module load\n", ret);
        return -EIO;
    }
    return ret < 0 ? ret : 0;
}

static void __exit fp64_rowmajor_ldp_stp_exit(void)
{
    pr_info("unloaded\n");
}

module_init(fp64_rowmajor_ldp_stp_init);
module_exit(fp64_rowmajor_ldp_stp_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("sdc");
MODULE_DESCRIPTION("ldp/stp variant of neon_rot_ldr_at_top_rowmajor_fp64 (fp64 row-major rotating add/sub/mul/max), kernel-module form with dmesg miscompare reporting");
MODULE_VERSION("1.0");
