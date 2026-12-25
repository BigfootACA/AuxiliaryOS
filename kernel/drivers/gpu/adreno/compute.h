/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_COMPUTE_H
#define KERNEL_DRIVERS_GPU_ADRENO_COMPUTE_H
#include"exec.h"
#define ADRENO_COMPUTE_WORDS 256U

typedef struct adreno_shader{
	const uint32_t*code,*constants,*end;
	unsigned size,instrlen,preload,constlen,fullregs,halfregs;
	unsigned constant_count,constant_base,branchstack,workgroup,localid;
	unsigned local_x,local_y,isa;
	bool merged,early;
}adreno_shader;
typedef struct adreno_compute_state{
	const adreno_shader*shader;uint64_t address;bool lpac;
	bool skip_pre_sync,skip_post_flush;
}adreno_compute_state;

extern int adreno_compute_emit(const adreno_shader*shader,uint64_t address,uint64_t scratch,
	const uint32_t params[16],unsigned groups_x,unsigned groups_y,
	uint32_t*words,unsigned capacity,unsigned*count);
extern int adreno_compute_emit_cached(const adreno_shader*shader,uint64_t address,uint64_t scratch,
	const uint32_t params[16],unsigned groups_x,unsigned groups_y,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state);
extern int adreno_compute_emit_grid_cached(const adreno_shader*shader,uint64_t address,uint64_t scratch,bool lpac,
	const uint32_t params[16],unsigned groups_x,unsigned groups_y,unsigned groups_z,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state);
#endif
