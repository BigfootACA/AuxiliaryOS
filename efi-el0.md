# EFI EL0/EL1 与 kexec 实现计划

更新日期：2026-10-11。

状态：原生 EL0 EFI、HelloWorld、FDT/SMBIOS、全机 GetMemoryMap、管理接口、易失变量和基础事件已通过 KVM。
当前优先让未修改的 Linux EFI stub 和 Windows ARM64 加载链完成整机启动；先实现必要的 kexec/EBS、独立 RS 和 ACPI。
EL1 执行、virt 和其他非启动必需的扩展补全安排在第五阶段；下列阶段验收仍按实际能力分别记录。
本文记录已确认需求、实施路线和待讨论的架构问题；不得将建议或未验证方案写成已完成能力。

## 1. 已确认需求与决策

- 仅支持 ARM64 原生 EFI 可执行文件。
- 支持多个独立 EFI Runtime，创建默认 Runtime；同一 Runtime 的镜像及线程共享页表。
- 初始 EFI 地址布局使用 `VA=真实 PA`；完整物理内存图不等于允许访问全机内存。
- 支持多线程、并发镜像、自有线程扩展协议及 PI MP Services。
- 支持完整 DXE 服务环境，包括驱动绑定、协议通知、FV、DEPEX 和 DXE 调度。
- 每个 Runtime 从统一模板创建可写 BS/RS/ST，允许 EFI 程序动态替换表项。
- 内核提供的 EFI 函数通过 stub 进入内核处理；EFI 自行安装的协议函数和 patch 函数在所属执行域执行。
- 虚拟化引擎可用时默认使用 EL1，支持配置选择 EL1 或 EL0；无可用引擎时使用 EL0。
- 同时支持交出整机控制权和保留宿主的虚拟机启动方式。
- 实现 ExitBootServices 时同步建设类似 Linux kexec 的通用内核加载和交接机制。
- `handoff=kexec` 在成功 EBS 内自动清理宿主，关闭非 BSP 核心、停止所有进程、停止 DMA、禁用中断并关闭 MMU，随后返回 EFI 续执行点。
- 交接后 EFI 获得 EL1；若宿主拥有 EL2，则归还 EL2，EFI 在 EL2 续执行，不保留本内核的 EL2 监控层。Gunyah 环境始终只交还 EL1。
- 交接后仅 RTC 和变量的 Set 调用只读；RS 表本体仍可写，SetVirtualAddressMap/ConvertPointer、ResetSystem 和其他调用不受该限制。
- Runtime 内任何 App/DXE 都有权发起整机交接，默认 Runtime 也不例外；仍须满足 EBS 的标准参数和状态检查。
- 虚拟化属于独立 `virt` 子系统，提供 Linux KVM API 和 nVHE、VHE、Gunyah 引擎；EFI Runtime 只是它的调用者。
- Gunyah 同时支持 Qualcomm 下游私有接口及主线投稿接口，通过独立 ABI 适配器接入公共 virt 核心。
- DroidVM crosvm 的 `ProtectedPseudoUnprotected`（伪非保护模式）是必需参考和独立验收项，不能以普通非保护模式替代。
- kexec 是可独立启动 Linux 的通用框架，提供 Linux 兼容的加载/执行接口；EFI EBS 是其另一个调用路径。
- NV 变量按 Runtime 独立持久化。故障重建保留 NV 变量，清除易失状态，不自动重跑致错镜像。
- 普通 ResetSystem 默认终止并重建所属 Runtime；显式整机模式和客户机模式分别作用于整机、客户机。
- 已挂载范围禁止原始块写入，SFS 按挂载权限写入；卸载并独占后允许原始写盘。
- 第四阶段先在 QEMU 验收 Windows ARM64 到 WinPE 命令行，再另立实机适配验收。
- 交接后的 GetTime 使用 RTC 时间快照加持续时间计数器（如 CNTVCT），不依赖旧内核 RTC 驱动。
- 允许独立 ACPI 描述提供者覆盖未绑定驱动、probe 未成功或仅有 DT 描述的设备，不要求先完成设备驱动适配。
- 自动继承已有 FDT、SMBIOS 配置表，每个 Runtime 直接复制并修正所需内部地址；不使用 CoW，保持真实物理恒等映射。
- 不存在有效 SMBIOS 时自动生成基础表；SMBIOS 和 FDT 继承/生成通过独立配置表提供者完成。
- 尽可能实现 UEFI 标准协议，按协议族建立覆盖矩阵和验收，不将支持范围固定为四个启动器的最小需求。
- 默认物理内存分类：内核可执行为 BootServicesCode、内核不可执行为 BootServicesData、用户可执行为 LoaderCode、用户不可执行为 LoaderData。
- FreePool/FreePages 必须校验对应 AllocatePool/AllocatePages 的分配来源，不能释放仅因出现在内存图或地址空间中的内存。
- HII 的剩余补全安排在第五阶段查缺补漏；保留已验证的基础协议。
- 最新优先级：前四阶段集中完成 Linux/Windows 整机启动。EFI 在交接前先使用现有 EL0 路径；EL1 执行和整个 virt 子系统移到第五阶段。
- 完整 DXE/FV2、线程扩展/MP Services、扩展协议及完整启动器兼容性等非启动必需能力也移到第五阶段；只将实际加载链证明必需的缺口提前。
- 第五阶段保留所有原需求，不缩减最终兼容范围。已验证功能继续保留，新增非必需草稿单独备份，不纳入当前构建。

建议配置为两个独立维度：`execution=el0|el1` 与 `handoff=kexec|vm`。
显式选择不支持的执行级别必须返回错误，不能悄悄切换。交接后端在创建 Runtime 时确定，EBS 后不可切换。
第五阶段之前使用现有 EL0 执行与整机 `handoff=kexec`；这不改变 EBS 成功后交还 EL1/EL2 的要求，也不依赖新增 virt 引擎。
未指定 execution 时按引擎实际可用性选择，不仅检查 CPU 特性位或编译选项；默认选择结果应可查询。
虚拟化增加 `engine=nvhe|vhe|gunyah`。可用引擎决定未指定 execution 时默认选择 EL1，用户可显式选择 EL0；引擎不覆盖 Runtime 的交接方式。
`handoff=vm` 的 EBS 仅退出客户 EFI Boot Services，不清理宿主；整机交接权限不被取消，但须显式选择整机路径。

## 2. 当前代码基础和参考来源

- 本内核已有 `EXEC_EFI` 类型、exec handler 注册机制及共享 `mm_struct` 的线程创建机制。
- 原先 `user_task_entry` 和 `task_execve` 直接调用 ELF 加载器；现已接入执行格式分派及统一加载结果，保留 ELF 入口参数和 auxv。
- `kernel/uefi/runtime` 当前主要用于访问启动固件，不等于本文的多 EFI 执行域；新增对象避免与 `efi_rt` 混用。
- 现有 ARM64 EL2 monitor、调用门和跳转接口可供复用，但不能据此认定已经具有完整 VHE 宿主及客户 vCPU 后端。
- 当前 EFI 头文件声明版本较旧；ABI、表布局、协议版本必须逐项与目标规范核对，不能只提升 revision 常量。
- `/home/bigfoot/efi-wrapper`：优先复用 PE 加载、DevicePath、服务、协议、ARM64 指令解码和 MMU walker。
  其全局 current context、单执行线程物理映射注册表以及 Linux signal/mmap 后端需要改造。
- `/home/bigfoot/code/edk2`：UEFI/PI 接口、DXE 语义、标准库、测试应用和 HelloWorld 参考。
- `/home/bigfoot/code/edk2/DynamicTablesPkg`：采用 Configuration Manager 对象库、Table Generator 和 AML 构建器的分层思想，
  重点参考 SPCR、DBG2、PCIe SSDT、IORT 生成与 token 引用解析。按需要适配库，不要求内核驱动依赖 EDK II DXE 环境。
- `/home/bigfoot/code/embloader`：链式加载和实际应用兼容性测试。
- Windows ARM64 参考文件树使用 `/home/bigfoot/efi-wrapper/bootmgr-arm64`：包含实际 `bootmgfw.efi`、BCD、`winload.efi`、内核和注册表，内核版本为 `10.0.28000.2269`。
  `/home/bigfoot/efi-wrapper/build/boot-blue-fixture-core-26100-20260919` 包含 `10.0.26100.4343` 的既有交接调试样本。
  两者保持只读；后续测试介质使用独立副本。现有菜单/蓝屏记录不等于本内核已经启动 Windows，也不证明源树已有匹配 QEMU 的完整启动盘驱动。
- `/mnt/iot-premium-high-2026-le-spf-1-0_amss_standard_oem_apqgps/BOOT.MXF.2.5.1/boot_images/boot/QcomPkg/Drivers/AcpiTablesDxe`：
  参考其 DT 遍历、AML 构建、通用表生成和平台描述，分离通用生成器与 Qualcomm/具体板型代码。
- 复制前核对许可证，保留版权、来源版本和必要声明。
- Gunyah 参考：https://github.com/quic/gunyah-hypervisor 。
- VMM/Gunyah 客户端参考：https://github.com/Droid-VM/crosvm 。
  已针对 `droidvm` 分支核对 ProtectionType、Gunyah 后端和 shim ABI；关注 `ProtectedPseudoUnprotected`，不能预先假定 Linux ioctl 后端可直接用于本内核。
- 本地 Gunyah 内核参考：`/mnt/q87-kernel-platform/kernel_platform/msm-kernel/drivers/virt/gunyah`。
  这是下游内核/私有 Gunyah 参考；已检查 Makefile、gunyah_vcpu.c、vm_mgr.c 和 vm_mgr_mem.c，不把它等同于主线投稿 ABI。
- 主线 Gunyah 投稿参考：`/mnt/linux/linux-arm-msm-inbox-0` 与 `/mnt/linux/linux-arm-msm-inbox-1`。
  通过 Git subject/Message-ID 定位邮件，不扫描整个宿主目录；已在 inbox-0 定位 v17/35 系列封面 `89d132ecea`，
  Message-ID 为 `20240222-gunyah-v17-0-1e9da6763d38@quicinc.com`，并核对 vCPU 和 guestmem 绑定补丁。
  此处“主线版本”指主线投稿代码，不在未核对合并状态时声称已进入 Linux 主线；实现锁定一致的系列和依赖，不混拼版本。
- Linux KVM/kexec UAPI 直接参考 `/mnt/linux-mainline/include/uapi/linux/kvm.h`、ARM64 KVM UAPI 和 kexec 头文件/架构实现。
- TRM MCP 已索引 UEFI 2.11、ACPI 6.6、Arm A-profile DDI0487M.c 等手册；按条款先搜索再读取，记录文档 ID、章节和页码。
  已核对 UEFI 2.11 §4.6（PDF 页 182–188）配置表地址/DTB 规则及 §7.2.2（PDF 页 240）FreePages 来源要求。

## 3. 执行域和服务架构

### 3.1 Runtime 与镜像生命周期

每个 Runtime 持有地址空间、物理页归属、镜像、线程、协议数据库、事件、变量库和设备引用。
通过 initcall 创建默认 Runtime，提供 `efi` 管理命令用于创建、列举、销毁和指定域执行。
直接执行 `.efi` 默认加入默认 Runtime；父进程等待和退出状态的具体 ABI 见待讨论项。

加载支持 ARM64 PE32+ EFI Application、Boot Service Driver、Runtime Driver，FV 路径支持 TE。
实现边界检查、重定位、节属性、入口 ABI、LoadedImage、UTF-16 LoadOptions、父子镜像关系、
LoadImage/StartImage/Exit/UnloadImage。应用返回结束该次执行；驱动成功返回后驻留至合法卸载或域销毁。

### 3.2 EL0 和 EL1

- EL0：SVC stub 进入内核，按架构语义模拟必要特权指令和翻译状态。
- EL1：HVC stub 产生服务退出，由引擎路由到宿主服务分派；VHE 直接进入 EL2 内核，nVHE 经 EL2 monitor 返回 EL1 宿主。
  Gunyah 使用其实际支持的退出/共享内存通信机制，不假定自定义 HVC 会直接到达本内核。
  各引擎共用参数校验和服务实现；VHE 后端负责 E2H/TGE、EL12 别名和异常路由。
- EL1 使用 Stage-2 隔离，初始授权 RAM 使用 `VA=IPA=PA`。修改 TTBR 或关闭 Stage-1 后仍不得越权。
- 每个执行线程保存独立寄存器、模拟/客户 CPU 状态；共享页表和映射改变协调其他线程及 TLB。
- 安全的 EL1 指令可直接执行；影响宿主的中断、定时器、PSCI、设备和 DMA 操作仍受控。
- 未知指令和无法安全表达的地址转换不能当作成功的空操作；产生明确故障诊断。
- 提供宿主抢占和外部终止机制；可选 watchdog 处理 EFI 自有异常处理器形成的死循环。

### 3.2.1 独立 virt 子系统与三种引擎

公共核心放在 `kernel/virt`、公共接口放在 `include/kernel/virt`，核心/引擎不包含 EFI Runtime 类型、EFI_STATUS、协议 GUID 或 EFI 服务号。
依赖方向为 EFI/VMM → virt 公共 API → 引擎；virt 不调用或包含 EFI 实现，支持与 EFI 完全无关的 Linux 客户机。
EFI 启动、服务调用和 EBS 通过 EFI 侧适配器组合公共 API；上层设备模拟可由 VMM 实现，不强制放入内核。
统一抽象 VM 创建/销毁、内存授权/回收、vCPU 状态/运行/退出、IRQ/定时器和通用设备资源。
引擎能力显式上报；不支持的能力返回错误，不能只通过 CPU 版本决定可用性。

| 引擎 | 宿主与 hypervisor 布局 | 实现边界 |
| --- | --- | --- |
| ARMv8.0-A nVHE | 内核 EL1，小型 hypervisor EL2 | 隔离 EL2 地址空间及调用门，Stage-2、vCPU 切换、中断和定时器由 EL2 后端管理 |
| ARMv8.1-A VHE | 内核 EL2 | 使用 VHE 别名和宿主/客户切换机制，客户执行 EL1，保留独立 Stage-2 |
| Qualcomm Gunyah | 外部 Gunyah 占有 EL2，内核作为其 VM 运行 | 公共 Gunyah 控制层下分别适配 downstream-private/mainline-proposal，宿主侧不直接写 EL2 |

Gunyah 环境 kexec 仅替换本内核拥有的 VM/执行环境，以 EL1 返回 EFI；不拆除外部 Gunyah，也不干涉其他 VM。
CPU 停止、设备和内存移交仅作用于该环境拥有的资源；相关能力不足时在破坏性清理之前拒绝。
三种引擎提供通用 EL1 执行、资源及退出机制；EFI 侧适配器通过它们完成服务通信，后者未验证时不得标记为 EFI 可用。
同一 Runtime 的 EL0/EL1 选择在启动前固定，在线迁移暂不纳入目标。

下游参考及已核对的主线投稿中存在 vCPU run、VMMIO 读写退出/恢复、page fault、VM 状态退出、RM boot context 和内存共享/转移接口。
已检查的 vCPU 退出循环没有通用的任意 HVC 转发分支；EFI 服务桥优先验证“每 vCPU 请求页 + VMMIO 通知/返回”方案，
在平台验证之前不声明该桥可用。并发请求使用独立槽位、序列号、内存屏障及长度校验；回调返回必须能区分嵌套请求。
Gunyah vCPU run 参考要求宿主调用时保持中断可用，不能将 kexec 最后阶段的关中断规则套用到正常客户运行路径。
启动 context 设置不等于可任意修改运行中 vCPU 的全部寄存器；EFI 应从引擎支持的启动上下文进入，
再由受控 trampoline 建立完整状态，具体寄存器能力作为引擎探测的一部分。

### 3.2.2 Linux KVM API 与 Gunyah ABI

virt 的用户接口提供 `/dev/kvm`，以 Linux `KVM_API_VERSION=12` 的 ioctl 编号、结构布局和错误语义为准。
内核调用者和用户 VMM 使用同一 VM/vCPU/内存核心，不能把 `/dev/kvm` 实现为 EFI 命令的包装。
系统 FD、VM FD、vCPU FD 和 device FD 具有各自生命周期，close、mmap、并发 run、进程退出及信号中断按 Linux 契约处理。

先实现可独立启动 ARM64 Linux 的必需集合：GET_API_VERSION、CHECK_EXTENSION、CREATE_VM、CREATE_VCPU、
GET_VCPU_MMAP_SIZE、SET_USER_MEMORY_REGION、ARM_PREFERRED_TARGET、ARM_VCPU_INIT、GET_REG_LIST、GET/SET_ONE_REG、
RUN 与 `struct kvm_run`、PSCI、虚拟 timer、VGIC device 属性和 IRQ 注入。
随后补齐 IRQFD、IOEVENTFD、只读/dirty 内存槽、guestmemfd/MEMORY_REGION2、设备属性和实际 VMM 需要的扩展。
ARM64 中断控制器按 CREATE_DEVICE/VGIC UAPI 实现，不把其他架构 CREATE_IRQCHIP 语义生搬过来。
需要的 eventfd、文件映射/页 pin、共享 run 页及 poll 能力由通用内核框架补充。

能力报告必须对应实际功能；Gunyah 无法提供的寄存器访问或某种退出不能伪装为 KVM capability。
未知 ioctl 返回正确错误，对已支持调用校验 reserved 字段、对齐、长度及地址溢出；不能自定义同名但不兼容的 KVM ABI。
Gunyah 原生 `/dev/gunyah`/平台接口可作为独立适配层提供，以便兼容 DroidVM 的 Gunyah 后端；不要求私有 Gunyah ABI 冒充 KVM。

两种 Gunyah ABI 各自处理 hypercall 编码、RM RPC、VM 配置、内存 lend/share/donate/accept/reclaim、guestmemfd 和平台 SCM 钩子。
通过可查询的平台/ABI 能力选择，禁止“调用失败后尝试另一个会产生副作用的接口”的猜测式回退。
主线投稿 v17 的 guestmemfd/按需分页与下游版本的内存路径分开适配，共用资源归属及状态机，不能复制两套 EFI 实现。

### 3.2.3 DroidVM 伪非保护模式

`ProtectedPseudoUnprotected` 不等同于普通 Unprotected 或 UnprotectedWithFirmware：
hypervisor 仍按保护 VM 启动，boot shim 区域先 LEND，payload RAM 在 VM_START 后通过运行时 SHARE 提供，
客户 shim 必须自己接受 memparcel，宿主不能代替它 accept；接受成功后按有效客户资源修正 DT 并进入 payload。

适配时保留这一完整握手：统一 shim ABI、magic/version、payload/handoff 地址、parcel 列表、
宿主最后发布 ready、客户逐项接受并回报 status/error、执行权限探测、失败清理和重启。
按平台能力控制 share 的 EXEC 权限和实际可用粒度，不把只可读写的共享内存当作可执行 RAM。
源码还依赖独立 `/dev/gunyah_share` 扩展；该扩展能力需在本内核资源框架内实现/适配，不能只复制 crosvm 配置枚举。
分块、固定页/内存 parcel 上限和宿主仍可访问 payload 的生命周期需计入资源管理，并如实声明这不是内存机密保护模式。
模式不自动作为所有 Gunyah 平台的默认值，按能力和配置选择，但必须单独验收支持它的平台。

### 3.3 表、调用桥及并发

BS/RS/ST、DXE Services 和协议实例使用 Runtime 可访问地址；服务表可写，stub 代码与数据权限分开。
ST 是数据表，没有独立的服务函数集合。所有内核提供的方法通过执行后端传输桥接（SVC/HVC 或 Gunyah 的共享请求/MMIO），保留 EFI ABI、
EFI_STATUS、寄存器/栈参数和可变参数语义，校验指针长度、对象归属和生命周期。

内核内部元数据不信任可写表作为权限来源。支持保存旧指针、安装 hook、调用原 stub 和计算 CRC32。
EFI 提供的函数继续在 EFI 域内执行；内核发起通知、事件和 DriverBinding 调用时使用可嵌套的 upcall/return。
锁不能跨 EFI 回调或长期阻塞 I/O 持有。

采用协议数据库、内存、变量、设备和对象级锁，定义统一锁序和引用生命周期。
服务线程安全不保证第三方驱动自动线程安全；明确 BSP/AP、TPL 和事件通知执行规则。
实现完整 DXE 分派及协议 Open/Close/Install/Reinstall/Uninstall 的引用与独占语义。

### 3.4 故障回收

不可恢复错误统一转入终止流程：拒绝新调用、停止所有线程、撤销回调、取消或排空 I/O、撤销 DMA，
最后释放映射及资源。WARNING 包含 Runtime、镜像、线程、PC、异常原因。
默认 Runtime 重建后使用新代次，旧句柄/回调不能指向重建对象。
物理交接完成后故障由新操作系统处理，不再承诺恢复已退出的宿主。

## 4. 内存、协议与设备

### 4.1 内存

GetMemoryMap 使用真实物理区间，叠加 Runtime 分配、宿主占用、保留区及设备属性。
宿主和其他 Runtime 的已占用内存按真实用途分类，不可标记为本域 ConventionalMemory；为本域预留物理池，
确保声明可用的页面确实可分配。实现 Any/Max/Address 页分配、Pool 分配、失败回滚、
MapKey、描述符尺寸/版本、4 KiB EFI 页语义和 Memory Attributes。
查询本身不改变 MapKey；由 MapKey 覆盖的分配或属性变化必须产生一致更新。

初始恒等映射只覆盖授权范围。EFI 自建页表通过受控影子翻译或 Stage-2 执行；
EL0 模拟 MMU 开关不改变宿主 MMU。GPA/真实 PA/宿主 VA 不得在内部 API 中混淆。

### 4.1.1 物理映射类型

| 实际归属/用途 | EFI Memory Type |
| --- | --- |
| 内核态可执行 | EfiBootServicesCode |
| 内核态不可执行 | EfiBootServicesData |
| 用户态可执行 | EfiLoaderCode |
| 用户态不可执行 | EfiLoaderData |
| 交接后必须执行的 RS/Runtime Driver/独立固件代码 | EfiRuntimeServicesCode |
| 交接后必须保留的 RS 数据 | EfiRuntimeServicesData |
| DTB、可由新 OS 回收的 ACPI/配置表内存 | 按规范使用 EfiACPIReclaimMemory 等对应类型 |
| ACPI NVS、平台保留、安全固件、MMIO、持久内存等 | 按实际用途使用标准类型和属性 |
| 本 Runtime 可以实际分配的空闲物理页 | EfiConventionalMemory |

分类依据物理页的实际归属和有效映射权限，不能只看 kernel 的 direct-map 别名而把所有 RAM 当作内核数据。
用户页虽然有内核直接映射，仍按用户用途归类；代码页的只读数据别名不能把它误改为 Data。
输出以真实物理地址排序、不重叠；跨权限/类型边界拆分，兼容同页多别名和页粒度限制。
无法证明属性一致的页按保守属性表示，不虚报 RO/XP；特殊固件/MMIO 类型不由普通地址类别覆盖。

AllocatePages/AllocatePool 的成功分配使用调用者指定且标准允许的 MemoryType，显式分配记录优先于一般用途推导。
仅在内存图中标记为 Loader/BootServices 不意味着调用者有权访问或释放：映射授权、分配来源和 Memory Type 分开管理。
GetMemoryMap 要叠加内核页/堆分配和用户 VMA/执行权限，不能只输出启动时粗粒度的 MEM_KERNEL/MEM_HEAP 区间。

内存图和 MapKey 关联全局物理用途版本及本域分配版本；若宿主分配确实改变对外描述，也必须使 key 失效。
分配内部元数据和查询缓冲管理不能造成永无止境的查询自变；用预分配快照/分配器元数据和一致性读取解决。
EBS 核对期间冻结会影响当前内存图的修改，并明确通知回调产生变化时的重试语义。

### 4.1.2 Allocate/Free 来源与生命周期

维护内核不可由 EFI patch 修改的分配记录：Runtime/代次、API 来源、物理区间/原始指针、MemoryType 和释放状态。
同一 Runtime 的镜像/线程可按标准共享其分配，但不同 Runtime 不能释放对方对象。

- FreePages 只接受本域由 AllocatePages 成功返回且仍存活的合法页范围，检查对齐、页数、溢出和完整覆盖。
  合法部分页范围释放时更新/拆分分配记录；跨越非分配区、已释放洞或不同来源的请求拒绝。
- FreePool 只接受本域 AllocatePool 返回且仍存活的原始指针，拒绝内部指针、页地址、外域地址和二次释放。
- AllocatePool 的内部 page backing 不属于调用者 AllocatePages 分配，不能绕过 Pool 对其 FreePages。
- 内核/宿主/其他域内存、镜像映射、线程栈、BS/RS/ST、协议对象和直接复制的配置表，由各对象生命周期回收，不可通过 FreePool/FreePages 释放。
- 加载器和协议服务调用 AllocatePages/AllocatePool 对外返回的缓冲必须保留合法 API 来源；内部专用分配与标准可释放结果分开标记。
- 参数无效和来源不存在按标准返回 EFI_INVALID_PARAMETER/EFI_NOT_FOUND 等状态，不能尝试“兜底 free”。
- 检查、记录更新、映射撤销及实际回收组成事务；失败不部分释放，跨线程同时释放只允许一次成功。

UEFI 2.11 §7.2.2 明确 FreePages 只能回收 AllocatePages 的内存；以上来源隔离同时覆盖 FreePool 契约。

### 4.2 设备映射

| 内核对象 | EFI 协议及关联 |
| --- | --- |
| 整盘和分区 | 分别安装 BlockIo、DiskIo、DevicePath，保持父子关系和正确介质信息 |
| 每个挂载点 | SimpleFilesystem；优先与对应块设备共用 Handle，多挂载实例通过独立 Handle 关联 |
| stdin/stdout/stderr、Console | ST 控制台入口、SimpleTextIn/Out，支持重定向及聚合 |
| tty | SerialIo；Console tty 在同一 Handle 提供文本协议 |
| 键盘等 input | 按能力安装 SimpleTextIn、SimpleTextInEx |
| 鼠标/触摸板/触摸屏 | 按能力安装 SimplePointer、AbsolutePointer |
| 显示输出 | 自动安装 GOP，支持 QueryMode、SetMode、Blt 和 framebuffer 访问 |

DevicePath 覆盖标准节点、多实例、编码校验、复制/拼接、文本双向转换、LocateDevicePath 和实际设备拓扑。
未知节点保留其二进制信息，不越界解析，不凭空伪造设备身份。

已挂载分区及父盘对应重叠区禁止原始写入；跨 Runtime 也执行读写仲裁。
处理介质更换、热拔插、挂载/卸载、错误码转换、在途 I/O 和协议对象寿命。
GOP 的 framebuffer 必须具有正确刷新语义；无直接映射能力时使用明确的 Blt-only 模式。

### 4.3 驱动参与的 ACPI 生成框架

采用“平台/设备提供者 → 结构化对象库与 AML 树 → 表生成器 → 校验/发布”四层结构。
ACPI 核心独立于 EFI、DT 和某种虚拟化引擎，EFI ACPI Table 协议仅是发布适配器；
DT、实际驱动资源、虚拟设备模型和平台策略都通过相同的提供者接口输入。

驱动框架增加可选 `const struct driver_acpi_ops *acpi`，在公共 driver 头只前向声明该类型。
操作接口提供 `describe(device, context, builder)`，由驱动在独立 ACPI 适配文件实现，
向 builder 提交设备描述、表记录及受限命名空间内的 AML 节点；不直接修改 XSDT 或其他驱动的数据。
上下文包含目标物理机/客户机资源视图、表版本及生成代次；具体结构布局在实现时遵循现行头文件规范。

- PL011 提交串口类型、MMIO、IRQ、时钟/波特率及 AML 设备节点；平台策略选择一个 Console 生成 SPCR，DBG2 可以聚合多个调试端口。
- PCIe 根桥提交 segment、bus 范围、ECAM、地址窗口、中断路由及其 AML 桥节点；公共生成器处理 MCFG 和 DSDT/SSDT。
- SMMU 提交 IORT 节点，PCIe/命名设备提交 requester/stream ID 映射，ITS 提交关联信息；统一 token 在组装阶段转换为表内 offset。
- CPU、GIC、timer、内存及平台提供者生成全局表所需对象；ACPI 核心不维护按 compatible 分支的大型驱动清单。
- AML 使用统一 builder/模板库生成 `_HID`、`_UID`、`_CRS`、依赖和必要控制方法；驱动可贡献设备特定语义，公共层负责序列化。

公共框架负责唯一且稳定的 ACPI 路径、UID、重复节点检测、资源冲突、跨表引用、表长度、校验和及 RSDP/XSDT/FADT 指针关系。
使用“收集对象 → 解析引用/构建 → 校验 → 原子发布”的事务流程；失败保留上一次完整表集。
多个 Runtime 分别构建输出，不让客户机表引用宿主物理设备或另一个 Runtime 的数据。

回调运行在可睡眠上下文，不持有全局设备自旋锁。收集阶段需设备/驱动 pin 与资源快照，
防止回调和 remove 并发造成悬空引用；现有 driver/device 接口未提供可直接照用的完整生成期 pin 契约，需要补充。
回调只读取稳定描述，不做 probe、设备初始化、寄存器重配置或 DMA 操作。

表集在启动器首次获得配置表前发布；交接准备固定最终代次，EBS 提交不临时生成表或产生新的分配。
已发布表不能因后台设备变化被就地覆盖；更换表集要同步 EFI 配置表、引用和 MapKey，冻结后禁止改变拓扑。
EFI DXE 自行 InstallAcpiTable/UninstallAcpiTable 走同一校验与发布层，不能形成两套互不知情的表数据库。

### 4.4 FDT/SMBIOS 自动继承与基础 SMBIOS

新增通用 firmware table 提供者/注册层，保存来源、GUID、长度、内存类型、校验与引用；
从已验证的启动 EFI 配置表、内核持有的 FDT 和已知 SMBIOS 入口收集，不扫描宿主目录或任意物理内存寻找签名。
EFI ConfigTable 适配器负责每 Runtime 的实例化，表提供者不依赖 ELF/PE 加载器或 virt 后端。

已确认不使用 CoW：每 Runtime 直接复制整张 FDT、SMBIOS 入口及其结构表，保留真实物理恒等映射和独立可写内容。
复制后的内存固定持有，不能换出/迁移；不与内核私有 FDT/原固件内容形成可写别名，页尾 padding 清零。
校验表大小、边界、校验和、FDT header、SMBIOS 结构长度/字符串终止和句柄引用，拒绝越界来源。
SMBIOS 入口中的物理结构表地址、长度和校验和指向新副本；不是只复制一个还引用原表的入口。

配置表遵循一 GUID 一个实例；继承有效 SMBIOS2/SMBIOS3，保留对应 GUID，内部多入口按表归属正确关联。
不存在有效 SMBIOS 时自动生成基础 SMBIOS3：固件/系统身份、机箱、CPU、内存和结束记录，
按规范补齐必须类型及字段；板型来自有效平台信息，缺少的序列号/UUID/DIMM 信息标记未知，不编造。
CPU/内存描述依据该 Runtime 的物理机或客户机资源视图，不盲目复制宿主信息给客户机。
SMBIOS2 兼容入口只在版本、32-bit 地址和长度要求都满足时发布，不截断高地址。
可进一步提供 PI SMBIOS Protocol 的 Add/UpdateString/Remove/GetNext，并通过公共表发布层更新副本。

FDT 使用 EfiACPIReclaimMemory，在外部 App/DXE 运行前发布；按 UEFI §4.6.1.3，发布后内核/固件不再依赖或自动改写该副本。
应用可修改或替换它，内核设备框架继续读取自己的私有 FDT。
SMBIOS/ACPI 配置表地址按其规范作为物理地址，不能把它们当作 SetVirtualAddressMap 的普通指针自动转换。
应用正式替换配置表走 InstallConfigurationTable，内核更新条目/CRC/内存图代次；原副本的寿命不能因替换立即破坏缓存的引用。
EBS 前准备合法的副本和内存描述，EBS 内不重新复制表导致最终 MapKey 失效。

### 4.5 UEFI 协议覆盖路线

以标准协议族维护能力矩阵：GUID/revision、所需内核框架、完整方法集、状态码/异步/事件语义、正常与异常测试、当前缺口。
协议注册采用提供者机制，新增协议不需修改 Runtime 核心的大型 switch；纯软件能力优先，设备能力与实际设备相匹配。
所有已发布接口的方法必须完整且可调用，未完成的整组协议不发布虚假的成功接口。
首阶段合法 unsupported stub 不代表该服务已完成；持续扩展到标准中可实现的协议，不能只为固定测试 App 实现路径。

| 协议族 | 计划覆盖 |
| --- | --- |
| 加载/路径/驱动模型 | LoadedImage、DevicePath/Utilities/ToText/FromText、LoadFile/LoadFile2、DriverBinding、ComponentName/2、Driver/Platform Override 等 |
| Console/输入/显示 | SimpleTextIn/InEx/Out、SerialIo、SimplePointer、AbsolutePointer、GOP、EDID Discovered/Active/Override |
| 存储/文件系统 | BlockIo/2、DiskIo/2、PartitionInfo、SimpleFilesystem/File/File2、RamDisk，按总线能力提供 SCSI/ATA/NVMe/SD-MMC PassThru |
| 总线/设备访问 | PCI RootBridgeIo/PciIo、USB IO、设备路径和资源访问；中断/DMA/独占控制从公共框架取得 |
| 网络 | SNP、MNP、ARP、IP4/6、UDP4/6、TCP4/6、DHCP4/6、DNS4/6、PXE BaseCode、MTFTP4/6、HTTP/HTTP Boot、TLS、网络配置与 ServiceBinding |
| 字符/界面 | UnicodeCollation/2、HII Database/String/Font/Image/ConfigRouting、FormBrowser2，以及可实现的标准文本处理能力 |
| 基础/安全/管理 | RNG、Hash/Hash2、MemoryAttribute、Timestamp、ResetNotification、ACPI Table；Security/Security2、TCG/TCG2 等按实际策略和设备推进 |

网络协议使用现有网络/socket/DNS/TLS 后端，通过 EFI 适配层转换异步 token、event 和错误，不在 EFI 再实现 TCP/IP 或 TLS。
EDID、存储 pass-through、TPM 等硬件相关协议没有对应设备时如实不安装。
PI DXE/MP/SMBIOS/FV 等接口与 UEFI 标准协议分开标识，避免把所有 EDK II 私有协议都称为 UEFI 必需协议。
Secure Boot/认证变量/TPM measured boot 需要独立完整验收，不能因安装某个 GUID 或 Hash2 实现就声明已启用。

## 5. kexec 与 EFI 系统交接

### 5.1 通用 kexec

提供加载、检查、卸载、执行接口和用户命令，首期支持 ARM64 Linux Image、initrd、命令行及 DTB。
核心使用交接描述符表示入口、目标 EL、寄存器、镜像段、搬移计划、DTB/ACPI、保留区及 RS。

kexec 核心独立于 EFI，原生 Linux Image 路径不创建 EFI Runtime，也不调用 ExitBootServices。
提供 Linux ARM64 的 `kexec_load`、`kexec_file_load` 和 `reboot(LINUX_REBOOT_CMD_KEXEC)` ABI，
使用标准 syscall 编号（104/294）、结构、架构标志、段/文件参数、卸载和权限语义；不定义仅名字相同的私有替代接口。
用户工具支持独立加载、替换、卸载、执行及传入 initrd/DTB/命令行，可用 Linux kexec-tools 的对应调用验证。

Image 文件加载器按 ARM64 boot protocol 检查 image header、目标区间、对齐及 DTB/initrd 范围，
准备入口 `x0=DTB`、`x1..x3=0`、目标 EL、MMU/缓存/DAIF 等状态，不通过伪造 EFI EBS 路径启动普通 Image。
无 EFI 的独立启动 DTB 必须删除旧宿主的 EFI ST/mmap 等失效引用；只在确实提供新 RS 时安装新元数据。
内存冲突由通用段搬移/保留跳板处理，不能要求新内核永远加载到旧内核没有占用的固定地址。
文件加载、用户段加载、EFI continuation 分别作为加载/入口适配器，共用 kexec 资源准备、设备静止和架构跳板。

加载阶段完成可失败的分配、冲突检查和跳板准备，允许取消/替换待启动镜像。
执行阶段冻结新任务/设备操作，同步文件系统，停止 DMA、IRQ/定时器，停驻其他 CPU，
完成缓存/TLB 与内存搬移后进入新内核。
设备静止回调支持排序及错误返回，不直接沿用持有全局重启自旋锁的通知遍历方式。

明确不可回滚点：此前错误恢复宿主；此后只能完成交接或受控复位，不能返回半拆除系统。
首期不包含 crash-kexec/kdump；相关不支持 flag 按 Linux ABI 返回错误，不能悄悄作为普通交接执行。

### 5.2 ExitBootServices

状态从 BOOT_SERVICES 经 EXITING 到 RUNTIME；处理 MapKey、退出通知、AP 工作和服务生命周期。
EBS 失败返回原执行域；kexec 模式成功时在 EBS 内完成清理，通过物理跳板以新的 EL 返回原调用者续执行点。
不再等待或猜测后续“跳入 OS”的普通分支，也不按镜像名称/RVA 识别交接。

清理和状态转换按以下顺序实现：

1. 在不可逆操作前验证调用者、MapKey、EL 能力和所有交接资源；串行仲裁多个 Runtime 的并发交接请求。
2. 将交接协调工作及续执行上下文汇合到 BSP；保留 EFI 镜像、栈、返回地址、参数、数据、DTB/ACPI/SMBIOS 和独立 RS 所需内存。
3. 按规范派发退出事件，阻止新工作提交，冻结其余 EFI 线程和宿主进程；不得提前杀死仍需要执行退出回调的线程。
4. 完成文件系统同步，停止设备工作、取消或排空 DMA，确认总线主控/队列已静止后撤销 DMA/IOMMU 映射。
5. 停止调度和所有进程；调用者改为脱离进程生命周期的裸机续执行上下文，不释放其栈或仍活跃的 EFI 数据。
6. 关闭非 BSP CPU（平台支持时 CPU_OFF，否则使用已验证的复位/停驻协议），保留供新系统再次启动 CPU 的能力。
7. 在不再需要完成中断后屏蔽 IRQ/FIQ 等异常并关闭中断源和定时器；完成缓存清理、必要失效和屏障。
8. 在物理寻址安全的跳板内关闭 Stage-1 MMU，撤销本内核拥有的 Stage-2 和 trap 设置，切换 SP/PC/异常向量及目标 EL。
9. 返回 `EFI_SUCCESS` 到 EBS 调用者：通常为 EL1；若本系统拥有 EL2，则交还 EFI EL2，并正确退出 VHE 宿主寄存器布局。
   Gunyah 环境保留外部 hypervisor，只交还 EL1，按所属 VM 的资源边界完成上述操作。

不得直接把任意虚拟 SP/PC 当作物理地址。初始恒等映射之外的自建页表、地址别名和 hook 栈需要在准备阶段验证，
不能安全转换时在清理前返回失败。中断禁用必须晚于仍依赖中断的 I/O 排空和 CPU 汇合。

### 5.3 交接后的 Runtime Services 与 Set 限制

移交独立的固件调用实现及数据，不保留对旧宿主调度器、文件系统和 syscall/HVC 的依赖。
变量使用 EBS 时固定的快照提供 GetVariable/GetNextVariableName/QueryVariableInfo；GetTime 使用 RTC 时间快照加持续计数器。
只读限制仅适用于 SetVariable、SetTime、SetWakeupTime 等变量/RTC 设置接口，具体 EFI 错误码按服务定义确定。
RS 表本体仍可写；SetVirtualAddressMap、ConvertPointer、ResetSystem 及其他服务不被该策略禁用。
其他服务仍须逐项实现独立后端；例如 capsule 无平台支持时按规范声明不支持，不能借“只读”统一拒绝或虚报成功。
允许可写表 patch 不代表关闭 MMU 时仍有表页保护，也不代表独立 RS 可以访问旧宿主资源。
EFI runtime 驱动及应用 RS hook 不能自动继续调用旧内核 stub，需界定跨交接保留和转换规则。

### 5.4 虚拟机交接

VM 后端保留宿主，使用所选 nVHE/VHE/Gunyah 引擎将续执行状态交给客户 vCPU，
仅停止客户 EFI 的其他线程/AP，不停止宿主进程、物理 CPU 或无关设备。
只发布客户机拥有的资源并生成对应 DTB/ACPI；客户 EL1 的权限由引擎隔离。
EBS 前后的地址和协议数据保持连续，不能在交接时悄悄重编号应用已持有的物理地址。

## 6. 五阶段验收

### 第一阶段：Hello World

- [ ] 默认及独立 Runtime、ARM64 PE 加载、共享地址空间、服务 stub、基础内存和文本控制台。
- [x] EL0 下执行未修改的 EDK II HelloWorld，正确输出和退出（KVM 1/4 核，亦覆盖 shell 直接 execve）。
- [x] 重复运行、表项 hook/原 stub 调用、多 Runtime 隔离、故障退出及默认域重建（原生 EFI/KVM 和管理命令回归）。
- [x] 按指定 BootServices/Loader 类型生成真实物理内存图，验证 Allocate/Free 来源记录和非法释放拒绝（KVM 1/4 核及 AAVMF）。
- [x] 全机内存图捕获复用受管理 RAM 的执行映射计数，按静态页表块和实际 EFI 归属范围批量复制；跨块/权限回归通过，后台活动下的 Linux 四次查询实测成功。
- [x] 自动直接复制已有 FDT/SMBIOS 到配置表，无有效 SMBIOS 时生成基础表；副本恒等映射且不影响内核/其他域（KVM 直接启动及 AAVMF SMBIOS3 继承）。

### 第二阶段：整机启动所需 EFI 基础

- [ ] 复核实际 Linux EFI stub/Windows 加载链所需的设备协议、DevicePath、事件、变量、镜像加载及内存分配；按真实错误补齐启动阻塞项。
  以下已完成条目保留为能力和回归记录，不要求继续补齐同族扩展后才进入第三、第四阶段。
- [x] 易失变量的查询、枚举、追加、删除、容量限制及 GetTime/高位单调计数，通过原生 EFI 调用桥和域隔离回归。
- [x] 无通知回调事件、相对/周期/取消定时器、Signal/Check/Wait/Close、多事件等待及空 EventGroup 的 CreateEventEx，通过 KVM 1/4 核。
- [x] RegisterProtocolNotify 注册、协议安装/重装事件信号、registration key 的三种 Locate 查询；独立游标和失败重试通过原生 EFI 回归。
- [x] Guest 通知回调、TPL/FIFO/重入、Wait/Check 恢复、自定义事件组及协议通知回调；定时 IRQ 的通用/SIMD 寄存器恢复通过 KVM 1/4 核及 AAVMF。
- [x] 配置表修改和物理内存图变更通知组；回调自关闭、整域故障清理及默认域重建通过原生 EFI 回归。
- [x] Open/CloseProtocol 引用计数、七种标准属性、OpenProtocolInformation/ProtocolsPerHandle 池结果、原子多协议操作及 LocateDevicePath 前缀查询，通过 KVM 1/4 核及 AAVMF。
- [x] LoadImage 内存快照、嵌套 StartImage/Exit、Pool ExitData、BS/RT 驱动成功/警告驻留及 guest Unload 回调，通过 KVM 1/4 核及 AAVMF。
- [x] PE 镜像使用完整显式 Code 分配范围，覆盖所有节和 BSS；独立页表保持代码 RO+X、数据 RW+NX，非法 Pages/Pool 释放及类型改写拒绝，通过四组 KVM。
- [x] ARM64 EL0 的 CTR_EL0 读取及受控缓存维护；真实生成/修改机器码执行和非法缓存地址故障回收，通过四组 KVM。
- [x] 驻留驱动的事件/镜像引用独立于创建线程，回调与卸载互斥；跨任务通知、卸载拒绝和排队通知取消通过原生 EFI 回归。
- [x] DriverBinding Supported/Start/Stop、按版本/调用者上下文排序、递归子控制器、逐子设备及整树 Stop、独占接管前的驱动释放，通过原生 EFI 回归。
- [x] Context/Platform/Family/Bus/Binding 五级优先级、协议变更自动断开/重连、拒绝后的恢复和 StartImage 自动连接新句柄，通过原生 EFI 回归。
- [x] 控制器事务支持同线程重入、竞争线程等待和等待环检测；holder/peer 多任务及完整 Runtime 页回收通过 KVM 1/4 核和 AAVMF。
- [x] 无活动 EFI App 时的驻留定时/通知派发、独立栈及 foreground 交接；销毁等待线程、完整页回收和后台故障重建通过 KVM 1/4 核及 AAVMF。
- [x] PL011 SerialIo 的真实属性/控制、七参数 ABI、原始收发、超时/部分计数、Reset、软件回环、公开 Mode 修改及 Runtime 隔离，通过完整 KVM 矩阵。
- [x] 通用独立 input 流及物理 SimpleTextIn/InEx、SimplePointer、AbsolutePointer；默认 US 键盘、通知、修饰键、触摸/多点指针、Reset 隔离、热插拔与真实 QMP 输入，通过完整 KVM 矩阵。
- [x] EFI 提供者按方法参数数量捕获 ARM64 寄存器/栈参数；10 参数原生 GOP Blt、跨页/边界/权限及 Runtime 隔离检查通过完整 KVM 矩阵。
- [x] 通用显示端点的独立身份/模式副本、稳定 ID、短期访问与拔出同步，通过完整 KVM 矩阵。
- [x] GOP QueryMode/SetMode、四种 Blt 及 SetMode 后的真实物理 framebuffer；Runtime 隔离、直接写入自动刷新及宿主像素验证通过完整 KVM 矩阵。
- [x] GOP 发布前初始化模式及物理 framebuffer；真实 VirtIO-GPU EDID、Discovered/Active 和平台 Override 通过完整 KVM 矩阵。
- [x] EFI DXE 安装的 EDID Override 消费：驻留 GetEdid 五参数、后台派发、嵌套服务、重装/取消/卸载及故障隔离通过完整 KVM 矩阵。
- [x] HII Database 十一项方法、包副本/句柄、按类型及 GUID 更新、同步 NEW/REMOVE/ADD/EXPORT 回调、键盘布局与变更事件，通过四组 KVM。
- [x] HII String 五项方法、语言/别名匹配与 RFC4647 回退、跨语言 ID 保留、字体信息 Pool 所有权、真实包修改/导出和新语言同步通知，通过四组 KVM。
- [x] HII 图像包的调色板、逐行填充、透明像素、duplicate/skip、区间/尺寸检查和有边界的压缩数据视图，通过四组 KVM。
- [x] HII Image 五项方法、只读独立像素视图、真实包增改/导出、裁剪/透明/分配绘制及实际 GOP 十参数回调，PNG/JPEG 适配和故障回收通过四组 KVM。
- [x] HII ImageEx 六项方法、无像素解码的几何查询、内置标准图像解码协议、半透明 PNG 合成及驻留 DXE 解码器选择/调用/卸载/故障回收，通过四组 KVM。
- [x] HII Font/SimpleFont 包校验、稀疏字形索引、默认字格/多字形/重复/跳过、有符号偏移及宽字形覆盖转换，通过四组 KVM。
- [x] HII Font 四项方法、字体匹配/枚举、GetGlyph、文本与 StringId 绘制、行列信息、裁剪/换行和黑色透明 GOP 绘制，通过四组 KVM。
- [x] 同名字体跨包扩展、规范 Unicode 断行、非间距叠加、有符号字形边缘、可见像素裁剪及 PlatformLang 默认语言，通过四组 KVM。
- [x] FontEx/生成器标准 ABI、变量字形长度校验、真实字体包构造、跨回调目录快照及无像素分配的几何查询基础，通过四组 KVM。
- [x] HII FontEx 五项方法、真实驻留 DXE 字形生成/绘制、字体包缓存/导出、透明合成及回调故障回收，通过四组 KVM。
- [x] HII ConfigRouting 六项方法、块转换/备用配置筛选、真实 ConfigAccess 驱动的提取/导出/应用及故障回收，通过四组 KVM。
- [x] IFR 作用域/表单集/三种变量存储元数据、无 ConfigAccess 时的 EFI 变量路由后端及原子局部更新，通过四组 KVM。
- [x] 有界 FV/FFS2/FFS3 头部和文件校验、独立快照及嵌套 section 提取；DEPEX 校验/布尔求值和 BEFORE/AFTER/SOR 元数据，通过四组 KVM。
- [x] 按最长匹配 DevicePath Handle 调用已发布 SimpleFS/File、LoadFile2/LoadFile 镜像来源；BootPolicy、五参数 ABI、分段读取、错误回收和故障隔离通过四组 KVM。
- [x] PE/COFF 中命名 HII 资源解析、包列表边界检查和 EFI_HII_PACKAGE_LIST_PROTOCOL 原子发布；App/DXE、通知、只读权限及卸载回收通过四组 KVM。
- [ ] 使用未修改的 Linux EFI stub 和选定 Windows ARM64 加载器，确认能获得镜像、initrd/启动盘、命令行及真实配置表。
- [x] 独立最小 Linux EFI/ACPI 镜像与自动串口 shell 基准；保留 ThinLTO，同一未修改镜像在 AAVMF 四核 KVM 的 DT/ACPI 两组验证通过。
  此项仅证明测试镜像可用；复用同一镜像验收本内核的 EBS 交接仍是第三阶段任务。
- [ ] 按实际 Image/加载器需求补齐 EFI 物理池容量、对齐/地址选择和必要的 EL0 指令模拟，保持来源校验及真实内存图。

### 第三阶段：kexec、EBS 和 Linux

- [ ] 建设独立、可复用的整机 kexec 核心和 ARM64 交接跳板，供原生 Linux Image 和 EFI EBS 共用；Linux 用户态 syscall/工具补全移到第五阶段。
  物理资源保留、源数据快照/BSS 清零、依赖搬移及环处理、整机请求仲裁和可回滚准备流程已实现，核心不依赖 EFI。
  ARM64 Image 入口适配层校验真实头部及内存范围；独立 EL1 物理跳板已验证恒等映射、MMU/缓存关闭、完整寄存器恢复、实际搬移及重叠搬移。
  BSP 汇合、CPU 绑定、明确安全点上的线程冻结/回滚、AP 空闲边界停驻已通过单核/四核 KVM；输入、网络和 EFI 后台线程已接入安全等待。
  ARM64 PSCI 已验证 AP 真正 CPU_OFF、固件状态确认及交接后的 CPU_ON/再次下线；四核测试覆盖全部三个 AP。
  设备 I/O 排空、DMA 停止、EL2 交接和 EBS 接入仍待实现；现有探针不能替代 Linux EFI stub 启动验收，此项尚未完成。
- [ ] 以现有 EL0 EFI 运行环境加载未修改的 Linux EFI stub，成功 EBS 后完成整机交接，进入 Linux initramfs shell。
- [ ] 原生 Linux Image 的直接入口可用于验证通用交接核心，不能替代上面的 EFI stub/EBS 启动验收。
- [ ] 验证 EBS 重试、MMU 切换、内存图、SMP、启动盘、控制台、CPU/DMA 静止及交接前失败恢复。
- [ ] 实现启动后实际需要的独立 RS、EBS/虚拟地址切换通知和指针转换，验证不再依赖旧宿主的 syscall、调度器或驱动。
- [ ] framebuffer、启动盘、串口和实际启动必需设备完成可再次初始化的交接，保证 Linux/Windows 继续使用所发布的资源。
- [ ] EBS 返回点直接核对 CurrentEL、MMU、DAIF、CPU 数量、设备 DMA 静止状态及存活内存；覆盖 EL1 和 EL2 整机交接。
- [ ] 验证任意 App/DXE 发起交接、多个 Runtime 同时竞争、AP 调用汇合 BSP，以及失败不破坏原环境。
- [ ] 验证交接后变量/RTC 读取正常、修改请求被正确拒绝，不执行旧宿主 stub。

### 第四阶段：ACPI 和 Windows ARM64

- [ ] DT→ACPI 通用生成器、ACPI Table 协议，生成 RSDP/XSDT、FADT、MADT、GTDT、DSDT/SSDT。
- [ ] 按 QEMU 实际启动需求生成 SPCR、MCFG 及必需的 IORT/PPTT/DBG2 等记录，校验资源、IRQ、CPU 拓扑及 AML；其他平台扩展移到第五阶段。
- [ ] 保持驱动 ACPI 回调、对象库、AML builder、生成器及 EFI 发布分层；优先接入启动必需的 PL011、PCIe 根桥和 GIC/CPU/timer 描述。
- [ ] 校验实际 QEMU 整机资源、跨表引用、唯一节点、生成失败回滚和 EFI 发布寿命，避免把宿主未交出的设备提供给新 OS。
- [ ] 先验证 Linux ACPI 启动，再固定 Windows ARM64 WinPE 镜像、存储驱动及 QEMU 设备配置。
- [ ] 整机交接进入 Windows ARM64 WinPE 命令行，识别启动盘和基本输入输出；VM 后端及实机扩展移到第五阶段。

### 第五阶段：EL1、virt、扩展兼容性与查缺补漏

此阶段完成全部延后需求，不以 EL1/virt、完整 DXE/HII 或全部启动器兼容性作为整机 Linux/Windows 启动的前置条件。
当实际加载链确实依赖某项延后功能时，只将对应必需部分提前，并记录触发条件和测试证据。
已通过回归的 HII Database/String/Image/ImageEx/Font/FontEx/ConfigRouting 和 IFR 存储路由继续保留并纳入回归。
FormBrowser/IFR 问题与表达式模型的未验证草稿已单独保留，不纳入已完成能力或生产构建；恢复时先核对代码和规范。

- [ ] nVHE/VHE/Gunyah 的 EFI EL1 执行和服务桥；EL0/EL1 运行同一套服务和协议测试，恢复按引擎能力自动选择执行级别。
- [ ] 独立 virt 核心与 Linux KVM UAPI；无 EFI 的 VMM 完成 VM/vCPU/memslot/寄存器/MMIO/IRQ 往返及 ARM64 Linux 启动。
- [ ] 三种引擎的探测、隔离、IRQ、定时器和销毁；分别实现下游私有/主线投稿 Gunyah ABI 和 DroidVM 伪非保护模式。
- [ ] EFI VM 交接分别进入 Linux shell 和 Windows ARM64 WinPE；客户退出后宿主继续工作，验证宿主/客户资源隔离。
- [ ] Linux 兼容的 kexec_load/kexec_file_load/reboot ABI、原生用户工具、替换/卸载及独立 Linux 启动验收。
- [ ] FV2/DXE Services 标准入口、标准压缩/GUID 提取器、完整 FV/DEPEX/依赖分派及 DXE 生命周期，恢复已备份的 FV2 草稿。
- [ ] PI MP Services、自有线程扩展、AP 服务约束及非启动必需的并发/后台执行扩展。
- [ ] NV 变量持久化及故障重建恢复，补齐未被初次系统启动覆盖的 Runtime Services 语义。
- [ ] EFI Shell/systemd-boot/GRUB2/embloader 的完整菜单、文件和链式加载兼容性，使用真实未修改的程序验收。
- [ ] 完整显示总线路径、EDID 时序/模式过滤及真实硬件热插拔；基础 framebuffer 交接保留在第三阶段。
- [ ] 扩展存储/总线 pass-through、EFI 网络栈协议、管理协议及其他未被 Linux/Windows 加载链使用的标准协议。
- [ ] 扩展 ACPI 提供者顺序、热移除/多串口/多 Runtime/客户资源测试，以及 Windows 实机适配。
- [ ] FormBrowser2 的真实交互式 SendForm、BrowserCallback、表单导航及各类问题编辑，覆盖提交、取消和默认值操作。
- [ ] 完整 IFR 问题/选项/表达式/条件/默认值及存储语义，验证未提交状态、非法输入、资源限额和错误恢复。
- [ ] 浏览器 ConfigAccess 的 FORM_OPEN/RETRIEVE/CHANGING/CHANGED/SUBMITTED/FORM_CLOSE 回调流程，覆盖嵌套调用、并发及镜像生命周期。
- [ ] HII Popup 和配置关键字协议，以及对应正常、错误和 Runtime 隔离回归。
- [ ] 将 HII 键盘布局用于实际输入转换，覆盖布局切换、修饰键、非 US 布局和组合键语义。
- [ ] 完整 Unicode 布局、字体样式及 UnicodeCollation/2 语义，补齐真实 DXE/App 兼容性测试。
- [ ] 逐项复核其他已发布 UEFI/PI 协议和前四阶段边界，补齐可实现的遗漏并保持原有验收回归。

## 7. 验证与交付规则

暂定兼容基线 UEFI 2.10、PI 1.8，逐项维护必需能力和测试证据，不凭表项数量宣称完整兼容。
Secure Boot、认证变量、TPM measured boot 尚未纳入已确认验收，不能虚假声明启用。

自动化覆盖畸形 PE/TE/DevicePath、MapKey 竞争、跨域访问、表 patch、回调嵌套、热拔插、
原始写盘仲裁、EL1 改页表、MMIO/DMA 越权、线程退出和资源泄漏。
补充 KVM UAPI 布局/errno/capability、独立 Linux 客户机和 kexec 启动、两种 Gunyah ABI/伪非保护模式、
物理页类型细分、FreePool/FreePages 来源/部分释放/竞态、FDT/SMBIOS 副本边界和宿主隔离测试。
保持 LTO，最多八个编译任务；修改 C 文件和头文件分别通过真实目标/独立输入检查。
服务操作、状态、计时器模式等枚举概念必须使用 enum；禁止直接比较服务 magic number，表槽位从具名字段偏移推导。
QEMU 使用独立测试实例；实机使用现行授权流程。按功能拆分英文提交，不推送。
每轮 agents 报告不提交；本文维护计划和验收状态，不堆叠运行日志。

## 8. 复核发现的待明确细节

以下内容尚未定案，不能由实现者静默选择。
已确认的选择在各小节标明；后端能力和标准事实优先通过源码/手册调查解决，不重复要求用户选择已经确认的方案。

### 8.1 EBS 决策已确定，仍需明确的 RS 和兼容性细节

已确定在 kexec EBS 成功路径自动清理并返回 EL1/EL2，替代此前等待最终 OS 跳转的设计。
RS 表仍可写，只限制变量/RTC Set；地址转换、ResetSystem 和其他函数不受该限制。
不保留本内核的 EL2 监控层；Gunyah 的外部 hypervisor 保留，kexec 交还 EL1。
默认域重建仅适用于宿主仍运行阶段。以上问题已经确认，不再作为待选择项。

关闭 MMU并改变执行 EL 后直接返回加载器属于需要验证的执行环境变化，不得未经验证宣称与所有 UEFI 加载器兼容。
需用未修改的 Linux EFI stub、GRUB、embloader 和 Windows 加载链验证 EBS 之后的地址、缓存和寄存器假设。
动态 RS hook/驱动代码的完整可达对象图无法仅从函数指针推断，需明确是否保留、拒绝交接或以独立只读实现替换。

### 8.2 多线程与 TPL/MP Services

TPL 不是多核互斥锁。需确定通知回调是否集中在一个 BSP dispatcher、AP 允许哪些服务，
以及扩展线程调用事件/驱动时如何维持 PI/UEFI 语义。建议集中分派通知并显式限制 AP 服务调用。
EBS 需要定义同域其他镜像及线程的停止屏障，并阻止它们继续改变 MapKey；失败重试不能破坏域状态。

### 8.3 默认域并发启动程序与 exec 语义

多个从 shell 启动的 EFI 应用共享默认域后，stdin/stdout/stderr 不能同时直接覆盖同一份 ST。
需选择域级固定 Console，或用按调用线程分派的控制台代理；建议域级 Console 加每镜像显式重定向代理。
还需确定 exec/wait 的 PID、EFI_STATUS 到退出码转换和信号。
整机交接权限已确认：任何 App/DXE（含默认域）都可发起，成功交接会停止其他域和全部宿主进程。
该权限不取消 EBS 的 MapKey、ImageHandle、TPL 等标准检查；AP/扩展线程请求需要汇合 BSP 再执行。

### 8.4 真实内存图与物理页池

需确定每域内存配额、扩容和 AllocateAddress 可达范围，以及多 Runtime 并发时哪些区间进入保留状态。
UEFI MapKey 必须覆盖每次对外物理描述变化；不能为避免宿主分配抖动而忽略真正改变描述的事件。
通过一致性快照、查询不自变和 EBS 核对冻结解决稳定性，既不输出过期图，也不依赖长期锁住全机分配器。
系统交接后旧内核 RAM 是保留还是可回收、何时回收，必须在交接内存图中明确，避免重复分配或永久浪费。

### 8.5 文件系统身份与原始磁盘访问

同一分区多个挂载点不能在同一 Handle 安装多个同 GUID SFS 实例，需要主 Handle 加子 Handle 的明确规则。
还需定义 FAT 风格大小写/反斜杠、UTF-16、符号链接、挂载点边界、文件时间和卷标到 VFS 的转换。
BlockIo ReadOnly 是整介质属性，父盘部分范围被挂载时，应选择保守整盘只读或提供清晰的逐范围写保护行为。

### 8.6 DXE 硬件访问和系统表 patch

完整 DXE 调度不代表自动兼容所有板级驱动。PCI/MMIO、DMA、固件私有协议、SMC 和中断需要显式支持。
默认禁止 EFI 驱动与内核驱动同时控制同一设备；直通必须具备独占移交和 DMA 隔离/可证明静止条件。
任意 EFI 代码并发写表项不受内核锁保护；需规定 patch 时由程序自行停线程或使用扩展同步接口。
BS/RS hook 包装器、runtime 驱动函数和数据在 SetVirtualAddressMap 后的可达性需要专门测试。

### 8.7 标准范围及验收环境

需锁定 Windows ARM64 版本、WinPE 镜像来源及存储/输入驱动，确认启动策略是否要求 Secure Boot/TPM。
不能因 ACPI 校验通过就保证 Windows 能启动。列出必需与可选协议，未实现能力按标准返回错误。
已确认 kexec 提供独立 Linux 启动及 Linux kexec_load/kexec_file_load/reboot ABI，不再作为待选择项。
当前 run.sh 的既有 LTO/并行参数与用户约束存在冲突，执行验证前应核对并解决，不可重复运行冲突命令。

### 8.8 ACPI 内容覆盖和电源管理

DynamicTablesPkg 验证了对象库/生成器分离及 IORT token 解析的可复用性，但不能从 DT 机械推导所有 Windows ACPI 语义。
已确认允许不依赖成功 probe 的独立描述提供者。提供者从 DT/平台资源描述收集信息，不为生成 ACPI 强制 probe 或访问硬件。
绑定驱动和独立提供者对同一设备共用稳定身份；显式驱动描述优先，独立提供者补齐缺失内容，冲突不得静默覆盖。
未绑定不等于设备不可用，也不能仅因本内核 probe 失败就向新 OS 禁用该设备；按真实资源和移交能力决定可见状态。
确实不能安全移交时隐藏或输出禁用状态，启动关键设备缺失时拒绝交接。
物理机表不能只枚举“当前运行的驱动”；客户机表只描述实际虚拟或直通的设备。

需要平台提供合法 `_HID`/`_CID`、电源/时钟/复位关系、PCI `_OSC`/`_PRT`、DMA 一致性及中断路由。
平台策略补充共享电源域和 firmware mailbox 等依赖，不能把所有控制方法都塞进 ACPI 核心或 UART/PCI 驱动。
DSDT/SSDT 的设备方法不能依赖已退出宿主的服务；移交后仍需工作的 PSCI/SCMI/固件通道必须真实存在。
最终 ACPI 描述的是新系统可再次启动的 CPU 拓扑，不是 EBS 时暂时只剩 BSP 活跃的状态。

### 8.9 EFI ABI、映射保护和服务指针存续

EL1 服务请求在三种引擎上都必须有明确往返通道；特别是 Gunyah 不能先假设具备 Linux KVM ioctl 或任意 HVC 截获接口。
共享请求参数需快照和长度校验，防止另一 EFI 线程在校验后修改参数；协议函数/回调不得携带宿主指针。
写入代码页、动态 patch 和指令缓存同步需要独立契约；可写 BS/RS/ST 不代表所有页默认 RWX。

除 RS 表项外，EFI 可在 EBS 前缓存原函数指针；只替换 RS 表无法保证旧指针交接后仍有效。
建议默认 stub 使用稳定、可保留的地址及阶段分派，EBS 后转入独立实现；明确 hook/运行时驱动所引用数据的保留规则。
SetVirtualAddressMap 通知须正确处理 runtime 驱动与函数指针转换，不能因禁用 RTC/变量 Set 而省略。
配置表复制方式已确认采用直接复制，取消 CoW 候选；普通 ELF/virt 内存可按各自框架需要使用 CoW，不能将其自动套用到 EFI 恒等映射页。

### 8.10 交接后的 RTC 读取与异常处理

现有 RTC 操作以 device 指针和驱动回调为中心，可能依赖 I2C/SPMI、锁、IRQ 和调度器，不能直接复制为独立 RS。
已确认 GetTime 使用 EBS 时 RTC 快照加持续计数器，例如 CNTVCT。
保存时间基准、对应计数器值、频率和有效位宽，以整数运算换算秒/纳秒，处理回绕、溢出和 EFI 日历边界。
时间基准和计数器应成对采样；GetTime 不得输出冻结在 EBS 时刻的时间，也不触发旧内核设备 I/O。
独立计数器读取后端由执行引擎/平台提供：验证 EL1/EL2 访问权限，以及 CNTVOFF 在 VHE 退出或 Gunyah 交接前后的连续性。
在时钟域转换后重新锚定或补偿偏移，不能直接相减不属于同一计数域的两个采样。
测试覆盖跨 CPU、EBS、虚拟地址切换、日历进位和计数器回绕；跨 suspend 准确性只在平台证明计数持续时声明。
如无有效 RTC 基准或计数器不可用，按标准返回错误并报告能力，不伪造日期或误报精度。
ResetSystem 也需独立 PSCI/平台复位后端；Gunyah 只操作所属 VM，不复位其他 VM 或外部 hypervisor。

进入 EL1/EL2 裸机续执行后，异常向量和故障归属需要明确：旧宿主向量不能悬空，
独立交接向量提供最小诊断/复位直到新系统安装自己的向量，不能再走默认 Runtime 重建。

## 9. 第一轮实现准备

### 9.1 框架边界

以原生 ARM64 EL0 的 Hello World 闭环作为首轮验收；当前没有完成 EFI 执行/隔离能力的引擎时，自动模式合法选择 EL0。
以后引擎真正可用时默认选择 EL1，显式指定不支持的 EL1 必须拒绝。
EL0 首轮完成不代表已经完成 nVHE/VHE/Gunyah、完整 DXE、EBS 或 ACPI。

Runtime 对象使用与现有启动固件 `efi_runtime` 不冲突的独立名称，并分离以下接口：

- 执行加载：镜像格式探测、装载、入口寄存器和退出处理；共同 exec 路径保留现有 ELF 行为。
- Runtime：共享地址空间、物理页归属、每线程栈、表实例、句柄和生命周期；当前 Runtime 从任务取得，不用全局 current context。
- 服务桥：入口参数和返回值规范、stub、服务分派、对象验证；各执行后端接入共同服务实现。
- 设备协议：通过协议提供者绑定 VFS/tty/块设备/input/display；EFI 核心不包含设备驱动的实现细节。
- 虚拟化：引擎提供执行、资源映射和退出通信，不承担 EFI 服务语义。
- virt 公共 API/KVM UAPI、Gunyah ABI 适配和 EFI 侧传输分别分层；通用 virt 能力可独立加载、运行非 EFI 客户机。
- 交接与 ACPI：独立核心及适配器，后续由 EFI 调用 kexec、由驱动提供描述，保持单向依赖。
- 配置表：公共 firmware table 提供者收集源，EFI 层直接复制 FDT/SMBIOS 并实例化配置条目，不使用 CoW。

### 9.2 实施顺序

以下编号记录完整路线和已完成基础。当前优先级以本节的启动路线及第六节阶段安排为准，不继续按未完成协议族顺序补全。

当前执行顺序（2026-10-11 更新）：

1. 准备独立 `O=` 的最小 ARM64 Linux EFI/ACPI 测试构建和 initramfs，不使用 `/mnt/linux-mainline/build`。
   现有 `build-agent2/linux-kvm-build` 为网络测试镜像，`CONFIG_EFI` 未启用，不能用它声称已验证 EFI/EBS。
   已有 `utils/build-linux-efi.sh` 和最小 config，以 Clang ThinLTO、最多八任务构建到 `build-agent2/linux-efi-build`；独立 initramfs 约 1.4 MiB。
   `utils/run-linux-efi-baseline.sh` 在 AAVMF 四核 KVM 分别提供完整 DT 和 ACPI，真实 shell/EFI/CPU/表检查与关机通过；这不是本内核的交接验收。
2. 用真实未修改的 Linux EFI stub 验证镜像加载、参数、initrd 和配置表；扩展必需的受控物理池及 EL0 指令处理。
   原网络 Image 约 8 MiB；新测试 Image 约 5.3 MiB，PE 装载尺寸 5,832,704 字节，要求 64 KiB 对齐，默认 4 MiB EFI 池仍不足。
   需按 PE 内存布局、initrd、重定位和服务开销规划容量，不能只调大文件上限。
   `utils/run-linux-efi-handoff.sh` 已自动登录、创建 16 MiB Runtime 并执行真实 Linux EFI；当前能到达 EBS，但仍返回失败，未进入新 Linux shell。
   已修正整镜像类型范围和 CTR/cache 指令；批量捕获减少锁和页表重复遍历，保持一致版本检查。后台活动下 Linux 的四次内存图查询实测成功，BSS 警告消失。
   当前真实加载链已发起 ExitBootServices，尚因该服务未实现而失败；下一步实现 MapKey 冻结、退出通知和通用 kexec 整机交接。
3. 实现通用 kexec 准备/搬移/设备静止/CPU 停驻/物理跳板及 EFI EBS 的 MapKey/事件/冻结/整机续执行交接。
   保留原生 Linux Image 适配层与 EFI 无关的核心边界；Linux syscall 和用户工具完整兼容验收安排在第五阶段。
4. 完成交接后必要的独立 RS 和有效内存类型，自动检查新 Linux 的 CurrentEL、MMU、启动盘、Console、SMP 和 initramfs shell。
5. 接入框架化的启动必需 ACPI 表，先验证 Linux ACPI，再用指定的 Windows ARM64 WinPE 镜像验证真实加载链和命令行。
6. 前四阶段启动验收后恢复第五阶段的 EL1/virt、DXE/FV2/HII、扩展协议和完整应用兼容性；不删除任何原需求。

1. 核对 EFI/PE ABI 和原生 exec 路径，补齐共同格式分派及加载结果接口；旧 ELF 启动和 execve 行为作为回归基线。
   已接入进程启动/execve，增加入口参数与返回地址字段、加载器失败回收；PE32+ 解析、节装载和 DIR64 重定位已通过 KVM 测试。
   `utils/run-efi-tests.sh` 已覆盖 EFI handler、原生 service stubs、管理命令、变量、事件及 KVM 1/4 核和 AAVMF 启动。
   PE 核心已注册为原生 EFI App handler；实际执行和直接 execve 已通过未修改的 EDK II HelloWorld 验证。
2. 建立多 Runtime 注册、默认域 initcall、共享 mm、物理页持有及销毁/重建状态机；镜像和线程保存所属域引用。
   已实现域注册、默认域 initcall、引用和代次、共享 mm、镜像绑定、整域故障终止及下次获取时重建默认域。
   已分离驻留镜像和执行线程生命周期；EFI 自有线程扩展、PI MP Services 和 DXE 分派仍待实现。
3. 实现受控恒等映射分配、精确物理类型和 Allocate/Free 来源记录。EFI 页固定持有其真实物理 backing，不经 COW、换出或迁移改变 PA。
   已实现独立 MM pinned backing、域专属物理池、Any/Max/Address 选择、Pages/Pool/内核对象来源隔离及部分释放。
   默认池为 4 MiB，可通过创建参数调整；当前 Pool 每次按页分配。已实现全机物理用途分类与全局 MapKey，EBS 验证/冻结屏障及物理池扩展仍待实现。
   MM 按实际 ARM64 页表记录用户/特权执行别名，覆盖 CoW、共享、PROT_NONE、保护变更和释放。EFI 显式分配类型覆盖一般用途推导。
   GetMemoryMap 不在查询时分配 scratch，输出排序且不重叠的真实物理描述符（stride 48/version 1）；仅当前域实际可分配的池标为 ConventionalMemory。
   分类元数据在域初始化和通用 RAM 注册预留阶段预分配；查询先复制 PFN 用途、执行映射和 EFI 类型/权限，再验证版本并生成输出。
   输出期间的内存变化不会覆盖已捕获的 MapKey；RAM 注册在快照繁忙时安全返回错误，连续写入仍可能耗尽有界捕获重试。
   KVM 1/4 核、ELF 用户空间及 AAVMF 通过新快照 13 项、RAM 注册预留 12 项和原有真实内存图 31 项回归。
   宿主分配/页表变化及其他域分配均更新 MapKey；通过嵌套 writer/version 的一致性检查拒绝混合快照。繁忙时重试失败返回资源错误，未实现 EBS 冻结。
   KVM 1/4 核通过 exec 33、PE 27、pinned 23、domain 67 项检查；4 核 MM 回归 335 项、用户空间回归 923 项，均零失败。
4. 实现 ARM64 PE32+ 校验、装载和重定位；入口设置 `x0=ImageHandle`、`x1=SystemTable`，使用独立 EFI 栈及返回 trampoline。
   已注册原生 EFI App exec handler，使用域共享 mm、逐页权限及 Code/Data 分类、独立 64 KiB 物理栈和 64 位状态返回 stub。
   EDK II 可生成未标记 RELOCS_STRIPPED 且无重定位目录的位置无关镜像，已修正相应校验并通过 HelloWorld 验证。
5. 创建可写 BS/RS/ST 与只执行 stub，接通服务入口、页/池分配及严格来源释放、CRC32、LoadedImage、基础协议查询和文本输出。
   所有表项具有合法 stub，首轮尚未实现的服务按其签名和规范返回结果，不填空指针或伪报成功。
   发布每 Runtime 直接复制的 FDT/SMBIOS 配置表，无有效 SMBIOS 时生成基础表；复制与表发布通过独立提供者接口完成。
6. 接通镜像返回、故障终止和默认域重建，增加最小 `efi` 管理命令并实现 shell 直接运行 EFI 文件。
   已通过通用 exec binding 接通任务退出/syscall/fault；正常返回回收镜像和栈，故障终止同域活跃镜像并重建默认代次。
   BS/RS/ST 可写且具有合法 SVC stubs，基础分配、CRC、文本输出、LoadedImage 查询及表 patch 已通过原生 EFI 测试；未完成服务返回 EFI_UNSUPPORTED。
   `/dev/efi` 和独立 `efi` 管理命令已支持创建、查询、列举、指定域运行、销毁和终止，并保留完整 EFI_STATUS。
   LoadedImage 已提供 UTF-16 LoadOptions 和实际文件路径；基本协议注册库已实现域隔离和 install/lookup/modify/locate。
   已实现 Open/Close 引用记录及七种属性、信息/GUID 查询、原子多协议事务与 AAPCS64 可变参数、LocateDevicePath 最长前缀。
   LoadImage 快照和链式执行、应用/错误驱动回收、BS/RT 驱动驻留、可写 Unload 回调和 ExitData 池副本已通过原生回归。
   回调使用真实镜像引用和原子调用 pin，阻止卸载和物理句柄复用；生产者退出后新的 EFI 线程继续处理驻留事件。
   独立 DXE 读取层持有完整 FV 快照，校验头部、块映射、扩展头、FFS 文件与校验和，按状态选择更新文件并拒绝重复有效 GUID。
   section 支持 PI_NONE、disposable 和无需处理的 GUID 封装；提取接口限制嵌套/数量/展开容量，缺少必要解码器时返回真实错误。
   DEPEX 独立保存和校验字节码及栈，布尔求值查询调用者提供的协议视图；BEFORE/AFTER 保留顺序约束，SOR 要求显式调度。
   四组 KVM 中固件卷回归 125 项零失败；实际 GenSec/GenFfs/GenFv 输出可提取并执行 ARM64 EFI 应用，退出后资源完整回收。
   FV2、ProcessFirmwareVolume、实际依赖分派和标准/GUID 解码器仍待实现；读取/表达式层通过不代表完整 PI DXE 环境已经可用。
   DriverBinding 的基础连接/解绑、协议打开关系投影、调用者优先/版本排序、递归子设备及 EXCLUSIVE 断开后重试已接通。
   通用 guest upcall 以 typed ops 恢复/回收宿主续执行状态，每次调用使用独立栈；镜像层不依赖控制器操作结构。
   已接通 Platform/Family/Bus Override 的 guest 方法、五级优先排序和新 Binding 出现时的重排；支持原接口验证、Stop/commit/reconnect 和拒绝恢复。
   原生驱动入口新建控制器在 StartImage 返回前自动连接；句柄变化序号与协议通知序号分离，接口删除也会标记幸存句柄。
   同一控制器的多任务事务通过可重入保留和受保护等待串行化；并发回归验证调度恢复及代码/栈/事件/句柄/Pool 的完整页回收。
   驻留事件无人执行时懒创建独立 EL0 派发线程，复用域页表和 service stubs；foreground 执行保持创建者语义，后台只取孤立的镜像通知。
   最后一个通知关闭后派发线程退出；正常销毁先停止等待/启动中的线程再撤销映射，回调故障终止整域并重建默认代次。
   已添加独立协议提供者注册/分派接口，provider/method 使用 enum，服务 stub 不依赖单个设备协议实现。
   SimpleFilesystem 按真实挂载实例发布，挂载观察者在 VFS 锁外更新协议；发布不持有 VFS 引用，打开的 File 才持有卷引用。
   File/File2 已支持卷内 UTF-16 路径、ASCII 大小写匹配、读写/定位/目录/删除/刷新、三类信息和同步完成 token/event。
   路径中的绝对路径及符号链接限定在卷内，根目录的 `..` 返回错误，拒绝穿越其他挂载；关闭地址保留为 tombstone，拒绝旧及跨域 This。
   VFS 元数据接口按后端能力持久设置 tmpfs/FAT/ext 属性、时间和卷标，并返回实际分配空间；FAT 日期粒度和 ext 扩展 inode 限制按格式保留。
   LoadImage 经提供者按 SimpleFilesystem DevicePath 读取真实 VFS 文件；直接 exec 也按所属挂载卷生成路径。
   两条路径都在协议发布前关联 LoadedImage.DeviceHandle 与相对 FilePath；匿名来源保留内存路径回退。
   KVM 1/4 核、ELF 用户空间及 AAVMF 回归通过：EFI 文件系统 27 项、VFS 元数据 144 项，MM 338 项和用户空间 924 项均零失败。
   已发布 BlockIo/2、DiskIo/2 和分区信息；磁盘/分区使用稳定 ID、真实 MBR/GPT 信息和父路径，并提供实际 512/4096 逻辑块视图。
   文件系统主挂载及未挂载 FAT 卷与真实块设备共用 Handle；额外挂载实例通过附加 mount_id 的子路径关联，非块卷保留 vendor 节点。
   IO2 使用真实异步 FIFO；同步请求按序排队，Cancel/Reset 等待所有目标 I/O 收尾，域销毁在撤销映射前取消并排空队列。
   事件 pin 防止关闭/复用导致迟到完成误发；跨 Runtime 及普通块文件的 RMW 共用整盘祖先锁，已挂载兄弟分区保守保护。
   介质代次独立于只读策略；FAT/ext 在每次读写/flush 前验证存在与代次，旧文件关闭不会触及替换介质。
   协议容量提升至 2048；扩大快照/事务改用堆，保留 4 KiB 栈限制。KVM 块协议 108、容量 30 项和全部原有矩阵均通过。
   设备/挂载观察者只合并请求并唤醒预建后台线程；无前台 App 时仍可发现新 FAT 卷并向驻留 DXE 派发 SFS 通知。
   外部/后台提供者活动分别计数，繁忙介质延迟重试，不阻止无关 App 启动；域销毁先排空发现线程，再停止派发和 I/O 后撤销映射。
   最后一次后台或外部调用会补做 DYING 清理；默认域可在旧 I/O 排空期间重建，实际驻留回调故障回归验证映射保留和最终释放。
   VFS 按真实 disk/media/driver 共享匿名块卷 superblock；弱索引不保留设备引用，创建与最后关闭受保护，跨 Runtime 读写保持一致。
   已修正挂载根目录的相对 FilePath，挂载关联测试通过受保护的提供者接口读取，介质更新等待新 SFS 接口而非旧 tombstone。
   KVM 1/4 核、ELF 用户空间及 AAVMF 完整矩阵通过：发现 106、块协议 117、MM 338 和用户空间 924 项均零失败。
   已按真实 TTY 设备发布 SimpleTextIn/InEx/Out，关联标准输入/输出/错误和同设备 Handle；私有状态不依赖可写公开表。
   每个 UART 后端只有一个 RX 线程；独立原始字节订阅不改变 Linux termios、规范输入或其他读取者的游标。
   UART 输入已支持分片 UTF-8/VT100、非阻塞按键、持续就绪的 WaitForKey、Reset 和真实 guest 按键通知；回调按镜像寿命保留和取消。
   TextOut 支持模式、颜色、光标、标准控制字符及 UTF-16 校验；输出先快照字符串，标准输出/错误可使用调用线程的重定向文件。
   提供者遍历在介质暂忙时继续初始化独立提供者，避免无关 FAT 重试阻止 Console 发布。
   KVM 1/4 核、ELF 用户空间及 AAVMF 完整矩阵通过：控制台 18、TTY 72、发现 106、块协议 117 项均零失败，且全部验证真实 UART 输入。
   通用设备移除在可睡眠回调执行期间保留独占调用状态，防止并发重复拆除；KVM 并发/重试回归 15 项通过。
   SerialIo 已通过独立通用串口配置框架接通 PL01x/NS16550；从真实时钟/分频器回读格式，保留 IRQ/收发队列，暂忙重试有界且不持有设备自旋锁。
   物理 TTY Handle 同时提供文本/SerialIo 协议和 UART DevicePath；独立原始订阅、私有软件回环及超时不依赖可修改的公开 Mode。
   完整 KVM 1/4 核、ELF 用户空间及 AAVMF 矩阵验证真实 PL011 收发、二进制字节/CRLF、部分超时、Reset、回环及跨域隔离：SerialIo 31、TTY 84 项均零失败。
   NS16550 配置/控制后端及私有头文件通过单独编译，尚未验证真实 NS16550 硬件；PL011 硬件回环目前只验证控制位设置/回读/恢复。
   普通 input 设备通过通用独立输入流发布物理 SimpleTextIn/InEx、SimplePointer、AbsolutePointer，不消耗 evdev 或 Linux 读取游标。
   输入流在设备事件事务内发布并以 SYN_REPORT 为边界；独立快照/游标、溢出重同步、独占 grab 和拔出后元数据寿命均已验证。
   每 Runtime 保留独立按键/指针队列、私有 Mode、等待事件和镜像寿命通知；物理键盘同时进入标准输入，公开 Mode 修改不改变内核状态。
   默认 US 键盘支持修饰键、锁定键、重复、功能键、Basic Ctrl 转换及真实 LED 输出；指针保留点击/释放帧、触摸板相对派生、压力和多点主触点身份。
   AbsolutePointer Mode/State 按 EDK2 的自然对齐修正为 56/32 字节；声明 BTN_TOUCH 的 tablet 也可通过真实 BTN_LEFT 报告点击。
   完整 KVM 1/4 核、ELF 用户空间及 AAVMF 矩阵通过：EFI input 199、独立输入流 97、evdev 74、MM 338、用户空间 924 项均零失败。
   全部四组使用真实 VirtIO 键盘/鼠标/tablet QMP 注入，验证按键通知、修饰键、相对移动/滚轮、绝对坐标/点击释放及标准输入。
   提供者调用桥按声明的固定参数数量读取 x0..x7 和用户栈，避免将 stub 的 x8/x9 误当作第 9/10 个参数；未知方法不读取 guest 内存。
   栈参数验证 AAPCS64 对齐、完整可读范围和地址溢出，全部读取成功后才调用设备方法；短调用不读取无关栈地址。
   完整 KVM 矩阵中 ABI 回归 35 项均零失败，包含 10 参数快照、跨页、精确页尾、不可读/foreign 地址和真实 TextOut 方法调用；原生 GOP Blt 已验证用户栈内的 Height/Delta。
   通用显示端点复制身份/模式并提供独立 inventory/observer，元数据引用不持有硬件；短期访问按设备串行并保留实际 screen 引用。
   显示拔出阻止新访问，排空当前访问后再拆除客户端/后端；失败在释放移除门禁前恢复访问，拔出后端点副本仍可读且不允许旧设备访问。
   完整 KVM 四组中显示端点回归 57 项均零失败，验证真实模式/刷新回调、失败回滚、后端释放、重新注册及并发访问/移除。
   GOP 在发布前按最大设备模式分配独立连续物理 RAM，VA=真实 PA，并准备当前模式；背景 Runtime 不改变硬件模式和前台归属，App 启动后取得前台，模式切换地址稳定。
   对象所有映射独立于 AllocatePool/AllocatePages，FreePool/FreePages 拒绝释放；真实内存图描述为 LoaderData/WB/XP，Runtime 销毁前解绑图层和刷新线程，再撤销映射回收物理页。
   通用 surface 按设备管理前台图层；每 Runtime 的直接 framebuffer 写入由独立刷新线程检测并通过显示后端呈现，后台 Runtime 不争抢前台。
   完整 KVM 1/4 核、ELF 用户空间及 AAVMF 四组通过：GOP/EDID 76、display endpoint 82、MM 338、用户空间 939 项零失败；初始 framebuffer 不经 SetMode 直接写入后，四张宿主截图的完整 32x32 色块均正确。
   EDID 从 VirtIO GET_EDID 获取真实数据，限制传输长度并校验声明扩展块和校验和；通用显示元数据提供独立快照与平台替换策略，各 Runtime 发布私有只读字节副本及可写协议结构。
   无 EDID 的真实输出子句柄发布 Size=0/NULL；GetEdid 解引用 ChildHandle 地址，返回 caller-FreePool 数据；DONT_OVERRIDE 在缺少有效设备 EDID 时允许替换，空数据不会启用热插拔。
   EDID 更新和拔出后保留旧字节指针到 Runtime 销毁；已覆盖截断、多块、填充、错误校验、输出权限、跨 Runtime 隔离及平台策略。真实后端热插拔事件采集和监视器时序解析/模式过滤仍待补充。
   DXE Override 经通用异步 guest 标量调用队列执行，支持五参数及 EFI_STATUS 返回；协议变更在注册锁外通知，各 Runtime 独立排队、复制校验和应用结果，不修改全局显示元数据。
   GetEdid 调用期间保留逻辑镜像和参数，返回数据仅消费对应 AllocatePool 记录；句柄/接口/函数/协议版本和 EDID 版本变更会取消或丢弃旧请求，无前台 App 时由驻留 dispatcher 执行。
   原生 DXE 的 GetEdid 可以嵌套 AllocatePool、CRC 和 Stall；重装、DONT_OVERRIDE、坏校验、foreign 指针、正在执行时取消、卸载恢复及真实 guest fault/整域回收的 37 项回归通过四组 KVM。
   LoadImage 通过已发布的 SimpleFS/File 方法加载，包括原生提供者的 stub 和 guest DXE；OpenVolume/Open/GetInfo/Read/Close 使用可恢复调用状态机，允许动态 patch 和嵌套 Boot Services。
   没有匹配的文件系统时，非 BootPolicy 优先 LoadFile2 再 LoadFile，BootPolicy 使用 LoadFile；传入剩余 DevicePath，按查询长度分配并限制重试，检查返回字节数后加载实际 PE。
   SourceBuffer 绕过设备读取并按任意匹配 DevicePath 记录来源；LoadFile 变更设备路径后重建完整 LoadedImageDevicePath 并保留文件后缀。原生加载/子镜像元数据、资源回收和 guest fault 的 10 项回归通过四组 KVM，MM 338 和用户空间 939 项零失败。
   通用 PE 资源层独立解析 type/name/language，检查目录/UTF-16 名称/数据范围、初始化 backing、循环/深度/遍历上限和重复类型；资源索引使用命名 enum。
   镜像中的 HII 包列表检查外层 length、逐包边界及 END，并将真实镜像数据指针和 LoadedImage 一起原子发布。App 退出、失败加载、DXE 驻留/卸载和 Runtime 销毁沿用镜像生命周期，不另复制包列表或允许 FreePool/FreePages 释放镜像资源。
   使用 EDK2 GenFw 从 ELF .hii 生成真实只读 PE .rsrc 的 App/DXE 验证直接执行和 LoadImage；四组 KVM 中 PE 31、资源解析 19、HII 31、MM 338、用户空间 939 项零失败。此能力不包含 HII 数据库注册、包内字符串/字体/表单解释或 FormBrowser。
   HII Database 已作为独立域提供者实现十一项方法；按包类型/GUID 更新，删除前同步通知，导出回调更新后才复制最终数据。可恢复提供者调用桥在 guest 回调期间释放互斥锁，同时保持域与调用寿命；支持嵌套服务、自注销、镜像退出及故障回收。键盘布局包含边界检查、UINT16 长度、当前布局副本及变更事件；原生 EFI 和四组 KVM 中数据库 16 项零失败。输入布局消费及完整 DXE 分派仍待实现。
   HII String 与 Database 共用私有包存储及调用锁，五项方法已发布；解析 UCS2/SCSU、single/multi/font、duplicate/skip 和扩展块，修改后重新序列化并保留未识别扩展。按语言保留字符串 ID，支持字体信息查询/Pool 释放、数据库内字体匹配以及新语言 NEW_PACK 回调中的嵌套修改。元数据、实际压缩解码容量和索引扩展均受独立配额约束，扩展块以顺序游标导出。恶意包/配额/域隔离 21 项零失败；ConfigRouting、FormBrowser 和完整 DXE 分派仍待实现。
   已补上 UEFI SCSU 的 DEL 控制码扩展与保留字符检查；定义的 font/size/style 控制码转换为规范 UCS2 形式，原生导出/重新注册保持其内容。字符串回归增至 34 项零失败。HII 图像包已有私有元数据视图和 1/4/8 位调色板、24 位 BGR 像素转换，验证调色板索引/区间、逐行填充、透明索引、重复/跳过 ID、扩展块及压缩数据长度；四组 KVM 中图像包 33 项零失败。
   HII Image 五项方法与 Database/String 原子发布，New/Set 修改真实包，Get 返回只读、独立限额且保留旧内容的 guest 像素视图。绘制支持裁剪、分配、透明读回合成和实际可 patch GOP 方法；通用 guest 回调支持对齐栈上的第九至十六个标量参数。独立 libs/image 复用 LodePNG/TJpgDec 实现 PNG/基线 JPEG，校验尺寸、压缩输入和 JPEG 固定段边界。四组 KVM 中 Image 29 项零失败，覆盖原生 ABI、PNG/JPEG、GOP hook/嵌套调用、导出重新注册、只读写入与回调故障后完整域回收。
   HII ImageEx 与 Decoder 标准协议已原子发布，分别提供六项和三项方法。几何查询独立读取图像头而不生成像素；内置 Decoder 返回受保护的名称数组、可 FreePool 的格式信息及位图，支持半透明 PNG 与现有缓冲区合成。ImageEx 按协议注册顺序选择首个声明支持格式的驻留 DXE，复制压缩数据、保留镜像寿命、验证返回 Pool 来源与尺寸，并在返回后释放外部数据；首个解码器失败不自动尝试后一个，协议重装/删除拒绝旧结果。解码到 GOP 绘制的续执行交接保持同一提供者调用寿命。四组 KVM 中 ImageEx 27 项零失败，覆盖实际 DXE 回调、卸载保护、非法返回、协议自删除、驱动卸载、GOP 绘制及回调故障完整域回收。内置 JPEG 仍仅解码基线格式，更复杂编码由外部协议提供；ConfigRouting/FormBrowser 和完整 DXE 分派仍待实现。
   HII Font/SimpleFont 包已通过共同解析层校验，建立仅按实际字形分配的稀疏索引，保留默认字格变更、多字形、duplicate/skip、扩展块、有符号偏移和步进。普通字形按逐行位图生成覆盖值，简单宽字形正确读取两列独立的十九行数据；简单字体索引用无额外分配的堆排序规范化，元数据和像素扩展分别设限。数据库导入和字符串字体注册共用该层；四组 KVM 中字体包 36 项零失败，覆盖实际 EFI 导入/更新失败保护/字体注册/导出重新注册和资源回收。
   HII Font 四项方法已原子发布。字体目录受配额限制，枚举游标按域保留源身份，未请求句柄的查询不分配游标；GetGlyph 返回可 FreePool 的字形及位图，系统字库复用 thin-ascii，缺字用替换字形并返回警告。文本绘制支持字体选择/缩放/样式、默认或导入字形、有符号度量、显式断行/换行、裁剪及整字/整行裁剪，输出按输入字符索引排列的列信息和行信息；StringId 绘制使用真实字符串包和十二参数 ABI。独立覆盖掩码支持黑色透明前景，整字/整行裁剪保留目标像素；GOP 续执行负责成功后发布行列信息，回调释放输出内存时返回错误并回收暂存 Pool。四组 KVM 中 Font 34 项零失败，覆盖方法、精确像素、枚举无隐藏分配、行列/栈 ABI、样式控制、GOP 及故障完整回收。
   同名、同尺寸、同样式的后续字体包补充缺少字形，已存在字形保持先注册的定义，枚举不重复返回同一字体。断行实现 UEFI 列出的空格、连字符、零宽空格及成对长破折号规则；字体控制会覆盖冲突的 ANY/SYS 掩码。非间距字形透明叠加到前一字格，不增加步进。负边缘可在 BltX 前的有效区域绘制，列信息包含字形偏移和 BltX；整字/整行裁剪按实际覆盖像素判断，行宽/行高不越出整裁剪边界。空 Language 使用域内 PlatformLang，无变量时使用 en-US，并拒绝无终止符或过长的变量。FontEx、外部字形生成器、完整 Unicode 布局和样式精度仍需后续验收。
   FontEx/字形生成器已定义标准五项/两项方法 ABI，包含精确的可写 GlyphBuffer 参数类型。变量字形按总像素位数确定有界长度，保留生成器私有编码；生成的稀疏 Font 包可以由真实 HII 包解析层导入。可跨回调保存的字体目录复制源字节并保持原句柄/偏移身份，普通同步 Font 继续借用源数据。几何查询与绘制共用有符号缩放规则，支持变量字形但不分配像素，也不会用替换字形掩盖缺字。四组 KVM 中基础检查 32 项零失败。
   FontEx 五项方法已与其它 HII 协议原子发布。缺字按注册顺序调用驻留生成器，保留首个支持者并传播其真实错误；生成结果加入可导出/重导入的真实 Font 包，返回前同步派发 NEW_PACK 通知。已有变量格式通过 GenerateGlyphImage 绘制；深浅背景探测仅取得裁剪覆盖范围，实际颜色另外在真实目标背景上绘制，保留彩色、抗锯齿和黑色前景。文本按输入顺序处理普通/生成字形，使用原始可 patch GOP 回调读取背景及输出，行列信息仍由最终绘制完成后发布。私有格式的尺寸/样式变更交给生成器按新字体身份生成，避免放大预混合颜色时误用邻近像素背景。系统字体扩展同样遵守此规则。独立生成/绘制镜像 pin、协议身份检查、分配来源和调用状态保护覆盖卸载、自删除及故障回收；并发安装首个定义时返回 MEDIA_CHANGED。GetGlyphInfo 不调用像素生成，GetFontInfoEx 共用原有枚举。四组 KVM 中 FontEx 18 项零失败，覆盖真实驻留 DXE、透明位图/GOP、十二参数 ABI、字体包更新通知重入、导出重导入、变换、错误和两种回调故障后的完整 Runtime 回收。ConfigRouting/FormBrowser、完整 Unicode 布局与样式精度及完整 DXE 依赖分派仍待验收。
   ConfigRouting 六项方法已与 HII 协议原子发布。配置字符串共同解析 GUID 原始字节、UTF16 NAME、完整二进制 PATH、块范围、普通名称及 ALTCFG；输入和合并输出均受配额限制。BlockToConfig 按标准数值格式输出，ConfigToBlock 保留未指定字节、支持奇数位数/前导零/重叠范围，语法错误前的合法更新保留，缓冲区不足或查询大小时不写数据；成功返回最高修改索引，短缓冲返回所需长度。GetAltConfig 按语义筛选并移除 ALTCFG，输出可 FreePool。提取和应用按精确设备路径分发各子配置，导出调用每个 ConfigAccess 的空请求；回调输入独立保留，原始 Progress 正确映回调用者字符串。协议和路径身份、可写路径内容、结果 Pool 来源和终止符检查覆盖自删除/动态路径变化/非法返回；镜像 pin 允许嵌套转换调用但阻止卸载，异常只终止所属 Runtime。四组 KVM 中 ConfigRouting 26 项零失败，覆盖真实双设备驻留 DXE、六项方法、备用筛选、错误位置、多请求/导出/部分应用、域隔离和两种回调故障完整回收。FormBrowser、IFR 存储解释/无需 ConfigAccess 的 EFI 变量后端、完整 DXE 依赖分派和后续阶段仍待实现。
   IFR 已有具备配额的作用域解析和独立表单集/类 GUID/表单 ID/变量存储元数据，区分 buffer、name/value 和 EFI 三种存储，校验非零及重复 ID、名称/长度/作用域边界并保留独立名称。直接 EFI 变量后端根据真实 Forms 包声明和包内 DevicePath 匹配配置，读取域内变量；有 ConfigAccess 时优先使用驱动回调。支持头部请求提取全部数据、多存储提取/应用，以及与驱动导出合并。变量尺寸/属性必须匹配声明，范围或语法错误不提交变量；保留未指定字节。通用内核变量事务在 variable_lock 内取得最新值、在私有副本应用局部修改，成功才替换，避免并发更新丢失。四组 KVM 中 IFR 存储 46 项零失败，覆盖真实 EFI 包导入/变量路由/尺寸与属性错误、元数据校验及两线程累计 256 次更新。FormBrowser2 ABI 已定义但尚未发布；交互浏览、问题/选项/表达式/默认值解释、未提交状态和完整 ConfigAccess 浏览回调仍待实现，结构解析不代表完整 IFR 语义验收。
   内部 dispatcher 等待 syscall 不再登记无关外部设备刷新，避免空闲 Runtime 销毁间歇返回 EBUSY；取消定时器后排空既有通知，再验证销毁，四组矩阵及额外八次四核回归通过。
   原生 PE 回归验证 QueryMode Pool 来源、四种 Blt、重叠复制、Delta/溢出/边界、公开 Mode 指针 patch；内核回归验证 PTE 物理恒等映射、跨 Runtime/只读缓冲区和拔出后的独立 RAM 寿命。
   AAVMF 的 PCI 停机前先排空并解绑 ConOut，避免禁用 bus mastering 后固件 VirtIO-GPU 日志输出永久等待。
   EBS 后显示交接、其他 UART/USB/虚拟串口的 SerialIo、任意重定向输入、完整 HII/Unicode 键盘布局及物理总线路径仍待实现。
   原始写入保护目前以整盘为范围；更细的挂载区间保护和完整物理总线路径仍待实现。
   完整 Unicode Collation、扩展 MBR/El Torito 分区格式、完整设备驱动 Stop/移除生命周期仍待实现。
   设备提供者及其消费者完整生命周期仍待实现；未成功 Stop 时保留原引用并恢复已经断开的驱动。
   内存图回归暴露并修复了 ARM64 TPIDR_EL0 未保存导致的主线程 TLS 丢失；异常入口保存新值，exec 清理旧 TLS，强制调度回归已通过。
   独立 firmware table 注册层已验证 FDT/SMBIOS 源并为每域直接复制，SMBIOS2/3 内嵌物理地址与校验和会修正，缺少源时生成基础 SMBIOS3。
   已在宿主页分配器启动前保留固件配置数组和 SMBIOS 来源区间；AAVMF KVM 启动已验证真实 SMBIOS3 继承及 HelloWorld。
   InstallConfigurationTable 的 GUID 唯一性、替换/删除及 ST CRC 更新已接入。Provider 33 项、域副本隔离 19 项通过；这不代替完整物理内存图或 EBS 验收。
   Runtime 易失变量库通过 mutex 保证事务替换、容量限制及域隔离；调用桥校验 guest 指针和 UINT32 标量，支持 GetTime 和高位单调计数。
   Boot Services 事件使用域内对象及自旋锁，检查状态与注册等待在同一锁序下完成；分配、释放和 guest 内存复制放在锁外。
   已支持可嵌套 guest 通知、TPL 掩蔽、FIFO/合并、Wait/Check 恢复和事件组；内存图/配置表通知已接通。
   定时通知可在不执行服务调用和计数器读取的 guest 循环中触发并完整恢复通用/SIMD 寄存器；回调故障终止整域并重建默认域。
   ELF 执行绑定提供通用返回用户态 hook，EFI 层独立实现回调和只读 ARM 计数器寄存器模拟；EBS/SetVirtualAddressMap 阶段转换仍待实现。
7. 完成测试代码后统一构建与运行首轮验收，依据问题补修，再按功能拆分英文源码/测试提交；不提交 agents 报告。

### 9.3 首轮通过条件

- 未修改的 ARM64 EDK II HelloWorld 正常执行，EFI_STATUS 可被管理命令完整查询，正常成功退出不杀死 Runtime。
- `.efi` 直接执行确实走格式探测；同架构 ELF 和 Linux syscall ABI 保持可用。
- 同域镜像可访问其共同表和资源，不同域的映射和句柄相互隔离；独立栈不重叠。
- BS/RS/ST 可 patch，保存的原 stub 可再次调用；服务参数含 EFI_STATUS 高位及栈参数时不截断。
- 畸形 PE、越界指针和非法访问产生确定性失败，宿主继续运行；默认域重建使用新代次。
- 重复执行和销毁没有物理页、mm、句柄或线程引用泄漏；编译保留 LTO，输出目录和并行度遵守当前约束。
- 内核/用户 Code/Data 分类真实；标准释放 API 不能回收镜像、表、栈、Pool 的内部 page backing 或其他 Runtime 的分配。
- FDT/SMBIOS 副本的指针/内部地址、校验和和 memory type 正确，运行时修改不影响宿主；没有 SMBIOS 的平台自动提供基础表。

第一阶段不依赖第四阶段的 Windows 镜像或完整 ACPI 内容。第 8 节剩余事项按所属阶段解决，
遇到影响行为或验收的关键选择时记录证据并确认，不阻止已确定的基础实现。
