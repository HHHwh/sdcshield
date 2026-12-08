# vmcore_repro 五项用例的误报、漏报与修复方案

审查版本为 `ce7893d3`，五项用例由 `b58a173c` 引入。本文中的源码行号对应审查版本。实验覆盖正常框架入口与临时插桩副本。修复前影响最大的两项是共用的 qspinlock 超时判定，以及内核用例无声跳过的迁移压力路径。两类问题都会改变现场对一条红灯或绿灯的解释。

## 修复与复验结果

本节记录修复后的行为。下文“本机证据”与源码行号保留审查基线的结果，便于复现前后差异。

| 路径 | 修复后的可观察结果 |
|---|---|
| LSE、LL/SC | 迟释放实验中，两臂都成功完成交接。把 MCS 交棒字从 1 改成 3，两臂均报 `CORRUPT_MCS_BATON`。tail_loss 自检分阶段建立四名参与者的队列，unlock_loss 仍产生预期签名。无注入的长时间无进展会记录等待阶段与锁字，幽灵锁疑似签名需结合调度证据归因。 |
| 模拟 rq | 错层绑定触发 `SE_BAD_CFSRQ_PTR`。非槽位指针、越界队头、退出前排队任务丢 on_rq 都在对应结构检查处被捕获。临时错读 curr 在锁内恢复时仍会报告两次观察值。一个线程也能实际走到一层、两层父链。 |
| CFS | 原始反例中的非法颜色触发 `RB_NODE_ID_OR_COLOR`；越过祖先的键、跳过 vruntime 自增、退出前破坏链表尾分别触发 `RB_BST_ANCESTOR_ORDER`、`CFS_VRUNTIME_MISMATCH`、`CFS_LIST_HALF_UPDATE`。 |
| 内核压力 | 分片丢增量即使保有自洽的 checksum 也在 join 后与独立提交数对账失败。eventfd 的事件与读回值、procfs 自身样本均有检查。原单批次 stall 反例报 `SELFTEST_INCOMPLETE`。选 CPU 4、52，启用 `--thread-ratio=.5`，单个 worker 在两个选定设备间发起并完成 544 次迁移，getcpu 实测 544 次跨节点，strace 确认交替绑核并恢复原掩码。 |

五项用例各跑 1、2、4 线程各 1s，并在八核跨节点各跑 8s，20 个目标结果均为 PASS。原有 15 个注入组合均得到对应签名，`zstd19 -t 2s -n 1` 和随跑的 mce_check 通过。五个目标翻译单元另以 ASan/UBSan 插桩，在四核跨节点各跑 250ms 通过。跨节点用 `--no-slicing` 保证目标 CPU 位于同一测试 slice；工作线程恢复原 affinity。可在本机选出的节点上复查覆盖计数：

```sh
builddir/sdcshield --quality=-1 --full-log --no-slicing --cpuset=0,48 \
  -e kernel_sched_qspin_repro -t 2s -o /tmp/kernel-repro.yaml
```

### 操作吞吐的变化

CPU 0–3，同一 NUMA 节点，每次 700ms，每个版本三轮，交替顺序，取各轮实际运行毫秒数归一化后的中位数。基线仅在 cleanup 中输出原有操作计数。频率、电压与后台负载未固定。两种锁按完成的临界区计数，其余按各自已有的操作定义计数。

| 用例 | 修复前（百万操作/秒） | 修复后（百万操作/秒） |
|---|---:|---:|
| qspinlock_lse_coherence | 3.72 | 3.62 |
| qspinlock_llsc_coherence | 4.91 | 3.75 |
| sched_rq_curr_coherence | 15.52 | 14.41 |
| cfs_rbtree_list_coherence | 2.06 | 1.99 |
| kernel_sched_qspin_repro | 1.23 | 0.39 |

内核用例现在实际迁移且核验回读，每轮执行的工作发生变化；模拟 rq 也新增了原本不会执行的父链遍历。若比较现场两版的暴露量，应同时记录时长、线程、交棒/迁移/实体操作数以及频压条件。上述数据用于核对激发路径和校验开销，检出率仍需病核与对照核运行评估。

## 五项用例测到了什么

| 用例 | 激发方式 | 可以直接观测的结果 |
|---|---|---|
| qspinlock_lse_coherence | 32 位 CAS、16 位 tail 交换、8 位解锁和 MCS 交棒，LSE 臂使用 CASAL/SWPALH | 单线程检查子字写后整个锁字的精确值。并发时检查互斥、epoch、全局与各线程操作数，并在收尾核对静止锁字及 canary |
| qspinlock_llsc_coherence | 同一协议，CAS 和交换改用独占加载/条件存储循环 | 与 LSE 臂共享判据，可比较两种指令实现的表现。单线程只覆盖子字语义，并发交棒需要多个工作线程 |
| sched_rq_curr_coherence | 模拟任务认领、睡眠、唤醒、换入换出，使用原始指针加载和存储，构造三级调度实体 | 锁内检查 curr、任务状态、计数与实体归属，能识别残留 curr 和 on_rq 丢写。单线程轮转模拟 rq |
| cfs_rbtree_list_coherence | 本地摘除、调整 vruntime、重新插入，同一节点同时挂在红黑树和双链表。迁移时按地址顺序持双锁 | 热路径检查父子链接、黑高、leftmost、链表回链、节点集合与计数，相邻操作之间可捕获结构撕裂 |
| kernel_sched_qspin_repro | BETA。调用真实 mutex/futex、eventfd/epoll、affinity 和 procfs 接口 | 用户态可观测分片数据错误、部分系统调用结果及线程停顿。真实内核 rq 或 qspinlock 内容没有用户态 golden，内核 WARN、panic 与 vmcore 须另行关联 |

这些负载有定时外循环，针对锁字与指针的整数精确比较可直接反映位差。并发执行允许多种合法状态，对含地址、填充和并发写入的整个结构取一个固定镜像做 memcmp 会引入误报。适合字节级 golden 的对象包括单线程确定的锁字、不可变字段、独立提交账本以及静止后的规范化状态。浮点、NaN、向量 lane 和 VL/SVL 不参与这些判据。

## 本机证据

AArch64 Linux 6.6.0-145.3.23.154.oe2403sp3，CPU 型号标识 0xd01。常规矩阵使用 CPU 0 或 0–3，跨节点实验使用 CPU 0 和 48。未控制电压或固定频率，未使用现场病核。短跑用来判定软件路径，无法据此估算边际缺陷检出率。

| 实验 | 输入与观察 |
|---|---|
| 正常入口，无注入 | 每项各跑 `-n 1`、`-n 4`，每次 `-t 250ms`。10/10 个目标用例结果 PASS，随跑的 mce_check 也通过 |
| 正常入口，内置注入 | 四线程，关闭失败重试。两种锁的 magic、unlock_loss、tail_loss 分别得到 MAGIC_CORRUPTED、GHOST_LOCK_CONFIRMED、ORPHAN_MCS_WAITER。rq 的 curr_loss、magic、se_off_rq 得到残留 curr、坏指针、SE_NOT_ON_RQ。CFS 的 rb_loss、list_half、cross_rq_link、magic 均得到相应结构错误。内核 data、stall 得到分片损坏和同伴停顿。合计 15/15 个预期失败；普通注入用 300ms，unlock_loss 和 stall 用 3100ms、stall_ms=500 |
| 正常入口，缩短循环 | 内核 stall 自检，两个线程，时长 3s、阈值 500ms，加 `--max-test-loop-count=1`。目标用例实际运行 4.103ms，结果 PASS。注入线程可提前结束等待，cleanup 未要求观测到 stall |
| 正常入口，跨节点 | `--cpuset=0,48` 选中了 NUMA 0、2，结果 PASS。strace 显示控制线程设置了 [0 48]，初始化线程读回 [0]；两个 worker 起始分别固定在 [0]、[48]，末尾各恢复一次原掩码。负载内部跨 CPU 的 sched_setaffinity 调用为 0 |
| 临时插桩，只控制锁交接时序 | 两线程，stall_ms=500，首位持锁者等到 pending 等待者开始确认，再走原释放路径。两指令臂均在 1.500s 报 LOCK_STALL；原始锁字同为 0x00040100，locked=0、pending=1、epoch=1、active_cs=0。实验没有制造坏锁字 |
| 临时插桩，错层指针 | 将每次绑定的叶实体从本 rq 的 cfs[2] 改为 cfs[1]，其余绑定、热校验和收尾照常运行。四线程 250ms，PASS |
| 临时插桩，非法颜色 | 初始化完成后给红叶翻一位，将颜色 0 改成 2，直接调用原结构校验器。日志为 `validator accepted leaf color 2, idx=7`。校验返回后恢复颜色，继续运行通过。本实验只证明该次完整检查漏检 |
| 临时插桩，丢失分片更新 | 每个 worker 首次提交时跳过 seq 自增，继续用实际 seq 生成 checksum，操作仍计入 worker 完成数。四线程 250ms，PASS |

三类数据变异与时序控制在 /tmp 的独立源码副本中编译，使用仓库编译参数和同一框架。正常入口测试未包含变异。自检假通过可以直接复查：

```sh
builddir/sdcshield --quality=-1 -e kernel_sched_qspin_repro -n 2 -t 3s \
  --max-test-loop-count=1 --retest-on-failure=0 \
  -O kernel_sched_qspin_repro.selftest=stall \
  -O kernel_sched_qspin_repro.stall_ms=500
```

## 根因、修复与验收

### 1. 两种 qspinlock 的确认循环阻塞了正常进度（优先级最高）

[qspinlock_coherence_common.h](../../tests/cpu/platform/vmcore_repro/qspinlock_coherence_common.h) 第 314–351、389–409、807–831 行。持锁者在临界区增加 epoch，释放锁时只清 locked 字节。pending 等待者本应在这个字节变为零时接手。一旦进入一秒确认窗，它只看 epoch；即使持锁者已经释放，只有它接手后才能产生的下一次 epoch 仍不会出现。这解释了两臂实验中锁已释放却报超时的原始锁字。

- 在确认期间复查当前阶段的实际等待条件。pending 看 locked，队头看 locked/pending，MCS waiter 看本节点交棒；条件满足立即回原状态机。监控读写采用一致的原子访问方式。保留当次锁字、阶段、epoch 和前后两次观测。
- 两个相邻的时序问题来自静态分析。第 429 行在发布队尾之前读取 arrival_epoch；此时被抢占即可积累任意历史进度，后继入队造成 tail 变化又是正常现象，第 476–492 行可据此误报孤儿。第 556 行等待 next 使用整次获锁的起点，允许先前排队消耗掉后继发布 next 的全部期限。应以实际入队后的进度与本阶段的起点判定，不能仅依据墙钟间隔将停顿归因为写丢失。
- 保留真实锁死的监测。分别控制持锁者正常迟释放、后继换尾后迟发布 next、等待者发布 tail 前被抢占，要求恢复后持续获得锁。再跑现有 unlock_loss 和 tail_loss，核对确切签名。只增大 stall_ms 会移动误报窗口。

### 2. qspinlock 的非法值和自检触发需要单独核对

同一头文件第 382–412、420–467、552–568、852–888 行。node->locked 合法值只有 0 和 1，把已交棒的 1 翻为 3 仍会通过“非零”检查。静止锁字若只有 0x02，fast CAS 和期望值为 1 的 pending CAS 都会失败，反复重试绕开内部故障转储。读出的非空 next 在写入 next->locked 前也缺少合法节点槽位检查。

建议单次加载后验证精确取值和实际使用的 tail/节点槽位，非法值在首次观察时保全原字。自检分别记录“注入已发生”和“预期签名已观测”；tail_loss 的四线程门槛只提供排队机会，收尾没有检查 inject_armed。在两臂分别注入非法 locked/交棒值，并构造必定入队和完全串行的自检对照，要求区分检出、未触发和触发后漏检。

### 3. 模拟 rq 的层级别名、零遍历与收尾盲区

[sched_rq_curr_coherence.cpp](../../tests/cpu/platform/vmcore_repro/sched_rq_curr_coherence.cpp) 第 246–337、438–458、555–605、738–767 行。所有任务绑定同一 rq 内的同一套 cfs。健康负载中，两任务一比较叶指针就相等，find_matching_se 的父链上行次数为零。检查只要求指针落在范围内、magic 和 owner 正确，实验中的错层别名满足全部检查。最后一次入队后若带有错误的 se->on_rq，退出时也可能再无热检查机会，cleanup 只看 curr 的部分字段和计数。

- 分别验证每层精确目标、level/depth、父子关系与末级空指针。增加同 rq 不同叶组、共享中层或仅共享根的布局。记录实际走过 0、1、2 层的次数；一个线程模式也要安排两个非 idle 实体共存，再调用匹配路径。
- join 后逐槽核对 curr、活动队列、睡眠/认领状态和唯一归属。先验 head、tail、count 与精确对象起点，再访问成员。当前第 456 行把已判坏的 next 传给会读其字段的 dump，第 758 行在错误消息中再次解引用可疑 cur；应优先保留原指针与队列槽位。
- 验收用同 rq 错层、末次入队后破坏实体、非对象起点和环索引越界。分别要求结构化首错及无二次崩溃。正常切换先清 on_cpu 再 release claimed，且首次读到旧 curr 会在锁内复核；这段释放顺序本身没有给出健康误报反例。

### 4. CFS 树的局部正确不足以证明全局顺序

[cfs_rbtree_list_coherence.cpp](../../tests/cpu/platform/vmcore_repro/cfs_rbtree_list_coherence.cpp) 第 645–750、810–829、1098–1130 行。检查器会确认根为黑、红红冲突和各叶黑高，却没有要求每个非根节点的颜色只能为 0/1。另一个静态反例是根键 10，左子键 5，其右孩子的键从 8 变到 11。两条直接父子边仍有序，整树的最小值也可保持不变，但 11 已越过祖先 10。用与左子树形状相同的右子树即可同时保持黑高。node_id 仅作排序平局裁决，其不可变值也没有和池内索引对账。cleanup 检查总数和根的空性，没有再次遍历最后的树和链表。

建议热验证明确拒绝非法颜色，以中序严格递增或祖先上下界验证完整的 (vruntime,node_id) 顺序；用物理槽位重建 node_id。join 后逐 rq 复用无副作用或独立标记的结构检查，再按全池位图核对每个节点恰好出现一次。对于仍在合法排序区间内的 vruntime 丢更新，要用独立记录的增量做精确比较，结构检查无法单独给出预期数值。验收分别注入非法颜色、越过祖先但不越过父节点的键、保持排序的丢增量，以及最后一轮校验后的断链。

### 5. 内核用例的跨 NUMA 路径、数据对账与停顿归因

[框架入口](../../framework/sandstone_run.cpp) 第 1483–1491、1580 行；[kernel_sched_qspin_repro.cpp](../../tests/cpu/platform/vmcore_repro/kernel_sched_qspin_repro.cpp) 第 192–210、246–277、357–366、388–435、437–523、529–560 行。

- 用当前测试 slice 选中的逻辑 CPU 和实际 NUMA 节点构造候选集。从不同节点选目的 CPU，分别记录请求数、成功次数和执行 CPU 观测到的跨节点次数。双节点验证要求观测到实际迁移；只有一个可选 CPU 时仍可运行本地 futex 等路径，应明确披露迁移覆盖为零。
- 分片 checksum 与 seq 来自同一次更新，旧的合法二元组也能通过检查。另存每个 worker 对每个 shard 的成功提交数，收尾逐 shard 与 seq 精确比较，保留现有热校验。要求丢一次更新、重放旧二元组都能被定位到具体 shard。
- 每线程独占 eventfd，但成功写后没有检查 epoll 返回的事件标志、fd、读出长度或值；procfs 的 open/read 失败也能使有效样本长期为零。补全 EINTR 重试和写入/读出协议，对 peer 正常退出的竞争单列；记录成功样本数，并优先使用本线程作为稳定的 procfs 对照。资源不足、权限错误或没有有效样本应独立标识。
- 心跳按 64 次操作更新。调度饥饿、进程暂停和慢系统调用都可产生同样的墙钟间隔；peer 的 ops 在失败时还被并发非原子读取。分别记录工作阶段、原子进度快照、观察者自身停顿与复核结果。保留“无进展”报告和外部内核证据的关联。自检若被时长或循环预算截断，必须输出未完成原因；验收包含正常 stall 注入及本报告的单批次反例。

## 建议的合入顺序

1. 先分开提交 qspinlock 等待判定修复、内核迁移候选集修复、以及自检完成性修复。门槛分别为合法交接可恢复、双 NUMA 节点实测迁移非零、未完成注入不能报通过。
2. 再按用例分别提交 rq 精确层级与退出审计、CFS 完整树序与颜色、内核逐分片对账、锁字/交棒非法值诊断。每个独立修复保留一个此前可通过的最小坏例和一个正常对照；故障模型不同的修复分提交。
3. 最后评估激发强度与可重放性。三个使用 xorshift 的用例当前按 worker 编号硬编码起始状态，框架 -s 不改变这批输入。以框架 RNG 派生 worker 流并记录 seed、实际逻辑 CPU、NUMA、操作/迁移/各等待阶段计数；相同种子可复用输入，并发交错仍需阶段记录。对比修改前后的单位时间交棒数、迁移数和实体操作数，避免新增校验稀释压力。
4. 修复后在 1、2、4 线程及跨节点长跑中分别核对阴性和阳性，继续运行原有 15 个注入组合，并保留首错及位差。现场病核与对照核需在相同线程、频率、电压与时长条件下比较，再关联内核日志或 vmcore。本次没有健康群体误报率、现场检出率或历史事故根因的统计证据。

## 病核实机评估（2026-12-04 晚，收尾项执行记录）

在 0102 病机本机执行（Kunpeng-920，192 核，CPU179 为病核，kernel 6.6.0-145，与本机开发为同一台）。上机须知：该机装有 `cpu179-keep-offline.timer`，每 60 秒强制 179 离线；在 179 上做复现实验须先 `systemctl stop cpu179-keep-offline.timer`，结束后下线并重启定时器（服务描述自述的正规流程）。

- 二进制：独立 worktree（detached c18419e8）全新构建，冒烟五件 + zstd19 全绿后才上机，避开当日并行会话对主 builddir 的重建。
- 匹配对比：病核臂 `--cpuset=176,177,178,179`（含 179，NUMA7/socket4）对照臂 `--cpuset=168,169,170,171`（同 socket 同 NUMA，远离 179），同 `-n 4`、同 `-t 8s`、同 seed（`-s LCG:1790204`）；kernel 件用跨节点迁移对 `52,179` vs `52,171`。五件两臂 10/10 PASS，无首错、无位差、无假阳。
- 病核臂 60s 加压：五件 5/5 PASS。
- 内核关联：179 在线约 7 分钟窗口内，`journalctl -k` 仅新增其热插拔上线消息，无 newidle_balance/find_busiest_group/panic/MCE 签名；kdump 存量 50，零新增；无复位。历史签名仍止于 11-26 复位对。
- 复原：179 恢复离线，timer=active，机器原状；运行明细与 16 份 yaml 留存于 `~/sdcshield-vmcrepro-wt/field-results/`。
- 诚实边界：8s/60s 短暴露只构成"病核上无健康误报 + 短窗未复现"的阴性证据，不给出检出率；检出率与激发强度评估需后续在病核臂与对照臂上以相同线程、频率、电压与时长跑更长战役。

