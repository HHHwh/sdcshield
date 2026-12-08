# Copyright 2022 Intel Corporation.
# SPDX-License-Identifier: Apache-2.0

dep_static = get_option('dependency_link') == 'static'

setmod = import('sourceset')

tests_config = configuration_data()
tests_set_base = setmod.source_set()
tests_set_hsw = setmod.source_set()
tests_set_skx = setmod.source_set()
tests_set_sve = setmod.source_set()
# All-VL Phase 2 P5: true-VLA SVE tests (sleef_sve + the sve_rot probe
# family) — compiled in their own library WITHOUT -msve-vector-bits (see
# the tests_sve_vla build block near the tests_sve one).
tests_set_sve_vla = setmod.source_set()

tests_common_c_args = [
    debug_c_flags,
    default_c_warn,
    default_c_flags,
    march_flags,
]

tests_common_cpp_args = [
    debug_c_flags,
    default_cpp_warn,
    default_cpp_flags,
    march_flags,
]

tests_common_incdirs = [
    framework_incdir,
]

if target_machine.cpu_family() != 'x86_64'
    # non-x86 Eigen does not get as much attention so this annoying
    # warning was left behind
    tests_common_cpp_args += '-Wno-deprecated-copy'
endif

# GCC 12.3 对 SVE intrinsics + sanitizer 插桩存在 codegen ICE(RTL expand
# 段错误,2026-09-27 本地 -Db_sanitize=address,undefined 全量构建实证:
# 14 个 SVE TU 全崩、非 SVE 449 个 TU 全过)。SVE 专属库(arm64/sve 子目录
# 各 static_library)在启用 b_sanitize 时整体豁免插桩:库内代码不受
# ASan/UBSan 逐条插桩(全局 malloc 拦截器仍生效),非 SVE 代码全量插桩。
# 见 .github/workflows/sanitizer.yaml 夜巡。
sve_sanitize_exempt = []
if get_option('b_sanitize') != 'none'
    sve_sanitize_exempt = ['-fno-sanitize=all']
endif

# SVE/SME 测试以「FP 指令算、整数缓冲按位比」为方法学:svst1_f32/f64 的结果
# 直接写进 uint32_t/uint64_t 缓冲,随后按位读回与标量 golden 比较——这是刻意
# 的类型双关。GCC/Clang 的 TBAA(严格别名)会据此判定该 double/float 写不与
# 整数读别名,把整个 SVE 计算连同 store 当死代码删除,缓冲区保持零值,每条
# lane 都报出 actual=0x0 的**假 SDC**。2026-10-26 实证:CI(GCC 16.2.0)上
# sve512_*_svd 三例失败,反汇编其二进制可见 sve512_f64_chain_svd_run 内 SVE
# 指令数为 0(同 TU 的 _arm 孪生为 6);同构最小复现在本机 GCC 12.3.1 与
# Clang 17.0.6 上均可重现并被本开关修好。与 CPU 运行时 VL 无关。故对这些
# SVE/SME 目标关闭严格别名(仅影响这两个目标,非 SVE 代码不受影响)。
sve_bitpattern_exempt = ['-fno-strict-aliasing']
if target_machine.system() == 'windows' and get_option('buildtype') == 'debug'
    # Force a little bit of optimization, otherwise we get:
    # Fatal error: tests/libtests_base.a.p/eigen_svd_svd_cdouble_noavx512.cpp.obj: file too big
    tests_common_cpp_args += '-Og'
endif

tests_set_base.add(
    files(
        'platform/ifs/sandstone_ifs.c',
        'platform/ifs/ifs.c',
        # Memory test suite (ported from the reference tree). The 7 NEON-backed
        # tests (vmovnt*, memcpy_variations_dyn) self-skip on non-aarch64 via
        # #ifdef __aarch64__ guards in init/run; the other 12 are arch-neutral
        # (std::memcpy / std::atomic / __sync_synchronize / portable inline asm).
        'memory/copy/memcpy0.cpp',
        'memory/copy/memcpy1.cpp',
        'memory/copy/memcpy_l1d_size.cpp',
        'memory/copy/memcpy_l2_cache_size.cpp',
        'memory/cache/llc/memcpy_l3_cache_size.cpp',
        'memory/copy/memcpy_sem.cpp',
        'memory/copy/memcpy_shuffle.cpp',
        'memory/copy/memcpy_shuffle_v2.cpp',
        'memory/forwarding/mem_disambiguation.cpp',
        'memory/ordering/mfence.cpp',
        'memory/ordering/mfence_pure.cpp',
        'memory/copy/modified_sort.cpp',
        'memory/copy/memcpy_variations_dyn.cpp',
        'memory/access/vmovnt1.cpp',
        'memory/access/vmovnt1_vex.cpp',
        'memory/access/vmovnt2.cpp',
        'memory/access/vmovnt2_vex.cpp',
        'memory/access/vmovnt3.cpp',
        'memory/access/vmovnt3_vex.cpp',
        # MMU/TLB targeted stress test ("版图二 脆弱性驱动的靶向施压"). Stresses
        # the ARM64 page-table-walker state machine via forced TLB misses
        # (madvise MADV_DONTNEED), cross-page-boundary accesses, unaligned
        # accesses and stride sweeps; detects silent MMU/translation
        # corruption via byte-exact golden compare. The run path is compiled
        # out under #ifdef __aarch64__ and returns a clean EXIT_SKIP on
        # non-aarch64 (x86-64 untouched).
        'memory/mmu/mmu_stress_arm.cpp',
        # Random-access sweep over a large mmap: random offset + log-uniform
        # block length (64B..2MB) + NEON RMW transform with same-iteration
        # scalar golden (randomization hardening H5'). aarch64 NEON under
        # #ifdef, clean EXIT_SKIP elsewhere (x86-64 untouched).
        'memory/access/random_access_sweep.cpp',
        # Cache coherency / stress tests. cachebounce is portable (std::atomic);
        # cache_stress_aggressor uses ARM NEON under #ifdef __aarch64__ guards and
        # returns a clean EXIT_SKIP on non-aarch64 (x86-64 untouched).
        'memory/cache/stress/cachebounce.cpp',
        'memory/cache/stress/cache_stress_aggressor.cpp',
        # Load-port pressure test (ported from the reference tree). Uses NEON
        # 128-bit vld1q_u32/vst1q_u32 under #ifdef __aarch64__ and returns a
        # clean EXIT_SKIP ("to be implemented (placeholder): ARM NEON required")
        # on non-aarch64 (x86-64 untouched).
        'memory/load_port/load_port.cpp',
        # bit-41 address-path SDC fast reproducer (issue #874, 950-machine
        # campaign). NEON streaming RMW under #ifdef __aarch64__; the DECLARE_
        # TEST is outside the guard, so the id registers on all arches and
        # self-skips honestly on non-aarch64 (x86-64 untouched).
        'memory/access/bit41_dram_stream_arm.cpp',
    )
)

# MPSC memcpy coherence stress test (ARM64-only). Ported from a standalone
# GlusterFS-IOT-scheduler stress tool: producers route requests through a
# 4-priority linked-list queue (tests/cpu/memory/copy/list.h, kernel-style) and
# consumers memcpy per-thread mem_info_s buffers, checking b1..b5 stay byte-
# identical (silent-data-corruption detection). Roles are assigned from CPU
# topology (device_info[cpu].numa_id/die_id/core_id) per a pluggable
# strategy config (tests/cpu/memory/copy/strategy_config.h +
# memcpy_rewr_strategies.conf; cycle strategies via SANDSTONE_STRATEGY_INDEX,
# override path via SANDSTONE_STRATEGY_CONF). The arch-timer inline asm
# (mrs cntvct_el0/cntfrq_el0) has no x86 equivalent, so the test is built
# and registered only on aarch64 (x86-64 untouched). list.h and
# strategy_config.h are header-only and picked up via relative #include.
# MEMCPY_REWR_SRC_DIR is injected so the test can locate its default .conf
# beside the source at runtime regardless of the caller's CWD.
if host_machine.cpu_family() == 'aarch64'
    memcpy_rewr_dep = declare_dependency(
        compile_args : ['-DMEMCPY_REWR_SRC_DIR="' + meson.current_source_dir() + '/memory/copy"'],
    )
    tests_set_base.add(
        when : memcpy_rewr_dep,
        if_true : files(
            'memory/copy/memcpy_rewr.cpp',
            # NEON variant shares the original .conf via the same
            # MEMCPY_REWR_SRC_DIR define (memory/copy/memcpy_rewr_neon.cpp)
            'memory/copy/memcpy_rewr_neon.cpp',
        )
    )
endif

# Mesh/UPI inter-core traffic stress tests (27 tests, ported from the
# reference tree). These are REAL ARM NEON ports: all NEON intrinsics
# (vld1q_s32/vst1q_s32/vceqq_s32/etc.) are under #ifdef __aarch64__ with
# an #else path that returns EXIT_SKIP via log_skip(CpuNotSupportedSkipCategory,
# "to be implemented (placeholder): ARM NEON required for <test>") on
# non-aarch64. DECLARE_TEST is outside the guard so the test is registered
# on all arches and self-skips on x86-64 (no-op returning success is a bug).
# The _mm_/__m strings appearing in 12 files are comments (e.g. "类似
# _mm_sfence"), not real x86 intrinsics — verified 0 files have real x86 code.
# Test IDs inherit x86 AVX/SSE naming from the reference port but use NEON.
tests_set_base.add(
    files(
        'memory/interconnect/mesh_upi_avx_sym.cpp',
        'memory/interconnect/mesh_upi_avx2_asymm_distrib_int.cpp',
        'memory/interconnect/mesh_upi_avx2_asymm_distrib_write_int.cpp',
        'memory/interconnect/mesh_upi_avx2_asymm_int.cpp',
        'memory/interconnect/mesh_upi_avx2_asymm_write_int.cpp',
        'memory/cache/llc/mesh_upi_avx2_read_L3_int.cpp',
        'memory/cache/llc/mesh_upi_avx2_read_only_int.cpp',
        'memory/interconnect/mesh_upi_avx2_symm_int.cpp',
        'memory/cache/llc/mesh_upi_avx2_write_only_int.cpp',
        'memory/interconnect/mesh_upi_avx512_asymm_distrib_int.cpp',
        'memory/interconnect/mesh_upi_avx512_asymm_distrib_write_int.cpp',
        'memory/interconnect/mesh_upi_avx512_asymm_int.cpp',
        'memory/cache/llc/mesh_upi_avx512_asymm_read_L3_int.cpp',
        'memory/cache/llc/mesh_upi_avx512_asymm_read_only_int.cpp',
        'memory/interconnect/mesh_upi_avx512_asymm_write_int.cpp',
        'memory/cache/llc/mesh_upi_avx512_asymm_write_only_int.cpp',
        'memory/interconnect/mesh_upi_avx512_sym.cpp',
        'memory/interconnect/mesh_upi_avx512_symm_int.cpp',
        # First FP mesh variant: cross-core shared-data f64
        # production/consumption — NEON vfmaq_f64 chains on both sides
        # of the shared buffer with exact 0.5-multiple arithmetic
        # (order-independent sums, byte-exact). The remote-access x
        # compute compound the int-only mesh family never covered.
        'memory/interconnect/mesh_upi_avx512_symm_f64.cpp',
        'memory/interconnect/mesh_upi_sse_asymm_distrib_int.cpp',
        'memory/interconnect/mesh_upi_sse_asymm_distrib_write_int.cpp',
        'memory/interconnect/mesh_upi_sse_asymm_int.cpp',
        'memory/interconnect/mesh_upi_sse_asymm_write_int.cpp',
        'memory/cache/llc/mesh_upi_sse_read_L3_int.cpp',
        'memory/cache/llc/mesh_upi_sse_read_only_int.cpp',
        'memory/interconnect/mesh_upi_sse_sym.cpp',
        'memory/interconnect/mesh_upi_sse_symm_int.cpp',
        'memory/cache/llc/mesh_upi_sse_write_only_int.cpp',
    )
)

# Lock test suite (9 tests, std::atomic/std::atomic_flag-based, no x86
# intrinsics, no inline asm — portable C++ that builds on all arches).
tests_set_base.add(
    files(
        'synchronization/locks/lockgen.cpp',
        'synchronization/locks/lock_instr.cpp',
        'synchronization/locks/lockless_cmpxchg.cpp',
        'synchronization/locks/lockless_cmpxchg8b.cpp',
        'synchronization/locks/lockless_cmpxchg16b.cpp',
        'synchronization/locks/locks.cpp',
        'synchronization/locks/locks_ccb.cpp',
        'synchronization/locks/locks_ccb_xch_only.cpp',
        'synchronization/locks/locks_xch_only.cpp',
    )
)

# ARM64-native In-Silicon Test (IST), the counterpart of Intel IFS on x86.
# Only built on aarch64; on x86 the IFS tests above provide the equivalent.
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'platform/ist/ist.c',
        )
    )
endif


# Vector test suite: NEON-backed counterparts of the x86 AVX-512 k-register
# (mask register) and swizzle/insert-extract tests. All 11 files use
# <arm_neon.h> under an #ifdef __aarch64__ guard and self-skip with
# EXIT_SKIP on non-AArch64; the former scalar sw=hw self-comparisons in
# kreg2/3/5/6/8/9 were replaced (B1-004) with real NEON vector paths
# (vshlq/vorrq/vbicq/vzip1q/vmaxvq...) plus independent scalar goldens.
tests_set_base.add(
    files(
        'execution/vector/swizzle.cpp',
        'execution/vector/insert_extract.cpp',
        'execution/vector/kreg1.cpp',
        'execution/vector/kreg2.cpp',
        'execution/vector/kreg3.cpp',
        'execution/vector/kreg4.cpp',
        'execution/vector/kreg5.cpp',
        'execution/vector/kreg6.cpp',
        'execution/vector/kreg7.cpp',
        'execution/vector/kreg8.cpp',
        'execution/vector/kreg9.cpp',
    )
)

# Atomic / memory-ordering test suite. The NEON-backed variants
# (atomic_simd_128/256/512) guard their ARM SIMD usage with #ifdef
# __aarch64__ and return a clean placeholder skip on other arches
# (CLAUDE.md placeholder-test honesty). atomic_seq_cst and atomic_simd_128
# (which uses the portable __int128 extension, not NEON) build on all
# arches. The two *_unaligned SIMD tests are kept commented out, matching
# the reference tree's selection.
tests_set_base.add(
    files(
        'synchronization/atomic/atomic_simd_128.cpp',
        #'synchronization/atomic/atomic_simd_128_unaligned.cpp',
        'synchronization/atomic/atomic_simd_256.cpp',
        #'synchronization/atomic/atomic_simd_256_unaligned.cpp',
        'synchronization/atomic/atomic_simd_512.cpp',
        'synchronization/atomic/atomic_seq_cst.cpp',
    )
)

# Portable and dual-architecture forwarding and vector-transfer tests.
# The ARM-only mite/movdq2q and movbe probes have separate build guards.
tests_set_base.add(
    files(
        'memory/forwarding/partial_store_forwarding.cpp',
        'execution/vector/movmskpspd.cpp',
        'execution/vector/movq2dq.cpp',
        'memory/forwarding/mrn/mrn_nuke.cpp',
        'memory/forwarding/mrn/mrn_pairs.cpp',
        'memory/forwarding/mrn/mrn_reloaded.cpp',
        'memory/forwarding/mrn/mrn_rmw.cpp',
        'memory/forwarding/mrn/mrn_rmw_dump.cpp',
        'memory/forwarding/mrn/mrn_flags.cpp',
    )
)

# ARM64-only NEON SDC probes of the core-179 attribution split. These use
# aarch64 inline asm (ldr %q0) and <arm_neon.h> with no x86 counterpart, so
# they are built and registered only on aarch64 (x86-64 untouched), like the
# ist/ block above.
# neon_rot_ldr_rand_thread: issue #339 fix — the board-local wangxu draft
# carved ALL buffers from one pool with independent random offsets (false-SDC
# overlap); this variant partitions the pool into disjoint init/thread zones.
# This source group includes ARM rotation, forwarding, byte-swap and
# execution probes. The movbe base/dump tests are registered in arm64/.
# The adaptive_mem_sdc family lives in memory/adaptive/. Its original
# 2026-11-16 import was a three-file, byte-identical
# migration from the research repo's working tree).  The 2026-11-25 second
# backport (research working-tree snapshot, NOT byte-identical: the #868
# latecomer fstat gate and the @test parblock are autoci-only and were
# re-applied on top) redefines the str axis as chained copies (str2/3/4 =
# 2/3/6 copies with asm-volatile reloads), adds the {64K..512K} runtime
# footprint tiers under a MemAvailable guard, the opt-in PROFILE=stress|soak
# engine (adaptive_mem_sdc_stress.cpp) and the shared adaptive_sdc_*
# forensics library (adaptive_mem_sdc_detect.cpp/.h — both support TUs with
# no DECLARE_TEST of their own; the DECLARE_TEST stays adaptive_mem_sdc):
# 36-combo rotation SDC test — NEON engine + DECLARE_TEST here, SVE/SVE2
# engine TU in the dedicated tests_sve_adaptive static_library below (see
# the SVE library block). HWCAP ladder SVE2>SVE>NEON self-selects at
# runtime; PROFILE!=standard bypasses ISA routing into the stress engine.
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'memory/adaptive/adaptive_mem_sdc.cpp',
            'memory/adaptive/adaptive_mem_sdc_detect.cpp',
            'memory/adaptive/adaptive_mem_sdc_stress.cpp',
            'memory/fmov/fmov_train_3ldp_stp.cpp',
            'memory/fmov/fmov_train_3ldr_str.cpp',
            'memory/fmov/fmov_train_ldr_str.cpp',
            'memory/fmov/fmov_train_ldp_stp.cpp',
            'memory/fmov/fmov_train_ldr_str_l2l3.cpp',
            'memory/fmov/fmov_train_ldp_stp_l2l3.cpp',
            'memory/fmov/fmov_train_droop.cpp',
            'memory/fmov/fmov_train_gdroop_ldr_str.cpp',
            'memory/fmov/fmov_train_gdroop_ldp_stp.cpp',
            'memory/fmov/fmov_train_gdroop_ldr_str_intr.cpp',
            'memory/fmov/fmov_train_gdroop_ldp_stp_intr.cpp',
            'execution/frontend/loop_check_m.cpp',
            'execution/frontend/mite.cpp',
            'execution/vector/movdq2q.cpp',
            'memory/rotation/neon_rot_ldr_at_top.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_strfwd.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_waw2str.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_dstr4.cpp',
            # L2_cache/ —— 2026-11-26 分支 L2 驻留族回迁（2026-11-27 落 main）：
            # 19 族 × 128k/256k/512k 三档（block=档位、WIN=2×、每 sweep 随机
            # 64B 对齐共享偏移滑窗 + 0x5A 污染；标量全窗金身或 src-窗口
            # memcmp），纯 NEON/标量数据面。恒等直通三族（写侧快检测器 L2 版）：
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_strfwd_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_strfwd_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_strfwd_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_waw2str_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_waw2str_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_waw2str_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dstr4_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dstr4_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dstr4_l2_512k.cpp',
            # 1a 波计算底盘八族（rowmajor 谱系 L2 扩展，batch1 模板）：
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dump_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dump_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dump_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dump_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dump_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dump_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dualcmp_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dualcmp_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_dualcmp_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dup2_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dup2_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dup2_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dup3_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dup3_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_fp64_dup3_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_str3_checkall_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_str3_checkall_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_str3_checkall_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_scalar64_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_scalar64_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_scalar64_l2_512k.cpp',
            # GPS 标签族：gps_l2（32 位偏移档族自有标签格式）+ k3res_l2
            # （K3 驻留判别格底盘 L2 版，判别使命退役披露=常驻慢检测器）：
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_gps_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_gps_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_gps_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k3res_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k3res_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k3res_l2_512k.cpp',
            # 1b 波 k 系六族（跨距/图案/纯读轴的 L2 版，18 件 24 id）：
            # k4gap=4 跨距 ldr 前置 8 连 nop（RF 旁路窗臂）/ k4bgap=4 跨距
            # store 背靠背（ALU→store-data 旁路臂）/ k5far=5 跨距远邻 /
            # k5inter_rand=5 跨距随机交错 / k7pattern=zero/one/hiham 三图案
            # ×3 档=9 id（第四格 k7p_rand 故意不移植=字节同假象克隆）/
            # k2pureload=纯读风暴臂（热环零 store）。0102 病核 179 协议见
            # 各件头注（本机按健康机全核）。
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k4gap_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k4gap_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k4gap_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k4bgap_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k4bgap_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k4bgap_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k7pattern_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k7pattern_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k7pattern_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k5far_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k5far_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k5far_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k5inter_rand_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k5inter_rand_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k5inter_rand_l2_512k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k2pureload_l2_128k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k2pureload_l2_256k.cpp',
            'memory/cache/l2/neon_rot_ldr_at_top_rowmajor_k2pureload_l2_512k.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_k5inter_rand.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_k7pattern.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_k3res.cpp',
            'memory/forwarding/agu_stress_1src.cpp',
            'memory/forwarding/agu_stress_store_only.cpp',
            'memory/forwarding/agu_stress_unaligned.cpp',
            'memory/cache/stress/cachebounce_sdc.cpp',
            'memory/cache/stress/cache_stress_civac.cpp',
            'memory/cache/stress/cache_stress_clflush_2.cpp',
            'memory/cache/stress/cache_stress_memcpy_2.cpp',
            'memory/cache/llc/llcstress.cpp',
            'memory/cache/llc/llc_randomized_load.cpp',
            'memory/cache/llc/llc_uniform_load.cpp',
            'memory/cache/llc/l3_execute.cpp',
            # adaptive_l3_sdc (2026-11-18): adaptive_mem_sdc runtime
            # chassis (21-combo shm rotation: combat/test/verify, KEY/
            # MODE/TEST_SLICE/ORDER/COMBO/VERIFY/COVFILE env contract)
            # with the L3_cache_920 load patterns as the engine layer
            # (7 patterns x scalar/NEON/FP64 datapaths, each pattern
            # semantically identical to its parent test in this
            # directory).  NOTE: no .fracture_loop_count override in the
            # test — the rotation model relies on the framework's
            # default auto-fracture re-forking short-lived children.
            'memory/cache/llc/adaptive_l3_sdc.cpp',
            'memory/cache/stress/flushed_memcpy.cpp',
            'memory/cache/stress/flushed_memcpy_bis.cpp',
            'memory/ordering/sfence.cpp',
            'platform/vmcore_repro/core179_kernel_sdc_repro.cpp',
            'memory/forwarding/mem_disambig_alu.cpp',
            'memory/byte_swap/movbe_dump_golden.cpp',
            'memory/byte_swap/movbe_l1d_vs_l2.cpp',
            'memory/byte_swap/movbe_str_multiload.cpp',
            'memory/forwarding/mrn/mrn_nuke_2src_add.cpp',
            'memory/forwarding/mrn/mrn_nuke_2src_alu.cpp',
            'memory/forwarding/mrn/mrn_nuke_2src_and.cpp',
            'memory/forwarding/mrn/mrn_nuke_2src_eor.cpp',
            'memory/forwarding/mrn/mrn_nuke_2src_sub.cpp',
            'memory/forwarding/mrn/mrn_nuke_3src_alu.cpp',
            'memory/forwarding/mrn/mrn_nuke_4src_alu.cpp',
            'memory/forwarding/mrn/mrn_nuke_dense.cpp',
            'memory/forwarding/mrn/mrn_nuke_recross.cpp',
            'memory/forwarding/mrn/mrn_pairs_2src_alu_keep8.cpp',
            'memory/forwarding/mrn/mrn_pairs_2src_alu.cpp',
            'memory/forwarding/mrn/mrn_reloaded_2src_alu.cpp',
            'memory/forwarding/mrn/mrn_rmw_diff_footprint.cpp',
            'memory/forwarding/mrn/mrn_rmw_diff_timing_probe.cpp',
            'memory/forwarding/mrn/mrn_rmw_fwd_vs_diff.cpp',
            'memory/forwarding/mrn/mrn_rmw_fwd_vs_l1d.cpp',
            'memory/forwarding/mrn/mrn_rmw_timing_probe.cpp',
            'memory/byte_swap/movbe_l1d_variants.cpp',
            'memory/rotation/neon_rot_1src.cpp',
            'memory/rotation/neon_rot_fwd_probe.cpp',
            'memory/rotation/neon_rot_ldr_at_top_dump.cpp',
            'memory/rotation/neon_rot_ldr_at_top_ldr4.cpp',
            'memory/rotation/neon_rot_ldr_at_top_ldr5.cpp',
            'memory/rotation/neon_rot_ldr_at_top_lsqfill.cpp',
            'memory/rotation/neon_rot_ldr_at_top_lsqfill_v2.cpp',
            'memory/rotation/neon_rot_ldr_at_top_mla.cpp',
            'memory/rotation/neon_rot_ldr_at_top_offdiag.cpp',
            'memory/rotation/neon_rot_ldr_at_top_prefetch.cpp',
            'memory/rotation/neon_rot_ldr_at_top_priv.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rfport.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rfport_v2.cpp',
            'memory/rotation/neon_rot_ldr_at_top_robfill_np.cpp',
            'memory/rotation/neon_rot_ldr_at_top_robfill.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_dualcmp.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_dump.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_fp64_dump.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_fp64_dup2.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_fp64_dup3.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_gps.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_k2pureload.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_k4bgap.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_k4gap.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_k5far.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_scalar64.cpp',
            'memory/rotation/neon_rot_ldr_at_top_rowmajor_str3_checkall.cpp',
            'memory/rotation/neon_rot_ldr_at_top_str3.cpp',
            'memory/rotation/neon_rot_ldr_at_top_str4_checkall.cpp',
            'memory/rotation/neon_rot_ldr_at_top_str4.cpp',
            'memory/rotation/neon_rot_ldr_at_top_sub.cpp',
            'memory/rotation/neon_rot_ldr_at_top_tlbstress.cpp',
            'memory/rotation/neon_rot_ldr_rand_thread.cpp',
            'memory/rotation/neon_rot_ldp.cpp',
            'memory/rotation/neon_rot_nop_gap.cpp',
            'memory/rotation/neon_rot_stale_reload.cpp',
            'memory/rotation/neon_rot_store_only.cpp',
            'memory/rotation/neon_rot_u32x4.cpp',
            'memory/rotation/neon_rot_u8x16.cpp',
            'memory/forwarding/probe_asm_fwd.cpp',
            'memory/forwarding/probe_alu_fwd.cpp',
            'platform/scheduler/sched_storm_baseline.cpp',
            'platform/scheduler/sched_storm_futex.cpp',
            'platform/scheduler/sched_storm_hybrid.cpp',
            'platform/scheduler/sched_storm_thread.cpp',
            'execution/fma/stress_fma.cpp',
            'execution/integer/stress_sub.cpp',
            'execution/integer/stress_xor.cpp',
            # Address-randomized carve variant: exclusive 16 KiB slots
            # allocated once at init, so no two regions can overlap
            # (issue #339 fix).
            'memory/rotation/neon_rot_ldr_rand.cpp',
        )
    )
endif

if framework_config.get('SANDSTONE_SSL_BUILD') == 1
    tests_set_base.add(
        when : crypto_dep,
        if_true: files(
            # Tests that depends on openssl
            'crypto/openssl/openssl_sha.cpp',
            # SHA-3/SHAKE (Keccak) bit-diffusion SDC stress — same golden
            # copy/compute/verify pattern as openssl_sha, orthogonal
            # AND-XOR-rotate datapath vs SHA-2's additive chains.
            'crypto/openssl/openssl_sha3.cpp',
            # SM3/SM4 Chinese national crypto (国密): SM3 digest (integer
            # mixing structure distinct from SHA-2/3) + SM4 block cipher
            # (own S-box/round function vs AES) — two new integer-path
            # phases; EVP golden encrypt/decrypt-roundtrip/digest pattern.
            'crypto/openssl/openssl_sm3sm4.cpp',
            # Intel IPSEC suite. On x86-64 the _sse/_avx/_avx512/_x86_64
            # variants gate on x86 arch constants via IPSEC_X86_GATE(); on
            # AArch64 the gate is dropped (the variants are all portable
            # OpenSSL C — the suffix names OpenSSL's internal runtime-dispatched
            # provider path, not test-source intrinsics), so every variant
            # builds on AArch64 and OpenSSL's own dispatch picks the aarch64
            # crypto backends. See docs/IPSEC_ARM64_PORTING_PROPOSAL.md.
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_aes_cmac_avx512.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_aes_cmac_x86_64.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_aes_xcbc_avx512.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_aes_xcbc_x86_64.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha1_avx512.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha1_x86_64.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha224_avx512.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha224_x86_64.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha256_avx512.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha256_x86_64.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha384_avx512.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha384_x86_64.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha512_avx512.cpp',
            'crypto/ipsec/3des_docsis/ipsec_3des_docsis_hmac_sha512_x86_64.cpp',
            'crypto/ipsec/aes128_cbc/ipsec_aes128_cbc_aes_cmac_avx.cpp',
            'crypto/ipsec/aes128_cbc/ipsec_aes128_cbc_aes_cmac_sse.cpp',
            'crypto/ipsec/aes128_cbc/ipsec_aes128_cbc_hmac_sha1_avx.cpp',
            'crypto/ipsec/aes128_cbc/ipsec_aes128_cbc_hmac_sha1_sse.cpp',
            'crypto/ipsec/aes128_cbc/ipsec_aes128_cbc_sha2_224_avx.cpp',
            'crypto/ipsec/aes128_cbc/ipsec_aes128_cbc_sha2_224_sse.cpp',
            'crypto/ipsec/aes192_cbc/ipsec_aes192_cbc_sha2_384_avx.cpp',
            'crypto/ipsec/aes192_cbc/ipsec_aes192_cbc_sha2_384_sse.cpp',
            'crypto/ipsec/aes192_cbc/ipsec_aes192_cbc_sha2_512_avx.cpp',
            'crypto/ipsec/aes192_cbc/ipsec_aes192_cbc_sha2_512_sse.cpp',
            'crypto/ipsec/aes192_cbc/ipsec_aes192_cbc_xcbc_96_avx.cpp',
            'crypto/ipsec/aes192_cbc/ipsec_aes192_cbc_xcbc_96_sse.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha1_avx.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha1_sse.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha224_avx.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha224_sse.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha256_avx.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha256_sse.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha384_avx.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha384_sse.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha512_avx.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_hmac_sha512_sse.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_xcbc_avx.cpp',
            'crypto/ipsec/aes192_ctr/ipsec_aes192_ctr_xcbc_sse.cpp',
            'crypto/ipsec/aes192_gcm/ipsec_aes192_gcm_avx512.cpp',
            'crypto/ipsec/aes192_gcm/ipsec_aes192_gcm_avx.cpp',
            'crypto/ipsec/aes192_gcm/ipsec_aes192_gcm_sse.cpp',
            'crypto/ipsec/aes256_cbc/ipsec_aes256_cbc_hmac_sha1_avx.cpp',
            'crypto/ipsec/aes256_cbc/ipsec_aes256_cbc_hmac_sha1_sse.cpp',
            'crypto/ipsec/aes256_cbc/ipsec_aes256_cbc_sha2_224_avx.cpp',
            'crypto/ipsec/aes256_cbc/ipsec_aes256_cbc_sha2_224_sse.cpp',
            'crypto/ipsec/aes256_cbc/ipsec_aes256_cbc_sha2_256_avx.cpp',
        )
    )
elif target_machine.system() == 'windows'
    tests_set_base.add(
        files(
            # Print skip in windows
            'crypto/openssl/openssl_sha.cpp',
        )
    )
endif

# On aarch64, system Eigen 3.3.x breaks on GCC 12+ (deprecated-enum-enum
# conversions turn into hard errors under the framework's -Wextra). The repo
# ships Eigen 5.0.0+ under third-party/eigen5 for this exact reason, so prefer
# it unconditionally on ARM64 and make the build self-contained (no need to
# export PKG_CONFIG_PATH=./third-party/eigen5). On x86-64 keep the historical
# behaviour of looking up the system eigen3 via pkg-config.
if host_machine.cpu_family() == 'aarch64'
    eigen3_dep = declare_dependency(
        include_directories: include_directories(
            '../../third-party/eigen5',
            is_system : true,
        ),
    )
else
    eigen3_dep = dependency('eigen3', include_type : 'system', static : dep_static)
endif
tests_set_base.add(
    when : eigen3_dep,
    if_true : files(
        'numerics/eigen/gemm/double14.cpp',
        'numerics/eigen/gemm/gemm_cdouble_dynamic_square.cpp',
        'numerics/eigen/gemm/gemm_cdouble_dynamic_square_dump.cpp',
        'numerics/eigen/gemm/gemm_double_ab_split.cpp',
        'numerics/eigen/gemm/gemm_double_dynamic_square.cpp',
        'numerics/eigen/gemm/gemm_double_dynamic_square_dump.cpp',
        'numerics/eigen/gemm/gemm_float_dynamic_square.cpp',
        'numerics/eigen/gemm/gemm_float_dynamic_square_dump.cpp',
        'numerics/eigen/sparse/eigen_sparse.cpp',
        'numerics/eigen/svd/svd.cpp',
        'numerics/eigen/svd/svd_cdouble_noavx512.cpp',
        'numerics/eigen/svd/svd_double.cpp',
        'numerics/eigen/svd/svd_fvectors.cpp',
        'numerics/eigen/jacobi/svd.cpp',
        'numerics/eigen/jacobi/svd_cdouble.cpp',
        'numerics/eigen/jacobi/svd_double.cpp',
        'numerics/eigen/jacobi/svd_fvectors.cpp',
    )
)

# On non-x86 (e.g. ARM64) eigen_svd_cdouble is not in the x86-only SKX set, so
# build the NEON baseline copy here. On x86 the SKX build block below compiles
# it with AVX-512 instead.
if host_machine.cpu_family() != 'x86_64'
    tests_set_base.add(
        when : eigen3_dep,
        if_true : files(
            'numerics/eigen/svd/svd_cdouble.cpp',
        )
    )
endif

tests_set_skx.add(
    when : eigen3_dep,
    if_true : files(
        'numerics/eigen/svd/svd_cdouble.cpp',
    )
)

# ARM64 SVE-backed Eigen cases (the SVE counterparts of the NEON
# eigen_svd/eigen_svd_jacobi/eigen_gemm families; 2 pre-existing + 12
# added 2026-11-03 by the eigen SVE unification, each joined 2026-11-13
# by an _sve2 companion from feat/eigen-sve2-companion); only built on
# aarch64 (see the SVE build block below). These 28 files are the
# DISPATCH TUs (14 SVE-family + 14 _sve2 companions) —
# the only members of tests_sve from this block — and are deliberately
# vector-length agnostic: they hold no
# Eigen SVE types, so tests_sve compiles them with march_sve_dispatch
# (-march=armv8.2-a+sve, NO -msve-vector-bits). Eigen's SVE packet
# backend is compile-time fixed-width (arm_sve_vector_bits(
# EIGEN_ARM64_SVE_VL)) and VLA is un-compilable at the C++ language level
# (sizeless struct members / NumTraits sizeof, twice-confirmed spike), so
# the PAYLOAD is not built here: the eigen_sve_body_specs table +
# `foreach tier` loop in the ARM64 SVE build block below instantiate it
# once per tier as tests_eigen_<pfx>_vl<N> static libraries (Eigen
# namespace and test symbol namespace renamed per tier). The dispatcher
# reads the worker's pinned VL and calls into the matching tier variant
# at run time; every payload — complex ones included — is built at all
# four tiers (128/256/512/1024) since the issue #410 ptranspose scatter
# rewrite (see the loop's comment). VL plumbing:
# framework/device/cpu/arm64/arm64_vl.h.
tests_set_sve.add(
    when : eigen3_dep,
    if_true : files(
        'numerics/eigen/gemm/gemm_double_max_arm.cpp',
        'numerics/eigen/gemm/gemm_double_max_arm_sve2.cpp',
        'numerics/eigen/gemm/gemm_double_dynamic_square_sve.cpp',
        'numerics/eigen/gemm/gemm_double_dynamic_square_sve2.cpp',
        'numerics/eigen/gemm/gemm_float_dynamic_square_sve.cpp',
        'numerics/eigen/gemm/gemm_float_dynamic_square_sve2.cpp',
        'numerics/eigen/gemm/gemm_cdouble_dynamic_square_sve.cpp',
        'numerics/eigen/gemm/gemm_cdouble_dynamic_square_sve2.cpp',
        'numerics/eigen/gemm/gemm_double14_sve.cpp',
        'numerics/eigen/gemm/gemm_double14_sve2.cpp',
        'numerics/eigen/svd/svd_cdouble_sve.cpp',
        'numerics/eigen/svd/svd_cdouble_sve2.cpp',
        'numerics/eigen/svd/svd_double_sve.cpp',
        'numerics/eigen/svd/svd_double_sve2.cpp',
        'numerics/eigen/svd/svd_double2_sve.cpp',
        'numerics/eigen/svd/svd_double2_sve2.cpp',
        'numerics/eigen/svd/svd_float_sve.cpp',
        'numerics/eigen/svd/svd_float_sve2.cpp',
        'numerics/eigen/svd/svd_fvectors_sve.cpp',
        'numerics/eigen/svd/svd_fvectors_sve2.cpp',
        'numerics/eigen/jacobi/svd_cdouble_sve.cpp',
        'numerics/eigen/jacobi/svd_cdouble_sve2.cpp',
        'numerics/eigen/jacobi/svd_double_sve.cpp',
        'numerics/eigen/jacobi/svd_double_sve2.cpp',
        'numerics/eigen/jacobi/svd_float_sve.cpp',
        'numerics/eigen/jacobi/svd_float_sve2.cpp',
        'numerics/eigen/jacobi/svd_fvectors_sve.cpp',
        'numerics/eigen/jacobi/svd_fvectors_sve2.cpp',
    )
)

# ARM64-only SVE SDC probes: SVE/SVE2 ports of the core-179 NEON attribution
# family (tests/cpu/memory/rotation/neon_rot_ldr_at_top*.cpp). All-VL Phase 2 P5 —
# the migration the previous comment here scheduled is DONE: they compile
# in the dedicated true-VLA tests_sve_vla library
# (-march=armv8.2-a+sve, NO -msve-vector-bits), so the sizeless types
# adopt the runtime VL and the svcnt-stepped/whilelt-tailed geometry is
# exact at every tier 128..1024-bit (spike evidence: three-state compile
# probe 128/256/no-flag, zero warnings; the geometry has been
# svcnt-dynamic since birth — only the library lock was 128-bit). The
# framework auto-skips them on non-SVE hardware via
# compiler_minimum_device (framework/sandstone_run.cpp); the
# test_init arm64_require_sve_vl gate keeps a test-specific skip reason
# even if that ordering ever changes. No Eigen macros reach them (they
# never include Eigen). x86-64 untouched.
if host_machine.cpu_family() == 'aarch64'
    tests_set_sve_vla.add(
        files(
            'sve/sve_rot_ldr_at_top.cpp',
            'sve/sve_rot_ldr_at_top_rowmajor.cpp',
            'sve/sve_rot_ldr_at_top_rowmajor_k5inter_rand.cpp',
            'sve/sve_rot_ldr_at_top_rowmajor_k7pattern.cpp',
            'sve/sve_rot_ldr_at_top_rowmajor_k3res.cpp',
        )
    )
endif

zstd_dep = dependency('libzstd', static : dep_static)
tests_set_base.add(
    when : zstd_dep,
    if_true : files(
        'codecs/zstd/test.c',
    )
)

zlib_dep = dependency('zlib', static : dep_static)
tests_set_base.add(
    when : zlib_dep,
    if_true : files(
        'codecs/zlib/fuzz.c',
        'codecs/zlib/test.c',
    )
)

# CRC test suite (15 tests, tests/cpu/codecs/crc/). Three groups:
#  - zpclmul / zpclmul_rep: CRC-32 folded over NEON PMULL/PMULL2
#    carry-less multiplication on aarch64 (DUT, structure after
#    libdeflate's crc32_arm_pmullx4, function-level target("+crypto")
#    so no extra -march is needed here) vs the independent zlib
#    crc32() software golden. On non-aarch64 they compile to a clean
#    EXIT_SKIP placeholder. Wired under the zlib_dep gate since the
#    golden calls zlib crc32().
#  - 10 isal_* tests: isa-l (libisal) CRC functions. isal is a portable C
#    library with arch-optimised dispatch internally; the tests declare their
#    own extern "C" prototypes. Wired under the isal_lib gate below.
#  - 3 crc32* tests: ARM ACLE __crc32b/h/w intrinsics (<arm_acle.h>).
#    aarch64-only (the intrinsics need +crc); built in the dedicated
#    tests_crc_a static_library with -march=armv8.1-a+crc (see below). On
#    non-aarch64 they compile to a clean EXIT_SKIP placeholder.
tests_set_base.add(
    when : zlib_dep,
    if_true : files(
        'codecs/crc/zpclmul.cpp',
        'codecs/crc/zpclmul_rep.cpp',
    )
)

# OpenBLAS GEMM tests (vendored under third-party/openblas, built by its
# build.sh). Hand-written NEON fmla micro-kernels: the highest-density
# vector-FMA payload available, targeting the literature-confirmed #1 SDC
# source. The library is single-threaded (USE_THREAD=0) but must be built
# with USE_LOCKING=1 so the framework's one-worker-per-core threads can call
# cblas_dgemm concurrently: without it the internal packing-buffer pool
# (blas_memory_alloc) is a process-wide unlocked table and concurrent calls
# corrupt each other (empirically confirmed: 8 threads x 10s -> 62 byte
# mismatches; with USE_LOCKING=1: 128 cores (this machine, all cores) x 30s -> 0
# (see allcore.yaml). The locks guard
# only the buffer-table metadata, not the kernel, so results stay
# byte-identical to the unlocked build.
# include_directories() must use a source-tree-relative path (meson rejects
# absolute paths into the source tree), so the include dir is given relative
# to this tests/cpu/ subdir while the archive probe and link args use the
# joined absolute path (same pattern as the vendored OpenSSL block in
# framework/meson.build).
openblas_install = meson.current_source_dir() / '../../third-party/openblas/install'
if host_machine.cpu_family() == 'aarch64' and run_command('test', '-f',
        openblas_install / 'lib/libopenblas.a', check: false).returncode() == 0
    openblas_dep = declare_dependency(
        include_directories: include_directories('../../third-party/openblas/install/include', is_system: true),
        link_args: ['-L' + openblas_install / 'lib', '-l:libopenblas.a'],
    )
    tests_set_base.add(
        when : openblas_dep,
        if_true : files(
            'numerics/openblas/dgemm.cpp',
            'numerics/openblas/sgemm.cpp',
            'numerics/openblas/zgemm.cpp',
            'numerics/openblas/cgemm.cpp',
            'numerics/openblas/lu.cpp',
        )
    )
else
    # Not a disabler(): a disabler propagates through tests_base_a ->
    # sandstone_tests -> the root executable and silently suppresses the
    # sdcshield binary entirely (meson setup still exits 0). An empty list
    # just contributes nothing to the dependencies (same pattern as
    # boost_dep in the root meson.build); the openblas_gemm sources only
    # enter the sourceset in the if-branch above.
    openblas_dep = []
    message('OpenBLAS install/ not found under third-party/openblas — run its build.sh to enable the openblas_* tests.')
endif

# SLEEF vectorized transcendental functions (vendored third-party/sleef, built
# by its build.sh). Polynomial FMA dependency chains over NEON wide vectors;
# pure functions => deterministic golden values (computed once in init), so
# the whole payload funnels into a byte-exact memcmp per iteration. Targets
# the newest-instruction-generation risk area (PinDrop Obs12: instructions
# fail most often in their first architecture generation) — the u10 advsimd
# kernels are SLEEF's newest NEON codepaths. Same else-branch discipline as
# the OpenBLAS block above: an empty list, never a disabler().
sleef_install = meson.current_source_dir() / '../../third-party/sleef/install'
if host_machine.cpu_family() == 'aarch64' and run_command('test', '-f',
        sleef_install / 'lib/libsleef.a', check: false).returncode() == 0
    sleef_dep = declare_dependency(
        include_directories: include_directories('../../third-party/sleef/install/include', is_system: true),
        link_args: ['-L' + sleef_install / 'lib', '-l:libsleef.a'],
    )
    tests_set_base.add(
        when : sleef_dep,
        if_true : files(
            'numerics/sleef/sleef_neon.cpp',
        )
    )
    # SVE variant goes into the dedicated true-VLA tests_sve_vla static
    # library (compiled with -march=armv8.2-a+sve, NO -msve-vector-bits —
    # all-VL Phase 2 P5 migration), NOT the NEON baseline: SVE object code
    # in tests_base would SIGILL on non-SVE silicon. Both this TU and the
    # vendored SLEEF library are pure VLA (spike: three-state compile
    # probe 128/256/no-flag with zero warnings; libsleef.a disassembly
    # shows cntd/cntp/rdvl and no ptrue_pat fixed-width patterns), so the
    # test runs at any runtime VL inside its 128..1024-bit gate range.
    tests_set_sve_vla.add(
        when : sleef_dep,
        if_true : files(
            'numerics/sleef/sleef_sve.cpp',
        )
    )
else
    sleef_dep = []
    message('SLEEF install/ not found under third-party/sleef — run its build.sh to enable the sleef_neon test.')
endif

# pocketfft (vendored third-party/pocketfft, BSD-3, single header + single
# .c, no prebuilt step). The FFT payload stresses the CORE179-discriminating
# access structure (bit-reversal-style decimation reordering = store->load
# scatter across the working set) plus twiddle-FMA butterfly chains. The .c
# is compiled straight into tests_base_a; the plan API is re-entrant (all
# per-call scratch is malloc'd inside the call, the plan's twiddle tables
# are read-only after make), so one plan is shared across the worker
# threads. The pocketfft.h/pocketfft.c/LICENSE.md triple is committed
# explicitly (git add -f) while .gitignore keeps the rest of the tarball
# extraction out; the tarball stays for provenance.
pocketfft_dir = meson.current_source_dir() / '../../third-party/pocketfft/pocketfft-master'
if host_machine.cpu_family() == 'aarch64' and run_command('test', '-f',
        pocketfft_dir / 'pocketfft.h', check: false).returncode() == 0
    pocketfft_files = files(pocketfft_dir / 'pocketfft.c')
    # include_directories() must use a source-tree-relative path (meson
    # rejects absolute paths into the source tree — same lesson as the
    # OpenBLAS block); only the file/probe paths use the joined absolute.
    pocketfft_dep = declare_dependency(
        include_directories: include_directories('../../third-party/pocketfft/pocketfft-master', is_system: true),
    )
    tests_set_base.add(
        when : pocketfft_dep,
        if_true : [
            files('numerics/pocketfft/fft.cpp'),
            pocketfft_files,
        ]
    )
else
    # Not a disabler(): same discipline as the OpenBLAS/SLEEF blocks above —
    # an empty list contributes nothing, a disabler would silently suppress
    # the whole sdcshield binary through the dependency chain.
    pocketfft_dep = []
    message('pocketfft.h not found under third-party/pocketfft — extract pocketfft-master.tar.gz to enable the pocketfft_fft test.')
endif

# Gather/scatter tests, ported in 9e06e31e. The x86 AVX-style names
# (gatherscatterpd/ps) are inherited from the reference tree. On aarch64 the
# DUT drives real NEON vector lanes (vld1q_lane_*/vst1q_lane_* gathers and
# scatters with an independent scalar golden — load_port.cpp precedent);
# inputs come from the framework RNG and are re-rolled every round (0445a218).
# Elsewhere the tests skip honestly with "to be implemented (placeholder)"
# (no vacuous pass).
tests_set_base.add(
    files(
        'memory/gather/gather_f32.cpp',
        'memory/gather/gather_f64.cpp',
        'memory/gather/gather_i32.cpp',
        'memory/gather/gather_i64.cpp',
        'memory/gather/gatherscatter_f32.cpp',
        'memory/gather/gatherscatter_f64.cpp',
        'memory/gather/gatherscatter_i32.cpp',
        'memory/gather/gatherscatter_i64.cpp',
        'memory/gather/gatherscatterpd.cpp',
        'memory/gather/gatherscatterps.cpp',
    )
)

# port/arm64-fma-tests
# FMA test suite. Ported from the x86 AVX2/AVX-512 FMA tests to ARM NEON
# vfma. The "avx2"/"avx512" suffixes are inherited x86 names; on aarch64 the
# implementations use NEON float32x4_t/float64x2_t vfmaq. On non-aarch64
# (e.g. x86-64) every _run is compiled out via #ifdef __aarch64__ and returns
# EXIT_SKIP from init with "to be implemented (placeholder): ARM NEON FMA
# required", so the suite is built on all arches but only executes on ARM64.
#
# fpu_special_values: FPU special-value sweep (the "版图一.1 操作数空间" floating-
# point gap). The fmatail_* variants inject only {0,1,-1,+Inf}; this test sweeps
# the full IEEE-754 special table {qNaN,sNaN,±Inf,±0,±min_denorm,±max/±min normal}
# through NEON vfmaq and compares byte-exact vs fma()/fmaf() (a 1-bit ULP flip is
# caught, unlike the tolerance-based comparison in fma.cpp / fma_patterns_*).
tests_set_base.add(
    files(
        'execution/fma/fma.cpp',
        # FPCR rounding-mode x FZ cartesian (NEON): the rounding network is
        # a distinct FPU silicon region the rest of the suite exercises
        # only at the reset default. Same-mode fesetround golden, software
        # FZ flush mirror, per-mode tie liveness assertion, FPCR
        # save/restore discipline. Runs on ANY aarch64 (no SVE needed).
        'execution/fma/fpcr_rounding_cartesian_arm.cpp',
        'execution/fma/fma_patterns_avx512_pd.cpp',
        'execution/fma/fma_patterns_avx512_ps.cpp',
        'execution/fma/fma_tail_avx2.cpp',
        'execution/fma/fma_tail_avx512.cpp',
        'execution/fma/fmatail_avx2.cpp',
        'execution/fma/fmatail_avx512.cpp',
        'execution/fma/fmatail_double_nested_avx2.cpp',
        'execution/fma/fmatail_double_nested_avx512.cpp',
        'execution/fma/fmatail_nested_avx2.cpp',
        'execution/fma/fmatail_nested_avx512.cpp',
        'execution/fma/fpu_special_values.cpp',
    )
)

# Spinlock stress suite. The tests are std::atomic-based (no x86 intrinsics,
# no arm_neon.h) and portable across both reference architectures: aarch64
# uses an ARM "yield" hint in the spin loop, x86-64 an "rep nop" (encoded as
# the "pause" mnemonic) hint. Both are guarded per-arch inside each source
# file, so the whole set builds unconditionally on tests_set_base.
tests_set_base.add(
    files(
        'synchronization/spinlocks/spinlock_array.cpp',
        'synchronization/spinlocks/spinlock_bank.cpp',
        'synchronization/spinlocks/spinlock_crosses_cacheline.cpp',
        'synchronization/spinlocks/spinlock_cross_socket.cpp',
        'synchronization/spinlocks/spinlock_mini.cpp',
        'synchronization/spinlocks/spinlock_randomsweep.cpp',
        'synchronization/spinlocks/spinlock_rmw_cmpxchg.cpp',
        'synchronization/spinlocks/spinlock_rmw_cmpxchg_pause.cpp',
        'synchronization/spinlocks/spinlock_rmw_xchg.cpp',
        'synchronization/spinlocks/spinlock_rmw_xchg_pause.cpp',
        'synchronization/spinlocks/spinlock_same_core.cpp',
        'synchronization/spinlocks/spinlock_stress.cpp',
        'synchronization/spinlocks/spinlock_stress_bts.cpp',
        'synchronization/spinlocks/spinlock_stress_cmpxchg.cpp',
        'synchronization/spinlocks/spinlock_stress_cmpxchg16b.cpp',
        'synchronization/spinlocks/spinlock_stress_cmpxchg_even_odd.cpp',
        'synchronization/spinlocks/spinlock_with_hle.cpp',
    )
)

# spinlock_unaligned 以 ARMv8.4 USCAT 为前提(非对齐单拷贝原子性;无 USCAT
# 时非对齐 CAS 直接 SIGBUS),minimum_cpu = cpu_feature_uscat 是 aarch64
# 专属枚举项,x86 构建因枚举缺失而编译失败——仅 aarch64 构建。
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'synchronization/spinlocks/spinlock_unaligned.cpp',
        )
    )
endif

# spinlock_add/ —— 现象驱动新增（qiling-vmcore 五案：qspinlock 硬锁死 = 锁
# cacheline 一致性元数据瞬态故障，现有 spinlock 用例遇之只会无声挂死）。
# 三检测通道：NEON golden 逐字节比对 / 锁内共享计数器 Σ 校验 / 10s 获锁
# 停滞看门狗 + 锁行 64B dump（硬锁死签名）。NEON 内核 aarch64 专属，
# 仅 aarch64 构建（spinlock_unaligned 同款门）——非 aarch64 构建不含
# 本用例（无占位注册，文件内亦无永不编译的死分支）。
# spinlock_stale_read(_xchg)：CORE179 读路径缺陷类探针（CAS/xchg 两差分
# 臂，纯 std::atomic，无内在函数；因面向 ARM64 病机现象、避免改变 x86
# 参考集，同样仅 aarch64 构建）。2026-11-02 自 arm64-sdc-fuzzing/opendcdiag
# 研究仓逐字节迁移。
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'synchronization/spinlocks/spinlock_add_neon.cpp',
            'synchronization/spinlocks/spinlock_stale_read.cpp',
            'synchronization/spinlocks/spinlock_stale_read_xchg.cpp',
        )
    )
endif

# platform/vmcore_repro/ —— 基于 /home/sdc/wangxu/qiling-vmcore 现网鲲鹏 920 vmcore
# 病机解剖新增的 5 项差分/内核等价复现测试：
#   - qspinlock_lse_coherence / qspinlock_llsc_coherence：32-bit qspinlock
#     混合位宽（1B/2B/4B）与 MCS qnode 一致性差分（Case 2/3/13 孤立 waiter & 幽灵锁）
#   - sched_rq_curr_coherence：rq->curr 8B 指针残留与 3 级 cgroup SE 根失配
#     （Case 1/6/7/8/11 find_matching_se + Case 10 !se->on_rq / 位翻转）
#   - cfs_rbtree_list_coherence：CFS rb_root_cached + cfs_tasks 双向链表
#     跨 CPU double_rq_lock 迁移一致性（Case 4/5/9/20261103rbcx & sanxia）
#   - kernel_sched_qspin_repro（BETA）：跨 NUMA 迁移 + futex + epoll + /proc
#     实核态路径压测（支持 -n 1 与全核并行，恢复线程亲和性掩码）。
# 全组仅 aarch64 构建，x86-64 参考集完全不受影响。
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'platform/vmcore_repro/qspinlock_lse_coherence.cpp',
            'platform/vmcore_repro/qspinlock_llsc_coherence.cpp',
            'platform/vmcore_repro/sched_rq_curr_coherence.cpp',
            'platform/vmcore_repro/cfs_rbtree_list_coherence.cpp',
            'platform/vmcore_repro/kernel_sched_qspin_repro.cpp',
        )
    )
endif

# 访存顺序与缓存压力探针。 2026-11-02 用户规格 10 测试中查重后落地的 7 个（3 个已存在
# 不重复实现：atomic_simd_128/256_unaligned、spinlock_unaligned）。
# A 组 5 个 = str 失效故障报告五维探针（跨域写可见性 / 三层回读丢写 /
# 锁+屏障路径丢写 / 低占空比跨 die / 高密度多宽度 str 批）；B 组 2 个 =
# 633 #210/#211 ARM64 等价（DC CIVAC 冲刷干扰复制 + 纯复制对照）。
# 全部 ARM64 指令语义（dmb/dsb ish、ldaxr/stxr、dc civac、cntvct），
# 仅 aarch64 构建——x86-64 不含。
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'memory/ordering/store_visibility_cross_class.cpp',
            'memory/ordering/store_lost_write_detect.cpp',
            'memory/ordering/barrier_after_lock_store.cpp',
            'memory/cache/stress/low_load_cache_pressure.cpp',
            'memory/ordering/str_instruction_stress.cpp',
            'memory/cache/stress/cache_stress_clflush.cpp',
            'memory/cache/stress/cache_stress_memcpy.cpp',
            'memory/cache/stress/cache_stress_clflush_2_neon.cpp',
            'memory/cache/stress/cache_stress_memcpy_2_neon.cpp',
            'memory/cache/stress/flushed_memcpy_neon.cpp',
            'memory/cache/stress/flushed_memcpy_bis_neon.cpp',
            'memory/cache/llc/llcstress_ddr_256m_neon.cpp',
            'memory/cache/llc/llc_randomized_load_neon.cpp',
            'memory/cache/llc/llc_uniform_load_neon.cpp',
            'memory/cache/llc/l3_execute_neon.cpp',
            'memory/ordering/sfence_neon.cpp',
            'memory/ordering/store_visibility_cross_class_neon.cpp',
            'memory/ordering/store_lost_write_detect_neon.cpp',
            'memory/ordering/barrier_after_lock_store_neon.cpp',
            'memory/ordering/barrier_after_lock_store_neon_2.cpp',
            'memory/cache/stress/low_load_cache_pressure_neon.cpp',
            'memory/ordering/str_instruction_stress_neon.cpp',
            'memory/cache/stress/cache_stress_clflush_neon.cpp',
            'memory/cache/stress/cache_stress_memcpy_neon.cpp',
            'memory/cache/stress/cachebounce_neon.cpp',
            'memory/forwarding/mem_disambiguation_neon.cpp',
            'memory/forwarding/mem_disambig_alu_neon.cpp',
            'memory/ordering/mfence_neon.cpp',
            'memory/ordering/mfence_pure_neon.cpp',
            'memory/copy/memcpy0_neon.cpp',
            'memory/copy/memcpy1_neon.cpp',
            'memory/copy/memcpy2_neon.cpp',
            'memory/copy/memcpy_l1d_size_neon.cpp',
            'memory/copy/memcpy_l2_cache_size_neon.cpp',
            'memory/cache/llc/memcpy_l3_cache_size_neon.cpp',
            'memory/copy/memcpy_sem_neon.cpp',
            'memory/copy/memcpy_shuffle_neon.cpp',
            'memory/copy/memcpy_shuffle_v2_neon.cpp',
        )
    )
endif

# JIT code-generation test suite. Each test mmaps executable memory and
# emits a chain of machine-code instructions (at runtime, not compile-time)
# to stress microarchitectural features: move elimination / register rename,
# partial store-to-load forwarding, and VEX/EVEX/SSE upper-bits zero control.
# Every source file carries dual-arch #if defined(__x86_64__) /
# #elif defined(__aarch64__) guards: the x86 path emits x86-64 opcodes
# (VEX/EVEX/RAX..R15); the aarch64 path emits ARM64 instructions (mov x/w,
# NEON orr v, ldr/str q/d, strb/h). The three zero_control_vec_* tests probe
# x86 AVX-512 YMM/ZMM upper-bits aliasing — a genuinely x86-only concept with
# no ARM equivalent — so on aarch64 they skip cleanly (EXIT_SKIP +
# OsNotSupportedSkipCategory) from init, matching the "truly-absent hardware
# stays a documented stub" rule. The other four (move_elimination_*,
# part_store_fwd) run real aarch64 JIT code. The whole set builds on all
# arches unconditionally.
tests_set_base.add(
    files(
        'execution/jit/move_elimination_8_jit.cpp',
        'execution/jit/move_elimination_jit.cpp',
        'execution/jit/part_store_fwd_jit.cpp',
        'execution/jit/move_elimination_vec_evex_jit.cpp',
        'execution/jit/zero_control_vec_sse_jit.cpp',
        'execution/jit/zero_control_vec_evex_jit.cpp',
        'execution/jit/zero_control_vec_vex_jit.cpp',
    )
)

# Arithmetic tests (multi-precision carry chains). Ported from the x86
# ADCX/ADOX tests to ARM64. adcx/adcxlong use an ARM64 "adcs" inline-asm
# carry chain (the ARM equivalent of the x86 adcx instruction); adox and
# adcx_adox_interleaved are software-simulated via unsigned __int128 and have
# no arch-specific code. All four build on aarch64; the inline-asm paths in
# adcx/adcxlong are ARM64-native and are the point of those tests.
tests_set_base.add(
    files(
        'execution/integer/adcx.cpp',
        'execution/integer/adcx_adox_interleaved.cpp',
        'execution/integer/adcxlong.cpp',
        'execution/integer/adox.cpp',
    )
)

# isa-l (libisal) tests — 11 total.
#  - codecs/crc/isal_*.cpp (10): CRC functions.
#  - codecs/igzip/igzip.cpp: igzip deflate/inflate round-trip SDC stress.
# Prefer the vendored static isa-l under third-party/isa-l/install (built by
# its build.sh from the committed v2.32.1 tarball — same provenance pattern
# as openssl/openblas/sleef); fall back to the system package (hosts ship
# /usr/lib(64)/libisal.{a,so} but no libisal.pc, so dependency('libisal')
# fails — cpp.find_library works, mirroring the reference tree). isa-l is a
# portable C library with arch-optimised dispatch internally, so the isal_*
# tests build on all arches; required:false keeps the build working on hosts
# with neither vendored install nor system libisal.
# include_directories() must use a source-tree-relative path (meson rejects
# absolute paths into the source tree), so the include dir is given relative
# to this tests/cpu/ subdir while the archive probe and link args use the
# joined absolute path (same pattern as the openblas/sleef blocks above and
# the vendored OpenSSL block in framework/meson.build).
# (The excitation-enhancement branch had switched this to dynamic linking to
# sidestep the non-PIC system static lib; superseded by the vendored build,
# which controls PIC itself — the merge keeps the vendored-first solution.)
isal_install = meson.current_source_dir() / '../../third-party/isa-l/install'
if run_command('test', '-f', isal_install / 'lib' / 'libisal.a', check: false).returncode() == 0
    isal_lib = declare_dependency(
        include_directories: include_directories('../../third-party/isa-l/install/include', is_system: true),
        link_args: ['-L' + isal_install / 'lib', '-l:libisal.a'],
    )
    message('Using vendored isa-l (third-party/isa-l/install)')
else
    isal_lib = cpp.find_library('isal', required : false, static : true)
    if not isal_lib.found()
        message('No vendored or system libisal found — isal_* tests disabled. Run third-party/isa-l/build.sh to enable.')
    endif
endif
tests_set_base.add(
    when : isal_lib,
    if_true : files(
        'codecs/crc/isal_crc32_gzip.cpp',
        'codecs/crc/isal_crc_ieee.cpp',
        'codecs/crc/isal_crc_iscsi.cpp',
        'codecs/crc/isal_crc_t10dif.cpp',
        'codecs/crc/isal_crc64_ecma182_norm.cpp',
        'codecs/crc/isal_crc64_ecma182_refl.cpp',
        'codecs/crc/isal_crc64_iso_norm.cpp',
        'codecs/crc/isal_crc64_iso_refl.cpp',
        'codecs/crc/isal_crc64_jones_norm.cpp',
        'codecs/crc/isal_crc64_jones_refl.cpp',
        'codecs/igzip/igzip.cpp',
    )
)

# Virtualization test suite (9 tests). Named after x86 VMX (Intel VT-x)
# instructions, but on ARM64 there is no VT-x, so most tests are SIMULATED
# (do a memory store+reload consistency check as a stand-in) or read an ARM64
# system register (MIDR_EL1, CNTVCT_EL0) / run a cache-maintenance hint
# (dc civac, yield) as the architectural counterpart. vmx_io_exit.cpp is the
# only file with real x86 intrinsics (#include <immintrin.h>, _mm_mfence(),
# inb/outb, cpuid); these are fully enclosed inside the x86-only #else branch
# of an existing #ifdef __aarch64__ ... #else ... #endif, with an aarch64
# simulated-consistency path under #ifdef __aarch64__ — so x86-64 is untouched
# and ARM64 gets a real (non-skip) implementation. The other 8 files are plain
# C++ with ARM64 inline asm (mrs/dc/yield) and __sync_synchronize() fences,
# no x86 intrinsics, and build on all arches.
tests_set_base.add(
    files(
        'platform/virtualization/vmx_io_exit.cpp',
        'platform/virtualization/vmx_vmexit_cpuid.cpp',
        'platform/virtualization/vmx_vmexit_from_cr8.cpp',
        'platform/virtualization/vmx_vmexit_to_cr8.cpp',
        'platform/virtualization/vmx_vmexit_invd.cpp',
        'platform/virtualization/vmx_vmexit_pause.cpp',
        'platform/virtualization/vmx_vmexit_vmcall.cpp',
        'platform/virtualization/vmx_vmexit_to_dr7.cpp',
        'platform/virtualization/vmxmsr.cpp',
    )
)


# neon_lock/（原 lock_arm/，2026-11-19 目录改名）—— 2026-11-03 spinlock/lock 族的 NEON 扩展（锁协议原样保留——
# CAS/ldaxr-stxr/xchg 获取与屏障释放正是被测对象且无 NEON 等价；锁内/
# 原子更新旁新增 per-thread uint32x4 向量槽 payload（asm ld_vec/st_vec），
# 原版全部校验保留 + 新增槽 == local_sum 低 32 位校验。仅 aarch64。
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'synchronization/spinlocks/spinlock_stress_neon.cpp',
            'synchronization/spinlocks/spinlock_stress_bts_neon.cpp',
            'synchronization/spinlocks/spinlock_stress_cmpxchg_neon.cpp',
            'synchronization/spinlocks/spinlock_stress_cmpxchg_even_odd_neon.cpp',
            'synchronization/spinlocks/spinlock_stress_cmpxchg16b_neon.cpp',
            'synchronization/spinlocks/spinlock_rmw_cmpxchg_neon.cpp',
            'synchronization/spinlocks/spinlock_rmw_cmpxchg_pause_neon.cpp',
            'synchronization/spinlocks/spinlock_rmw_xchg_neon.cpp',
            'synchronization/spinlocks/spinlock_rmw_xchg_pause_neon.cpp',
            'synchronization/locks/lockless_cmpxchg_neon.cpp',
            'synchronization/locks/lockless_cmpxchg8b_neon.cpp',
            'synchronization/locks/lockless_cmpxchg16b_neon.cpp',
        )
    )
endif

# memory/access/ —— 2026-11-04 尾部访存对探针家族：负载头是扫描变量
# （随机/步长 ldr 扫、纯 str 流、copy 交替、dc-civac 维护、屏障流、
# ldaxr/stxr 独占对、stnp NT 流、固定 NEON ALU 链），尾部统一
# str→str / ldr→str→str 背靠背 asm 探针（≤2 周期 store→load 转发窗口）
# + init 快照 golden + 段轮转防折叠（ma_tail_probe.h）。针对实测故障
# 签名：负载结束后连续访存对中第二个写回错位。仅 aarch64。
#
# 注：2026-11-04 增补的 ma_l2evict_{rev,2src,plain} / ma_src_overl2 四个
# 基测试曾长期为 co-worker 未提交 WIP（其 FP64 变体先行落地，见下方
# FP64 变体）；2026-11-21 基测试连同 meson 注册一并入库（11-04 判别格
# 战役产物，两阶段验证全过、判读 A 落定——档案 docs/runs/
# 20261104_l2evict_validation/，本地）；2026-11-26 自 feat/migrate-
# opendcdiag-tests 分支回迁 main。
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'memory/access/ma_ldr_random.cpp',
            'memory/access/ma_ldr_stride.cpp',
            'memory/access/ma_str_stream.cpp',
            'memory/access/ma_copy_stream.cpp',
            'memory/access/ma_civac.cpp',
            'memory/access/ma_barrier.cpp',
            'memory/access/ma_atomic.cpp',
            'memory/access/ma_nt.cpp',
            'memory/access/ma_alu_fixed.cpp',
            'memory/access/ma_l2evict_rev.cpp',
            'memory/access/ma_l2evict_2src.cpp',
            'memory/access/ma_l2evict_plain.cpp',
            'memory/access/ma_src_overl2.cpp',
        )
    )
endif

# FP64 数据通路变体与各自的访存、顺序和同步用例同目录。
# A 类：ALU 消费端换 FP64 四槽轮转
# add/sub/mul/rev-sub——整数口→FP 口；B 类：载荷寄存器通路换 FP 寄存器。
# load/store 骨架与检测语义逐字节保持父测试。golden 遵守 issue #373
# 标量独立重算纪律（纯 C +,-,* 编译为 FADD/FSUB/FMUL D，与向量形式共享
# pseudocode 位级一致；弃 fmax——std::fmax 实现自由度可破坏标量 golden 的
# 双 NaN 位级一致性）。仅 aarch64。
if host_machine.cpu_family() == 'aarch64'
    tests_set_base.add(
        files(
            'memory/access/ma_l2evict_2src_fp64.cpp',
            'memory/access/ma_src_overl2_fp64.cpp',
            'memory/access/ma_l2evict_rev_fp64.cpp',
            'memory/access/ma_alu_fixed_fp64.cpp',
            # lock_arm（现 neon_lock）pass: lock/CAS protocol bit-level untouched; slot RMW
            # vaddq_u32 -> vaddq_f64, plain-counter variants double+FADD
            # (exact domain < 2^53), pack variants keep integer packing.
            'synchronization/spinlocks/spinlock_stress_neon_fp64.cpp',
            'synchronization/spinlocks/spinlock_stress_cmpxchg_neon_fp64.cpp',
            'synchronization/spinlocks/spinlock_stress_cmpxchg_even_odd_neon_fp64.cpp',
            'synchronization/spinlocks/spinlock_stress_bts_neon_fp64.cpp',
            'synchronization/spinlocks/spinlock_stress_cmpxchg16b_neon_fp64.cpp',
            'synchronization/spinlocks/spinlock_rmw_cmpxchg_neon_fp64.cpp',
            'synchronization/spinlocks/spinlock_rmw_cmpxchg_pause_neon_fp64.cpp',
            'synchronization/spinlocks/spinlock_rmw_xchg_neon_fp64.cpp',
            'synchronization/spinlocks/spinlock_rmw_xchg_pause_neon_fp64.cpp',
            'synchronization/locks/lockless_cmpxchg_neon_fp64.cpp',
            'synchronization/locks/lockless_cmpxchg8b_neon_fp64.cpp',
            'synchronization/locks/lockless_cmpxchg16b_neon_fp64.cpp',
            # arm_add（现 neon_memcpy_cache）A-class: consumer ALU re-typed to the FP64 pipe
            'memory/cache/stress/cachebounce_neon_fp64.cpp',
            'memory/cache/llc/llcstress_ddr_512m_neon_fp64.cpp',
            'memory/cache/llc/l3_execute_neon_fp64.cpp',
            'memory/forwarding/mem_disambig_alu_neon_fp64.cpp',
            'memory/ordering/store_visibility_cross_class_neon_fp64.cpp',
            # L3_cache_920 FP64 expansion (2026-11-18, user directive):
            # every L3-capable test's f64x2 datapath twin — dynamic L3
            # windows / 4MB shared arrays / golden k-space sums, the
            # 2026-11-17/18 L3-capability design born from the start.
            # Parents: tests/cpu/memory/cache/llc/ (canonical) + arm_add
            #（现 neon_memcpy_cache）NEON twins; see that directory's README.
            'memory/cache/llc/llc_randomized_load_neon_fp64.cpp',
            'memory/cache/llc/llc_uniform_load_neon_fp64.cpp',
            # 2026-12-03: retired the redundant memcpy_l3_cache_size_neon_fp64
            # copy twin; its slot now carries the dynamic L3-total-fill test.
            'memory/cache/llc/l3_total_fill_neon_fp64.cpp',
            'memory/cache/llc/mesh_upi_avx2_read_L3_neon_fp64.cpp',
            'memory/cache/llc/mesh_upi_avx512_asymm_read_L3_neon_fp64.cpp',
            'memory/cache/llc/mesh_upi_avx2_write_only_neon_fp64.cpp',
            'memory/cache/llc/mesh_upi_sse_write_only_neon_fp64.cpp',
            'memory/cache/llc/mesh_upi_avx512_asymm_write_only_neon_fp64.cpp',
            # memory-access B-class: tail access pair + load heads on the
            # FP-register datapath (d-reg ldr/str, ldaxr/fadd/stxr,
            # stnp d,d), shared ma_tail_probe_fp64.h bit-exact golden
            'memory/access/ma_ldr_stride_fp64.cpp',
            'memory/access/ma_ldr_random_fp64.cpp',
            'memory/access/ma_atomic_fp64.cpp',
            'memory/access/ma_barrier_fp64.cpp',
            'memory/access/ma_civac_fp64.cpp',
            'memory/access/ma_nt_fp64.cpp',
            # arm_add（现 neon_memcpy_cache）B-class probes: payload re-typed to the FP-register
            # datapath (str/ldr %d0 scalar, f64x2 vectors); lock/ver/marker
            # protocols bit-level untouched.  mem_disambiguation_neon
            # re-audited to C-class (q-register bit-pattern IO: the f64
            # retype is a compile-time no-op) — honestly skipped.
            'memory/ordering/barrier_after_lock_store_fp64.cpp',
            'memory/ordering/barrier_after_lock_store_neon_fp64.cpp',
            'memory/ordering/barrier_after_lock_store_neon_2_fp64.cpp',
            'memory/cache/stress/low_load_cache_pressure_fp64.cpp',
            'memory/cache/stress/low_load_cache_pressure_neon_fp64.cpp',
            'memory/ordering/store_lost_write_detect_fp64.cpp',
            'memory/ordering/store_lost_write_detect_neon_fp64.cpp',
            'memory/ordering/store_visibility_cross_class_fp64.cpp',
            'memory/ordering/str_instruction_stress_fp64.cpp',
            'memory/ordering/str_instruction_stress_neon_fp64.cpp',
            # Task 6 re-audited: the q-pass-through _neon family members
            # (clflush_neon/_2, flushed×2, llc_load×2, mfence×2) are honest
            # no-ops under an f64 re-view — skipped.  Real B-class only:
            'memory/cache/stress/cache_stress_clflush_fp64.cpp',
            'memory/ordering/sfence_neon_fp64.cpp',
            # gather family: the s32-lane members re-typed to f64 lanes
            # (4B->8B element width, LD1/ST1 {Vt.D} lanes; the in-register
            # multiply moves to the FP unit).  i64 members skipped: LD1/ST1
            # {Vt.D} is encoding-identical for s64/f64 lanes (no-op); f32
            # members duplicate the existing f64 members; f64/pd are FP64.
            'memory/gather/gather_i32_fp64.cpp',
            'memory/gather/gatherscatter_i32_fp64.cpp',
            # user-recipe excitation probe (2026-11-12): 2 ldr + 4 ext + 1 stp
            'memory/access/fp64_2ldr_4ext_stp.cpp',
        )
    )
endif

tests_config_base = tests_set_base.apply(tests_config)

# libatomic provides the __atomic_load_16 / __atomic_store_16 /
# __atomic_compare_exchange_16 runtime symbols that the C++ standard library
# emits for std::atomic<unsigned __int128> (a 128-bit CAS, used by the
# lockless_cmpxchg16b test). AArch64's base ISA has no single 128-bit CAS
# instruction, so GCC lowers it to a libatomic call; x86-64 likewise emits
# these calls unless compiled with -mcx16. required:false keeps the build
# working on toolchains that inline 128-bit atomics natively.
atomic_lib = cc.find_library('atomic', required : false)

# shm_open — used by adaptive_mem_sdc / adaptive_l3_sdc for cross-fork named
# shared memory (siblings each mmap independently, so MAP_ANONYMOUS is not a
# substitute) — lives in librt on glibc < 2.34 (openEuler 20.03 images:
# glibc 2.28; Multi-OS Verify run 44683247314, all five 20.03 jobs died at
# the final link with "undefined reference to `shm_open'" in exactly these
# two tests). glibc 2.34 folded shm_open into libc, so 22.03/24.03 and any
# newer toolchain link without it. Probe instead of linking unconditionally:
# hosts whose libc already provides it keep an unchanged link line, and only
# the genuinely affected toolchains gain -lrt (mirrors the libatomic guard
# above; x86-64 is left untouched per CLAUDE.md rule 5).
rt_lib = []
if host_machine.cpu_family() != 'x86_64' and not cc.has_function('shm_open', prefix: '#include <sys/mman.h>')
    rt_lib = cc.find_library('rt')
endif


tests_base_a = static_library(
    'tests_base',
    sources : tests_config_base.sources(),
    build_by_default: false,
    include_directories : [
        tests_common_incdirs,
    ],
    dependencies: [
        tests_config_base.dependencies(),
        boost_dep,
        atomic_lib,
        rt_lib,
        isal_lib,
        openblas_dep,
        sleef_dep,
        pocketfft_dep,
    ],
    c_args : [
        tests_common_c_args,
    ],
    cpp_args : [
        tests_common_cpp_args,
    ],
)

sandstone_tests += [
    tests_base_a,
]

# ARM ACLE CRC tests (tests/cpu/codecs/crc/crc32*.cpp). The __crc32b/h/w intrinsics
# from <arm_acle.h> require the +crc extension, which the baseline build's
# empty -march on aarch64 does not enable (armv8.1-a implies +crc). The
# reference tree gets this for free because its top-level meson.build sets
# march_base='armv8.1-a' globally on aarch64; this fork does not, so the 3
# crc32* files live in a dedicated static_library compiled with
# -march=armv8.1-a+crc. aarch64-only (the intrinsics are ARM); on other
# arches the sources compile to a clean EXIT_SKIP placeholder via
# #ifdef __aarch64__ guards, so the block is skipped entirely off-arm.
if host_machine.cpu_family() == 'aarch64'
    tests_crc_a = static_library(
        'tests_crc',
        sources : files(
            'codecs/crc/crc32.cpp',
            'codecs/crc/crc32_fixed.cpp',
            'codecs/crc/crc32_fixed_shuffled.cpp',
        ),
        build_by_default: false,
        include_directories : [
            tests_common_incdirs,
        ],
        dependencies: [
            boost_dep,
        ],
        cpp_args : [
            tests_common_cpp_args,
            '-march=armv8.1-a+crc',
        ],
    )
    sandstone_tests += [tests_crc_a]
endif

if host_machine.cpu_family() == 'x86_64'
    march_hsw = [
        '-march=haswell',
        '-mtune=skylake',
    ]
    march_skx = [
        '-march=skylake-avx512',
        '-mtune=skylake-avx512',
    ]

    # Check if march_base has a higher CPU target, in which case
    # we should not downgrade
    if cc.has_define('__AVX512F__', args: tests_common_c_args)
        # We're already targeting AVX512
        march_skx = []
        march_hsw = []
    elif cc.has_define('__AVX2__', args: tests_common_c_args)
        march_hsw = []
    endif

    tests_config_hsw = tests_set_hsw.apply(tests_config)
    tests_hsw_sources = tests_config_hsw.sources()

    if tests_hsw_sources.length() > 0
        tests_hsw_a = static_library(
            'tests_hsw',
            sources : tests_hsw_sources,
            dependencies : tests_config_hsw.dependencies(),
            build_by_default: false,
            include_directories : [
                tests_common_incdirs,
            ],
            c_args : [
                tests_common_c_args,
                march_hsw,
            ],
            cpp_args : [
                tests_common_cpp_args,
                march_hsw,
                '-DEigen=EigenAVX2',
            ],
        )
        sandstone_tests += [tests_hsw_a]
    endif

    tests_config_skx = tests_set_skx.apply(tests_config)
    tests_skx_sources = tests_config_skx.sources()

    if tests_skx_sources.length() > 0
        tests_skx_a = static_library(
            'tests_skx',
            sources : tests_skx_sources,
            build_by_default: false,
            include_directories : [
                tests_common_incdirs,
            ],
            dependencies: [
                tests_config_skx.dependencies(),
                boost_dep,
            ],
            c_args : [
                tests_common_c_args,
                march_skx,
            ],
            cpp_args : [
                tests_common_cpp_args,
                march_skx,
                '-DEigen=EigenAVX512',
            ],
        )
        sandstone_tests += [tests_skx_a]
    endif

    unittests_sources += files(
        'platform/ifs/unit/ifs_unit_utils.cpp',
        'platform/ifs/unit/ifs_unittests.cpp',
        )
endif

# ARM64 SVE build block: mirror of the x86 SKX/HSW blocks above. Compiles the
# per-tier payloads of the 14 Eigen SVE cases and their 14 _sve2 companions
# (28 dispatch TUs in tests_sve above — the 14 SVE cases are 2 pre-existing
# + 12 added 2026-11-03 by the eigen SVE unification, the 14 _sve2
# companions were added 2026-11-13 by feat/eigen-sve2-companion; both
# families share these 10 body sources) against Eigen's SVE packet backend
# (-DEIGEN_ARM64_USE_SVE) with a fixed vector length, renaming the Eigen
# namespace per tier so the variants link beside each other and the NEON
# baseline without symbol clashes. Eigen's SVE packets are compile-time
# fixed-width (VLA is un-compilable at the C++ language level,
# twice-confirmed spike). All-VL Phase 2 (design 2026-10-27 §4.7) turned that
# limitation into a per-tier instantiation: the eigen_sve_body_specs table
# below (10 body families) is built once per width (128/256/512/1024) as
# tests_eigen_<pfx>_vl<N> static libraries, and the vector-length-agnostic
# dispatchers pick the variant that matches the worker's pinned tier at run
# time.
# Dual-target extension (2026-11-12, SVE2 companion design): the same table
# is additionally compiled for the armv8.2-a+sve2 target as
# tests_eigen_<pfx>_sve2_vl<N> libraries (Eigen namespace EigenSVE2<N>, body
# symbol namespace <pfx>_sve2_vl<N>) for the _sve2 companion cases; the sve
# rows keep their library names and args byte-identical. Honesty boundary
# (corrected 2026-11-17): the sve2 libraries recompile the same SVE1-subset
# stress bodies for backward-compatible execution on SVE2 hardware — but
# GCC idiom-recognizes the Eigen copy plumbing (call_assignment/
# gemm_pack_rhs aliasing-checked copy loops) into WHILEWR, an SVE2-only
# address-overlap instruction: 1549 instances in 35/40 libraries, present
# since #661 (armv9-a+sve2) and per-library identical after the
# armv8.2-a+sve2 switch (the earlier "objdump-audited: zero SVE2-only"
# claim missed this class; caught by the binutils SVE1-only assembler
# gate). Runtime is unaffected (HWCAP2_SVE2-gated, executes only on SVE2
# hardware). The libraries still provide an SVE2-gated entry point, a
# compile-target declaration and the future hook for an Eigen SVE2
# backend — NOT SVE2-only datapath coverage.
if host_machine.cpu_family() == 'aarch64'
    # --- Eigen payload: one instantiation per VL tier, table-driven --------
    # Eigen's SVE packet types are compile-time fixed-width and appear as
    # struct members, so a single VLA TU is impossible at the C++ language
    # level (twice-confirmed spike). Build the payload sources once per tier,
    # each under its own Eigen namespace and its own symbol namespace; the
    # dispatch TUs below pick the matching one at run time.
    # Real-packet payloads are valid at every tier we build.
    # Complex payloads are valid at every tier since the ptranspose scatter
    # rewrite (issue #410): the earlier memory-bridge form indexed buf[N][NC]
    # with i < NC — out of bounds at 1024-bit (NC = 8 > N = 4 in the GEBP
    # nr=4 cols4 tail, GCC -Warray-bounds). The scatter form
    # (third-party/eigen5/Eigen/src/Core/arch/SVE/Complex.h) is in bounds for
    # any N/NC and is bit-identical to the old permutation in every square
    # shape, so all four tiers are built.
    # Table-driven (2026-11-02 eigen SVE unification, design §3):
    #   [body-source, namespace-prefix, eigen_stack_limit_1024]
    #   — library name = tests_eigen_<pfx>[_sve2]_vl<t>
    # The existing svd/gemm prefixes keep their library names; the per-tier
    # symbol namespace is now injected uniformly as
    # -DEIGEN_SVE_BODY_NS=<pfx>_vl<t> (the body TUs' old
    # SVD_TEST_NAMESPACE/GEMM_TEST_NAMESPACE macros are unified into the one
    # body contract: make_data/solve_once/run_body(test,cpu)/cleanup — see
    # tests/cpu/numerics/eigen/svd/sandstone_eigen_sve_dispatch.h).
    #
    # eigen_stack_limit_1024 (issue #520): EIGEN_STACK_ALLOCATION_LIMIT
    # override applied ONLY to that spec's tier=='1024' compilation
    # (0 = no override). At VL=1024 the f32 SVD bodies (BDCSVD via
    # HouseholderQR/copyUV, JacobiSVD via qr_preconditioner_impl) instantiate
    # Eigen's triangular product kernel, whose fixed panel buffer
    # Matrix<float, SmallPanelWidth = 2*max(mr,nr) = 192, 192> = 147456 B
    # exceeds Eigen's default 131072 B sentinel. Without NDEBUG (CI's
    # debugoptimized buildtype) that sentinel is a hard static_assert
    # (OBJECT_ALLOCATED_ON_STACK_IS_TOO_BIG, DenseStorage.h:61); with NDEBUG
    # (release) it compiles away — which is why only CI saw it. The f64/c128
    # bodies and every 128/256/512 tier stay under the default sentinel
    # (per-TU verified) and are NOT overridden, keeping them bit-identical
    # to main. 262144 = smallest power-of-two budget over 147456. Known
    # side effect (same macro also gates the alloca/malloc switch,
    # Memory.h:803-810): run-time buffers in the 128 KiB..256 KiB window
    # switch from aligned_malloc to alloca in these two TUs only —
    # computation stays value-identical, worker stacks are 8 MiB
    # (THREAD_STACK_SIZE, framework/sandstone.h).
    eigen_sve_body_specs = [
        ['numerics/eigen/svd/svd_cdouble_sve_body.cpp',         'svd',        0],
        ['numerics/eigen/gemm/gemm_double_max_arm_body.cpp',    'gemm',       0],
        ['numerics/eigen/gemm/gemm_f64_sve_body.cpp',          'gemm_f64',   0],
        ['numerics/eigen/gemm/gemm_f32_sve_body.cpp',          'gemm_f32',   0],
        ['numerics/eigen/gemm/gemm_c128_sve_body.cpp',         'gemm_c128',  0],
        ['numerics/eigen/svd/svd_double_sve_body.cpp',         'svd_f64',    0],
        ['numerics/eigen/svd/svd_float_sve_body.cpp',          'svd_f32',    262144],
        ['numerics/eigen/jacobi/svd_cdouble_sve_body.cpp', 'svd_j_c128', 0],
        ['numerics/eigen/jacobi/svd_double_sve_body.cpp',   'svd_j_f64',  0],
        ['numerics/eigen/jacobi/svd_float_sve_body.cpp',    'svd_j_f32',  262144],
    ]
    foreach spec : eigen_sve_body_specs
        body_src = spec[0]
        pfx = spec[1]
        stack_limit_1024 = spec[2]
        # [suffix, march, Eigen-ns-prefix]: sve keeps the existing
        # names/args byte-identical; sve2 adds the armv8.2-a+sve2 target
        # (NOT armv9-a+sve2: the armv9-a base name needs GCC 11+, which
        # broke the GCC-10 Multi-OS Verify images 2026-11-10..17
        # — cc1plus "unknown value 'armv9-a+sve2' for '-march'",
        # run 44011713221. SVE2 has been a plain -march extension on
        # the armv8.x-a base since GCC 10; the gcc-12 objdump A/B audit
        # (2026-11-17, same-source full builds, compile flags verified
        # identical modulo march) shows all 40 libraries differ in raw
        # disassembly (branch-offset/address shifts + scalar
        # scheduling reorder, ~10.2k lines total); 32/40 keep an
        # identical mnemonic multiset, the remaining 8/40 (gemm_c128
        # vl256/vl1024, svd_j_c128 vl256/vl1024, f32-svd vl128-1024)
        # add ±1..13 scalar-only count deltas (mov/ldr/str/stp/ldp/
        # ldur/stur/nop/add/lsl/madd/mul/b.*; one integer mul↔madd
        # fusion flip) — ZERO SVE- or FP-family mnemonic count changed
        # anywhere, so the numeric datapath is untouched; and the
        # SVE2-only WHILEWR footprint (GCC's aliasing-checked
        # copy-loop idiom — see the honesty note in the block header
        # above) is per-library IDENTICAL under both marches (1549
        # instances across 35/40 libraries), so the SVE2-gated entry
        # point is unaffected).
        foreach tgt : [['',   'armv8.2-a+sve', 'EigenSVE'],
                       ['_sve2', 'armv8.2-a+sve2', 'EigenSVE2']]
            foreach tier : ['128', '256', '512', '1024']
                eigen_tier_args = [
                    '-march=' + tgt[1],
                    '-msve-vector-bits=' + tier,
                    '-DEIGEN_ARM64_SVE_VL=' + tier,
                    '-DEigen=' + tgt[2] + tier,
                    '-DEIGEN_SVE_BODY_NS=' + pfx + tgt[0] + '_vl' + tier,
                ]
                # issue #520: only the f32 SVD bodies exceed Eigen's 128 KiB
                # stack sentinel at VL=1024 (see the table comment above);
                # applies to both targets — the sve2 compilation
                # instantiates the same Eigen kernels.
                if tier == '1024' and stack_limit_1024 != 0
                    eigen_tier_args += [
                        '-DEIGEN_STACK_ALLOCATION_LIMIT=' + stack_limit_1024.to_string(),
                    ]
                endif
                eigen_vl_a = static_library(
                    'tests_eigen_' + pfx + tgt[0] + '_vl' + tier,
                    sources : body_src,
                    dependencies: [ eigen3_dep, boost_dep ],
                    build_by_default: false,
                    include_directories: [ tests_common_incdirs ],
                    c_args : [ tests_common_c_args, eigen_tier_args ],
                    cpp_args : [ tests_common_cpp_args, eigen_tier_args,
                                 '-DEIGEN_ARM64_USE_SVE', sve_bitpattern_exempt ],
                )
                sandstone_tests += [eigen_vl_a]
            endforeach
        endforeach
    endforeach

    # --- Dispatch TUs: deliberately vector-length agnostic ---------------
    # No -msve-vector-bits: their arm64_sve_vl_bytes() readback and the switch
    # on the actual tier must not be constant-folded, and they hold no Eigen
    # types any more.
    march_sve_dispatch = ['-march=armv8.2-a+sve']

    tests_config_sve = tests_set_sve.apply(tests_config)
    tests_sve_sources = tests_config_sve.sources()

    if tests_sve_sources.length() > 0
        tests_sve_a = static_library(
            'tests_sve',
            sources : tests_sve_sources,
            dependencies: [
                tests_config_sve.dependencies(),
                boost_dep,
            ],
            build_by_default: false,
            include_directories: [
                tests_common_incdirs,
            ],
            c_args : [
                tests_common_c_args,
                march_sve_dispatch,
            ],
            cpp_args : [
                tests_common_cpp_args,
                march_sve_dispatch,
                sve_bitpattern_exempt,
            ],
        )
        sandstone_tests += [tests_sve_a]
    endif
endif

# All-VL Phase 2 P5: true-VLA SVE tests — sleef_sve (the vendored SLEEF
# static library is pure VLA, disassembly-verified: cntd/cntp/rdvl, no
# ptrue_pat fixed-width patterns) and the sve_rot core-179 probe family
# (geometry svcnt-dynamic since birth). Migrated off the 128-bit-locked
# tests_sve library above; spike evidence: three-state compile probe
# (128 / 256 / no flag) with zero warnings for every TU. Runtime evidence
# (sleef_sve half): gem5-fi sleef_vla_dual 16-run matrix all green with
# cross-tier byte-identity (feat/sleef-vla-dual @ 6d740525); sve_rot
# family stays compile-probe-only — shallow self-written kernels (bare
# z-ldr/str + integer _x operators) whose instruction face is not
# exercised by the sleef matrix (library-vs-kernel risk asymmetry,
# recorded in progress-log 2026-10-24). No Eigen macros:
# none of these TUs includes Eigen. sve_sanitize_exempt mirrors the
# tests/cpu/sve sibling libraries (GCC 12.3 SVE-intrinsics + sanitizer
# codegen ICE). x86-64 untouched (aarch64 guard).
if host_machine.cpu_family() == 'aarch64'
    tests_config_sve_vla = tests_set_sve_vla.apply(tests_config)
    tests_sve_vla_sources = tests_config_sve_vla.sources()

    if tests_sve_vla_sources.length() > 0
        tests_sve_vla_a = static_library(
            'tests_sve_vla',
            sources : tests_sve_vla_sources,
            dependencies: [
                tests_config_sve_vla.dependencies(),
                boost_dep,
                sleef_dep,
            ],
            build_by_default: false,
            include_directories: [
                tests_common_incdirs,
            ],
            c_args : [
                tests_common_c_args,
                '-march=armv8.2-a+sve',
            ],
            cpp_args : [
                tests_common_cpp_args,
                '-march=armv8.2-a+sve',
                sve_sanitize_exempt,
            ],
        )
        sandstone_tests += [tests_sve_vla_a]
    endif
endif

# adaptive_mem_sdc SVE/SVE2 引擎 TU (2026-11-16 研究仓逐字节迁移): 独立翻译
# 单元用 +sve2 march 编译 (编译期无需 SVE 硬件——本机鲲鹏 920 编过、运行期
# HWCAP 永不选中; SVE 机上由 adaptive_mem_sdc.cpp 的 getauxval 探测分发,
# SVE/SVE2 共码, SVE2-only 轮换槽是 future extension, 当前零 SVE2 指令)。
# 库名避撞既有 tests_sve (dispatch TU 库); sve_sanitize_exempt 对齐全部 SVE
# 库纪律 (GCC 12.3 SVE intrinsics + 插桩 codegen ICE, 见文件头注释)。
# 真实 VL 几何 (svcntd/cntb 步进) 与 tests_sve_vla 同为 VLA, 但保研究仓
# +sve2 march 编译语义 (spec: 研究仓 docs/ADAPTIVE_MEM_SDC_DESIGN_20261113.md
# §3), 故独立成库而非并入 sve_vla。
if host_machine.cpu_family() == 'aarch64'
    sve2_march = cpp.compiles(
        '#include <arm_sve.h>\nint f(void) { return 0; }',
        args: ['-march=armv9-a+sve2'],
        name: 'armv9-a+sve2 compile probe',
    ) ? ['-march=armv9-a+sve2'] : ['-march=armv8.2-a+sve2']

    tests_sve_adaptive_a = static_library(
        'tests_sve_adaptive',
        sources: ['memory/adaptive/adaptive_mem_sdc_sve.cpp'],
        build_by_default: false,
        include_directories: [tests_common_incdirs],
        cpp_args: [tests_common_cpp_args, sve2_march, sve_sanitize_exempt],
    )
    sandstone_tests += [tests_sve_adaptive_a]
endif

# ARM64-native arithmetic tests that exercise third-party optimised libraries
# (GMP / Arm Compute Library / compiler-rt). The subdir's own meson.build
# defines gmp_dep/acl_dep/crt_builtins_lib via cc.find_library/declare_dependency
# with required:false where possible, and the whole subdir is entered only on
# aarch64 so x86-64 is untouched. Test IDs carry an `_arm` suffix and are
# distinct from the tests/cpu/execution/integer (no-suffix) set ported earlier.
if host_machine.cpu_family() == 'aarch64'
    subdir('execution/integer/arm')
endif

# ARM64-native NEON + crypto (AES) tests. The subdir guards the actual build
# behind `if host_machine.cpu_family() == 'aarch64'` so x86-64 is untouched.
subdir('arm64')

# sdc_fuzzing (the 100 core-179 SDC reproducer cases, BETA) was retired by
# main 102891dd "dele" (2026-11-26): the whole tests/cpu/arm64/sdc_fuzzing/
# tree went away. Its subdir() reference is removed here to match — a stale
# reference breaks every meson reconfigure/fresh setup (nonexistent build
# file). The generator scripts/generate_sdc_fuzz_cases.py stays untouched.
# SVE ports of the 53 avx-named tests (fma/mesh/eigen/ipsec). Same
# self-gating pattern as arm64/ above: the subdir's own meson.build wraps
# everything in the aarch64 guard, so x86-64 is untouched.
subdir('sve')
# fmov/: LDP/STP 拷贝探针族 + adaptive_ldp_stp 引擎（346 套件
# SIMDFPLoadStoreMemLoopCpy 谱系）。同上自门控模式，x86-64 untouched。
subdir('memory/fmov')
