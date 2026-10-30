/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_PAINT_H
#define KERNEL_DRIVERS_GPU_ADRENO_PAINT_H
#include"compute.h"
#include<kernel/interaction/display/gfx2d.h>
#define ADRENO_PAINT_WORDS (3U*ADRENO_COMPUTE_WORDS)

typedef struct adreno_paint_addresses{
	uint64_t source,destination,command,temporary,scratch;
	unsigned isa;
	bool lpac;
}adreno_paint_addresses;

extern size_t adreno_paint_library_size(unsigned isa);
extern void adreno_paint_library_copy(unsigned isa,void*cpu,uint32_t offsets[GFX2D_OP_COUNT]);
extern size_t adreno_paint_temporary_size(const gfx2d_op*op);
extern int adreno_paint_check(const gfx2d_op*op);
extern int adreno_paint_emit(const gfx2d_op*op,uint64_t shader,const adreno_paint_addresses*addresses,
	uint32_t*words,unsigned capacity,unsigned*count);
extern int adreno_paint_emit_cached(const gfx2d_op*op,uint64_t shader,const adreno_paint_addresses*addresses,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state);
extern int adreno_paint_emit_masks(const gfx2d_op*op,uint64_t shader,const adreno_paint_addresses*addresses,
	unsigned width,unsigned height,unsigned masks,
	uint32_t*words,unsigned capacity,unsigned*count,adreno_compute_state*state);
#endif
