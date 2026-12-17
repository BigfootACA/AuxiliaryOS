/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_INTERACTION_DISPLAY_GFX2D_H
#define _KERNEL_INTERACTION_DISPLAY_GFX2D_H

#include<sys/gfx2d.h>
#include<kernel/interaction/display/display-core.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/page.h>
#include<kernel/mm/shmem.h>
#include<kernel/soc/dma-buffer.h>

#define GFX2D_FORMAT(fmt) (1ULL<<(fmt))
#define GFX2D_FORMATS ((1ULL<<(FORMAT_A8+1))-4)
#define GFX2D_MAX_ENGINES 16U

typedef struct gfx_bo gfx_bo;
typedef struct gfx2d_op gfx2d_op;
typedef struct gfx2d_queue gfx2d_queue;
typedef struct gfx2d_engine gfx2d_engine;
typedef struct gfx2d_ops gfx2d_ops;
typedef struct gfx2d_binding gfx2d_binding;
typedef struct gfx_bo_mapping gfx_bo_mapping;
typedef struct gfx_bo_dma_mapping gfx_bo_dma_mapping;
typedef struct gfx_bo_reservation gfx_bo_reservation;
struct display_fence;
typedef struct gfx2d_write_reservation{
	struct gfx2d_queue*queue;
	uint64_t sequence;
}gfx2d_write_reservation;

struct gfx_bo_page_span;

struct gfx_bo{
	uint32_t width,height;
	size_t stride,size;
	color_format format;
	page*const*pages;
	size_t npages;
	/* The bytes used in each page, sorted by page, so alias checks stay linear. */
	struct gfx_bo_page_span*page_index;
	size_t page_index_count;
	void*cpu;
	file*memfd;
	uint64_t offset;
	shmem_kmapping*mapping;
	dma_buffer_view*dma;
	/* A DMA-backed BO can be programmed without an intermediate surface. */
	dma_addr_t dma_address;
	device*dma_device;
	gfx_bo_dma_mapping*dma_mapping;
	gfx_bo_mapping*mappings;
	unsigned refs;
	/* Direct scanout is restricted to kernel-owned immutable DMA views. */
	unsigned scanout_refs;
	const void*scanout_owner;
	spinlock scanout_lock;
	bool scanout_lock_initialized;
	bool writable,uncached,backing_valid;
	bool scanout_immutable;
	/* Private aliases require CPU acquire under the buffer's owner lock. */
	bool cpu_managed,gpu_dirty;
	int cpu_error;
	/* Reservation state is shared by GFX2D writers and native presents. */
	gfx_bo_reservation*reservation;
};

struct gfx2d_op{
	struct gfx2d_cmd cmd;
	gfx_bo*src;
	gfx_bo*dst;
};

struct gfx2d_binding{
	const gfx2d_op*op;
	void*src,*dst;
};

struct gfx2d_ops{
	/* Optional on-demand diagnostics, with a live engine callback reference. */
	void(*profile)(gfx2d_engine*engine,ipcbus_writer*writer);
	/* Release mappings at final BO put or after engine callbacks drain. */
	bool persistent_maps;
	/* No allocation, mapping, submission or destination writes. */
	int(*check_op)(gfx2d_engine*engine,const gfx2d_op*op);
	/* Task context; return only once writes are visible to the next op. */
	int(*exec)(gfx2d_engine*engine,const gfx2d_op*op,void*src,void*dst);
	/* ENOTSUP/EBUSY must leave every destination unchanged. */
	int(*batch)(gfx2d_engine*engine,const gfx2d_binding*ops,size_t count);
	int(*map)(gfx2d_engine*engine,gfx_bo*bo,bool write,void**mapping);
	void(*unmap)(gfx2d_engine*engine,gfx_bo*bo,bool write,void*mapping);
	int(*compose)(
		gfx2d_engine*engine,screen*output,
		const display_layer_view*layers,size_t layer_count,const area*dirty
	);
	int(*fill)(gfx2d_engine*engine,screen*output,const area*dirty,color fill);
	int(*copy)(
		gfx2d_engine*engine,screen*output,const area*dest,
		const void*src,size_t src_stride,color_format src_format,const area*src_rect
	);
};

struct gfx2d_engine{
	const char*name;
	const gfx2d_ops*ops;
	uint32_t caps;
	uint64_t formats;
	void*private_data;
	gfx2d_engine*next;
	gfx2d_engine*previous;
	gfx_bo_mapping*mappings;
	completion callbacks_idle;
	unsigned callbacks;
	bool registered;
	bool unregistering;
	bool validated;
};

extern int gfx_bo_create(uint32_t width,uint32_t height,size_t stride,color_format fmt,gfx_bo**out);
extern int gfx_bo_create_cached(uint32_t width,uint32_t height,size_t stride,color_format fmt,gfx_bo**out);
extern int gfx_bo_create_private(uint32_t width,uint32_t height,size_t stride,color_format fmt,gfx_bo**out);
extern int gfx_bo_cpu_acquire(gfx_bo*bo);
extern int gfx_bo_import_dma(device*dev,void*cpu,dma_addr_t dma,size_t size,
	uint32_t width,uint32_t height,size_t stride,color_format fmt,gfx_bo**out);
extern int gfx_bo_dma_map(gfx_bo*bo,device*dev,dma_addr_t*address);
extern void gfx_bo_dma_unmap(gfx_bo*bo,device*dev);
extern bool gfx_bo_scanout_eligible(const gfx_bo*bo,device*dev);
extern int gfx_bo_scanout_acquire(gfx_bo*bo,const void*owner);
extern int gfx_bo_scanout_release(gfx_bo*bo,const void*owner);
/* Writable producers must wait until direct scanout has retired. */
extern int gfx_bo_scanout_write_check(const gfx_bo*bo);
extern int gfx_bo_import(const ipcbus_kshm*shm,uint32_t width,uint32_t height,size_t stride,color_format fmt,gfx_bo**out);
extern void gfx_bo_get(gfx_bo*bo);
extern void gfx_bo_put(gfx_bo*bo);
extern int gfx2d_map_bo(gfx2d_engine*engine,gfx_bo*bo,bool write,void**mapping);
extern void gfx2d_unmap_bo(gfx2d_engine*engine,gfx_bo*bo,bool write,void*mapping);
extern void gfx_bo_release_mappings(gfx_bo*bo);
extern void gfx2d_engine_release_mappings(gfx2d_engine*engine);
extern bool gfx_bo_rect_valid(const gfx_bo*bo,const struct gfx2d_rect*rect);
extern bool gfx_bo_alias(const gfx_bo*a,const gfx_bo*b);
extern int gfx_bo_present_claim(gfx_bo*bo,bool has_acquire);
extern int gfx_bo_present_claim_fence(gfx_bo*bo,struct display_fence*acquire);
extern void gfx_bo_present_release(gfx_bo*bo);
extern int gfx_bo_write_reserve(gfx_bo*bo,gfx2d_queue*queue,uint64_t sequence);
extern void gfx_bo_write_complete(gfx_bo*bo,gfx2d_queue*queue,uint64_t sequence);
extern void gfx_bo_write_snapshot(gfx_bo*bo,gfx2d_write_reservation*state);
extern void gfx_bo_write_restore(gfx_bo*bo,const gfx2d_write_reservation*state);
extern void gfx_bo_write_restore_if(gfx_bo*bo,gfx2d_queue*queue,uint64_t sequence,
	const gfx2d_write_reservation*state);
extern int gfx2d_validate(const gfx2d_op*op);
extern int gfx2d_paint_validate(const gfx2d_op*op);
extern int gfx2d_paint_exec(const gfx2d_op*op);
/* Endpoint offsets use 1/256 pixel units. */
extern void gfx2d_arc_cap(const struct gfx2d_paint*p,unsigned end,int32_t point[2]);
extern int gfx2d_execute_counted(const gfx2d_op*op,bool*hardware);
extern int gfx2d_execute_batch(const gfx2d_op*ops,size_t count,uint64_t*hardware,uint64_t*software);
/* Caller owns the unpublished engine and its mappings until testing ends. */
extern int gfx2d_engine_test_batch(gfx2d_engine*engine,const gfx2d_op*ops,size_t count);
extern int gfx2d_accelerate_batch(const gfx2d_op*ops,size_t count);
extern int gfx2d_check_batch(const gfx2d_op*ops,size_t count);
extern int gfx2d_cpu_exec(const gfx2d_op*op);
/* How many strips the CPU turns a width x height destination in. */
extern int gfx2d_rotate_strip_count(uint32_t width,uint32_t height);
/* The same plan for a given number of CPUs, and the queue each strip goes to. */
extern int gfx2d_rotate_strips(uint32_t width,uint32_t height,unsigned cpus);
extern unsigned gfx2d_rotate_queue_for_strip(unsigned strip);
/* The destination rows of one strip, and how the last parallel turn really ran. */
extern void gfx2d_rotate_strip_rows(uint32_t height,uint32_t strips,uint32_t index,uint32_t*y0,uint32_t*y1);
typedef struct gfx2d_rotate_stats{
	unsigned strips,queued,queues;
}gfx2d_rotate_stats;
extern void gfx2d_rotate_last_stats(gfx2d_rotate_stats*stats);
/* Selftests only: plan turns for this many CPUs instead of those online, 0 to stop. */
extern void gfx2d_rotate_set_test_cpus(unsigned cpus);
extern int gfx2d_cpu_exec_c(const gfx2d_op*op);
extern int gfx2d_execute(const gfx2d_op*op);
/* One op on a 2D engine only, never the CPU; ENOTSUP or EBUSY leave dst unchanged. */
extern int gfx2d_accelerate(const gfx2d_op*op);
extern int gfx2d_legacy_exec(gfx2d_engine*engine,const gfx2d_op*op);
extern int gfx2d_engine_register(gfx2d_engine*engine);
extern void gfx2d_engine_unregister(gfx2d_engine*engine);
extern void gfx2d_engines_write(ipcbus_writer*writer);
extern void gfx2d_profiles_write(ipcbus_writer*writer);
extern bool gfx2d_hardware_available(void);
extern bool gfx2d_hardware_supports_convert(color_format from, color_format to);
extern void gfx2d_engines_changed(void);
extern gfx2d_queue*gfx2d_queue_create(void);
/* References pin a queue while its owner detaches or seals it. */
extern gfx2d_queue*gfx2d_queue_get(gfx2d_queue*queue);
extern void gfx2d_queue_put(gfx2d_queue*queue);
/* Wake all waiters and fail new work; queued work is drained by destroy. */
extern void gfx2d_queue_cancel(gfx2d_queue*queue);
/* No new callers after destroy starts; accepted work drains before return. */
extern void gfx2d_queue_destroy(gfx2d_queue*queue);
extern int gfx2d_submit(gfx2d_queue*queue,const gfx2d_op*ops,size_t count,
	gfx2d_queue*acquire,uint64_t point,uint64_t*release);
/* Milliseconds: -1 forever, 0 poll. Failed queues keep their first error. */
extern int gfx2d_wait(gfx2d_queue*queue,uint64_t seq,int timeout);
extern int gfx2d_queue_fence(gfx2d_queue*queue,uint64_t seq,struct display_fence**fence);
extern void gfx2d_queue_stats(gfx2d_queue*queue,uint64_t*hardware,uint64_t*software);

/* Queue a complete display scene into a retained destination BO. */
extern int display_gfx2d_compose_queue(gfx2d_queue*queue,
	const display_layer_view*layers,size_t layer_count,const area*dirty,
	gfx_bo*destination,uint64_t*release);

#endif
