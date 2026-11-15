/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIRT_ENGINE_H
#define KERNEL_VIRT_ENGINE_H

#include<kernel/virt/memory.h>
#include<kernel/virt/platform.h>
#include<kernel/core/initdata.h>

typedef enum virt_engine_kind{
	VIRT_ENGINE_AUTO,
	VIRT_ENGINE_ARM64_NVHE,
	VIRT_ENGINE_ARM64_VHE,
	VIRT_ENGINE_GUNYAH_DOWNSTREAM,
	VIRT_ENGINE_GUNYAH_UPSTREAM,
}virt_engine_kind;

typedef enum virt_architecture{
	VIRT_ARCH_ARM64=1,
}virt_architecture;

typedef enum virt_run_model{
	VIRT_RUN_BOUNDED,
	VIRT_RUN_PROXY,
}virt_run_model;

typedef enum virt_capability{
	VIRT_CAP_STATE=1U<<0,
	VIRT_CAP_IMAGE_BOOT=1U<<1,
	VIRT_CAP_DEDICATED_MEMORY=1U<<2,
	VIRT_CAP_MMIO_COMPLETION=1U<<3,
	VIRT_CAP_DOORBELL=1U<<4,
	VIRT_CAP_MEMORY_SHARE=1U<<5,
	VIRT_CAP_MEMORY_LEND=1U<<6,
	VIRT_CAP_IRQFD=1U<<7,
	VIRT_CAP_IOEVENTFD=1U<<8,
}virt_capability;

typedef struct virt_boot{
	uint64_t address;
	uint64_t entry;
	uint64_t dtb_offset;
	uint64_t dtb_size;
	bool lend;
}virt_boot;

typedef enum virt_engine_feature{
	VIRT_ENGINE_BOUNDED_RUN=1U<<0,
	VIRT_ENGINE_SHARED_TRANSLATION=1U<<1,
	VIRT_ENGINE_REPLACE_MEMORY=1U<<2,
	VIRT_ENGINE_FP_STATE=1U<<3,
	VIRT_ENGINE_INVALIDATE_MEMORY=1U<<4,
	VIRT_ENGINE_CPU_IRQ_LINES=1U<<5,
	VIRT_ENGINE_ARM_GIC_SYSREGS=1U<<6,
	VIRT_ENGINE_UNCHANGED_TRANSLATION_WRITES=1U<<7,
	VIRT_ENGINE_ARM64_NV_EL2=1U<<8,
	VIRT_ENGINE_ARM64_NV_FAULT_TRAPS=1U<<9,
	VIRT_ENGINE_ARM64_NV_TRANSLATION_READS=1U<<10,
	VIRT_ENGINE_ARM64_NV_AT=1U<<11,
	VIRT_ENGINE_ARM64_NV_REGISTERS=1U<<12,
	VIRT_ENGINE_ARM64_NV_SCTLR_WRITES=1U<<13,
	VIRT_ENGINE_ARM64_NV_ZERO_VBAR=1U<<14,
	VIRT_ENGINE_ARM64_NV_RESTORE_VBAR=1U<<15,
	VIRT_ENGINE_ARM64_NV_AT_TRANSLATION_FAULTS=1U<<16,
	VIRT_ENGINE_ARM64_NV_CONTEXT=1U<<17,
	VIRT_ENGINE_ARM64_NV_LOWER_CONTROLS=1U<<18,
	/* Guest HVC exits expose the immediate and the complete register bank.
	 * Proxy engines must not advertise forwarding they do not implement. */
	VIRT_ENGINE_HVC_EXIT=1U<<19,
	VIRT_ENGINE_ARM64_NATIVE_POU=1U<<20,
}virt_engine_feature;

/* Optional architecture groups supplement, rather than resize, the base
 * register ABI. Unknown groups return ENOTSUP; sizes must match exactly. */
typedef enum virt_state_group{
	VIRT_STATE_GROUP_ARM64_NV_CONTEXT=1,
	VIRT_STATE_GROUP_ARM64_NV_LOWER=2,
	VIRT_STATE_GROUP_ARM64_DEBUG=3,
}virt_state_group;

typedef enum virt_run_flag{
	/* Complete identical translation writes internally, including their real
	 * architectural MSR effects. Changed writes still exit. The caller must
	 * keep any frontend-shared translation model stable until run returns. */
	VIRT_RUN_UNCHANGED_TRANSLATION_WRITES=1U<<0,
	/* ARM64 NV=1/NV1=1/AT=1, NV2=0: physical EL1 reports EL2 and uses
	 * non-VHE EL2 descriptor permissions. The state bank still describes
	 * the effective physical EL1 registers. The client handles virtual
	 * system/ERET exits, including lower translation-register reads when
	 * NV_TRANSLATION_READS is advertised. Do not combine with unchanged writes. */
	VIRT_RUN_ARM64_NV_EL2=1U<<1,
	/* With NV_EL2, separately trap MRS/MSR of lower ESR_EL1/FAR_EL1.
	 * Physical NATIVE_ESR/FAR then hold the active virtual EL2 fault bank;
	 * the client owns and emulates accesses to the lower EL1 bank. */
	VIRT_RUN_ARM64_NV_FAULT_TRAPS=1U<<2,
	/* With NV_EL2, complete S1E2R/W internally only after both the active
	 * S1 walk and a matching S1+S2 permission check succeed. PAR reports
	 * the S1 IPA, never host backing. Faults and lower-bank AT still exit.
	 * Budget expiry leaves the pending instruction for the next run. */
	VIRT_RUN_ARM64_NV_AT=1U<<3,
	/* With NV_EL2 and a stable shared control snapshot, read canonical
	 * SCTLR_EL2 from its representable effective bank; mirror VBAR_EL2
	 * reads/identical writes and keep TPIDR_EL2 in state.tpidr_el2. Changed
	 * VBAR and every SCTLR write still exit for client validation. */
	VIRT_RUN_ARM64_NV_REGISTERS=1U<<4,
	/* With NV_EL2, normalize canonical SCTLR_EL2 RES1 fields and complete
	 * only exact unchanged writes, including the effective physical MSR.
	 * The caller retains a stable shared control snapshot and must perform
	 * any required first-write notification before opting in. Other writes
	 * still exit. Independent of NV_REGISTERS read/thread assistance. */
	VIRT_RUN_ARM64_NV_SCTLR_WRITES=1U<<5,
	/* With NV_EL2, complete VBAR_EL2 writes whose canonical value is zero.
	 * Other changed vectors still exit for client authorization. The client
	 * imports the resulting NATIVE_VBAR into its logical EL2 bank after run.
	 * This does not authorize reads, lower-bank access or other registers. */
	VIRT_RUN_ARM64_NV_ZERO_VBAR=1U<<6,
	/* With NV_EL2, restore only the canonical nonzero NATIVE_VBAR installed
	 * at this run's entry, even after a separately authorized zero write.
	 * The caller authorizes the full vector RX range and guarantees that its
	 * S1 descriptors, control snapshot and physical access remain stable for
	 * the entire run. Authorization expires on return, including interrupts.
	 * After memory publication the first entry retains ordinary client exits
	 * so a proof predating that publication cannot authorize restoration.
	 * Reads, zero writes and different vectors retain their own policies. */
	VIRT_RUN_ARM64_NV_RESTORE_VBAR=1U<<7,
	/* Requires NV_EL2 and NV_AT. Complete only hardware S1 translation
	 * faults at levels0..3 (FST4..7, S=0, PTW=0), reporting normalized
	 * PAR F/FST/RES1. Other faults keep their existing client exit and PAR.
	 * The independent deadline still leaves an unstarted AT unconsumed. */
	VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS=1U<<8,
	/* Requires NV_EL2. Use the independently installed private NV context
	 * for HCR_EL2, ELR/SPSR/ESR/FAR_EL2 and inactive lower SP_EL1 accesses.
	 * HCR accepts only RW/TGE and never writes the physical monitor HCR.
	 * Actual hardware exceptions exit before shadow-bank access. Shared
	 * translation, vector changes and ERET/HVC retain normal client exits. */
	VIRT_RUN_ARM64_NV_CONTEXT=1U<<9,
	/* Requires NV_EL2 and a leased inactive lower snapshot. Read its five
	 * EL1 controls without exposing the active physical virtualEL2 bank.
	 * Pending hardware exceptions and deadline expiry retain full exits. */
	VIRT_RUN_ARM64_NV_LOWER_CONTROLS=1U<<10,
	/* Requires NV_LOWER_CONTROLS plus prior first-write notification and
	 * current TTBR authorization. Complete only identical logical writes;
	 * SCTLR normalizes the AArch64-only ITD/SED fields. No physical MSR is
	 * performed on the active virtualEL2 controls. A memory publication
	 * revokes this grant until the client has an ordinary exit to recheck. */
	VIRT_RUN_ARM64_NV_LOWER_WRITES=1U<<11,
	/* Run cached EL1 PoU maintenance under the installed guest VMID.
	 * Set/way maintenance still exits. Incompatible with virtual EL2. */
	VIRT_RUN_ARM64_NATIVE_POU=1U<<12,
}virt_run_flag;

typedef enum virt_cpu_line{
	VIRT_CPU_IRQ,
	VIRT_CPU_FIQ,
}virt_cpu_line;

typedef enum virt_exit_reason{
	VIRT_EXIT_NONE,
	VIRT_EXIT_HVC,
	VIRT_EXIT_SMC,
	VIRT_EXIT_MMIO,
	VIRT_EXIT_SYSREG,
	VIRT_EXIT_WFI,
	VIRT_EXIT_WFE,
	VIRT_EXIT_INTERRUPT,
	VIRT_EXIT_TIMESLICE,
	VIRT_EXIT_FAULT,
	VIRT_EXIT_CANCELLED,
	VIRT_EXIT_INTERNAL,
	VIRT_EXIT_ERET,
	VIRT_EXIT_MMIO_DATA,
	VIRT_EXIT_SHUTDOWN,
}virt_exit_reason;

typedef struct virt_exit{
	virt_exit_reason reason;
	uint64_t memory_generation;
	bool memory_invalidated;
	union{
		struct{
			uint64_t address;
			uint64_t data;
			unsigned size;
			bool write;
		}mmio;
		struct{
			uint64_t esr;
			uint64_t far;
			uint64_t hpfar;
			uint64_t vector;
		}arm64;
	};
}virt_exit;

typedef struct virt_engine_info{
	/* What the provider promises its guests; NULL is not a provider. */
	const virt_platform*platform;
	const char*name;
	virt_engine_kind kind;
	virt_architecture architecture;
	unsigned features;
	unsigned capabilities;
	virt_run_model run_model;
	unsigned max_vcpus;
	unsigned min_ipa_bits;
	unsigned max_ipa_bits;
	unsigned max_budget_us;
	size_t state_size;
	size_t max_memory_size;
}virt_engine_info;

/* Providers have kernel-image lifetime. Register-capable providers share
 * their architecture's state ABI. Bounded providers must preempt execution
 * within the requested budget even with guest IRQs masked; proxy providers
 * accept zero budget and return according to their hypervisor's run model.
 * stop only posts a cancellation request and must never block or allocate.
 * replace_memory is transactional: any error retains the previous root. */
typedef struct virt_engine_ops{
	int(*probe)(virt_engine_info*info);
	int(*create_vm)(virt_memory_view*memory,void**backend);
	/* Failure leaves the backend and every retained owner record intact. */
	int(*destroy_vm)(void*backend);
	int(*replace_memory)(void*backend,virt_memory_view*memory);
	/* Allocation-free synchronous descriptor retirement + TLB completion;
	 * may run under a source-MM spinlock while guest execution is active. */
	int(*invalidate_memory)(void*backend);
	int(*create_vcpu)(void*vm,unsigned id,void**backend);
	void(*destroy_vcpu)(void*backend);
	int(*get_state)(void*backend,void*state);
	int(*set_state)(void*backend,const void*state);
	/* Optional native boot and trap decoding for the managed bus frontend. */
	int (*boot_vcpu)(void *backend, const virt_boot *boot);
	int (*frontend_exit)(void *backend, virt_exit *exit);
	int(*get_state_group)(void*backend,virt_state_group group,void*state,size_t size);
	int(*set_state_group)(void*backend,virt_state_group group,const void*state,size_t size);
	int(*run)(void*backend,unsigned budget_us,virt_exit*exit);
	int(*run_flags)(void*backend,unsigned budget_us,unsigned flags,virt_exit*exit);
	void(*stop)(void*backend);
	/* Nonblocking and concurrent with run; reflected by the next bounded
	 * guest entry. The caller retains the vCPU for this operation. */
	int(*set_interrupt)(void*backend,virt_cpu_line line,bool asserted);
	int(*alloc_memory)(void*backend,size_t size);
	int(*copy_memory)(void*backend,size_t offset,void*data,size_t size,bool write);
	int(*boot)(void*backend,const virt_boot*boot);
	int(*halt_vm)(void*backend);
	int(*reset_vm)(void*backend);
	int(*reclaim_memory)(void*backend);
	int(*complete_mmio)(void*backend,uint64_t data,bool fault);
	int(*doorbell)(void*backend,unsigned label,uint64_t flags);
	/* Assert or deassert a guest SPI at the provider's interrupt controller.
	 * A provider without one leaves it NULL and devices see ENOTSUP. */
	int(*set_irq_level)(void*backend,unsigned intid,bool asserted);
	int(*shutdown_vm)(void*backend);
}virt_engine_ops;

typedef struct virt_engine{
	const char*name;
	virt_engine_kind kind;
	unsigned priority;
	const virt_engine_ops*ops;
}virt_engine;

extern int virt_engine_query(virt_engine_kind kind,virt_engine_info*info);

#define REGISTER_VIRT_ENGINE(_engine) INITDATA(virt_engine_##_engine,INITDATA_VIRT_ENGINE,&(_engine))

#endif
