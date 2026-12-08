# CPU 测试源码索引

同一检测机制的标量、NEON 和 FP64 变体放在同一目录。测试 ID 由源码中的 `DECLARE_TEST` 等注册宏提供，可用 `sdcshield --list-tests` 查看当前机器可运行的用例。

| 目录 | 检测对象和测试族 |
| --- | --- |
| [execution/](execution/) | 整数算术与 ARM 优化库、FMA、向量寄存器、指令前端与 JIT |
| [memory/](memory/) | 缓存、内存拷贝、访存模式、互连、转发、访存顺序和地址转换 |
| [synchronization/](synchronization/) | 原子操作、锁和自旋锁 |
| [numerics/](numerics/) | Eigen 的 GEMM、SVD、Jacobi、稀疏矩阵，以及 OpenBLAS、PocketFFT 和 SLEEF |
| [codecs/](codecs/) | CRC、ISA-L igzip、zlib 和 zstd |
| [crypto/](crypto/) | IPsec 组合和 OpenSSL 算法 |
| [platform/](platform/) | IFS、IST、虚拟化和系统级调度、同步诊断 |
| [arm64/](arm64/)、[sve/](sve/) | 由各自 Meson 入口管理的 ISA 套件，涵盖 NEON、SVE、SVE2 和 SME |
| [neon_920/](neon_920/) | NEON 运行清单及其输入覆盖文档 |

在 `memory/` 下，按以下位置查找常见的测试族。

| 位置 | 测试族 |
| --- | --- |
| [cache/l2/](memory/cache/l2/)、[cache/llc/](memory/cache/llc/)、[cache/stress/](memory/cache/stress/) | L2 驻留、末级缓存扫描、缓存一致性与冲刷压力 |
| [copy/](memory/copy/)、[fmov/](memory/fmov/) | memcpy、MPSC 拷贝及其默认策略配置、FMOV 搬运链 |
| [access/](memory/access/)、[gather/](memory/gather/)、[load_port/](memory/load_port/) | 访存模式、离散向量访存、加载端口 |
| [rotation/](memory/rotation/)、[adaptive/](memory/adaptive/) | NEON 轮转与 LDR 探针、自适应内存压测 |
| [forwarding/](memory/forwarding/)、[ordering/](memory/ordering/) | 存储转发及消歧、屏障与写入可见性 |
| [interconnect/](memory/interconnect/)、[mmu/](memory/mmu/)、[byte_swap/](memory/byte_swap/) | 跨核互连、地址转换、加载与字节交换变体 |
| [common/](memory/common/) | 跨访存测试族共享的探针头文件 |

新增用例时，优先沿用同族目录，并在 [Meson 入口](meson.build) 或该族现有的 `meson.build` 中显式登记源文件。按指令集、依赖和向量长度选择相应的构建目标。用例名、质量级和硬件筛选由框架读取。

逐文件历史路径可通过 Git 的重命名记录查询。日常运行可继续使用已有的用例 ID 和 [NEON 运行清单](neon_920/test_ids.txt)。
