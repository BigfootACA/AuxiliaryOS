/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_KEXEC_H
#define KERNEL_CORE_KEXEC_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>

struct mm_pinned_region;
typedef struct kexec_plan kexec_plan;

typedef enum kexec_entry_kind{
	KEXEC_ENTRY_ARM64_IMAGE,
	KEXEC_ENTRY_ARM64_CONTINUATION,
	KEXEC_ENTRY_ARM64_RAW,
}kexec_entry_kind;

typedef enum kexec_execution_level{
	KEXEC_LEVEL_EL1=1,
	KEXEC_LEVEL_EL2=2,
}kexec_execution_level;

typedef enum kexec_memory_permission{
	KEXEC_MEMORY_READ=0x01,
	KEXEC_MEMORY_WRITE=0x02,
	KEXEC_MEMORY_EXECUTE=0x04,
}kexec_memory_permission;

typedef enum kexec_plan_state{
	KEXEC_PLAN_BUILDING,
	KEXEC_PLAN_PREPARING,
	KEXEC_PLAN_READY,
	KEXEC_PLAN_QUIESCING,
	KEXEC_PLAN_QUIESCED,
	KEXEC_PLAN_COMMITTED,
	KEXEC_PLAN_CANCELLED,
}kexec_plan_state;

typedef enum kexec_backend_capability{
	KEXEC_BACKEND_ARM64_IMAGE=0x01,
	KEXEC_BACKEND_ARM64_CONTINUATION=0x02,
	KEXEC_BACKEND_EL1=0x04,
	KEXEC_BACKEND_EL2=0x08,
	KEXEC_BACKEND_STOP_CPUS=0x10,
	KEXEC_BACKEND_STOP_DMA=0x20,
	KEXEC_BACKEND_STOP_TASKS=0x40,
	KEXEC_BACKEND_STOP_IRQS=0x80,
	KEXEC_BACKEND_MMU_OFF=0x100,
	KEXEC_BACKEND_ARM64_MMU=0x200,
	KEXEC_BACKEND_ARM64_RAW=0x400,
}kexec_backend_capability;

/* Resources are physical. A translated continuation supplies authorized
 * physical PC/SP backing separately from its final virtual register values. */
typedef struct kexec_target{
	kexec_entry_kind kind;
	kexec_execution_level level;
	uint64_t pc;
	uint64_t sp;
	uint64_t registers[31];
	uint64_t vectors[64];
	uint64_t condition;
	uint32_t fpsr;
	uint32_t fpcr;
	uint64_t physical_pc;
	uint64_t physical_sp;
	bool translated;
}kexec_target;

typedef struct kexec_move{
	uint64_t source;
	uint64_t destination;
	size_t size;
}kexec_move;

typedef int(*kexec_source_reader)(void*context,size_t offset,void*buffer,size_t length);

/* All reversible callbacks run with scheduling/IRQs available, without core
 * locks. prepare allocates resources only; release handles partial prepare.
 * rollback undoes partial or successful quiesce before release frees resources.
 * commit is the irreversible boundary, must not return and must consume only
 * previously prepared/pinned resources. Its control block, code and stack must
 * survive every destination write. No lazy allocation after quiesce. */
typedef struct kexec_backend_ops{
	const char*name;
	uint32_t capabilities;
	int(*prepare)(kexec_plan*plan,void*context);
	int(*quiesce)(kexec_plan*plan,void*context);
	void(*rollback)(kexec_plan*plan,void*context);
	void(*release)(kexec_plan*plan,void*context);
	void(*commit)(kexec_plan*plan,void*context);
}kexec_backend_ops;

extern kexec_plan*kexec_plan_create(const kexec_target*target);
/* The owner serializes destruction with all other callers and borrowed views. */
extern int kexec_plan_destroy(kexec_plan*plan);
extern kexec_plan_state kexec_plan_get_state(const kexec_plan*plan);
extern int kexec_plan_preserve(kexec_plan*plan,struct mm_pinned_region*memory,size_t offset,size_t size,uint32_t permissions);
/* The image's DTB was built from this reservation snapshot. */
extern void kexec_plan_track_reserved_generation(kexec_plan*plan,uint64_t generation);
/* The image's DTB was built from this reservation-map snapshot. */
extern void kexec_plan_track_physical_reservation_generation(kexec_plan*plan,uint64_t generation);
/* Memory that hardware keeps using after handoff; the next OS must not reuse it. */
#define KEXEC_RESERVED_MAX 32U
#define KEXEC_RESERVED_SEAL_MAX 128U
typedef struct kexec_reserved_range{
	uint64_t base;
	uint64_t size;
}kexec_reserved_range;
/* Locked copy of the physical reservations and their change generation. */
extern int kexec_reserved_snapshot(kexec_reserved_range*out,size_t capacity,size_t*count,uint64_t*generation);
/* Atomically validate target ranges against reservations, then block new overlaps. */
extern int kexec_reserved_seal(const kexec_reserved_range*ranges,size_t count,const uint64_t*generation);
extern void kexec_reserved_unseal(void);
extern int kexec_reserve_physical(uint64_t base,uint64_t size);
extern bool kexec_physical_reserved(uint64_t address);
extern bool kexec_physical_reserved_range(uint64_t address,size_t size);
extern bool kexec_physical_ram(uint64_t address,size_t size);
/* Bytes from address, at most limit, that share its reservation, reported in *covered. */
extern uint64_t kexec_physical_reserved_extent(uint64_t address,uint64_t limit,bool*covered);
/* Changes whenever a reservation is added. */
extern uint64_t kexec_reserved_generation(void);
/* The caller's source is snapshotted immediately. Targets may replace old
 * kernel RAM, but must be disjoint from each other and retained resources. */
extern int kexec_plan_stage(kexec_plan*plan,uint64_t destination,const void*data,size_t size,size_t memory_size,uint32_t permissions);
/* Snapshot from a bounded reader without a second whole-image allocation.
 * The callback may sleep, returns a positive errno, and is never retained. */
extern int kexec_plan_stage_read(
	kexec_plan*plan,uint64_t destination,kexec_source_reader reader,void*context,
	size_t size,size_t memory_size,uint32_t permissions
);
extern size_t kexec_plan_staging_limit(void);
extern int kexec_plan_prepare(kexec_plan*plan,const kexec_backend_ops*backend,void*context);
extern int kexec_plan_quiesce(kexec_plan*plan);
extern int kexec_plan_cancel(kexec_plan*plan);
extern noreturn void kexec_plan_commit(kexec_plan*plan);
extern const kexec_target*kexec_plan_target(const kexec_plan*plan);
/* Refresh a retained continuation without allocating or changing any resource
 * or relocation. Entry kind/EL cannot change after initial plan creation. */
extern int kexec_plan_update_target(kexec_plan*plan,const kexec_target*target);
/* Backend callbacks may borrow these views after move preparation. Other callers
 * serialize access with cancel/destroy. No host pointer is a physical address;
 * a backend copies this list to retained physical memory before quiesce. */
extern const kexec_move*kexec_plan_moves(const kexec_plan*plan,size_t*count);
/* Backend prepare only: owned pinned backing outside every destination. */
extern struct mm_pinned_region*kexec_plan_control_alloc(kexec_plan*plan,unsigned order);
extern int kexec_arm64_image_target(const void*header,size_t file_size,uint64_t address,uint64_t dtb,kexec_target*target,size_t*size);

#endif
