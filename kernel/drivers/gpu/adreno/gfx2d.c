/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"platform.h"
#include<errno.h>
#include<stdlib.h>
#include<kernel/core/cmdline.h>
#include<kernel/soc/dma.h>

#if __has_include(<kernel/interaction/display/gfx2d.h>)
#include<kernel/interaction/display/gfx2d.h>

typedef struct adreno_gfx_mapping{dma_addr_t iova;void*cpu;size_t size;bool completed;}adreno_gfx_mapping;
static struct{adreno_exec*exec;device*dev;adreno_platform*gpu;gfx2d_engine engine;}backend;

static int format(color_format format,enum adreno_2d_format*out){
	if(format==FORMAT_RGBA8888)*out=ADRENO_2D_RGBA8888;
	else if(format==FORMAT_RGB565)*out=ADRENO_2D_RGB565;
	else return ENOTSUP;
	return 0;
}
static int map(gfx2d_engine*engine,gfx_bo*bo,bool write,void**out){
	adreno_gfx_mapping*mapping;
	(void)engine;(void)write;
	if(!bo||!out)return EINVAL;
	if(bo->size>dma_max_coherent_size(backend.dev))return ENOTSUP;
	mapping=zalloc(sizeof(*mapping));
	if(!mapping)return ENOMEM;
	mapping->size=bo->size;
	mapping->cpu=dma_alloc_coherent(backend.dev,mapping->size,&mapping->iova);
	if(!mapping->cpu){free(mapping);return ENOTSUP;}
	memcpy(mapping->cpu,bo->cpu,bo->size);
	adreno_barrier();
	*out=mapping;
	return 0;
}
static void unmap(gfx2d_engine*engine,gfx_bo*bo,bool write,void*private){
	adreno_gfx_mapping*mapping=private;
	(void)engine;
	if(!mapping)return;
	adreno_barrier();
	if(write&&mapping->completed)memcpy(bo->cpu,mapping->cpu,mapping->size);
	if(__atomic_load_n(&backend.exec->irq_error,__ATOMIC_ACQUIRE)&&backend.exec->power_on){
		/* Retain coherent staging if the GPU could still master it. */
		free(mapping);
		return;
	}
	(void)dma_free_coherent_checked(backend.dev,mapping->size,mapping->cpu,mapping->iova);
	free(mapping);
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
	if((error=format(op->dst->format,&command.dst.format)))return error;
	if(command.opcode!=ADRENO_2D_FILL){
		if(!source||!op->src)return EINVAL;
		command.src=(adreno_2d_surface){.iova=source->iova,.size=op->src->size,
			.width=op->src->width,.height=op->src->height,.stride=op->src->stride};
		if((error=format(op->src->format,&command.src.format)))return error;
	}
	command.sx=op->cmd.from.x,command.sy=op->cmd.from.y;
	command.sw=op->cmd.from.w,command.sh=op->cmd.from.h;
	command.dx=op->cmd.to.x,command.dy=op->cmd.to.y;
	command.dw=op->cmd.to.w,command.dh=op->cmd.to.h;
	command.argb=op->cmd.argb;
	*out=command;
	return 0;
}
static int batch(gfx2d_engine*engine,const gfx2d_binding*ops,size_t count){
	adreno_mem memory[3]={{0}};
	unsigned used=0,ends[16],buffers=0,start=0;
	int error=ENOTSUP;
	(void)engine;
	if(!count||count>GFX2D_MAX_OPS)return EINVAL;
	memory[0].size=count*512U*4U,memory[1].size=count*sizeof(struct gfx2d_cmd);
	for(size_t i=0;i<count;i++)memory[2].size=MAX(memory[2].size,adreno_paint_temporary_size(ops[i].op));
	for(unsigned i=0;i<ARRAY_SIZE(memory);i++)if(memory[i].size){
		if(memory[i].size>dma_max_coherent_size(backend.dev))goto out;
		memory[i].cpu=dma_alloc_coherent(backend.dev,memory[i].size,&memory[i].iova);
		if(!memory[i].cpu)goto out;
	}
	for(size_t i=0;i<count;i++){
		adreno_2d_op command;
		uint32_t words[512];
		unsigned emitted=0;
		error=build(ops[i].op,ops[i].src,ops[i].dst,&command);
		if(!error)error=adreno_2d_emit(&command,words,ARRAY_SIZE(words),&emitted);
		if(error&&backend.gpu->paint_validated){
			adreno_gfx_mapping*source=ops[i].src,*destination=ops[i].dst;
			adreno_paint_addresses addresses={.source=source?source->iova:0,
				.destination=destination->iova,.command=memory[1].iova+i*sizeof(struct gfx2d_cmd),
				.temporary=memory[2].iova};
			memcpy((uint8_t*)memory[1].cpu+i*sizeof(struct gfx2d_cmd),&ops[i].op->cmd,sizeof(struct gfx2d_cmd));
			error=adreno_paint_emit(ops[i].op,backend.gpu->shaders.iova+
				backend.gpu->shader_offsets[ops[i].op->cmd.op],&addresses,words,ARRAY_SIZE(words),&emitted);
		}
		if(error){if(error==EINVAL)error=ENOTSUP;goto out;}
		if(used-start+emitted>0xfffffU){
			if(buffers==ARRAY_SIZE(ends)-1U){error=E2BIG;goto out;}
			ends[buffers++]=used,start=used;
		}
		memcpy((uint32_t*)memory[0].cpu+used,words,emitted*4U);
		used+=emitted;
	}
	ends[buffers++]=used;
	error=adreno_exec_indirects_wait(backend.exec,&memory[0],ends,buffers,5000U);
	if(error)dev_err(backend.dev,"Adreno gfx2d batch %zu ops, %u words: %s",count,used,strerror(error));
	if(!error)for(size_t i=0;i<count;i++)((adreno_gfx_mapping*)ops[i].dst)->completed=true;
out:
	if(__atomic_load_n(&backend.exec->irq_error,__ATOMIC_ACQUIRE)&&backend.exec->power_on)return error?:EIO;
	for(unsigned i=0;i<ARRAY_SIZE(memory);i++)if(memory[i].cpu){
		int cleanup=dma_free_coherent_checked(backend.dev,memory[i].size,memory[i].cpu,memory[i].iova);
		if(!error)error=cleanup;
	}
	return error;
}
static int execute(gfx2d_engine*engine,const gfx2d_op*op,void*src,void*dst){
	gfx2d_binding binding={.op=op,.src=src,.dst=dst};
	return batch(engine,&binding,1);
}
static const gfx2d_ops ops={.map=map,.unmap=unmap,.exec=execute,.batch=batch};

int adreno_gfx2d_register(adreno_exec*exec,device*dev){
	int error;
	if(!exec||!dev||exec->state!=ADRENO_EXEC_RUNNING||exec->config->emulated||
		!exec->pixel_validated||cmdline_lookup("adreno_gfx2d")<0)return ENOTSUP;
	if(backend.exec)return EBUSY;
	backend.exec=exec,backend.dev=dev;
	backend.gpu=container_of(exec,adreno_platform,exec);
	backend.engine=(gfx2d_engine){.name="adreno-2d",.ops=&ops,
		.caps=GFX2D_CAP(GFX2D_FILL)|GFX2D_CAP(GFX2D_COPY)|GFX2D_CAP(GFX2D_SCALE)|GFX2D_CAP(GFX2D_CONVERT),
		.formats=GFX2D_FORMAT(FORMAT_RGBA8888)|GFX2D_FORMAT(FORMAT_RGB565)};
	if(backend.gpu->paint_validated){
		backend.engine.caps=GFX2D_CAP_ALL;
		backend.engine.formats|=GFX2D_FORMAT(FORMAT_BGRA8888)|GFX2D_FORMAT(FORMAT_A8)|
			GFX2D_FORMAT(FORMAT_BGR565);
	}
	error=gfx2d_engine_register(&backend.engine);
	if(error)backend.exec=NULL,backend.dev=NULL;
	return error;
}
void adreno_gfx2d_unregister(adreno_exec*exec){
	if(backend.exec!=exec)return;
	gfx2d_engine_unregister(&backend.engine);
	backend.exec=NULL,backend.dev=NULL;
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
		__atomic_load_n(&backend.exec->irq_error,__ATOMIC_ACQUIRE))return EIO;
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
		memory[i].cpu=dma_alloc_coherent(backend.dev,memory[i].size,&memory[i].iova);
		if(!memory[i].cpu){error=errno?:ENOMEM;goto out;}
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
int adreno_gfx2d_register(adreno_exec*exec,device*dev){
	if(!exec||!dev||exec->state!=ADRENO_EXEC_RUNNING||exec->config->emulated||
		!exec->pixel_validated||cmdline_lookup("adreno_gfx2d")<0)return ENOTSUP;
	if(backend.exec)return EBUSY;
	backend.exec=exec,backend.dev=dev;
	backend.engine=(blit2d_engine){.name="adreno-2d",.ops=&ops};
	int error=blit2d_engine_register(&backend.engine);
	if(error)backend.exec=NULL,backend.dev=NULL;
	return error;
}
void adreno_gfx2d_unregister(adreno_exec*exec){
	if(backend.exec!=exec)return;
	blit2d_engine_unregister(&backend.engine);
	backend.exec=NULL,backend.dev=NULL;
}
#endif

bool adreno_gfx2d_registered(adreno_exec*exec){return exec&&backend.exec==exec;}
