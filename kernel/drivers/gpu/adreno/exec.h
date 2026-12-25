/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_EXEC_H
#define KERNEL_DRIVERS_GPU_ADRENO_EXEC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include"adreno.h"
#include"regs.h"

typedef struct adreno_exec adreno_exec;
#define ADRENO_CHECKPOINT_OFFSET 32U
#define ADRENO_FENCE_WORDS 32U
#define ADRENO_BEGIN_WORDS 8U
#define ADRENO_FLUSH_WORDS 3U
typedef struct adreno_mem{
	void*cpu;
	uint64_t iova;
	size_t size;
	device*dev;
	bool cpu_coherent;
}adreno_mem;
#include"backend.h"
typedef struct adreno_mmio{volatile uint8_t*base;uint32_t offset;size_t size;}adreno_mmio;
typedef struct adreno_exec_ops{
	int(*power)(void*context,bool on);
	int(*secure_init)(void*context);
	int(*zap)(void*context,bool on);
	int(*reset)(void*context);
	int(*release)(void*context);
	void(*report_faults)(void*context);
	uint64_t(*now)(void*context);
	void(*progress)(void*context);
	/* sleep on the queue until a wake or ms passes; a waiter with no IRQ never calls it */
	void(*sleep)(void*context,wait_queue*queue,uint64_t ms);
	void(*read)(void*context,uint32_t reg,uint32_t value);
	void(*written)(void*context,uint32_t reg,uint32_t value);
	void(*published)(void*context,const adreno_mem*mem,size_t offset,size_t size,bool synced);
}adreno_exec_ops;
typedef struct adreno_level{uint32_t vote,dependency,khz;}adreno_level;
typedef struct adreno_exec_config{
	const adreno_info*info;
	const adreno_exec_ops*ops;
	void*context;
	adreno_mmio mmio[5];
	unsigned mmio_count;
	const void*firmware;
	size_t firmware_size;
	adreno_mem hfi,icache,dummy,debug,log,ring,memstore,sqe,aqe,pwrup;
	adreno_level gx[32],cx[4];
	unsigned gx_count,cx_count;
	const uint32_t*bw_table;
	unsigned bw_words;
	uint32_t chipid,gbif_halt_clear;
	uint32_t rscc,pdc,pdc_seq;
	const adreno_reg*gbif;
	unsigned gbif_count;
	unsigned fixed_gx;
	bool emulated,zap,checkpoints,hwcg;
}adreno_exec_config;
typedef enum adreno_exec_state{
	ADRENO_EXEC_OFF,ADRENO_EXEC_GMU,ADRENO_EXEC_RUNNING,
	ADRENO_EXEC_STOPPED,ADRENO_EXEC_FAULT,
}adreno_exec_state;
struct adreno_exec{
	const adreno_exec_config*config;
	adreno_hfi hfi;
	mutex lock;
	spinlock ring_lock;
	adreno_exec_state state;
	uint32_t wptr,submitted,completed,retired,failed_through,irq_error;
	adreno_reg fault_regs[12];
	unsigned fault_count;
	/* what interrupted a start; its source stays masked */
	uint32_t start_fault;
	uint32_t fault_ring[16],fault_checkpoint,fault_memstore,fault_ib[1024];
	uint64_t fault_ring_iova,fault_ib_iova,fault_ring_base;
	size_t fault_ring_size;
	unsigned fault_ring_count,fault_ib_count,fault_ib_words,fault_ib_buffers;
	const adreno_mem*active_ib;
	unsigned active_ib_words,active_ib_buffers;
	unsigned recoveries;
	unsigned wptr_retries,wptr_timeouts;
	unsigned active_gx,active_bw;
	bool power_on,firmware_started,zap_on,oob,sleeping;
	bool has_whereami;
	/* the fence IRQ is wired: a waiter sleeps on fence_wait instead of polling */
	bool irq_wake;
	wait_queue fence_wait;
	/* fences a waiter had to find for itself */
	unsigned fence_missed;
	/* what fault_record held as this start began: a fault of before, which nothing clears */
	uint32_t fault_seen;
	bool pixel_validated,render_validated;
	bool gmu_active;
	uint64_t activity_seq;
	delayed_work idle_work;
};
typedef struct adreno_exec_timing{
	uint64_t lock_us,wake_us,submit_us,wait_us,idle_us;
	unsigned gx,bw,khz;
}adreno_exec_timing;
enum adreno_2d_opcode{ADRENO_2D_FILL,ADRENO_2D_COPY,ADRENO_2D_SCALE,ADRENO_2D_CONVERT};
/* RGB565 sources expand to opaque RGBA. */
enum adreno_2d_format{ADRENO_2D_RGBA8888,ADRENO_2D_RGB565};
typedef struct adreno_2d_surface{
	uint64_t iova;
	size_t size;
	uint32_t width,height,stride;
	enum adreno_2d_format format;
}adreno_2d_surface;
typedef struct adreno_2d_op{
	enum adreno_2d_opcode opcode;
	adreno_2d_surface src,dst;
	uint32_t sx,sy,sw,sh,dx,dy,dw,dh,argb;
	uint32_t checkpoint;
}adreno_2d_op;

extern uint32_t adreno_pkt4(uint32_t reg,unsigned words);
extern uint32_t adreno_pkt7(unsigned opcode,unsigned words);
extern void adreno_barrier(void);
extern int adreno_mem_alloc(device*dev,adreno_mem*mem,size_t size);
extern int adreno_read(adreno_exec*exec,uint32_t reg,uint32_t*out);
extern int adreno_write(adreno_exec*exec,uint32_t reg,uint32_t value);
extern int adreno_write64(adreno_exec*exec,uint32_t reg,uint64_t value);
extern int adreno_poll(adreno_exec*exec,uint32_t reg,uint32_t mask,uint32_t wanted,unsigned ms);
extern uint64_t adreno_now(adreno_exec*exec);
extern void adreno_progress(adreno_exec*exec);
extern int adreno_hfi_command(adreno_exec*exec,unsigned id,const uint32_t*message,unsigned words);
extern int adreno_hfi_command_reply(adreno_exec*exec,unsigned id,const uint32_t*message,unsigned words,
	uint32_t*reply,unsigned capacity,unsigned*reply_words);
extern int adreno_gmu_start(adreno_exec*exec);
extern int adreno_gmu_stop(adreno_exec*exec,bool force);
extern const adreno_reg adreno_gen8_gbif[6];
extern int adreno_gen8_config_valid(const adreno_info*info);
extern int adreno_gen8_init(adreno_exec*exec);
extern int adreno_gen8_pwrup(adreno_exec*exec);
extern int adreno_gen8_hwcg(adreno_exec*exec);
extern int adreno_gen8_nonsecure(adreno_exec*exec);
extern int adreno_oob(adreno_exec*exec,bool on);
extern int adreno_block_fw_load(adreno_exec*exec);
extern int adreno_block_memory_valid(const adreno_exec_config*cfg);
extern int adreno_block_oob(adreno_exec*exec,bool on);
extern int adreno_block_active(adreno_exec*exec,bool active);
extern int adreno_exec_init(adreno_exec*exec,const adreno_exec_config*config);
extern int adreno_exec_start(adreno_exec*exec);
extern int adreno_exec_stop(adreno_exec*exec);
extern int adreno_exec_abort(adreno_exec*exec);
extern int adreno_exec_handoff(adreno_exec*exec);
extern int adreno_exec_zap_release(adreno_exec*exec);
extern int adreno_exec_recover(adreno_exec*exec);
extern bool adreno_exec_irq(adreno_exec*exec);
extern bool adreno_exec_gmu_irq(adreno_exec*exec,bool hfi);
extern void adreno_exec_report_fault(adreno_exec*exec);
extern int adreno_exec_nop(adreno_exec*exec,uint32_t*fence);
extern int adreno_exec_submit(adreno_exec*exec,const uint32_t*commands,unsigned count,uint32_t*fence);
extern int adreno_exec_wait(adreno_exec*exec,uint32_t fence,unsigned timeout);
extern int adreno_exec_drain(adreno_exec*exec);
extern int adreno_exec_indirect_wait(adreno_exec*exec,const adreno_mem*commands,unsigned words,unsigned timeout);
extern int adreno_exec_indirects_wait(adreno_exec*exec,const adreno_mem*commands,
	const unsigned*ends,unsigned buffers,unsigned timeout);
extern int adreno_exec_indirects_timed(adreno_exec*exec,const adreno_mem*commands,
	const unsigned*ends,unsigned buffers,unsigned timeout,adreno_exec_timing*timing);
extern int adreno_exec_indirects_fenced(adreno_exec*exec,const adreno_mem*commands,
	const unsigned*ends,unsigned buffers,unsigned timeout,adreno_exec_timing*timing,uint32_t*fence);
extern int adreno_gmu_active(adreno_exec*exec,bool active);
extern int adreno_2d_emit(const adreno_2d_op*op,uint32_t*words,unsigned capacity,unsigned*count);
extern int adreno_2d_validate(const adreno_2d_op*op);
extern int adreno_exec_blit(adreno_exec*exec,const adreno_2d_op*op,uint32_t*fence);
extern int adreno_exec_blit_wait(adreno_exec*exec,const adreno_2d_op*op,unsigned timeout);

#endif
