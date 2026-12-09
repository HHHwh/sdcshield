# CPU 测试源码索引

用例按主要靶点或工作负载归档。同一机制的标量、NEON、SVE 等实现放在同一族下。一个用例可以覆盖多个单元，例如存储转发探针也会给地址生成单元施压。查找时以首要检测机制为入口。

## 微架构靶点

| 单元或机制 | 源码目录与测试族 |
| --- | --- |
| 取指、分支预测和指令缓存 | [execution/frontend/](execution/frontend/) 的分支目标和指令前端探针 |
| 乱序与依赖链 | [execution/ooo/](execution/ooo/) 的寄存器、ALU 与访存依赖链 |
| 整数执行单元 | [execution/integer/](execution/integer/) 的进位、整数算术、位操作与高翻转操作数 |
| 浮点与向量执行 | [execution/fma/](execution/fma/) 的 FMA、浮点依赖链和特殊值，[execution/floating_point/](execution/floating_point/) 的 FPCR 和转换，[execution/matrix/](execution/matrix/) 的 FMMLA、FMOPA 和 ZA，[execution/vector/](execution/vector/) 的谓词、寄存器和 lane 操作 |
| 加载、存储与地址转换 | [memory/forwarding/](memory/forwarding/) 的 AGU、消歧与存储转发，[memory/load_port/](memory/load_port/) 的加载端口，[memory/mmu/](memory/mmu/) 的 TLB，[memory/gather/](memory/gather/) 的离散访存 |
| 访存数据路径 | [memory/access/](memory/access/) 的步长和非暂存访问，[memory/rotation/](memory/rotation/) 的轮转 LDR，[memory/byte_swap/](memory/byte_swap/) 的 MOVBE/REV，[memory/fmov/](memory/fmov/) 的寄存器与内存搬运链 |
| 缓存和跨核互连 | [memory/cache/](memory/cache/) 的 L2、LLC 和缓存维护，[memory/interconnect/](memory/interconnect/) 的跨核、跨集群数据交换 |
| 访存顺序和同步 | [memory/ordering/](memory/ordering/) 的屏障与写入可见性，[synchronization/](synchronization/) 的原子操作、锁和自旋锁 |
| JIT 指令流 | [execution/jit/](execution/jit/) 生成寄存器重命名、部分存储转发与向量高位清零序列 |
| 密码指令 | [crypto/instructions/](crypto/instructions/) 的 ARM AES 数据通路 |

## 工作负载

| 功能 | 源码目录 |
| --- | --- |
| 数值计算 | [numerics/](numerics/) 下的 Eigen、OpenBLAS、ACL、GMP、PocketFFT、SLEEF、Arm Optimized Routines、compiler-rt 和 stencil |
| 数据拷贝与自适应访存 | [memory/copy/](memory/copy/) 的 memcpy 与 MPSC 策略，[memory/adaptive/](memory/adaptive/) 的运行时足迹和组合访存 |
| 压缩与校验 | [codecs/](codecs/) 下的 CRC、ISA-L igzip、zlib 和 zstd |
| 密码负载 | [crypto/ipsec/](crypto/ipsec/) 按密码模式归组，[crypto/openssl/](crypto/openssl/) 按算法归组 |
| 系统与平台 | [platform/](platform/) 下的 IFS、IST、虚拟化、调度、上下文切换、电压瞬态及内核诊断 |

带 SVD 数据规模的 FMLA 和 gather 探针归各自的指令族，Eigen SVD 矩阵求解归 [numerics/eigen/](numerics/eigen/)。

## 构建与运行

[主 Meson 文件](meson.build)登记通用源。ARM64、SVE 和 ARM 数值库的编译规则分别在 [build/arm64/](build/arm64/)、[build/sve/](build/sve/) 和 [build/arm_integer/](build/arm_integer/)。新增用例选择对应的测试族，再按 ISA、VL 和依赖将源文件显式登记到相应目标。

测试 ID 由 `DECLARE_TEST` 等注册项提供。用 `sdcshield --list-tests` 查看当前机器可用的测试，用 `-e <id>` 选取单项。
