/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"platform.h"
#include<errno.h>
#include<assert.h>
#include<limits.h>
#include<stdlib.h>
#include<kernel/core/cmdline.h>
#include<kernel/soc/dma.h>
#include<kernel/time/timer.h>
#include<kernel/mm/cache.h>
#include<kernel/task/workqueue.h>

#if __has_include(<kernel/interaction/display/gfx2d.h>)
#include"gfx2d.h"

struct adreno_gfx_timing{
	uint64_t plan_us,map_us,device_us,cpu_us,free_us;
};
typedef struct adreno_gfx_batch{
	adreno_gfx_mapping**maps;
	adreno_gfx_cache_plan cache;
	struct adreno_gfx_timing timing;
	size_t count,span,mapped,sg_count;
	uint64_t read_bytes,write_bytes;
	uint64_t iova;
	bool safe;
}adreno_gfx_batch;
typedef struct adreno_write_span{
	const gfx_bo*bo;
	struct gfx2d_rect rect;
}adreno_write_span;
typedef struct adreno_op_box{
	const void*dst,*src;
	uint32_t dx1,dy1,dx2,dy2;
	uint32_t sx1,sy1,sx2,sy2;
	uint8_t op;
}adreno_op_box;
static struct{
	adreno_exec*exec;
	device*dev;
	adreno_platform*gpu;
	gfx2d_engine engine;
	mutex lock;
	/* Protects backend.imports; lock order is lock -> import_lock. */
	mutex import_lock;
	uint64_t last_profile;
	adreno_exec_timing last_execution;
	size_t hint_size;
	uint32_t checkpoint_sequence;
	adreno_mem scratch[3];
	adreno_mem retired[7];
	bool retired_active;
	bool retire_blocked;
	adreno_gfx_imports imports;
	delayed_work retire_work;
	adreno_write_span written[512];
	gfx2d_binding reordered[512];
	adreno_op_box boxes[512];
	uint16_t wave[512],order[512];
}backend;

static uint64_t microseconds(void){
	uint64_t ticks=timer_read_tick(),frequency=timer_read_freq();
	return ticks/frequency*1000000U+(ticks%frequency)*1000000U/frequency;
}

static unsigned timestamp(uint32_t*words,uint32_t reg,uint64_t address){
	words[0]=adreno_pkt7(0x3eU,3U);
	words[1]=reg|(2U<<18)|BIT(30);
	words[2]=address,words[3]=address>>32;
	return 4U;
}

static int format(color_format format,enum adreno_2d_format*out){
	if(format==FORMAT_RGBA8888)*out=ADRENO_2D_RGBA8888;
	else if(format==FORMAT_RGB565)*out=ADRENO_2D_RGB565;
	else return ENOTSUP;
	return 0;
}
/* A GPU which failed stays off: its engine takes nothing more, and the CPU draws. */
static bool usable(void){
	return backend.exec->state==ADRENO_EXEC_RUNNING&&!__atomic_load_n(&backend.exec->irq_error,__ATOMIC_ACQUIRE);
}
static bool pending_retired_memory(void)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(backend.retired); i++)
		if (backend.retired[i].cpu)
			return true;
	return false;
}

static bool pending_retirements(void)
{
	if (__atomic_load_n(&backend.retire_blocked, __ATOMIC_ACQUIRE))
		return true;
	return pending_retired_memory();
}

static void defer_memory(adreno_mem*memory,bool active){
	for(unsigned i=0;i<ARRAY_SIZE(backend.retired);i++)if(!backend.retired[i].cpu){
		backend.retired[i]=*memory;
		*memory=(adreno_mem){0};
		backend.retired_active|=active;
		__atomic_store_n(&backend.retire_blocked, true, __ATOMIC_RELEASE);
		schedule_delayed_work(&backend.retire_work,100);
		return;
	}
	/* One failed batch owns four allocations and three old cached buffers. */
	assert(false);
}

static int reap_retirements(void){
	if((backend.retired_active||__atomic_load_n(&backend.exec->irq_error,__ATOMIC_ACQUIRE))&&backend.exec->power_on)
		(void)adreno_exec_abort(backend.exec);
	else{
		int error=adreno_exec_drain(backend.exec);
		if(error&&error!=EBUSY)dev_warn(backend.dev,"DMA retirement drain: %s",strerror(error));
	}
	uint32_t retired = __atomic_load_n(&backend.exec->retired, __ATOMIC_ACQUIRE);
	bool import_busy;
	int error;

	mutex_lock_uninterruptible(&backend.import_lock);
	error = adreno_gfx_import_reap(&backend.imports, retired);
	import_busy = adreno_gfx_import_busy(&backend.imports);
	mutex_unlock(&backend.import_lock);
	if(backend.retired_active&&backend.exec->power_on)return EBUSY;
	backend.retired_active=false;
	for(unsigned i=0;i<ARRAY_SIZE(backend.retired);i++){
		adreno_mem*memory=&backend.retired[i];
		if(!memory->cpu)continue;
		int result=dma_free_coherent_checked(backend.dev,memory->size,memory->cpu,memory->iova);
		if(result)error=result;
		else *memory=(adreno_mem){0};
	}
	__atomic_store_n(&backend.retire_blocked, import_busy || pending_retired_memory(),
			 __ATOMIC_RELEASE);
	return error;
}

static void retry_retirements(work_struct*work){
	bool has_retired;

	(void)work;
	mutex_lock_uninterruptible(&backend.lock);
	(void)reap_retirements();
	mutex_lock_uninterruptible(&backend.import_lock);
	has_retired = backend.imports.retired != NULL;
	mutex_unlock(&backend.import_lock);
	if (pending_retirements() || has_retired)
		schedule_delayed_work(&backend.retire_work,100);
	mutex_unlock(&backend.lock);
}

static int map(gfx2d_engine*engine,gfx_bo*bo,bool write,void**out){
	adreno_gfx_mapping*mapping;
	int error;
	(void)engine;
	if(!bo||!out)return EINVAL;
	*out=NULL;
	if(bo->cpu&&!bo->memfd&&!bo->mapping&&!bo->pages&&!bo->npages&&!bo->backing_valid)
		return ENOTSUP;
	if(!usable())return ENOTSUP;
	mutex_lock_uninterruptible(&backend.import_lock);
	if (__atomic_load_n(&backend.retire_blocked, __ATOMIC_ACQUIRE) ||
	    adreno_gfx_import_busy(&backend.imports)) {
		dev_err(backend.dev,"import blocked by pending DMA retirement");
		mutex_unlock(&backend.import_lock);
		return EIO;
	}
	const adreno_info*info=backend.exec->config->info;
	error=adreno_gfx_import_map(&backend.imports,bo,write,info->iova_min,info->iova_max,&mapping);
	if(error){
		dev_err(backend.dev,"import map: %s pages %zu",strerror(error),bo->npages);
	}else{
		*out=mapping;
	}
	if(backend.imports.retired)schedule_delayed_work(&backend.retire_work,100);
	mutex_unlock(&backend.import_lock);
	return error;
}

static void unmap(gfx2d_engine*engine,gfx_bo*bo,bool write,void*private){
	adreno_gfx_mapping*mapping=private;
	(void)engine;(void)bo;(void)write;
	if(!mapping)return;
	mutex_lock_uninterruptible(&backend.import_lock);
	adreno_gfx_import_close(&backend.imports,mapping);
	schedule_delayed_work(&backend.retire_work,1);
	mutex_unlock(&backend.import_lock);
}

static bool retire(adreno_gfx_batch*batch){
	for(size_t i=0;i<batch->count;i++){
		adreno_gfx_mapping*mapping=batch->maps[i];
		mapping->profiled=false;
	}
	if(!batch->safe)dev_err(backend.dev,"imported mappings remain pinned until DMA retirement");
	free(batch->maps);
	adreno_gfx_cache_plan_free(&batch->cache);
	return batch->safe;
}

static int bind_buffers(adreno_gfx_batch*batch,const gfx2d_binding*ops,size_t count,bool profile){
	struct adreno_gfx_timing*timing=profile?&batch->timing:NULL;
	uint64_t begin=profile?microseconds():0;
	int error;
	batch->safe=true;
	if((error=adreno_gfx_cache_plan_build(ops,count,&batch->cache)))return error;
	batch->maps=calloc(count*2U,sizeof(*batch->maps));
	if(!batch->maps)return ENOMEM;
	for(size_t i=0;i<count;i++)for(unsigned side=0;side<2;side++){
		adreno_gfx_mapping*mapping=side?ops[i].dst:ops[i].src;
		if(!mapping||mapping->profiled)continue;
		if(mapping->npages>(SIZE_MAX-batch->span)/PAGE_SIZE)return EOVERFLOW;
		mapping->profiled=true;
		batch->span+=mapping->span;
		batch->mapped+=mapping->mapped;
		batch->sg_count+=mapping->sg_count;
		if(!batch->count)batch->iova=mapping->base;
		batch->maps[batch->count++]=mapping;
	}
	for(size_t i=0;i<batch->cache.reads;i++)batch->read_bytes+=batch->cache.read[i].len;
	for(size_t i=0;i<batch->cache.writes;i++)batch->write_bytes+=batch->cache.write[i].len;
	uint64_t start=timing?microseconds():0;
	if(timing)timing->plan_us=start-begin;
	if(batch->cache.cleans&&!backend.imports.coherent){
		cache_wb_ranges(batch->cache.clean,batch->cache.cleans);
	}
	if(timing)timing->device_us=microseconds()-start;
	backend.hint_size=MAX(backend.hint_size,batch->span);
	return 0;
}
static int build(const gfx2d_op*op,void*src,void*dst,adreno_2d_op*out){
	adreno_gfx_mapping*source=src,*destination=dst;
	adreno_2d_op command={0};
	int error;
	if(!op||!op->dst||!destination||op->cmd.flags)return ENOTSUP;
	if(op->cmd.op==GFX2D_FILL)command.opcode=ADRENO_2D_FILL;
	else if(op->cmd.op==GFX2D_COPY)command.opcode=ADRENO_2D_COPY;
	else if(op->cmd.op==GFX2D_SCALE)command.opcode=ADRENO_2D_SCALE;
	else if(op->cmd.op==GFX2D_CONVERT)command.opcode=ADRENO_2D_CONVERT;
	else return ENOTSUP;
	command.dst=(adreno_2d_surface){.iova=destination->iova,.size=op->dst->size,
		.width=op->dst->width,.height=op->dst->height,.stride=op->dst->stride};
	bool bgra=command.opcode==ADRENO_2D_FILL&&op->dst->format==FORMAT_BGRA8888;
	bool raw=(command.opcode==ADRENO_2D_COPY||command.opcode==ADRENO_2D_SCALE)&&
		op->src&&op->src->format==op->dst->format&&
		(op->dst->format==FORMAT_RGBA8888||op->dst->format==FORMAT_BGRA8888);
	if(bgra||raw)command.dst.format=ADRENO_2D_RGBA8888;
	else if((error=format(op->dst->format,&command.dst.format)))return error;
	if(command.opcode!=ADRENO_2D_FILL){
		if(!source||!op->src)return EINVAL;
		command.src=(adreno_2d_surface){.iova=source->iova,.size=op->src->size,
			.width=op->src->width,.height=op->src->height,.stride=op->src->stride};
		if(raw)command.src.format=ADRENO_2D_RGBA8888;
		else if((error=format(op->src->format,&command.src.format)))return error;
	}
	command.sx=op->cmd.from.x,command.sy=op->cmd.from.y;
	command.sw=op->cmd.from.w,command.sh=op->cmd.from.h;
	command.dx=op->cmd.to.x,command.dy=op->cmd.to.y;
	command.dw=op->cmd.to.w,command.dh=op->cmd.to.h;
	command.argb=op->cmd.argb;
	if(bgra)command.argb=(command.argb&0xff00ff00U)|
		((command.argb&255U)<<16)|((command.argb>>16)&255U);
	*out=command;
	return 0;
}
static unsigned mask_run(const gfx2d_binding*ops,size_t count,unsigned*width,unsigned*height){
	const struct gfx2d_cmd*first=&ops[0].op->cmd;
	unsigned n=1;
	uint64_t sum_grid;
	*width=first->to.w,*height=first->to.h;
	if(first->op!=GFX2D_MASK)return n;
	sum_grid=(uint64_t)round_up(first->to.w,8U)*round_up(first->to.h,8U);
	for(;n<count&&n<64U;n++){
		const struct gfx2d_cmd*c=&ops[n].op->cmd;
		unsigned nw,nh;
		uint64_t next_cell,merged_grid;
		if(c->op!=GFX2D_MASK||ops[n].src!=ops[0].src||ops[n].dst!=ops[0].dst)break;
		nw=MAX(*width,c->to.w);
		nh=MAX(*height,c->to.h);
		next_cell=(uint64_t)round_up(c->to.w,8U)*round_up(c->to.h,8U);
		merged_grid=(uint64_t)round_up(nw,8U)*round_up(nh,8U)*(n+1U);
		if((nw>32U||nh>32U)&&merged_grid>(sum_grid+next_cell)*3U)break;
		for(unsigned j=0;j<n;j++){
			const struct gfx2d_rect*r=&ops[j].op->cmd.to;
			if(c->to.x<(uint64_t)r->x+r->w&&r->x<(uint64_t)c->to.x+c->to.w&&
				c->to.y<(uint64_t)r->y+r->h&&r->y<(uint64_t)c->to.y+c->to.h)return n;
		}
		*width=nw,*height=nh;
		sum_grid+=next_cell;
	}
	return n;
}
static size_t command_size(const gfx2d_op*op){
	return op->cmd.op==GFX2D_MASK?offsetof(struct gfx2d_cmd,paint):sizeof(struct gfx2d_cmd);
}
static bool rect_overlap(const struct gfx2d_rect*a,const struct gfx2d_rect*b){
	return a->x<(uint64_t)b->x+b->w&&b->x<(uint64_t)a->x+a->w&&
		a->y<(uint64_t)b->y+b->h&&b->y<(uint64_t)a->y+a->h;
}
/* Group independent ops into dependency-preserving shader waves to cut waits. */
static const gfx2d_binding*reorder_waves(
	const gfx2d_binding*ops,size_t count,gfx2d_binding*out
){
	uint16_t*wave=backend.wave;
	uint16_t*order=backend.order;
	adreno_op_box*boxes=backend.boxes;
	unsigned max_wave=0;
	if(count<=2U||count>ARRAY_SIZE(backend.reordered))return ops;
	for(size_t i=0;i<count;i++){
		const struct gfx2d_cmd*c=&ops[i].op->cmd;
		boxes[i]=(adreno_op_box){
			.dst=ops[i].dst,.src=ops[i].src,
			.dx1=c->to.x,.dy1=c->to.y,
			.dx2=c->to.x+c->to.w,.dy2=c->to.y+c->to.h,
			.sx1=c->from.x,.sy1=c->from.y,
			.sx2=c->from.x+c->from.w,.sy2=c->from.y+c->from.h,
			.op=(uint8_t)c->op,
		};
	}
	for(size_t i=0;i<count;i++){
		const adreno_op_box*bi=&boxes[i];
		bool bi_shadow=bi->op==GFX2D_SHADOW;
		unsigned w=0;
		for(size_t j=0;j<i;j++){
			if((unsigned)wave[j]+1U<=w)continue;
			const adreno_op_box*bj=&boxes[j];
			bool conflict=bi_shadow||bj->op==GFX2D_SHADOW||
				(bj->dst==bi->dst&&
				 bj->dx1<bi->dx2&&bi->dx1<bj->dx2&&
				 bj->dy1<bi->dy2&&bi->dy1<bj->dy2)||
				(bi->src&&bj->dst==bi->src&&
				 bj->dx1<bi->sx2&&bi->sx1<bj->dx2&&
				 bj->dy1<bi->sy2&&bi->sy1<bj->dy2)||
				(bj->src&&bj->src==bi->dst&&
				 bj->sx1<bi->dx2&&bi->dx1<bj->sx2&&
				 bj->sy1<bi->dy2&&bi->dy1<bj->sy2);
			if(conflict)w=(unsigned)wave[j]+1U;
		}
		wave[i]=(uint16_t)w;
		order[i]=(uint16_t)i;
		if(w>max_wave)max_wave=w;
	}
	if(max_wave+1U>=count)return ops;
	for(size_t i=1;i<count;i++){
		uint16_t key=order[i];
		unsigned kw=wave[key],kop=boxes[key].op;
		const void*ksrc=boxes[key].src;
		size_t j=i;
		while(j>0){
			uint16_t prev=order[j-1U];
			unsigned pw=wave[prev],pop=boxes[prev].op;
			if(pw<kw)break;
			if(pw==kw&&(pop<kop||(pop==kop&&boxes[prev].src<=ksrc)))break;
			order[j]=prev;
			j--;
		}
		order[j]=key;
	}
	for(size_t i=0;i<count;i++)out[i]=ops[order[i]];
	return out;
}
static bool span_hazard(const gfx2d_binding *ops, unsigned int n,
	const adreno_write_span *written, unsigned int count, bool overflow)
{
	if (overflow)
		return true;
	for (unsigned int k = 0; k < n; k++) {
		const gfx2d_op *op = ops[k].op;

		for (unsigned int w = 0; w < count; w++) {
			if (op->src &&
			    rect_overlap(&op->cmd.from, &written[w].rect) &&
			    (op->src == written[w].bo ||
			     gfx_bo_alias(op->src, written[w].bo)))
				return true;
			if (rect_overlap(&op->cmd.to, &written[w].rect) &&
			    (op->dst == written[w].bo ||
			     gfx_bo_alias(op->dst, written[w].bo)))
				return true;
		}
	}
	return false;
}
static int batch(gfx2d_engine*engine,const gfx2d_binding*ops,size_t count){
	adreno_mem memory[4]={{0}};
	adreno_gfx_batch imported={.safe=true};
	adreno_compute_state state={0};
	unsigned written_count=0;
	bool written_overflow=false;
	bool prefer_compute=backend.exec->config->info->blit_eco&&
		backend.exec->config->info->backend->paint&&backend.gpu->paint_validated;
	adreno_exec_timing execution={0};
	unsigned used=0,ends[16],buffers=0,start=0;
	uint32_t fence=0;
	size_t packed=0;
	bool enabled=cmdline_lookup("adreno_profile")>=0,profile=false,counters=false;
	uint64_t begin=microseconds(),acquired,prepared=begin;
	uint64_t allocated=0,bound=0,finished=0,retired=0;
	const char*stage="admission";
	int error=ENOTSUP;
	(void)engine;
	if(!count||count>GFX2D_MAX_OPS)return EINVAL;
	/* A batch waits for its fence longer than this: nothing is drawn yet, so leave it to the CPU. */
	if((error=mutex_lock_uninterruptible_timeout(&backend.lock,2000U)))return error==ETIMEDOUT?EBUSY:error;
	if(!usable()){
		mutex_unlock(&backend.lock);
		return ENOTSUP;
	}
	if(pending_retirements()){error=EIO;goto unlock;}
	acquired=microseconds();
	profile=enabled&&acquired-backend.last_profile>=1000000U;
	if(profile)backend.last_profile=acquired;
	counters=profile&&backend.exec->config->info->backend->profile;
	ops=reorder_waves(ops,count,backend.reordered);
	memory[0].size=32U*4U;
	stage="command-allocate";
	if(counters)memory[3].size=64U+count*8U;
	for(size_t i=0;i<count;){
		unsigned width,height,n=mask_run(ops+i,count-i,&width,&height);
		memory[0].size+=(ADRENO_COMPUTE_WORDS+4U)*4U;
		memory[1].size+=n*command_size(ops[i].op);
		memory[2].size=MAX(memory[2].size,adreno_paint_temporary_size(ops[i].op));
		if(ops[i].op->cmd.op==GFX2D_SHADOW)
			memory[0].size+=(ADRENO_PAINT_WORDS-ADRENO_COMPUTE_WORDS)*4U;
		i+=n;
	}
	size_t max_coherent = dma_max_coherent_size(backend.dev);

	for (unsigned int i = 0; i < ARRAY_SIZE(memory); i++) {
		size_t alloc_size;

		if (!memory[i].size)
			continue;
		if (memory[i].size > max_coherent) {
			error = ENOTSUP;
			goto out;
		}
		if (i < ARRAY_SIZE(backend.scratch) && backend.scratch[i].cpu &&
		    memory[i].size <= backend.scratch[i].size) {
			memory[i] = backend.scratch[i];
			backend.scratch[i] = (adreno_mem) {0};
			continue;
		}
		alloc_size = memory[i].size;
		if (i < ARRAY_SIZE(backend.scratch)) {
			size_t min_size = i == 0 ? 256U * 1024U :
					  i == 1 ? 128U * 1024U : 0U;
			size_t grown = alloc_size;

			if (grown < min_size)
				grown = min_size;
			else if (grown < 4U * 1024U * 1024U)
				grown = round_up(grown + grown / 2U, PAGE_SIZE);
			if (grown > max_coherent)
				grown = max_coherent;
			if (grown >= alloc_size)
				alloc_size = grown;
		}
		error = adreno_mem_alloc(backend.dev, &memory[i], alloc_size);
		if (error)
			goto out;
	}
	if(profile)allocated=microseconds();
	stage="import-map";
	if((error=bind_buffers(&imported,ops,count,profile)))goto out;
	if(profile)bound=microseconds();
	stage="emit";
	if(counters){
		uint32_t*head=memory[0].cpu;
		bool gen8=backend.exec->config->info->family==ADRENO_8XX_GEN1;
		uint32_t aon_reg=gen8?0x8e9U:0x980U;
		uint32_t cyc_reg=gen8?0x1b0U:0x400U;
		if(gen8){
			error=adreno_write(backend.exec,0x460U,1U);
			if(!error)error=adreno_write(backend.exec,0x8d0U,1U);
			if(error)goto out;
			head[0]=adreno_pkt7(AD_CP_THREAD,1U),head[1]=BIT(27)|1U;
			used=2U;
		}
		used+=timestamp(head+used,aon_reg,memory[3].iova);
		used+=timestamp(head+used,cyc_reg,memory[3].iova+16U);
	}
	for(size_t i=0;i<count;){
		adreno_2d_op command;
		uint32_t words[ADRENO_PAINT_WORDS+4U];
		unsigned emitted=0,width,height,n=mask_run(ops+i,count-i,&width,&height);
		size_t size=command_size(ops[i].op);
		/* Route large fills (>= 128K px) and copies (>= 256K px) to the 2D blitter; keep smaller ops in compute waves. */
		uint64_t op_pixels=(uint64_t)ops[i].op->cmd.to.w*ops[i].op->cmd.to.h;
		bool use_compute=prefer_compute&&
			((ops[i].op->cmd.op==GFX2D_FILL&&op_pixels<131072U)||
			 (ops[i].op->cmd.op==GFX2D_COPY&&op_pixels<262144U))&&
			!adreno_paint_check(ops[i].op);
		error=use_compute?ENOTSUP:build(ops[i].op,ops[i].src,ops[i].dst,&command);
		if(!error){
			state=(adreno_compute_state){0};
			written_count=0,written_overflow=false;
			if(backend.exec->config->checkpoints){
				if(backend.checkpoint_sequence==0xffffffU){error=EOVERFLOW;goto out;}
				command.checkpoint=++backend.checkpoint_sequence<<8;
				dev_dbg(backend.dev,"Adreno checkpoint %#x op %zu format %u opcode %u",
					command.checkpoint,i,ops[i].op->dst->format,command.opcode);
			}
			error=backend.exec->config->info->backend->emit_2d(backend.exec,&command,words,ARRAY_SIZE(words),&emitted);
		}
		if(error&&backend.exec->config->info->backend->paint&&backend.gpu->paint_validated){
			adreno_gfx_mapping*source=ops[i].src,*destination=ops[i].dst;
			adreno_paint_addresses addresses={.source=source?source->iova:0,
				.isa=backend.exec->config->info->backend->paint_isa,
				.lpac=backend.exec->config->info->has_lpac,
				.scratch=backend.exec->config->memstore.iova+16U,
				.destination=destination->iova,.command=memory[1].iova+packed,
				.temporary=memory[2].iova};
			bool hazard=written_count==0&&!written_overflow?false:
				span_hazard(ops+i,n,backend.written,written_count,written_overflow);
			state.skip_pre_sync=!hazard&&i>0;
			state.skip_post_flush=true;
			if(hazard)written_count=0,written_overflow=false;
			for(unsigned j=0;j<n;j++)memcpy((uint8_t*)memory[1].cpu+packed+j*size,
				&ops[i+j].op->cmd,size);
			uint64_t shader=backend.gpu->shaders.iova+backend.gpu->shader_offsets[ops[i].op->cmd.op];
			if(n>1)error=adreno_paint_emit_masks(ops[i].op,shader,&addresses,width,height,n,
				words,ARRAY_SIZE(words),&emitted,&state);
			else error=adreno_paint_emit_cached(ops[i].op,shader,&addresses,
				words,ARRAY_SIZE(words),&emitted,&state);
			if(!error){
				for(unsigned j=0;j<n;j++){
					const gfx2d_op *written_op=ops[i+j].op;
					if(written_op->src){
						if(written_count<ARRAY_SIZE(backend.written))
							backend.written[written_count++]=(adreno_write_span){
								.bo=written_op->src,.rect=written_op->cmd.from};
						else written_overflow=true;
					}
					if(written_count<ARRAY_SIZE(backend.written))
						backend.written[written_count++]=(adreno_write_span){
							.bo=written_op->dst,.rect=written_op->cmd.to};
					else written_overflow=true;
				}
			}
		}
		if(error){if(error==EINVAL)error=ENOTSUP;goto out;}
		if(counters){
			uint32_t aon_reg=backend.exec->config->info->family==ADRENO_8XX_GEN1?0x8e9U:0x980U;
			if(emitted>ARRAY_SIZE(words)-4U){error=E2BIG;goto out;}
			emitted+=timestamp(words+emitted,aon_reg,memory[3].iova+64U+(i+n-1U)*8U);
		}
		if(used-start+emitted>0xfffffU){
			if(buffers==ARRAY_SIZE(ends)-1U){error=E2BIG;goto out;}
			ends[buffers++]=used,start=used;
		}
		if((uint64_t)used+emitted>memory[0].size/4U){error=E2BIG;goto out;}
		memcpy((uint32_t*)memory[0].cpu+used,words,emitted*4U);
		used+=emitted;
		packed+=n*size;
		i+=n;
	}
	if(counters){
		bool gen8=backend.exec->config->info->family==ADRENO_8XX_GEN1;
		uint32_t aon_reg=gen8?0x8e9U:0x980U;
		uint32_t cyc_reg=gen8?0x1b0U:0x400U;
		if(used-start+9U>0xfffffU){
			if(buffers==ARRAY_SIZE(ends)-1U){error=E2BIG;goto out;}
			ends[buffers++]=used,start=used;
		}
		uint32_t*tail=(uint32_t*)memory[0].cpu+used;
		tail[0]=adreno_pkt7(AD_CP_WAIT_IDLE,0);
		used+=1U+timestamp(tail+1,aon_reg,memory[3].iova+8U);
		used+=timestamp((uint32_t*)memory[0].cpu+used,cyc_reg,memory[3].iova+24U);
	}
	ends[buffers++]=used;
	prepared=microseconds();
	imported.safe=false;
	stage="fence";
	error=adreno_exec_indirects_fenced(backend.exec,&memory[0],ends,buffers,5000U,enabled?&execution:NULL,&fence);
	if(enabled&&!error)backend.last_execution=execution;
	for(size_t i=0;i<imported.count;i++)adreno_gfx_import_use(imported.maps[i],fence);
	imported.safe=!fence||__atomic_load_n(&backend.exec->retired,__ATOMIC_ACQUIRE)>=fence;
	if(counters&&!error){
		const uint64_t*stamps=memory[3].cpu;
		uint32_t power=0,dcvs=0;
		(void)adreno_read(backend.exec,AD_GMU_PWR_STATUS,&power);
		(void)adreno_read(backend.exec,0x1cbfdU,&dcvs);
		dev_dbg(backend.dev,"gfx2d profile ops=%zu prepare_us=%"FMT_U64
			" wait_us=%"FMT_U64" cp_ticks=%"FMT_U64" cycles=%"FMT_U64" power=%#x dcvs=%#x",
			count,prepared-begin,microseconds()-prepared,stamps[1]-stamps[0],
			stamps[3]-stamps[2],power,dcvs);
		dev_dbg(backend.dev,"gfx2d memory bos=%zu read_bytes=%"FMT_U64" write_bytes=%"FMT_U64,
			imported.count,imported.read_bytes,imported.write_bytes);
		dev_dbg(backend.dev,"gfx2d vote gx_index=%u requested_khz=%u bw_index=%u",
			backend.exec->active_gx,backend.exec->config->gx[backend.exec->active_gx].khz,
			backend.exec->active_bw);
		uint64_t previous=stamps[0],longest=0;
		uint64_t ticks[4]={0};
		size_t slowest=0;
		for(size_t i=0;i<count;i++){
			if(!stamps[8U+i])continue;
			uint64_t elapsed=stamps[8U+i]-previous;
			unsigned op=ops[i].op->cmd.op;
			ticks[op==GFX2D_ROUND_RECT?0:op==GFX2D_MASK?1:op==GFX2D_AFFINE?2:3]+=elapsed;
			if(elapsed>longest)longest=elapsed,slowest=i;
			previous=stamps[8U+i];
		}
		const struct gfx2d_cmd*c=&ops[slowest].op->cmd;
		dev_dbg(backend.dev,"gfx2d slow op=%u width=%u height=%u gradient=%u ticks=%"FMT_U64,
			c->op,c->to.w,c->to.h,c->paint.gradient,longest);
		dev_dbg(backend.dev,"gfx2d gpu ticks round=%"FMT_U64" mask=%"FMT_U64
			" image=%"FMT_U64" other=%"FMT_U64,ticks[0],ticks[1],ticks[2],ticks[3]);
	}
	if(!error){
		uint64_t start=microseconds();
		if(imported.cache.writes&&!backend.imports.coherent)
			cache_inv_ranges(imported.cache.write,imported.cache.writes);
		adreno_barrier();
		if(profile)imported.timing.cpu_us=microseconds()-start;
	}
out:
	if(profile)finished=microseconds();
	if(!imported.safe){
		if(backend.exec->power_on)(void)adreno_exec_abort(backend.exec);
		if(!backend.exec->power_on)imported.safe=true;
	}
	if(fence)for(size_t i=0;i<count;i++)for(unsigned side=0;side<2;side++){
		gfx_bo*bo=side?ops[i].op->dst:ops[i].op->src;
		if(!bo||!bo->cpu_managed)continue;
		if(!imported.safe)__atomic_store_n(&bo->cpu_error,EIO,__ATOMIC_RELEASE);
		if(side)__atomic_store_n(&bo->gpu_dirty,true,__ATOMIC_RELEASE);
	}
	if(!retire(&imported)){
		if(!error)error=EIO,stage="import-unmap";
	}
	if(profile)retired=microseconds();
	if(backend.exec->power_on&&!imported.safe){
		for(unsigned i=0;i<ARRAY_SIZE(memory);i++)if(memory[i].cpu)defer_memory(&memory[i],true);
		goto unlock;
	}
	for(unsigned i=0;i<ARRAY_SIZE(memory);i++)if(memory[i].cpu){
		/* Only completed jobs may return private command storage to the cache. */
		if(!error&&i<ARRAY_SIZE(backend.scratch)&&memory[i].size<=8U*1024U*1024U){
			adreno_mem*old=&backend.scratch[i];
			int cleanup=old->cpu?dma_free_coherent_checked(backend.dev,old->size,old->cpu,old->iova):0;
			if(!cleanup){*old=memory[i];continue;}
			defer_memory(old,false);
			dev_err(backend.dev,"retaining private command storage after failed DMA retirement");
			if(!error)error=EIO,stage="command-retire";
		}
		int cleanup=dma_free_coherent_checked(backend.dev,memory[i].size,memory[i].cpu,memory[i].iova);
		if(cleanup)defer_memory(&memory[i],false);
		if(!error&&cleanup)error=cleanup,stage="command-free";
	}
	if(profile&&!error){
		dev_dbg(backend.dev,"gfx2d host ops=%zu bos=%zu pages=%zu sg=%zu lock_us=%"FMT_U64
			" alloc_us=%"FMT_U64" bind_us=%"FMT_U64" emit_us=%"FMT_U64" retire_us=%"FMT_U64" free_us=%"FMT_U64,
			count,imported.count,(size_t)(imported.span/PAGE_SIZE),imported.sg_count,acquired-begin,
			allocated-acquired,bound-allocated,prepared-bound,retired-finished,microseconds()-retired);
		dev_dbg(backend.dev,"gfx2d execution lock_us=%"FMT_U64" wake_us=%"FMT_U64
			" submit_us=%"FMT_U64" fence_us=%"FMT_U64" idle_us=%"FMT_U64" gx=%u khz=%u bw=%u",
			execution.lock_us,execution.wake_us,execution.submit_us,execution.wait_us,execution.idle_us,
			execution.gx,execution.khz,execution.bw);
		dev_dbg(backend.dev,"gfx2d cache plan_us=%"FMT_U64" map_us=%"FMT_U64
			" clean_us=%"FMT_U64" invalidate_us=%"FMT_U64" free_us=%"FMT_U64,
			imported.timing.plan_us,imported.timing.map_us,imported.timing.device_us,
			imported.timing.cpu_us,imported.timing.free_us);
	}
unlock:
	if(error&&error!=ENOTSUP){
		dev_err(backend.dev,"Adreno gfx2d %s: %s ops %zu words %u IOVA %#"FMT_H64" span %zu mapped %zu",
			stage,strerror(error),count,used,imported.iova,imported.span,imported.mapped);
		dev_err(backend.dev,"gfx2d state %u power %u IRQ %#x fence %u/%u failed %u recoveries %u",
			backend.exec->state,backend.exec->power_on,backend.exec->irq_error,
			backend.exec->completed,backend.exec->submitted,backend.exec->failed_through,
			backend.exec->recoveries);
	}
	mutex_unlock(&backend.lock);
	return error;
}
static int execute(gfx2d_engine*engine,const gfx2d_op*op,void*src,void*dst){
	gfx2d_binding binding={.op=op,.src=src,.dst=dst};
	return batch(engine,&binding,1);
}
static int check(gfx2d_engine*engine,const gfx2d_op*op){
	adreno_gfx_mapping source={.iova=0x4000000U},destination={.iova=0x8000000U};
	adreno_2d_op native;
	(void)engine;
	if(!usable())return ENOTSUP;
	int error=build(op,op->src?&source:NULL,&destination,&native);
	if(!error)error=adreno_2d_validate(&native);
	if(error&&backend.exec->config->info->backend->paint&&backend.gpu->paint_validated)
		error=adreno_paint_check(op);
	return error;
}
static void profile(gfx2d_engine*engine,ipcbus_writer*writer){
	uint32_t average=0,peak=0;
	int error;
	(void)engine;
	mutex_lock_uninterruptible(&backend.lock);
	error=icc_get_bw(backend.gpu->bus,&average,&peak);
	uint64_t coherence_start=microseconds();
	bool coherent=dma_is_coherent(backend.dev);
	uint64_t coherence_us=microseconds()-coherence_start;
	#define VALUE(k,v) do{ipcbus_write_key(writer,k);ipcbus_write_int(writer,v);}while(0)
	VALUE("stamp_us",microseconds());
	VALUE("last_gx_index",backend.last_execution.gx);
	VALUE("last_requested_khz",backend.last_execution.khz);
	VALUE("last_bw_request",backend.last_execution.bw);
	VALUE("last_completed_fence",backend.exec->completed);
	VALUE("wptr_retries",backend.exec->wptr_retries);
	VALUE("wptr_timeouts",backend.exec->wptr_timeouts);
	VALUE("last_vote_valid",backend.last_execution.khz!=0);
	VALUE("gmu_clock_hz",clk_get_rate(backend.gpu->clocks[0]));
	VALUE("icc_status",error);
	VALUE("icc_average_kbps",average);
	VALUE("icc_peak_kbps",peak);
	mutex_lock_uninterruptible(&backend.import_lock);
	VALUE("map_calls",backend.imports.timing.calls);
	VALUE("map_failures",backend.imports.timing.failures);
	VALUE("map_pages",backend.imports.timing.pages);
	VALUE("map_sgs",backend.imports.timing.sgs);
	VALUE("iova_wraps",backend.imports.timing.wraps);
	VALUE("dma_coherent",backend.imports.coherent);
	VALUE("coherence_probe_us",coherence_us);
	VALUE("coherence_consistent",coherent==backend.imports.coherent);
	VALUE("alloc_us",backend.imports.timing.alloc_us);
	VALUE("pin_us",backend.imports.timing.pin_us);
	VALUE("find_us",backend.imports.timing.find_us);
	VALUE("coherence_us",backend.imports.timing.coherence_us);
	VALUE("validate_us",backend.imports.timing.validate_us);
	VALUE("snapshot_us",backend.imports.timing.snapshot_us);
	VALUE("pte_us",backend.imports.timing.map_us);
	VALUE("tlb_us",backend.imports.timing.flush_us);
	VALUE("release_us",backend.imports.timing.release_us);
	VALUE("sg_free_us",backend.imports.timing.free_us);
	VALUE("map_total_us",backend.imports.timing.total_us);
	VALUE("map_max_us",backend.imports.timing.max_us);
	mutex_unlock(&backend.import_lock);
	#undef VALUE
	mutex_unlock(&backend.lock);
}

static const gfx2d_ops ops={.profile=profile,.persistent_maps=true,.map=map,.unmap=unmap,
	.exec=execute,.batch=batch,.check_op=check};

static int test_aperture(adreno_exec*exec,uint64_t*iova,size_t*size){
	int error=0;
	if(!exec||!iova||!size||backend.exec!=exec)return EINVAL;
	mutex_lock_uninterruptible(&backend.lock);
	if(!backend.hint_size)error=ENOENT;
	else{
		const adreno_info*info=backend.exec->config->info;
		*size=backend.hint_size;
		error=iommu_find_iova_device(backend.dev,info->iova_min,info->iova_max,*size,iova);
	}
	mutex_unlock(&backend.lock);
	return error;
}

static int prepare_engine(adreno_exec*exec,device*dev){
	if(!exec||!dev||exec->state!=ADRENO_EXEC_RUNNING||exec->config->emulated||
		!exec->pixel_validated)return ENOTSUP;
	if(backend.exec)return EBUSY;
	backend.exec=exec,backend.dev=dev;
	backend.gpu=container_of(exec,adreno_platform,exec);
	backend.imports=(adreno_gfx_imports){.dev=dev,.profile=cmdline_lookup("adreno_profile")>=0,
		.coherent=dma_is_coherent(dev),.coherent_valid=true};
	backend.last_execution=(adreno_exec_timing){0};
	memzero(backend.retired,sizeof(backend.retired));
	backend.retired_active=false;
	backend.retire_blocked = false;
	INIT_DELAYED_WORK(&backend.retire_work,retry_retirements);
	backend.hint_size=0,backend.last_profile=0;
	backend.checkpoint_sequence=0;
	mutex_init(&backend.lock,"adreno-gfx2d");
	mutex_init(&backend.import_lock, "adreno-gfx2d-import");
	backend.engine=(gfx2d_engine){.name="adreno-2d",.ops=&ops,.validated=true,
		.caps=GFX2D_CAP(GFX2D_FILL)|GFX2D_CAP(GFX2D_COPY)|GFX2D_CAP(GFX2D_SCALE)|GFX2D_CAP(GFX2D_CONVERT),
		.formats=GFX2D_FORMAT(FORMAT_RGBA8888)|GFX2D_FORMAT(FORMAT_RGB565)};
	if(exec->config->info->backend->paint&&backend.gpu->paint_validated){
		backend.engine.caps=GFX2D_CAP_ALL;
		backend.engine.formats|=GFX2D_FORMAT(FORMAT_BGRA8888)|GFX2D_FORMAT(FORMAT_A8)|
			GFX2D_FORMAT(FORMAT_BGR565);
	}
	return 0;
}
static int test_batch(adreno_exec*exec,const gfx2d_op*commands,size_t count){
	if(backend.exec!=exec)return ENODEV;
	return gfx2d_engine_test_batch(&backend.engine,commands,count);
}
static int register_engine(adreno_exec*exec,device*dev){
	int error;
	if(!exec||!exec->render_validated||exec->state!=ADRENO_EXEC_RUNNING||
		__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return ENOTSUP;
	if(!backend.exec&&(error=prepare_engine(exec,dev)))return error;
	if(backend.exec!=exec||backend.dev!=dev)return EBUSY;
	return gfx2d_engine_register(&backend.engine);
}
static int unregister_engine(adreno_exec*exec){
	int error=0;
	if(backend.exec!=exec)return 0;
	if(!backend.engine.registered)gfx2d_engine_release_mappings(&backend.engine);
	gfx2d_engine_unregister(&backend.engine);
	cancel_delayed_work_sync(&backend.retire_work);
	mutex_lock_uninterruptible(&backend.lock);
	error=reap_retirements();
	if(error){
		schedule_delayed_work(&backend.retire_work,100);
		goto out;
	}
	for(unsigned i=0;i<ARRAY_SIZE(backend.scratch);i++){
		adreno_mem*memory=&backend.scratch[i];
		if(memory->cpu&&(error=dma_free_coherent_checked(backend.dev,memory->size,memory->cpu,memory->iova))){
			defer_memory(memory,false);
			goto out;
		}
		*memory=(adreno_mem){0};
	}
	backend.exec=NULL,backend.dev=NULL;
out:
	mutex_unlock(&backend.lock);
	return error;
}
#else
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/blit2d.h>
#include"screen.h"

static struct{adreno_exec*exec;device*dev;blit2d_engine engine;}backend;
static int format(color_format value,enum adreno_2d_format*out){
	if(value==FORMAT_RGBA8888)*out=ADRENO_2D_RGBA8888;
	else if(value==FORMAT_RGB565)*out=ADRENO_2D_RGB565;
	else return ENOTSUP;
	return 0;
}
static int transfer(screen*output,const area*dest,const void*src,size_t stride,
	color_format src_format,const area*source,const color*fill){
	adreno_mem memory[2]={0};
	adreno_2d_op op={0};
	adreno_screen_update update;
	area rect;
	int error;
	if(!backend.exec||backend.exec->state!=ADRENO_EXEC_RUNNING||
		__atomic_load_n(&backend.exec->irq_error,__ATOMIC_ACQUIRE))return ENOTSUP;
	if((error=adreno_screen_begin(output,dest,&update)))return error;
	const screen_info*info=&update.info;
	rect=update.rect;
	if(info->width>16384U||info->height>16384U||info->stride>0x1fffc0U||
		(info->stride&63U))return ENOTSUP;
	op.dst=(adreno_2d_surface){.size=info->buffer_size,.width=info->width,
		.height=info->height,.stride=info->stride};
	if((error=format(info->format,&op.dst.format)))return error;
	op.dx=rect.s.x,op.dy=rect.s.y,op.dw=rect.d.x-rect.s.x,op.dh=rect.d.y-rect.s.y;
	memory[0].size=info->buffer_size;
	if(fill){
		op.opcode=ADRENO_2D_FILL;
		op.argb=((uint32_t)fill->alpha<<24)|((uint32_t)fill->red<<16)|
			((uint32_t)fill->green<<8)|fill->blue;
	}else{
		if(!src||!source||src_format!=info->format)return ENOTSUP;
		area from=*source;area_fix(&from);
		if(from.d.x>16384U||from.d.y>16384U||from.s.x>=from.d.x||from.s.y>=from.d.y||
			op.dw>from.d.x-from.s.x||op.dh>from.d.y-from.s.y)return EINVAL;
		unsigned bpp=color_format_bytes(src_format);
		if(!bpp||stride>0x1fffc0U||(stride&127U)||stride<from.d.x*bpp)return ENOTSUP;
		if(from.d.y-1U>(SIZE_MAX-from.d.x*bpp)/stride)return EOVERFLOW;
		memory[1].size=(from.d.y-1U)*stride+from.d.x*bpp;
		op.opcode=ADRENO_2D_COPY;
		op.src=(adreno_2d_surface){.size=memory[1].size,.width=from.d.x,
			.height=from.d.y,.stride=stride,.format=op.dst.format};
		op.sx=from.s.x,op.sy=from.s.y,op.sw=op.dw,op.sh=op.dh;
	}
	for(unsigned i=0;i<(fill?1U:2U);i++){
		if(memory[i].size>dma_max_coherent_size(backend.dev)){error=ENOTSUP;goto out;}
		if((error=adreno_mem_alloc(backend.dev,&memory[i],memory[i].size)))goto out;
		if(i&&(error=adreno_screen_source(&update,memory[i].cpu,src,memory[i].size)))goto out;
	}
	op.dst.iova=memory[0].iova,op.src.iova=memory[1].iova;
	adreno_barrier();
	error=adreno_exec_blit_wait(backend.exec,&op,1000U);
	adreno_barrier();
	error=adreno_screen_commit(&update,memory[0].cpu,error);
out:
	if(backend.exec->power_on&&__atomic_load_n(&backend.exec->irq_error,__ATOMIC_ACQUIRE)){
		log_error("Adreno staging retained after failed DMA stop");
		return error;
	}
	for(unsigned i=0;i<ARRAY_SIZE(memory);i++)if(memory[i].cpu){
		int cleanup=dma_free_coherent_checked(backend.dev,memory[i].size,memory[i].cpu,memory[i].iova);
		if(!error)error=cleanup;
	}
	return error;
}
static int fill(blit2d_engine*engine,screen*output,const area*rect,color value){
	(void)engine;
	return transfer(output,rect,NULL,0U,FORMAT_NONE,NULL,&value);
}
static int copy(blit2d_engine*engine,screen*output,const area*dest,const void*src,
	size_t stride,color_format src_format,const area*source){
	(void)engine;
	return transfer(output,dest,src,stride,src_format,source,NULL);
}
static const blit2d_ops ops={.fill=fill,.copy=copy};
static int register_engine(adreno_exec*exec,device*dev){
	if(!exec||!dev||exec->state!=ADRENO_EXEC_RUNNING||exec->config->emulated||
		!exec->pixel_validated)return ENOTSUP;
	if(backend.exec)return EBUSY;
	backend.exec=exec,backend.dev=dev;
	backend.engine=(blit2d_engine){.name="adreno-2d",.ops=&ops};
	int error=blit2d_engine_register(&backend.engine);
	if(error)backend.exec=NULL,backend.dev=NULL;
	return error;
}
static int unregister_engine(adreno_exec*exec){
	if(backend.exec!=exec)return 0;
	blit2d_engine_unregister(&backend.engine);
	backend.exec=NULL,backend.dev=NULL;
	return 0;
}
#endif

static bool registered(adreno_exec*exec){return exec&&backend.exec==exec&&backend.engine.registered;}
const adreno_gfx2d_ops adreno_shared_gfx2d_ops={
	.register_engine=register_engine,.unregister_engine=unregister_engine,.registered=registered,
	#if __has_include(<kernel/interaction/display/gfx2d.h>)
	.prepare_engine=prepare_engine,.test_batch=test_batch,
	.test_aperture=test_aperture,
	#endif
};
