# L3_cache_920 —— 鲲鹏 920 L3 检测精选（2026-11-17/18 L3 审计 + 能力改造 + element-exact 收口；2026-12-03 DDR/L3 总量扩展）

本目录收纳在八节点实测的鲲鹏 920/0xd02 家族（分布式 L3：**24MB/24 核簇、
32MB/32 核簇、56MB/32 核簇**；整机 96–224MB，框架 cache-info 与 sysfs
双源一致）真正具备 **L3 数据/指令完整性检测能力** 的用例。
2026-11-18 能力改造（用户指令："原版是 x86 语义，改成本机能检测 L3"）后，
审计 14 件全部合格入夹；同日 element-exact 收口（检视裁决）将全部校验点
统一为**逐元素精确比对**。

## 收录判据（两条件缺一不可）

1. **工作集为 L3 尺度**（动态探测簇 L3：24/32/56MB；4MB 共享数组 ∈ (L2, 簇 L3)；或按整机 L3 总量 96–224MB 填充）
2. **校验点经存储层级重读、逐元素精确比对**（element-exact golden 副本
   逐 lane/逐字比较、延迟复验、跨核读者全量重读——而非 store-buffer
   立即转发回读，**也非 sum/reduce 聚合**：仓库铁律禁止聚合校验，
   保和类损坏（置换/对换/steering）对和值不可见、对逐元素比对可见）

## 收录用例（30 件 = 标量 14 + NEON 孪生 5 + FP64 孪生 10 + adaptive 1，2026-12-03 DDR/L3 总量改造后净件数不变）

**复制路径（2）**——L3 尺度块 memcpy + memcmp 全量重读：
- `memcpy_l3_cache_size`（libc 路径）、`memcpy_l3_cache_size_neon`（vld1q/vst1q 流）

**读路径（10）**——共享 4MB 数组顺序读 + element-exact golden 全量重读：
- 标量 6：`mesh_upi_{avx2,sse}_read_L3_int`、`mesh_upi_{avx2,sse}_read_only_int`、
  `mesh_upi_avx512_asymm_read_{L3,only}_int`（asymm 版含块级 reload 副校验）
- FP64 4：`mesh_upi_avx2_read_L3_neon_fp64`、`mesh_upi_avx512_asymm_read_L3_neon_fp64`、
  `llc_randomized_load_neon_fp64`、`llc_uniform_load_neon_fp64`（后两件归随机/步长组，
  此处按数据通路计）——**原 12 件 FP64 read/write 扩展矩阵中 4 件
  （avx2_read_only / sse_read_L3 / sse_read_only / avx512_asymm_read_only 的
  neon_fp64 版）经 2026-11-18 检视退役**：与保留件逐字节相同（diff 实证仅
  测试名行不同），零边际检出能力——保留每对代表件，复制体不保留。

**写路径（6，2026-11-18 改造 + element-exact 收口）**：
- `mesh_upi_avx2_write_only_int`——两遍式：写满 4MB/线程（同步双写 golden 副本）
  → 延迟全量重读**逐元素比对**
- `mesh_upi_sse_write_only_int`、`mesh_upi_avx512_asymm_write_only_int`——扩容 4MB
  共享（原 4KB），写点双写 golden，读者全量重读逐元素比对
  （原差分 sum 协议已退役）
- FP64 3：`mesh_upi_{avx2,sse,avx512_asymm}_write_only_neon_fp64`（同双写模式）

**指令路径（3，2026-11-18 改造）**：
- `l3_execute`——dc civac 逐出 L2（到 PoC）→ ic ivau 重取指由 **L3 供数**，init 快照位级比对
- `l3_execute_neon` / `l3_execute_neon_fp64`——同机制，NEON/FP64 计算核

**随机/步长压力 + L3/DDR 校验（7，2026-11-18 改造 + 2026-12-03 DDR 双档）**：
- `llcstress`——64MB 标量窗随机压力 + 每 8×bands 存储的全槽延迟复验
- `llcstress_ddr_256m_neon`——256MB 共享 DDR 窗（大于八节点整机 L3 总量
  96–224MB），每线程 uint32x4 交错独占槽 + NEON RMW + 延迟 element-exact
  全槽复验
- `llcstress_ddr_512m_neon_fp64`——512MB 共享 DDR 窗（≈2.29× 最大整机 L3
  总量），f64x2 交错独占槽 + 延迟 element-exact 全槽复验
- `llc_randomized_load` / `llc_uniform_load`（各 +`_neon`、`_neon_fp64`）——
  24MB 动态簇窗压力 + 周期稠密 element-exact golden 扫（逐元素比对）

**L3 总量填充（1，2026-12-03 新增，替换退役的 FP64 拷贝孪生）**：
- `l3_total_fill_neon_fp64`——init 扫描 sysfs 每 CPU `cache/index3`，按
  cache id/shared_cpu_list 去重求和得到整机 L3 总量（本机 96MB/4 实例；
  0101/0103/0203 128MB；0102 192MB；0104 224MB），f64x2 交错槽随机漫游 +
  延迟 element-exact 全槽复验；sysfs 无 L3 条目时诚实 SKIP。

**自适应编队（1）**：
- `adaptive_l3_sdc`——21-combo 轮换底盘（seq/rand/stride/read/write/copy/rmw/fetch
  × scalar/NEON/FP64），引擎层与上述父测试语义同步（element-exact）

## 改造前审计落选原因（存档；"改造手段"列为 2026-11-17 首轮，后续 element-exact 收口统一升级为 golden 副本逐元素比对）

| 原落选者 | 改造前缺陷 | 首轮改造手段 → element-exact 收口 |
|---|---|---|
| llc_randomized/uniform_load | data[] 载入翻转被寄存器洗白；check[] 校验=LSU 转发 | 稠密扫算 → golden 副本逐元素比对 |
| llcstress | store→立即回读 = store-buffer 转发 | 延迟复验扫（影子比对，本就 slot 粒度精确） |
| l3_execute | ic ivau 只到 PoU=L2，热 worker 恒驻 L2 | dc civac 清+失效到 PoC，逐出 L2 落驻 L3 切片 |
| mesh_upi_avx2_write_only | vst1q→立即 vld1q 回读 = 转发 | 两遍式延迟重读（sum）→ golden 副本逐元素比对 |
| mesh_upi_{sse,avx512_asymm}_write_only | 4KB 工作集纯 L1 域 | 扩容 4MB 共享（差分 sum）→ 写点双写 golden 逐元素比对 |

## 诚实边界

- element-exact golden 比对的残留风险 = golden 副本与被测数据**共模损坏**
  （同一物理缺陷同时翻转两份副本的对应位）——与全仓 byte-identical memcmp
  黄金模式同款边界；golden 副本与数据在不同缓存行/不同分配，共模概率极低
- llcstress 延迟复验中刚重写的尾部槽位停留 L2（混合服务，源码注记）
- `llcstress_ddr_256m_neon` / `llcstress_ddr_512m_neon_fp64` 的共享窗口
  固定 256MB/512MB，在八节点上均大于整机 L3 总量（96–224MB），延迟复验
  由 DDR 供数；单块共享窗口 + 每线程 per-band 影子（≤1MB×线程数），
  29GB 小内存节点亦安全
- `l3_total_fill_neon_fp64` 的总量必须取 sysfs 全机视角：test child 内
  `restrict_topology()` 会把 `device_info` 限到选中范围，`-n 1` 时实测
  只见单簇 24MB；sysfs 每 CPU `cache/index3` 去重求和才是 96–224MB
  整机总量。sysfs 缺失时 SKIP，不回退 8MB 冒充总量
- write_only avx2 版簇内并发 >6 线程时聚合超切片（流式为主，源码注记）
- SVE mesh 负载位于 `tests/cpu/memory/interconnect/`，覆盖跨核传输与缓存访问
- **NEON/FP64 孪生已统一迁入本目录（2026-11-18 用户指令）+ 复制体
  退役（同日及 2026-12-03 检视裁决）**：现存 NEON 孪生 5 件
  （`memcpy_l3_cache_size_neon`、`llc_{randomized,uniform}_load_neon`、
  `llcstress_ddr_256m_neon`、`l3_execute_neon`）+ FP64 孪生 10 件
  （`l3_execute_neon_fp64`、`llcstress_ddr_512m_neon_fp64`、
  `l3_total_fill_neon_fp64`、`llc_{randomized,uniform}_load_neon_fp64`、
  `memcpy_l3_cache_size_neon_fp64` 已由 `l3_total_fill_neon_fp64` 替换、
  `mesh_upi_{avx2_read_L3,avx512_asymm_read_L3,avx2,sse,avx512_asymm}_write_only*`
  的 neon_fp64 5 件）。标量 ↔ NEON ↔ FP64 三种数据通路 × 读/写/复制/指令
  四路径——30 件全在本目录（adaptive_l3_sdc 另计）

## 八节点 L3/DDR 标定（2026-12-03 SSH 实测）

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

- 256MB DDR 共享窗 > 八节点全部整机 L3 总量；512MB ≈ 最大总量 224MB 的
  2.29 倍；`l3_total_fill_neon_fp64` 按各节点总量（96/128/192/224MB）动态分配。
- 0104 是唯一 SVE1 机型（VL=256），但本目录用例均为 NEON/标量基线，无
  SVE 门控，八个节点全部可原生执行。
- 0104 的 224MB 档由该机 sysfs 实测（`L3_total_bytes=234881024`，
  4×56MB）推导；新二进制未在 0104 实跑。本机 0105 实跑
  `window 100663296 bytes from 4 unique L3 instances` 验证了解析与窗口路径。

## x86-64

本目录新增/改名件只注册在 `tests/cpu/meson.build` 的 aarch64 守卫列表，
x86-64 构建与测试面零变化；mesh 族 x86 仍走 `#else` 干净 SKIP。2026-12-03
三件 ID/语义改造：`llcstress_neon` → `llcstress_ddr_256m_neon`、
`llcstress_neon_fp64` → `llcstress_ddr_512m_neon_fp64`、退役
`memcpy_l3_cache_size_neon_fp64` 并由 `l3_total_fill_neon_fp64` 替换。

## adaptive_l3_sdc —— 本目录的自适应前门（2026-11-18）

`adaptive_l3_sdc.cpp`（第 31 个文件）：把本目录各件的负载模式装进
adaptive_mem_sdc 的运行时底盘（shm 槽位轮转/fork 循环/MODE=combat|test/
VERIFY/COVFILE/ORDER/COMBO，env 前缀 `ADAPTIVE_L3_SDC_`）——**21 组合 =
7 访问模式 × 3 数据通路**（seq/rand/stride-read、write、copy、rmw、fetch
× scalar/NEON/FP64），检出报告带组合标签；引擎层校验与父测试同步
（element-exact，2026-11-18 收口同日传导）。

本机 21 臂锁定标定（600s/臂，掩码 96-189 含 179，2026-11-18）：
**全部零检出！！！**——core-179 触发域在 L1D/转发紧时序，L3 容量域全负
空间；kPriorityOrder 表序恒等即本机序。**其他机器各自标定**：他机 L3 域
组合可能是最快臂（用户实证他机存在 4×ldr+1×str 触发），同法逐臂全扫
后用 `ADAPTIVE_L3_SDC_ORDER` 覆盖轮转序即可。专档：
`docs/20261118/adaptive_l3_sweep21/RESULTS.md`。
