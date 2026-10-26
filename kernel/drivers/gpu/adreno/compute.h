/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_COMPUTE_H
#define KERNEL_DRIVERS_GPU_ADRENO_COMPUTE_H
#include"exec.h"

typedef struct adreno_shader{
	const uint32_t*code,*constants;
	unsigned size,instrlen,preload,constlen,fullregs,halfregs;
	unsigned constant_count,constant_base,branchstack,workgroup,localid;
	bool merged,early;
}adreno_shader;

extern int adreno_compute_emit(const adreno_shader*shader,uint64_t address,
	const uint32_t params[16],unsigned groups_x,unsigned groups_y,
	uint32_t*words,unsigned capacity,unsigned*count);
#endif
