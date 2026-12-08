# Copyright 2025 Intel Corporation.
# SPDX-License-Identifier: Apache-2.0
#
# ARM64-native NEON and crypto (AES) tests. These are self-contained
# aarch64-only tests using <arm_neon.h>; they are skipped (no-op) on x86-64
# because the entire subdir is entered only under the aarch64 guard below.
# (The x86-64 counterpart of crypto coverage is the OpenSSL SHA test under
# tests/cpu/crypto/openssl, gated separately by ssl_link_type.)

if host_machine.cpu_family() == 'aarch64'
    # crypto_test.cpp uses vaeseq_u8 / vaesmcq_u8, which require the +crypto
    # target; neon_test.cpp uses baseline armv8.1-A NEON. A single march covers
    # both files.
    arm64_cpp_flags = [
        '-march=armv8.1-a+crc+crypto',
    ]

    arm64_tests = files(
        '../../execution/vector/neon_test.cpp',
        # NEON FP64 byte-exact L2-sized copy + FMA SDC stress — the FP64
        # NEON datapath variant of memcpy_l2_cache_size. Built only on aarch64.
        '../../memory/copy/memcpy_l2_cache_size_neon_fp64.cpp',
        '../../crypto/instructions/crypto_test.cpp',
        # di/dt voltage-transient power virus ("版图三 瞬态故障动态激发").
        # Alternates NEON full-load bursts with yield stalls to induce voltage
        # droop and excite transient SDC on the SIMD/FMA path — the only
        # burst/stall power-virus in the suite. Built only on aarch64.
        '../../platform/power/power_virus_dit.cpp',
        '../../codecs/crc/sdc_test.cpp',
        # Integer Execution Unit SDC stress — coverage-weak unit (IEX 70%).
        # Full IEX opcode combination (add/sub/and/or/xor/mul/shift/clz/rbit/
        # rev) over high-Hamming operands with serial dependency, plus
        # carry-flag dependent adcs/sbcs/csel chains run twice to detect
        # non-deterministic flag-rename SDC — the opcode-mix and flag-rename
        # surfaces operand_space_arm/adcx/mrn_ never cover. Built only on
        # aarch64.
        '../../execution/integer/iex_operand_combo_arm.cpp',
        # Instruction-Fetch Unit SDC stress — coverage-weak unit (IFU 66%).
        # JIT-generated data-dependent indirect-branch (br) dispatch table
        # with a high-Hamming target permutation and padded blocks, to
        # torture the branch predictor / BTB / instruction-cache path that no
        # existing test targets. Built only on aarch64.
        '../../execution/frontend/ifu_branch_target_arm.cpp',
        # Out-of-order execution SDC stress — coverage-weak unit (OoO 56%).
        # Pointer-chasing dependency chain, carry-dependent mixed ALU+memory
        # chain, RW-hazard interleave, and long dependent ALU chains to stress
        # the scheduler/ROB/rename under serial dependencies — the replay/
        # rename surface no existing test targets. Built only on aarch64.
        '../../execution/ooo/ooo_dep_chain_arm.cpp',
        # LSU store-buffer/load-forwarding SDC stress — coverage-weak unit
        # (LSU 54%). Same-size forward at widths 1/2/4/8/16B and offsets
        # including the cache-line boundary, partial-store forwarding/merging,
        # store-after-load hazard, 128B cross-line forward, and strided
        # same-line forward — the forwarding datapath no existing memory test
        # targets. Built only on aarch64.
        '../../memory/forwarding/lsu_store_forward_arm.cpp',
        # L2 cache coherency/split-access SDC stress — coverage-weak unit
        # (L2C 40%). Adds cross-64B-line exclusive ldxr/stxr RMW, store-to-load
        # forwarding across the line boundary, dc-civac writeback probe, and a
        # 2x-L2 thrash sweep — the coherency/snoop/split surfaces that
        # memcpy_l2_cache_size never touches. Built only on aarch64.
        '../../memory/cache/l2/l2c_cross_cache_line_arm.cpp',
        # MMU/TLB/PTW SDC stress — the coverage-weakest unit (MMU 20%). Adds
        # page-color aliasing (one physical page, many VAs), dual-TLB-lookup
        # cross-page and cross-cache-line split accesses, and a large-ASID
        # pressure sweep, none of which mmu_stress_arm exercises. Built only
        # on aarch64.
        '../../memory/mmu/mmu_split_tlb_arm.cpp',
        # Floating-point/SIMD Unit byte-exact SDC stress (FSU 80% — highest
        # weak unit, but with a real gap: fma.cpp compares with a 1e-6
        # tolerance, so a 1-bit FSU SDC passes. This test is byte-exact
        # throughout: FMA over the full IEEE-754 special-value table, cross-
        # cache-line 128B NEON data path, single<->double widen/narrow, and
        # a high-Hamming dependent FMA chain, all compared bit-exact against
        # libm. Built only on aarch64.
        '../../execution/fma/fsu_byteexact_arm.cpp',
        # AGU throughput stress: 2 source loads + data-ALU + store/reload/
        # store chain (3 ldr + 2 str per element), maximizing address-
        # generation pressure. Rotation uses {add,eor,and,orr} — a different
        # composition than mrn_nuke_2src_alu's {add,sub,eor,and} — to test
        # rotation-composition robustness of the core-179 trigger recipe.
        # Dual-arch inline asm (x86 movq / aarch64 str-ldr), placed in the
        # ARM64 suite per the arm64 classification. Built only on aarch64.
        '../../memory/forwarding/agu_stress_2src.cpp',
        # NEON/vector-datapath port of the core-179 trigger recipe: 2 source
        # vector loads + rotating vector ALU {add,eor,and,orr} (uint64x2) +
        # back-to-back vector store/reload/store. The asm-guaranteed str q ->
        # ldr q pair (the compiler eliminates the intrinsic reload) makes it
        # discriminate whether the trigger recipe is bound to the scalar
        # ALU/L1D path or also fires on the SIMD datapath. Uses uint64x2_t
        # unconditionally, so it can only be built on aarch64.
        '../../memory/rotation/neon_rot_2src.cpp',
        # movbe byte-swap SDC series (moved from tests/cpu/misc): the core-179
        # research testbed of the byte-swap round-trip trigger. movbe is the
        # baseline (bswap + store + bswap-back + compare), movbe_dump adds the
        # full dump on failure, and the 11 movbe_dump_probe_* variants remove
        # or vary one ingredient at a time (no-store, reload position, ...)
        # to localize the trigger. All portable __builtin_bswap32 (no arch
        # guards), classified ARM64-only with the rest of the core-179 probes.
        '../../memory/byte_swap/movbe.cpp',
        '../../memory/byte_swap/movbe_dump.cpp',
        '../../memory/byte_swap/movbe_dump_probe_a.cpp',
        '../../memory/byte_swap/movbe_dump_probe_b.cpp',
        '../../memory/byte_swap/movbe_dump_probe_c.cpp',
        '../../memory/byte_swap/movbe_dump_probe_d.cpp',
        '../../memory/byte_swap/movbe_dump_probe_e.cpp',
        '../../memory/byte_swap/movbe_dump_probe_f.cpp',
        '../../memory/byte_swap/movbe_dump_probe_g1.cpp',
        '../../memory/byte_swap/movbe_dump_probe_g2.cpp',
        '../../memory/byte_swap/movbe_dump_probe_h.cpp',
        '../../memory/byte_swap/movbe_dump_probe_x.cpp',
        '../../memory/byte_swap/movbe_dump_probe_xn.cpp',
        '../../memory/forwarding/mrn/locv_a1_mrn_bypass_gap.cpp',
        '../../memory/forwarding/mrn/locv_a2_mrn_split_consumer.cpp',
        '../../memory/forwarding/mrn/locv_a3_mrn_split_gap.cpp',
        '../../memory/forwarding/mrn/locv_b_pair_remote_store.cpp',
        # NOTE: neon_rot_ldr_at_top_rowmajor.cpp and its k*/sve* variant
        # family live in memory/rotation/ and sve/ (registered in
        # tests/cpu/meson.build). This directory's copy was a byte-identical
        # duplicate of misc/neon_rot_ldr_at_top_rowmajor.cpp (commits 8e397ec0
        # and 3a4043f2 landed the same file twice) and its double
        # registration broke the final link with "multiple definition of
        # _test_neon_rot_ldr_at_top_rowmajor" — removed here.
    )

    arm64_tests_lib = static_library(
        'tests_arm64',
        arm64_tests,
        build_by_default: false,
        include_directories: [
            framework_incdir,
        ],
        dependencies: [
            boost_dep,
        ],
        cpp_args: [
            debug_c_flags,
            default_cpp_warn,
            default_cpp_flags,
            march_generic_flags,
            arm64_cpp_flags,
        ],
    )

    # SVE full-vector-length (sve512_fma family) SDC stress tests. Compiled
    # in their own static library because <arm_sve.h> intrinsics require the
    # +sve target, while the tests_arm64 baseline stays armv8.1-a+crc+crypto:
    # enabling +sve for the whole library could let GCC auto-vectorize the
    # NEON tests into SVE instructions, which would SIGILL on SVE-less CPUs
    # such as this Kunpeng 920. Every test self-gates in test_init and
    # returns a clean EXIT_SKIP on SVE-less CPUs, so their SVE
    # codegen only ever executes on SVE-capable hardware. Built only on
    # aarch64. (Gate split as of all-VL Phase 2 P6: every SVE1 test in
    # this library gates via the framework layer — arm64_require_sve_vl:
    # HWCAP_SVE capability + 128..1024-bit range in one call. The only
    # getauxval hand-probes selected by this manifest are the SVE2
    # composite-gate files sve512_fmmla_arm/sve2_cross_precision_arm
    # (tests_arm64_sve2 below): their SVE2|F32MM|F64MM / SVE2|SVEBF16
    # HWCAP2 conjunctions are the tests' own semantics and stay hand-
    # probed by design, while their pure-SVE gate goes through the
    # require helper.)
    #
    # NOTE: sve512_fma_arm.cpp (orphan since ea879f68) was wired into the
    # sources list by the all-VL hardening unit — see the comment at its
    # entry below.
    arm64_sve_lib = static_library(
        'tests_arm64_sve',
        files(
            # workload 4: gather/FMA/scatter round-trip over a permuted
            # index table, byte-exact vs a scalar golden indexing through
            # the SAME indirection.
            '../../memory/gather/sve512_gather_scatter_arm.cpp',
            # workload 1: 512-step serial svmla_f64_x dependency chain over
            # high-Hamming finite operands (|x| <= 2, so the chain can never
            # overflow to Inf/NaN), byte-exact vs a scalar fma() golden
            # recomputed with the identical operation order.
            '../../execution/fma/sve512_f64_chain_arm.cpp',
            # workload 2: same serial FMLA chain over the IEEE-754 special
            # table (NaN/sNaN/Inf/+-0/+-1), compared by category per
            # fsu_byteexact_arm precedent — a category change is always a
            # failure; NaN payloads are not byte-compared because IEEE 754
            # does not require deterministic NaN payload propagation.
            '../../execution/fma/sve512_f64_special_arm.cpp',
            # workload 3: the same serial FMLA chain structure at f32 width
            # (svmla_f32_x), exercising the svcntw() f32 FMA/predicate
            # lanes at the runtime VL (all-VL Phase 2, 128..1024-bit),
            # byte-exact vs a scalar fmaf() golden recomputed with the
            # identical operation order.
            '../../execution/fma/sve512_f32_chain_arm.cpp',
            # SVD-format variant of workload 1: same serial svmla_f64_x
            # chain, but the operand streams are walked through a 16x16
            # nested block traversal (BDCSVD-style block-of-matrix access)
            # over an SVD-scale allocation whose size is proportional to
            # the runtime lane count (m+a streams total ~5.9..47.3 MB
            # across 128..1024-bit, i.e. ~2.95..23.7 MB per stream;
            # all-VL Phase 2). The per-iteration touched
            # set overflows L2 and pressures L3/TLB at every tier — the
            # first of eigen_svd_cdouble_sve's SVD-only trigger paths
            # (working set beyond L2).
            '../../execution/fma/sve512_f64_chain_svd.cpp',
            # SVD-format variant of workload 2: the same SVD-scale block
            # traversal over the IEEE-754 special-value table (64-step
            # chain), compared per lane by category (fsu_byteexact_arm
            # precedent). Allocation ∝ lanes (~1.5 MB per stream at
            # 512-bit, all-VL Phase 2).
            '../../execution/fma/sve512_f64_special_svd.cpp',
            # SVD-format variant of workload 3: the same SVD-scale block
            # traversal at f32 width (svmla_f32_x, svcntw() lanes),
            # byte-exact vs a scalar fmaf() golden. Allocation ∝ lanes
            # (~11.8 MB per stream at 512-bit, all-VL Phase 2).
            '../../execution/fma/sve512_f32_chain_svd.cpp',
            # SVD-format variant of workload 4: gather/FMA/scatter
            # round-trip over a 2-D 16x16 block-permuted index table
            # (90000 f64 elements, ~2.9 MB working set across src/dst),
            # byte-exact vs a scalar golden indexing through the SAME
            # indirection.
            '../../memory/gather/sve512_gather_scatter_svd.cpp',
            # SCF/stencil axis-kernel SDC trigger replicator — verbatim
            # port of the cn23154 NUMA3 field reproducer (example.cpp):
            # svdup_f64(coeff[r]) coefficient loads (ld1rd replicate-load
            # codegen under clang), dual-vector svmla_x chain, full unroll,
            # memory-resident loop counter, per-iteration VA[63:48] canary.
            # Inputs are per-element random small integers from the
            # framework RNG (re-seeded per fracture fragment), verified
            # per lane against the scalar reference — exact multiples of
            # 1/8 below 2^53, so byte-exact equality holds. (The original
            # standalone's fixed src reduced the expectation to
            # 1.5*iterations*(j+1); its stale RADIUS=4 formula
            # iterations*(j+1) was a software false positive.)
            '../../numerics/stencil/sve512_stencil_axis_arm.cpp',
            # Orphan since ea879f68, wired by the all-VL hardening unit:
            # P6 batch C migrated its gate to arm64_require_sve_vl (d8e6f625)
            # and an independent compile probe verified it clean; its four
            # workloads (f64/f32 FMLA chains, special-value chain,
            # gather/scatter round-trip) are the kernel shapes already
            # four-tier-validated by the sve512_chain_dual and
            # sve512_gather_dual gem5 kernels (family-level scoping).
            '../../execution/fma/sve512_fma_arm.cpp',
            # XLSDFT composite-context SDC stress (escalation T1):
            # interleaves the stencil axis kernel (phase A), the SVD-format
            # gather/scatter over an L2-overflow working set (phase B) and
            # a workspace pointer-table canary (phase C) in one per-core
            # loop — the known fault-window ingredients without the MPI/
            # libomp scaffolding.
            '../../platform/context/sve512_xlswave_ctx_arm.cpp',
            # libomp fork/join context emulation (escalation T2):
            # SVE FMLA bursts alternating with time-synchronized
            # collective park windows + function-pointer-table/counter
            # metadata canaries — the runtime-interaction ingredient of
            # the fault window, access-pattern only (layout honestly not
            # replicated). Deadlock-free by construction.
            '../../platform/context/libomp_ctx_arm.cpp',
            # Non-temporal access + stack-reload window family: the first
            # coverage of ld1rd/ldnt1d/stnt1d — the NUMA3 VA-path fault's
            # trigger-instruction window (field diagnosis 2026-09). Inline
            # asm (no ACLE intrinsic exists for ld1rd/ldnt1d-with-offset);
            # reload->use distance is a 1..4 knob; base pointer re-
            # materializes from the stack at every noinline step; per-step
            # ld1rd broadcasts; byte-exact golden with identical op order;
            # VA[63:48] canary per outer iteration.
            '../../memory/access/sve512_nt_reload_arm.cpp',
            # Complex FMA (FCMLA) all-rotation chain: svcmla_f64 at
            # 0/90/180/270 (literal rotation -> one specialized function
            # each) over dependent 512-step chains; golden is the DDI 0616
            # fused-semantics fma expansion (NOT std::complex — its
            # multiply is double-rounded); worked-example self-check per
            # rotation. Complex datapath had zero instruction-level
            # coverage (eigen_svd_cdouble only goes through scalar
            # complex expansion). SVE1 — any SVE machine runs it.
            '../../execution/fma/sve512_fcmla_arm.cpp',
            # Predicate-dimension stress: the predicate network every
            # full-true SVE test leaves untested — whilelt density sweep
            # (sentinel-guarded inactive lanes), svnot_b_z complement FMA,
            # FADDA sequential reduction chain, LDFF1+FFR first-fault
            # state, FMAXV masked-tree reduction. Predicate bit corruption
            # is silent (wrong lanes compute; result stays bit-legal) —
            # exactly an SDC shape.
            '../../execution/vector/sve512_pred_ops_arm.cpp',
            # SVE companion of fpcr_rounding_cartesian_arm: the same FPCR
            # RMode x FZ cartesian on the SVE datapath (the rounding
            # decision silicon is per-engine even though FPCR is shared).
            '../../execution/floating_point/sve_fpcr_cartesian_arm.cpp',
            # Full-width SVE di/dt power virus: dependent svmla_f64_x burst
            # with alternating high-Hamming operands + periodic
            # stack-reload SVE loads inside the burst window (address
            # generation x burst compound), yield stalls between bursts —
            # the SVE-512 port of power_virus_dit (SEVI Obs.4: wider
            # vectors carry additional low-frequency SDC).
            '../../platform/power/power_virus_dit_sve_arm.cpp',
        ),
        build_by_default: false,
        include_directories: [
            framework_incdir,
        ],
        dependencies: [
            boost_dep,
        ],
        cpp_args: [
            debug_c_flags,
            default_cpp_warn,
            default_cpp_flags,
            march_generic_flags,
            '-march=armv8.2-a+sve',
            sve_sanitize_exempt,
            sve_bitpattern_exempt,
        ],
    )

    # SVE2 matrix-multiply (FMMLA) SDC stress tests. Separate library
    # because FMMLA requires -march=armv9-a+sve2+f32mm+f64mm — stronger
    # than the tests_arm64_sve library's armv8.2-a+sve, and keeping the
    # SVE2-only instructions out of the SVE1 library means SVE1-only
    # machines can still run every other SVE test. test_init probes
    # HWCAP2 (SVE2 + F32MM + F64MM) and returns a clean EXIT_SKIP when
    # absent. Compiler-support guard follows the SME pattern below (the
    # gmp/acl/openblas graceful-degradation convention); the library is
    # also exempt from sanitizer instrumentation like every SVE library
    # (GCC 12.3 SVE-intrinsics + b_sanitize codegen ICE, see
    # tests/cpu/meson.build).
    # FMMLA (FEAT_F32MM / FEAT_F64MM) — deliberately NOT compiled with
    # +sve2: svmmla_f32/f64 are the matrix-multiply extension, available on
    # cores that have no SVE2 at all (measured 2026-10-27: a host with
    # FEAT_F32MM+F64MM and HWCAP2_SVE2=0 executes them correctly). Compiling
    # this TU with +sve2 made the framework's compiler_minimum_device gate
    # skip it on such hardware even though every instruction it uses works.
    # The test's own init still requires SVE2|F32MM|F64MM ... — narrowed
    # here to F32MM|F64MM, which is what the code actually uses.
    sve_mm_march = '-march=armv8.2-a+sve+f32mm+f64mm'
    if cpp.has_argument(sve_mm_march)
        arm64_sve_mm_lib = static_library(
            'tests_arm64_sve_mm',
            files(
                # FMMLA f32/f64 dependent chain over the packed 2D-tile lane
                # mapping, byte-exact vs a same-k-order scalar golden, with a
                # one-step lane-mapping self-check. That self-check is what
                # caught the ORIGINAL golden's two errors (transposed second
                # operand; whole-vector n x n instead of per-4-lane 2x2) the
                # first time the instructions ever executed — see the golden's
                # comment for the basis-probed semantics.
                '../../execution/matrix/sve512_fmmla_arm.cpp',
            ),
            build_by_default: false,
            include_directories: [
                framework_incdir,
            ],
            dependencies: [
                boost_dep,
            ],
            cpp_args: [
                debug_c_flags,
                default_cpp_warn,
                default_cpp_flags,
                march_generic_flags,
                sve_mm_march,
                sve_sanitize_exempt,
                sve_bitpattern_exempt,
            ],
        )
        sandstone_tests += [arm64_sve_mm_lib]
    else
        message('Compiler lacks SVE FMMLA support (' + sve_mm_march +
                ') - the FMMLA test is not built.')
    endif

    sve2_march = '-march=armv9-a+sve2+bf16+f32mm+f64mm'
    if cpp.has_argument(sve2_march)
        arm64_sve2_lib = static_library(
            'tests_arm64_sve2',
            files(
                # Cross-precision chains: svmlalb/svmlalt (FP16->FP32) and
                # svbfdot (BF16->FP32) — independent low-precision pipelines
                # and widening accumulators the regular FMLA tests never
                # touch; exact-table operands keep the chain byte-comparable;
                # per-family one-step self-checks.
                '../../execution/fma/sve2_cross_precision_arm.cpp',
            ),
            build_by_default: false,
            include_directories: [
                framework_incdir,
            ],
            dependencies: [
                boost_dep,
            ],
            cpp_args: [
                debug_c_flags,
                default_cpp_warn,
                default_cpp_flags,
                march_generic_flags,
                sve2_march,
                sve_sanitize_exempt,
                sve_bitpattern_exempt,
            ],
        )

        sandstone_tests += [
            arm64_sve2_lib,
        ]
    else
        message('Compiler lacks SVE2 matrix-mult support (' + sve2_march
                + ') - FMMLA/cross-precision tests are not built')
    endif

    # SME/ZA tile-view SDC stress (sme_za_tileview_arm). Own static_library
    # because the naked-asm ZA kernel needs armv9-a+sve+sme+sme-f64f64, which
    # neither the tests_arm64 baseline (armv8.1-a+crc+crypto) nor the SVE
    # library (armv8.2-a+sve) can host, and which GCC-12 cannot parse at all.
    # Compiler-support probed with the C++ compiler object so GCC builds
    # degrade gracefully (test simply absent, the gmp/acl/openblas pattern);
    # every test re-gates at runtime on HWCAP2_SME and the measured SVL
    # range (128..1024-bit, all-VL Phase 2), so it only ever executes on
    # characterized SME hardware. Built only on aarch64.
    sme_march = '-march=armv9-a+sve+sme+sme-f64f64'
    sme_args = [sme_march]
    # Clang keeps __ARM_FEATURE_BTI defined for v8.5+/v9 marches regardless
    # of emission; the TU undefines the macro (see its header comment), and
    # this flag keeps that claim true by explicitly disabling BTI emission.
    if cpp.has_argument('-mbranch-protection=none')
        sme_args += ['-mbranch-protection=none']
    endif

    # Mutated 0105 ARMv8.2+/v8.3+ TaiShan v110 LSU/NEON/long-window/xcluster kernels
    v82_mut_march = '-march=armv8.2-a+fp16+dotprod+fp16fml+crypto'
    if not cpp.has_argument(v82_mut_march)
        v82_mut_march = '-march=armv8.2-a+fp16+crypto'
    endif
    arm64_v82_mut_lib = static_library(
        'tests_arm64_v82_mut',
        files(
            '../../memory/forwarding/lsu_stlf_mut_xdomain_4k.cpp',
            '../../execution/vector/neon_v82_isa_mut_32reg.cpp',
            '../../execution/fma/fsu_long_window_mut.cpp',
            '../../memory/interconnect/lsu_neon_xcluster_mut.cpp',
            '../../memory/cache/stress/lsu_l1d_snoop_lse_mut.cpp',
            '../../execution/fma/neon_subnormal_ftz_mut.cpp',
        ),
        build_by_default: false,
        include_directories: [
            framework_incdir,
        ],
        dependencies: [
            boost_dep,
        ],
        cpp_args: [
            debug_c_flags,
            default_cpp_warn,
            default_cpp_flags,
            march_generic_flags,
            v82_mut_march,
        ],
    )

    if cpp.has_argument(sme_march)
        arm64_sme_lib = static_library(
            'tests_arm64_sme',
            files(
                '../../execution/matrix/sme_za_tileview_arm.cpp',
                '../../execution/matrix/sme_fmopa_stress_arm.cpp',
                # SME FMOPA/ZA outer-product chain: 256-step fmopa za0.s
                # accumulation inside one SMSTART..SMSTOP asm block (operands
                # staged through memory), column-slice extraction via mova
                # (four-tier gem5 axis verdict), byte-exact vs an
                # exact-integer scalar golden, one-step tile-mapping
                # self-check. Pure inline asm: GCC 12.3's <arm_sme.h> is an
                # empty shell; runtime-gated via arm64_require_sme_svl
                # (HWCAP2_SME + 128..1024-bit SVL range, all-VL Phase 2).
                '../../execution/matrix/sme_fmopa_za_arm.cpp',
            ),
            build_by_default: false,
            include_directories: [
                framework_incdir,
            ],
            dependencies: [
                boost_dep,
            ],
            cpp_args: [
                debug_c_flags,
                default_cpp_warn,
                default_cpp_flags,
                march_generic_flags,
                sme_args,
                sve_sanitize_exempt,
                sve_bitpattern_exempt,
            ],
        )

        sandstone_tests += [
            arm64_tests_lib,
            arm64_sve_lib,
            arm64_sme_lib,
            arm64_v82_mut_lib,
        ]
    else
        message('Compiler lacks SME support (' + sme_march + ') - '
                + 'sme_za_tileview_arm is not built')
        sandstone_tests += [
            arm64_tests_lib,
            arm64_sve_lib,
            arm64_v82_mut_lib,
        ]
    endif
endif
