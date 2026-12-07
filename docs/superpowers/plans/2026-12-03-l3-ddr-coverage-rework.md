# L3/DDR 覆盖补齐（L3_cache_920 冗余孪生改造）Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 用 `L3_cache_920/` 的重定型孪生作载体，补出 256MB/512MB 共享窗口 DDR 完整性专件与按节点 L3 总量动态填充件，使 0101–0105/0201–0203 八个节点的 L3（24/32/56MB 每簇，96–224MB 总量）与 DDR（256/512MB）都有专用覆盖；测试总数保持 30 不变。

**Architecture:** 复用 `llcstress` 底盘——单块共享窗口 + 每线程交错独占槽 + asm 强制走 LSU 的 RMW + per-band 计数影子 + 延迟 element-exact 全槽复验。把 `llcstress_neon.cpp` 改为 256MB NEON 专件、`llcstress_neon_fp64.cpp` 改为 512MB FP64 专件；新增 `l3_total_fill_neon_fp64.cpp`（init 期扫描 sysfs 每 CPU `cache/index3`、按 id/shared_cpu_list 去重求和得到整机总量，窗口按总量分配），同时退役冗余的 `memcpy_l3_cache_size_neon_fp64.cpp`，净件数零变化。

**Tech Stack:** C++20/C17、GCC-10、NEON（`arm_neon.h`）、meson/ninja；仅 aarch64 注册，x86-64 零触碰；不依赖 SVE/SVE2/SME。

**Spec:** 本文件即 spec。事实来源：2026-12-03 对八节点逐台 SSH 实测（`lscpu -C`/`/proc/cpuinfo`/`free`）+ `tests/cpu/` 全目录 L3/DDR 覆盖调研（见 Task 4 的节点表与覆盖矩阵）。

## Global Constraints

- **rule 1**：每个 feature 一提交，顺序 verify → commit → push；本计划 2 个 feature 提交 + 1 个 docs 提交，禁止打包。
- **rule 2**：每提交四项——(a) `./scripts/build.sh` 零**新**警告；(b) 引用真实运行输出；(c) `./builddir/sdcshield -e zstd19 -t 2000 -n 1` → `exit: pass`；(d) x86 非回归靠检视（改动仅落在 `tests/cpu/meson.build` 的 aarch64 列表）。
- **rule 3**：提交前 `git branch --show-current`；在 `feat/l3-ddr-coverage`（从 main 切出）提交并 push 该分支，永不 push main。
- **DCO**：`git commit -s`，尾行精确 `Signed-off-by: wangxu <wangxumarshall@qq.com>`，其后无任何内容、无 Co-Authored-By。
- **计数口径**：`L3_cache_920` 保持 30 件；默认集/README 计数链不变（退役 1 件 + 新增 1 件抵消）。
- **内存安全**：八节点最小内存 29GB；共享窗口最大 512MB，绝不做 per-thread 大窗口。
- **槽独占前提**：`LLSN_STRIDE_V = 512`，要求 `thread_count() <= 512`；八节点最大 192 线程，安全。
- **诚实边界**：L3 总量探测失败必须 `EXIT_SKIP` + `log_skip`，不得回退 8MB 静默通过。

## Review Focus

1. **0104（0xd02，56MB/簇，总量 224MB）**：总量汇总必须从 sysfs 全机视角按唯一 L3 实例去重（cache id/shared_cpu_list），不能按每 CPU 重复累加，也不能用 child 内被 `restrict_topology()` 限制的 `device_info`（`-n 1` 实测只见单簇 24MB）；运行日志必须打出 224MB 量级。
2. **0105（96MB 总量）与 0101/0103/0203（128MB）**：同一二进制动态窗口必须随节点缩小，不能写死。
3. **29GB 小内存节点**：512MB 共享窗口 + 每线程 per-band 影子（≤1MB×线程数）不得 OOM；OOM 走 SKIP 而非崩溃。
4. **多线程同槽竞争**：per-thread 交错槽必须保持零同槽写；192 线程下 `cpu < 512` 不变式成立。
5. **x86-64**：新增/改名文件只进 aarch64 守卫列表，x86 构建与测试面零变化。
6. **探测失败**：sysfs 无 `cache/index3` 条目或总量为 0 时 SKIP，不得把单簇尺寸当总量。

---

### Task 1: 256MB DDR 共享窗口专件（NEON 孪生改造）

**Files:**
- Rename: `tests/cpu/L3_cache_920/llcstress_neon.cpp` → `tests/cpu/L3_cache_920/llcstress_ddr_256m_neon.cpp`
- Modify: `tests/cpu/meson.build:1066`

**Interfaces:**
- Produces: 测试 ID `llcstress_ddr_256m_neon`，PROD，全核可跑，无 SVE 门控。
- 底盘契约不变：init 分配共享 256MB 零初始化窗口；run 每线程 `random64()%bands` 选 band，写 `(band*512+cpu)` 槽；per-band `uint32x4` 计数影子；每 `8*bands` 次 store 后延迟复验全部 own 槽。

- [ ] **Step 1: 改名前先确认工作树干净并建分支**

```bash
git status --porcelain
git branch --show-current
git switch -c feat/l3-ddr-coverage
```
Expected: 除本计划文件（`docs/superpowers/plans/2026-12-03-l3-ddr-coverage-rework.md`，未跟踪）外无改动；当前分支 main；新分支创建成功。

- [ ] **Step 2: 用 git mv 改名**

```bash
git mv tests/cpu/L3_cache_920/llcstress_neon.cpp \
       tests/cpu/L3_cache_920/llcstress_ddr_256m_neon.cpp
```

- [ ] **Step 3: 改窗口常量与节奏**

在 `llcstress_ddr_256m_neon.cpp` 中：
- `LLSN_MEM_SIZE` 改为 `256ULL * 1024 * 1024`（256MB）。
- `LLSN_SWEEP_EVERY` 改为 `8 * LLSN_BANDS`（=262144；保持原 64MB 件“每 sweep 每 band 约 8 次访问”的节奏）。
- `LLSN_STRIDE_V` 保持 `512`、`LLSN_BANDS = LLSN_MEM_SIZE / 16 / LLSN_STRIDE_V`（=32768）不变。
- init 的 `log_skip` 文案改为 `"memory: %s 256MB window"`。
- 注释：把 “64 MB shared window” 改为 “256 MB shared DDR window（大于八节点整机 L3 总量 96–224MB）”。

- [ ] **Step 4: 重命名函数与测试 ID**

- `llcstress_neon_init/_run/_cleanup` → `llcstress_ddr_256m_neon_init/_run/_cleanup`（全部调用点同步）。
- `DECLARE_TEST(llcstress_neon, ...)` → `DECLARE_TEST(llcstress_ddr_256m_neon, "High-frequency random roaming over a 256MB shared DDR window (larger than every fleet node's total L3: 96-224MB) with per-thread uint32x4 interleave slots: NEON vld1q/vaddq/vst1q RMW + immediate read-back verify PLUS delayed element-exact re-verification sweep (ARM64)")`。
- `report_fail_msg` 前缀同步为 `llcstress_ddr_256m_neon:`。
- 保留 `.groups`、`.fracture_loop_count = -1`、`.quality_level = TEST_QUALITY_PROD`。

- [ ] **Step 5: 更新 meson**

- `tests/cpu/meson.build:1066`：`'L3_cache_920/llcstress_neon.cpp'` → `'L3_cache_920/llcstress_ddr_256m_neon.cpp'`。
- 运行 `grep -rn "llcstress_neon\b" --include="*.cpp" --include="*.build" tests/`，除 `neon_920/test_ids.txt`、`neon-input-inventory.md`（历史快照）与 `adaptive_l3_sdc.cpp` 注释（留到 Task 4 统一改）外应无残留。

- [ ] **Step 6: 重新配置并构建**

```bash
meson setup --reconfigure builddir
./scripts/build.sh
```
Expected: 构建成功；无新增警告。

- [ ] **Step 7: 单线程与全核实跑**

```bash
./builddir/sdcshield --list-tests | grep llcstress_ddr_256m_neon
./builddir/sdcshield -e llcstress_ddr_256m_neon -t 2000 -n 1
./builddir/sdcshield -e llcstress_ddr_256m_neon -t 2000
```
Expected: 列表出现恰好 1 个 ID；两条运行均 `exit: pass`。

- [ ] **Step 8: 回归 + 提交**

```bash
./builddir/sdcshield -e zstd19 -t 2000 -n 1   # exit: pass
git add tests/cpu/L3_cache_920/llcstress_ddr_256m_neon.cpp tests/cpu/meson.build
git commit -s -m "feat(tests): llcstress 256MB DDR 共享窗口专件（NEON 孪生改造）

将冗余的 llcstress_neon 64MB 件改造为 256MB 共享窗口 DDR 完整性专件：
每线程交错独占 uint32x4 槽、asm 强制 LSU RMW、per-band 计数影子 +
延迟 element-exact 全槽复验。256MB 大于八节点整机 L3 总量（96–224MB），
小内存节点亦安全（单块共享窗口 + 每线程 ≤512KB 影子）。
测试 ID: llcstress_ddr_256m_neon（PROD，无 SVE 门控，x86-64 零改动）。"
git log -1 --format=%B | tail -1   # 必须是 Signed-off-by: wangxu <wangxumarshall@qq.com>
```

---

### Task 2: 512MB DDR 共享窗口专件（FP64 孪生改造）

**Files:**
- Rename: `tests/cpu/L3_cache_920/llcstress_neon_fp64.cpp` → `tests/cpu/L3_cache_920/llcstress_ddr_512m_neon_fp64.cpp`
- Modify: `tests/cpu/meson.build:1301`

**Interfaces:**
- Produces: 测试 ID `llcstress_ddr_512m_neon_fp64`，PROD，全核可跑，无 SVE 门控。
- 底盘与 Task 1 相同，仅 datapath 为 `float64x2` + `vaddq_f64(+1.0)`；计数为整数域（<2^53）精确。

- [ ] **Step 1: git mv 改名**

```bash
git mv tests/cpu/L3_cache_920/llcstress_neon_fp64.cpp \
       tests/cpu/L3_cache_920/llcstress_ddr_512m_neon_fp64.cpp
```

- [ ] **Step 2: 改窗口常量与节奏**

- `LLSN_MEM_SIZE` 改为 `512ULL * 1024 * 1024`（512MB）。
- `LLSN_SWEEP_EVERY` 改为 `8 * LLSN_BANDS`（=524288；512MB/16/512=65536 bands）。
- `LLSN_STRIDE_V` 保持 `512`。
- init 的 `log_skip` 文案改为 `"memory: %s 512MB window"`；注释改为 512MB DDR 窗口。

- [ ] **Step 3: 重命名函数与测试 ID**

- `llcstress_neon_fp64_*` → `llcstress_ddr_512m_neon_fp64_*`。
- `DECLARE_TEST(llcstress_ddr_512m_neon_fp64, "High-frequency random roaming over a 512MB shared DDR window (2.29-5.33x every fleet node's total L3) with per-thread f64x2 interleave slots: asm ldr/vaddq_f64/str RMW + immediate bit-exact read-back PLUS delayed element-exact re-verification sweep (ARM64)")`。
- 失败前缀同步；保留 PROD 与 `fracture_loop_count = -1`。

- [ ] **Step 4: 更新 meson**

- `tests/cpu/meson.build:1301` 路径改为 `'L3_cache_920/llcstress_ddr_512m_neon_fp64.cpp'`。

- [ ] **Step 5: 重新配置、构建、实跑**

```bash
meson setup --reconfigure builddir
./scripts/build.sh
./builddir/sdcshield --list-tests | grep llcstress_ddr_512m_neon_fp64
./builddir/sdcshield -e llcstress_ddr_512m_neon_fp64 -t 2000 -n 1
./builddir/sdcshield -e llcstress_ddr_512m_neon_fp64 -t 2000
./builddir/sdcshield -e zstd19 -t 2000 -n 1
```
Expected: 列表 1 个 ID；两跑 `exit: pass`；zstd19 `exit: pass`。

- [ ] **Step 6: 提交**

```bash
git add tests/cpu/L3_cache_920/llcstress_ddr_512m_neon_fp64.cpp tests/cpu/meson.build
git commit -s -m "feat(tests): llcstress 512MB DDR 共享窗口专件（FP64 孪生改造）

将冗余的 llcstress_neon_fp64 64MB 件改造为 512MB 共享窗口 DDR 完整性
专件：f64x2 交错独占槽、asm 强制 LSU RMW、整数域精确计数影子 +
延迟 element-exact 全槽复验。512MB ≈ 八节点整机 L3 总量的 2.29 倍，
可确定性压到 DDR。测试 ID: llcstress_ddr_512m_neon_fp64（PROD）。"
git log -1 --format=%B | tail -1
```

---

### Task 3: L3 总量填充专件 + 退役冗余 FP64 拷贝孪生

**Files:**
- Create: `tests/cpu/L3_cache_920/l3_total_fill_neon_fp64.cpp`
- Delete: `tests/cpu/L3_cache_920/memcpy_l3_cache_size_neon_fp64.cpp`
- Modify: `tests/cpu/meson.build:1313`

**Interfaces:**
- Produces: 测试 ID `l3_total_fill_neon_fp64`，PROD，窗口 = 本机所有唯一 L3 实例尺寸之和（0105=96MB、0101/0103/0203=128MB、0102=192MB、0104=224MB），钳位 `[1MiB, 512MiB]`。
- 探测失败/无唯一 id → `log_skip(RuntimeSkipCategory, ...)` + `EXIT_SKIP`。
- 底盘与 Task 2 相同，`bands = window / 16 / 512` 运行时计算，`sweep_every = 8 * bands`。

- [ ] **Step 1: 新建文件并实现总量探测**

创建 `tests/cpu/L3_cache_920/l3_total_fill_neon_fp64.cpp`，内容基于 `llcstress_ddr_512m_neon_fp64.cpp` 的底盘，差异如下：

```cpp
/* 从 sysfs 汇总所有唯一 L3（index3）实例：每 CPU 的 index3 描述同一
 * 共享切片，按 cache id（缺失时用 shared_cpu_list）去重。不能用
 * device_info：child 内 restrict_topology() 把它限到选中范围，-n 1
 * 时只剩单簇（实测 24MB 而非整机 96MB）。 */
static size_t l3_total_bytes(size_t *instances) {
    *instances = 0;
    glob_t g;
    if (glob("/sys/devices/system/cpu/cpu[0-9]*/cache/index3/size",
             0, nullptr, &g) != 0)
        return 0;
    std::vector<std::string> seen;
    size_t total = 0;
    char buf[128];
    for (size_t i = 0; i < g.gl_pathc; ++i) {
        std::string size_path = g.gl_pathv[i];
        std::string dir = size_path.substr(0, size_path.rfind('/'));
        if (!read_one_line(size_path, buf, sizeof buf))
            continue;
        size_t sz = parse_cache_size(buf);
        if (sz == 0)
            continue;
        std::string key;
        if (read_one_line(dir + "/id", buf, sizeof buf))
            key = buf;
        else if (read_one_line(dir + "/shared_cpu_list", buf, sizeof buf))
            key = buf;
        bool dup = false;
        for (const std::string &k : seen)
            if (k == key) { dup = true; break; }
        if (dup)
            continue;
        seen.push_back(key);
        total += sz;
        ++*instances;
    }
    globfree(&g);
    return total;
}
```

`read_one_line()` 读一行并去换行；`parse_cache_size()` 解析 `24576K` 形式的
K/M 后缀。init：

```cpp
size_t instances = 0;
size_t window = l3_total_bytes(&instances);
if (window == 0) {
    log_skip(RuntimeSkipCategory,
             "l3_total_fill: L3 total size not reported (device_info/sysfs)");
    return EXIT_SKIP;
}
if (window < (1ULL << 20)) window = 1ULL << 20;
if (window > (512ULL << 20)) window = 512ULL << 20;
log_info("l3_total_fill: window %zu bytes from %zu unique L3 instances",
         window, instances);
```

run 接口与结构：

```cpp
namespace { struct L3FillData { size_t window; std::vector<uint8_t> mem; }; }
static int l3_total_fill_neon_fp64_init(struct test *);
static int l3_total_fill_neon_fp64_run(struct test *, int cpu);
static int l3_total_fill_neon_fp64_cleanup(struct test *);
```

run 内 `window = td->window; bands = window / 16 / 512; sweep_every = 8 * bands;`；`counts` 为 `std::vector<double>(bands * 2, 0.0)`；若 `bands == 0` 则 `report_fail_msg`（正常不会发生）；其余 RMW/延迟复验逐行沿用 FP64 底盘，失败前缀 `l3_total_fill_neon_fp64:`。

- [ ] **Step 2: 写 DECLARE_TEST**

```cpp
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
```

- [ ] **Step 3: 退役冗余孪生并改 meson**

```bash
git rm tests/cpu/L3_cache_920/memcpy_l3_cache_size_neon_fp64.cpp
```
- `tests/cpu/meson.build:1313`：`'L3_cache_920/memcpy_l3_cache_size_neon_fp64.cpp'` → `'L3_cache_920/l3_total_fill_neon_fp64.cpp'`。

- [ ] **Step 4: 重新配置、构建、实跑并引用窗口日志**

```bash
meson setup --reconfigure builddir
./scripts/build.sh
./builddir/sdcshield --list-tests | grep -E 'l3_total_fill|llcstress_ddr'
./builddir/sdcshield -e l3_total_fill_neon_fp64 -t 2000 -n 1 -vvv --full-log 2>&1 | grep -E 'l3_total_fill|exit:'
./builddir/sdcshield -e l3_total_fill_neon_fp64 -t 2000
./builddir/sdcshield -e zstd19 -t 2000 -n 1
```
Expected（0105）：`l3_total_fill: window 100663296 bytes from 4 unique L3 instances`（通行的 compact 日志会丢弃通过测试的 message，必须 `--full-log`）；两条运行 `exit: pass`；zstd19 `exit: pass`；`--list-tests` 中 3 个新 ID 与 scalar `llcstress` 共存。

- [ ] **Step 5: 提交**

```bash
git add tests/cpu/L3_cache_920/l3_total_fill_neon_fp64.cpp \
        tests/cpu/L3_cache_920/memcpy_l3_cache_size_neon_fp64.cpp tests/cpu/meson.build
git commit -s -m "feat(tests): l3_total_fill 按节点 L3 总量填充专件

新增 l3_total_fill_neon_fp64：init 汇总 device_info[].cache[2] 的唯一
L3 实例尺寸，按整机总量（0105 96MB / 0101·0103·0203 128MB /
0102 192MB / 0104 224MB）分配共享窗口，f64x2 交错槽随机漫游 +
延迟 element-exact 全槽复验。退役冗余的
memcpy_l3_cache_size_neon_fp64（FP64 拷贝重定型孪生，零独立检测面），
L3_cache_920 件数保持 30。"
git log -1 --format=%B | tail -1
```

---

### Task 4: 文档同步（L3 拓扑标定 + 覆盖矩阵 + 回归）

**Files:**
- Modify: `tests/cpu/L3_cache_920/README.md`
- Modify: `docs/SDC_TEST_CAPABILITY_MATRIX_CN.md:196-200`（三行）
- Modify: `tests/cpu/L3_cache_920/adaptive_l3_sdc.cpp:33`（父件文件名注释）
- Create: `docs/superpowers/plans/2026-12-03-l3-ddr-coverage-rework.md`（本计划，纳入 docs 提交）
- Check: `README.md`、`CLAUDE.md`（计数不变，无需改；“30 件”口径核对）

**Interfaces:**
- 文档中的三个旧 ID 全部替换为新 ID；L3_cache_920 仍为 30 件；默认集计数不变。

- [ ] **Step 1: 更新 L3 README 的收录清单**

- 复制路径（2）不变（标量 + NEON `memcpy_l3_cache_size`）。
- 「随机/步长压力 + L3 校验（7）」改写为：
  - `llcstress`（64MB 共享，标量）
  - `llcstress_ddr_256m_neon`（256MB 共享 DDR，NEON）
  - `llcstress_ddr_512m_neon_fp64`（512MB 共享 DDR，FP64）
  - `llc_randomized_load` / `llc_uniform_load`（各 + NEON + FP64）不变。
- 「NEON 孪生 5 件」与「FP64 孪生 10 件」清单：把 `llcstress_neon` → `llcstress_ddr_256m_neon`、`llcstress_neon_fp64` → `llcstress_ddr_512m_neon_fp64`、`memcpy_l3_cache_size_neon_fp64` → `l3_total_fill_neon_fp64`。
- 新增小节「L3 总量填充（1 件）」：说明 `l3_total_fill_neon_fp64` 按 `device_info[].cache[2]` 唯一实例 id 汇总总量、窗口钳位 `[1MiB,512MiB]`、探测失败 SKIP。
- 新增小节「八节点 L3/DDR 标定（2026-12-03 SSH 实测）」，插入下表。
- 把 `adaptive_l3_sdc.cpp:33` 的父件清单 `llcstress.cpp / llcstress_neon.cpp / _neon_fp64` 更新为 `llcstress.cpp / llcstress_ddr_256m_neon.cpp / llcstress_ddr_512m_neon_fp64.cpp`。

| 节点 | 机型 | CPU part | 在线核 | L2/核 | L3/簇×簇 | L3 总量 | L1D/核 | NUMA | 内存 | SVE |
|---|---|---|---|---|---|---|---|---|---|---|
| 0101 | TG225 A1 | 0xd01 | 128 | 512K | 32M×4 | 128M | 64K | 4 | 29G | 无 |
| 0102 | R240K V2 | 0xd01 | 192 | 512K | 24M×8 | 192M | 64K | 8 | 754G | 无 |
| 0103 | TaiShan 2280 | 0xd01 | 128 | 512K | 32M×4 | 128M | 64K | 4 | 30G | 无 |
| 0104 | J353 G3 | 0xd02 | 128（127 在线） | 1.25M | 56M×4 | 224M | 64K | 4 | 61G | SVE1 VL=256 |
| 0105 | TG225 B1 | 0xd01 | 96 | 512K | 24M×4 | 96M | 64K | 4 | 1006G | 无 |
| 0201 | TG225 B1 | 0xd01 | 96 | 512K | 24M×4 | 96M | 64K | 2 | 29G | 无 |
| 0202 | Hengshan TS02F-F30 | 0xd01 | 96 | 512K | 24M×4 | 96M | 64K | 4 | 313G | 无 |
| 0203 | TG225 B1 | 0xd01 | 126（128 物理） | 512K | 32M×4 | 128M | 64K | 4 | 381G | 无 |

- 说明：256MB 共享窗口 > 所有节点整机 L3 总量；512MB ≈ 2.29× 最大总量；`l3_total_fill` 覆盖各节点总量。

- [ ] **Step 2: 更新能力矩阵三行**

在 `docs/SDC_TEST_CAPABILITY_MATRIX_CN.md` 中：
- 行 `llcstress_neon` → `llcstress_ddr_256m_neon`，工作集 64MB → 256MB，补“DDR，> 整机 L3 总量”。
- 行 `llcstress_neon_fp64` → `llcstress_ddr_512m_neon_fp64`，工作集 64MB → 512MB，补“DDR，≈2.29× 整机 L3 总量”。
- 行 `memcpy_l3_cache_size_neon_fp64` → `l3_total_fill_neon_fp64`，描述改为“按唯一 L3 实例汇总总量（96/128/192/224MB）+ f64x2 交错槽随机漫游 + 延迟 element-exact 复验”；来源列注明退役 FP64 拷贝孪生。

- [ ] **Step 3: 全仓残留检查**

```bash
grep -rn "llcstress_neon\b\|llcstress_neon_fp64\|memcpy_l3_cache_size_neon_fp64" \
  --include="*.cpp" --include="*.build" --include="*.md" tests/ docs/ README.md CLAUDE.md
```
Expected: 仅 `tests/cpu/neon_920/test_ids.txt` 与 `neon-input-inventory.md` 两个历史快照命中（不改，文件头已声明为迁移清单非实时注册表）；其余零命中。

- [ ] **Step 4: 最终回归（rule 2）**

```bash
./scripts/build.sh
./builddir/sdcshield --list-tests | wc -l
./builddir/sdcshield -e zstd19 -t 2000 -n 1
./builddir/sdcshield -e llcstress_ddr_256m_neon -t 2000 -n 1
./builddir/sdcshield -e llcstress_ddr_512m_neon_fp64 -t 2000 -n 1
./builddir/sdcshield -e l3_total_fill_neon_fp64 -t 2000 -n 1 -vvv --full-log
```
Expected: 构建零新警告；三条新测试 `exit: pass`；`l3_total_fill` 日志在 0105 打 `window 100663296 bytes from 4 unique L3 instances`；zstd19 `exit: pass`。改动前先记录基线：
```bash
./builddir/sdcshield --list-tests | wc -l
./builddir/sdcshield --quality=0 --list-tests | wc -l
./builddir/sdcshield --quality=-1 --list-tests | wc -l
```
改动后三档计数必须与基线一致（净 30 件不变；明细口径以本机实测为准，不套用他机历史数字）。

- [ ] **Step 5: 跨节点证据（可选但优先）**

若 0104（0xd02，224MB 总量）可登录且仓库可构建：
```bash
~/.../boards.sh 0104 os 'cd <repo> && git fetch && git switch feat/l3-ddr-coverage && meson setup --reconfigure builddir && ninja -C builddir && ./builddir/sdcshield -e l3_total_fill_neon_fp64 -t 2000 -n 1 -v 2>&1 | grep -E "window|exit:"'
```
Expected: `window 234881024 bytes from 4 unique L3 instances`（224MB），`exit: pass`。
若登录/构建不可用：在提交说明与报告中如实写明“224MB 档由 0104 sysfs `l3_cachesize` 实测 + 总量汇总逻辑推导，未在该机跑新二进制”，不得写成已实跑。

- [ ] **Step 6: 文档提交**

```bash
git add tests/cpu/L3_cache_920/README.md docs/SDC_TEST_CAPABILITY_MATRIX_CN.md \
        tests/cpu/L3_cache_920/adaptive_l3_sdc.cpp \
        docs/superpowers/plans/2026-12-03-l3-ddr-coverage-rework.md
git commit -s -m "docs(tests): L3_cache_920 覆盖矩阵与八节点 L3 拓扑标定

同步 256MB/512MB DDR 专件与 l3_total_fill 的收录清单；补 0101-0105/
0201-0203 实测 L3 拓扑表（24/32/56MB 每簇，96-224MB 总量）与
256/512MB DDR 覆盖对照；能力矩阵三行 ID/工作集同步；件数保持 30。"
git log -1 --format=%B | tail -1
```

---

## 验收清单（全部勾选才算完成）

- [ ] `llcstress_ddr_256m_neon` / `llcstress_ddr_512m_neon_fp64` / `l3_total_fill_neon_fp64` 三 ID 在 `--list-tests` 可见，PROD。
- [ ] 三件单线程 + 全核实跑 `exit: pass`；`l3_total_fill` `-v` 打出本机总量。
- [ ] `zstd19 -t 2000 -n 1` → `exit: pass`。
- [ ] `./scripts/build.sh` 零新警告。
- [ ] `L3_cache_920` 件数 = 30；默认集计数相对基线不变。
- [ ] x86-64 改动面 = 0（仅 aarch64 列表与 aarch64 源文件）。
- [ ] 三个提交均 DCO 尾行正确，已 push `feat/l3-ddr-coverage`，未 push main。
- [ ] 文档三行 ID、README 清单、八节点拓扑表 100% 准确。
