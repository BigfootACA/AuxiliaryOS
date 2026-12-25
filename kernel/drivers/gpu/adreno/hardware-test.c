/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"platform.h"
#include<kernel/video/color.h>
#include<kernel/soc/dma-buffer.h>
#if __has_include(<kernel/interaction/display/gfx2d.h>)
#include<kernel/interaction/display/gfx2d.h>
#include"paint-cases.h"

static int test_batch(adreno_platform*gpu,const gfx2d_op*ops,size_t count,uint64_t*hw,uint64_t*sw){
	*hw=*sw=0;
	int error=adreno_gfx2d_test_batch(&gpu->exec,ops,count);
	if(!error)*hw=count;
	return error;
}

static void paint_failure(adreno_platform*gpu,const adreno_mem*memory,size_t byte){
	if(gpu->config.info->backend->paint_isa!=6U)return;
	dev_err(gpu->dev,"Adreno paint readback gx=%u bw=%u coherent=%u fence=%u/%u",
		gpu->exec.active_gx,gpu->exec.active_bw,dma_is_coherent(gpu->dev),
		gpu->exec.completed,gpu->exec.submitted);
	for(unsigned i=0;i<5U;i++)dev_err(gpu->dev,
		"Adreno paint memory %u iova=%#"FMT_H64" phys=%#"FMT_H64" size=%zu",
		i,memory[i].iova,iommu_iova_to_phys_device(gpu->dev,memory[i].iova),memory[i].size);
	const uint32_t*source=memory[3].cpu,*destination=memory[0].cpu;
	dev_err(gpu->dev,"Adreno paint pixels byte=%zu dst=%#x src392=%#x src396=%#x",
		byte,destination[byte/4U],source[392U/4U],source[396U/4U]);
}

int adreno_hardware_paint(adreno_platform*gpu){
	adreno_mem memory[5]={{.size=4096},{.size=4096},{.size=4096},{.size=4096},{.size=4096}};
	uint8_t*expected=NULL;
	int error=ENOMEM;
	bool safe=true;
	for(unsigned i=0;i<ARRAY_SIZE(memory);i++){
		if((error=adreno_mem_alloc(gpu->dev,&memory[i],memory[i].size)))goto out;
	}
	if(!(expected=malloc(memory[0].size))){error=ENOMEM;goto out;}
	gfx_bo surface={.cpu=memory[0].cpu,.size=memory[0].size,.width=16,.height=16,
		.stride=128,.format=FORMAT_BGRA8888,.writable=true};
	gfx_bo reference=surface;
	gfx_bo source=surface;
	reference.cpu=expected;
	source.cpu=memory[3].cpu,source.size=memory[3].size;
	for(unsigned test=0;test<ARRAY_SIZE(paint_cases);test++){
		const paint_case*spec=&paint_cases[test];
		gfx2d_op op={.dst=&reference};
		paint_case_init(spec,&op.cmd);
		surface.format=reference.format=spec->destination,source.format=spec->source;
		if(paint_case_has_source(&op.cmd))op.src=&source;
		memset(memory[0].cpu,0xa5,memory[0].size);
		memset(memory[3].cpu,0x3c,memory[3].size);
		for(unsigned y=0;y<16;y++)for(unsigned x=0;x<16;x++){
			unsigned a=((x+y)%4)*85,r=x*17,g=y*17,b=(x^y)*17;
			if(op.cmd.op==GFX2D_AFFINE&&spec->variant==2){
				r=(r*a+127)/255,g=(g*a+127)/255,b=(b*a+127)/255;
			}
			uint32_t pixel=(a<<24)|(r<<16)|(g<<8)|b;
			memcpy((uint8_t*)memory[3].cpu+y*128+x*4,&pixel,4);
			pixel=0x9e38246aU^((x*7U+y*3U)&0x001f1f1fU);
			memcpy((uint8_t*)memory[0].cpu+y*128+x*4,&pixel,4);
		}
		memcpy(expected,memory[0].cpu,memory[0].size);
		if((error=gfx2d_cpu_exec(&op))){
			dev_err(gpu->dev,"Adreno shader %s reference: %s",spec->name,strerror(error));goto out;
		}
		op.dst=&surface;
		if(adreno_paint_temporary_size(&op)>memory[4].size){error=E2BIG;goto out;}
		memcpy(memory[2].cpu,&op.cmd,sizeof(op.cmd));
		adreno_paint_addresses addresses={.source=memory[3].iova,.destination=memory[0].iova,
			.command=memory[2].iova,.temporary=memory[4].iova,
			.isa=gpu->config.info->backend->paint_isa,.scratch=gpu->config.memstore.iova+16U,
			.lpac=gpu->config.info->has_lpac};
		unsigned count=0;
		error=adreno_paint_emit(&op,gpu->shaders.iova+gpu->shader_offsets[op.cmd.op],&addresses,
			memory[1].cpu,memory[1].size/4,&count);
		if(!error)error=adreno_exec_indirect_wait(&gpu->exec,&memory[1],count,1000);
		adreno_barrier();
		if(error){dev_err(gpu->dev,"Adreno shader %s: %s",spec->name,strerror(error));goto out;}
		for(size_t byte=0;byte<memory[0].size;byte++){
			unsigned actual=((uint8_t*)memory[0].cpu)[byte];
			if(actual==expected[byte])continue;
			dev_err(gpu->dev,"Adreno shader %s byte %zu read %#x expected %#x",
				spec->name,byte,actual,expected[byte]);
			paint_failure(gpu,memory,byte);
			error=EIO;goto out;
		}
		dev_dbg(gpu->dev,"Adreno shader %s matches CPU",spec->name);
	}
	gpu->paint_validated=true;
	dev_dbg(gpu->dev,"Adreno %zu shader cases match CPU",ARRAY_SIZE(paint_cases));
out:
	if(error&&gpu->exec.power_on){
		if(gpu->config.ops->report_faults)gpu->config.ops->report_faults(gpu->config.context);
		(void)adreno_exec_abort(&gpu->exec);
		safe=!gpu->exec.power_on;
	}
	if(safe)for(unsigned i=0;i<ARRAY_SIZE(memory);i++)if(memory[i].cpu){
		int cleanup=dma_free_coherent_checked(gpu->dev,memory[i].size,memory[i].cpu,memory[i].iova);
		if(!error)error=cleanup;
	}
	free(expected);
	return error;
}

int adreno_hardware_large_paint(adreno_platform*gpu,bool full){
	const int32_t fp=65536;
	const unsigned w=full?3200U:160U,h=full?2136U:96U,stride=full?12864U:704U;
	adreno_mem memory[3]={{.size=(size_t)stride*h},{.size=4096},{.size=4096}};
	gfx_bo surface={.width=w,.height=h,.stride=stride,.size=memory[0].size,
		.format=FORMAT_BGRA8888,.writable=true},reference=surface;
	gfx2d_op op={.dst=&reference,.cmd={.op=GFX2D_ROUND_RECT,.to={3,2,w-6U,h-4U},
		.argb=0x80402010,.alpha=177,.flags=GFX2D_DST_STRAIGHT,
		.paint={.box={2*fp+fp/4,fp+fp/2,(int32_t)(w-5U)*fp+fp/2,(int32_t)(h-3U)*fp},
			.radius={12*fp+fp/2,12*fp+fp/2,12*fp+fp/2,12*fp+fp/2}}}};
	int error=ENOMEM;
	unsigned count;
	uint64_t start;
	bool safe=true;
	gpu->paint_validated=false;
	if(!(reference.cpu=malloc(reference.size)))return ENOMEM;
	for(unsigned i=0;i<ARRAY_SIZE(memory);i++){
		if((error=adreno_mem_alloc(gpu->dev,&memory[i],memory[i].size)))goto out;
	}
	surface.cpu=memory[0].cpu;
	memset(surface.cpu,0x3c,surface.size),memset(reference.cpu,0x3c,reference.size);
	if((error=gfx2d_cpu_exec(&op)))goto out;
	op.dst=&surface;
	memcpy(memory[2].cpu,&op.cmd,sizeof(op.cmd));
	adreno_paint_addresses addresses={.destination=memory[0].iova,.command=memory[2].iova,
		.isa=gpu->config.info->backend->paint_isa,.scratch=gpu->config.memstore.iova+16U,
		.lpac=gpu->config.info->has_lpac};
	error=adreno_paint_emit(&op,gpu->shaders.iova+gpu->shader_offsets[op.cmd.op],&addresses,
		memory[1].cpu,memory[1].size/4,&count);
	start=adreno_now(&gpu->exec);
	if(!error)error=adreno_exec_indirect_wait(&gpu->exec,&memory[1],count,5000);
	adreno_barrier();
	if(!error&&memcmp(surface.cpu,reference.cpu,surface.size))error=EIO;
	if(!error){
		gpu->paint_validated=true;
		dev_dbg(gpu->dev,"Adreno 3200x2136 shader matches CPU and padding in %"FMT_U64" ms",
			adreno_now(&gpu->exec)-start);
	}
out:
	if(error){
		dev_err(gpu->dev,"Adreno large paint: %s",strerror(error));
		if(gpu->exec.power_on){
			if(gpu->config.ops->report_faults)gpu->config.ops->report_faults(gpu->config.context);
			(void)adreno_exec_abort(&gpu->exec);safe=!gpu->exec.power_on;
		}
	}
	if(safe)for(unsigned i=0;i<ARRAY_SIZE(memory);i++)if(memory[i].cpu){
		int cleanup=dma_free_coherent_checked(gpu->dev,memory[i].size,memory[i].cpu,memory[i].iova);
		if(!error)error=cleanup;
	}
	free(reference.cpu);
	return error;
}

static int imported_check(adreno_platform*gpu,const char*stage,gfx_bo*bo,
	const gfx_bo*reference,uint64_t hw,uint64_t sw,uint32_t before,unsigned count){
	uint32_t submitted=__atomic_load_n(&gpu->exec.submitted,__ATOMIC_ACQUIRE);
	int error=0;
	if(hw!=count||sw||submitted!=before+1U){
		dev_err(gpu->dev,"import %s counts GPU %"FMT_U64" CPU %"FMT_U64" fences %u expected ops %u fences 1",
			stage,hw,sw,submitted-before,count);
		error=EIO;
	}
	if(memcmp(bo->cpu,reference->cpu,bo->size)){
		const uint8_t*actual=bo->cpu,*expected=reference->cpu;
		for(size_t i=0;i<bo->size;i++)if(actual[i]!=expected[i]){
			dev_err(gpu->dev,"import %s byte %zu row %zu offset %zu read %#x expected %#x",
				stage,i,i/bo->stride,i%bo->stride,actual[i],expected[i]);
			break;
		}
		error=EIO;
	}
	return error;
}

static int imported_paint(adreno_platform*gpu,bool full){
	gfx_bo*bo=NULL,*mask=NULL,reference;
	gfx2d_op*ops=NULL;
	uint64_t hw=0,sw=0;
	uint64_t occupied=0;
	size_t alias_size=0;
	uint32_t before=gpu->exec.submitted;
	const char*stage="fill-reference";
	const int32_t fp=65536;
	const unsigned w=full?3200U:160U,h=full?2136U:96U,stride=full?12864U:704U;
	int error=gfx_bo_create(w,h,stride,FORMAT_BGRA8888,&bo);
	if(error)return error;
	reference=*bo;
	if(!(reference.cpu=malloc(bo->size))){error=ENOMEM;goto out;}
	memset(bo->cpu,0x3c,bo->size),memset(reference.cpu,0x3c,reference.size);
	for(unsigned y=0;y<bo->height;y++)for(unsigned x=0;x<bo->width;x++){
		((uint32_t*)((uint8_t*)bo->cpu+y*bo->stride))[x]=0xff3c3c3c;
		((uint32_t*)((uint8_t*)reference.cpu+y*reference.stride))[x]=0xff3c3c3c;
	}
	gfx2d_op op={.dst=&reference,.cmd={.op=GFX2D_FILL,.to={0,0,w,h},.argb=0x7a1234bc}};
	error=gfx2d_cpu_exec(&op);
	op.dst=bo;
	uint64_t start=adreno_now(&gpu->exec);
	stage=error?stage:"fill-submit";
	if(!error)error=test_batch(gpu,&op,1,&hw,&sw);
	stage=error?stage:"fill-verify";
	if(!error)error=imported_check(gpu,"fill",bo,&reference,hw,sw,before,1);
	if(error)goto out;
	dev_dbg(gpu->dev,"Adreno %ux%u BGRA fill matches CPU and padding in %"FMT_U64" ms",
		w,h,adreno_now(&gpu->exec)-start);
	before=gpu->exec.submitted,hw=0,sw=0;
	op=(gfx2d_op){.dst=&reference,.cmd={.op=GFX2D_ROUND_RECT,.to={w-20U,h-20U,17,17},
		.argb=0x80402010,.alpha=177,.flags=GFX2D_DST_STRAIGHT,
		.paint={.box={(int32_t)(w-20U)*fp+fp/4,(int32_t)(h-20U)*fp+fp/2,18*fp,18*fp},
			.radius={6*fp,6*fp,6*fp,6*fp}}}};
	stage="round-reference";
	error=gfx2d_cpu_exec(&op);
	op.dst=bo;
	stage=error?stage:"round-submit";
	if(!error)error=test_batch(gpu,&op,1,&hw,&sw);
	stage=error?stage:"round-verify";
	if(!error)error=imported_check(gpu,"round",bo,&reference,hw,sw,before,1);
	stage=error?stage:"mask-create";
	if(!error)error=gfx_bo_create(33,32,40,FORMAT_A8,&mask);
	if(!error&&!(ops=calloc(5,sizeof(*ops))))error=ENOMEM;
	if(!error){
		const unsigned mx=full?100U:16U,my=h-36U;
		const struct gfx2d_rect to[]={{mx,my,13,25},{mx+20U,my,9,17},
			{mx+40U,my+10U,21,19},{mx+25U,my+8U,16,20},{mx+70U,my+1U,13,25}};
		for(unsigned y=0;y<mask->height;y++)for(unsigned x=0;x<mask->stride;x++)
			((uint8_t*)mask->cpu)[y*mask->stride+x]=(x*13+y*29)&255U;
		stage="mask-reference";
		for(unsigned i=0;i<ARRAY_SIZE(to);i++){
			ops[i]=(gfx2d_op){.src=mask,.dst=&reference,.cmd={.op=GFX2D_MASK,
				.from={i,i,to[i].w,to[i].h},.to=to[i],.alpha=113+i*27,
				.argb=0xff804020,.flags=GFX2D_DST_STRAIGHT}};
			if((error=gfx2d_cpu_exec(&ops[i])))break;
			ops[i].dst=bo;
		}
		before=gpu->exec.submitted,hw=0,sw=0;
		stage=error?stage:"mask-submit";
		if(!error)error=test_batch(gpu,ops,ARRAY_SIZE(to),&hw,&sw);
		stage=error?stage:"mask-verify";
		if(!error)error=imported_check(gpu,"masks",bo,&reference,hw,sw,before,ARRAY_SIZE(to));
		if(!error){
			uint64_t hint;
			size_t size;
			stage="aperture-query";
			error=adreno_gfx2d_test_aperture(&gpu->exec,&hint,&size);
			if(!error&&size<4U*PAGE_SIZE){
				dev_err(gpu->dev,"import aperture size %zu expected at least %zu",size,(size_t)(4U*PAGE_SIZE));
				error=EIO;
			}
			if(!error){
				dma_sg sg={.addr=page_to_phys(mask->pages[0]),.len=PAGE_SIZE};
				occupied=hint+3U*PAGE_SIZE;
				stage="aperture-map";
				error=iommu_map_sg_device(gpu->dev,occupied,&sg,1,IOMMU_READ|IOMMU_NOEXEC,
					&alias_size,NULL);
			}
			stage=error?stage:"occupied-reference";
			for(unsigned i=0;!error&&i<ARRAY_SIZE(to);i++){
				ops[i].dst=&reference;
				error=gfx2d_cpu_exec(&ops[i]);
				ops[i].dst=bo;
			}
			before=gpu->exec.submitted,hw=0,sw=0;
			stage=error?stage:"occupied-submit";
			if(!error)error=test_batch(gpu,ops,ARRAY_SIZE(to),&hw,&sw);
			stage=error?stage:"occupied-verify";
			if(!error)error=imported_check(gpu,"occupied-masks",bo,&reference,hw,sw,before,ARRAY_SIZE(to));
			if(!error){
				uint64_t physical=iommu_iova_to_phys_device(gpu->dev,occupied);
				stage="aperture-preserve";
				if(physical!=page_to_phys(mask->pages[0])){
					dev_err(gpu->dev,
						"import aperture %#" FMT_H64 " maps %#" FMT_H64
						" expected %#" FMT_HN,
						occupied,
						physical,
						page_to_phys(mask->pages[0]));
					error=EIO;
				}
			}
			if(!error)dev_dbg(gpu->dev,"Adreno occupied aperture preserves the unrelated mapping and pixels");
		}
	}
out:
	if(error){
		dev_err(gpu->dev,"import %s returned %s",stage,strerror(error));
		if(gpu->exec.power_on&&gpu->config.ops->report_faults)
			gpu->config.ops->report_faults(gpu->config.context);
	}
	if(alias_size){
		size_t done=iommu_unmap_device(gpu->dev,occupied,alias_size);
		if(done!=alias_size){
			dev_err(gpu->dev,"import aperture cleanup %#"FMT_H64" unmapped %zu expected %zu",
				occupied,done,alias_size);
			gfx_bo_get(mask);
			if(!error)error=EIO,stage="aperture-cleanup";
		}
	}
	if(error)dev_err(gpu->dev,"import %s: %s state %u power %u IRQ %#x fence %u/%u failed %u recoveries %u",
		stage,strerror(error),gpu->exec.state,gpu->exec.power_on,gpu->exec.irq_error,
		gpu->exec.completed,gpu->exec.submitted,gpu->exec.failed_through,gpu->exec.recoveries);
	free(ops);
	free(reference.cpu);
	gfx_bo_put(mask);
	gfx_bo_put(bo);
	if(!error)dev_dbg(gpu->dev,"Adreno imported multi-page BO matches CPU and padding");
	else dev_err(gpu->dev,"Adreno imported paint: %s",strerror(error));
	return error;
}

static int native_batch(adreno_platform*gpu){
	gfx_bo*bo[6]={0};
	gfx2d_op ops[4],reference;
	uint64_t hw=0,sw=0;
	uint32_t before=gpu->exec.submitted;
	int error=0;
	for(unsigned i=0;i<ARRAY_SIZE(bo);i++){
		error=gfx_bo_create(16,16,128,i%3U==2U?FORMAT_RGB565:FORMAT_RGBA8888,&bo[i]);
		if(error)goto out;
		memset(bo[i]->cpu,0x3c,bo[i]->size);
	}
	ops[0]=(gfx2d_op){.dst=bo[0],.cmd={.op=GFX2D_FILL,.to={1,2,4,3},.argb=0xff123456}};
	ops[1]=(gfx2d_op){.src=bo[0],.dst=bo[1],.cmd={.op=GFX2D_COPY,.from={1,2,4,3},.to={5,4,4,3}}};
	ops[2]=(gfx2d_op){.src=bo[0],.dst=bo[1],.cmd={.op=GFX2D_SCALE,.from={1,2,4,3},.to={0,8,8,6}}};
	ops[3]=(gfx2d_op){.src=bo[1],.dst=bo[2],.cmd={.op=GFX2D_CONVERT,.from={0,8,8,6},.to={2,1,8,6}}};
	for(unsigned i=0;i<ARRAY_SIZE(ops);i++){
		reference=ops[i];
		for(unsigned j=0;j<3U;j++){
			if(ops[i].src==bo[j])reference.src=bo[j+3U];
			if(ops[i].dst==bo[j])reference.dst=bo[j+3U];
		}
		if((error=gfx2d_cpu_exec(&reference)))goto out;
	}
	if((error=test_batch(gpu,ops,ARRAY_SIZE(ops),&hw,&sw)))goto out;
	if(hw!=ARRAY_SIZE(ops)||sw||gpu->exec.submitted!=before+1U){error=EIO;goto out;}
	for(unsigned i=0;i<3U;i++)if(memcmp(bo[i]->cpu,bo[i+3U]->cpu,bo[i]->size)){
		dev_err(gpu->dev,"native batch BO %u differs from CPU",i);error=EIO;break;
	}
	if(!error)dev_dbg(gpu->dev,"Adreno native gfx2d batch matches CPU with one fence");
out:
	for(unsigned i=0;i<ARRAY_SIZE(bo);i++)gfx_bo_put(bo[i]);
	return error;
}
static __attribute__((noinline)) int private_batch(adreno_platform*gpu){
	const color_format formats[]={FORMAT_BGRA8888,FORMAT_RGBA8888};
	for(unsigned f=0;f<ARRAY_SIZE(formats);f++){
		gfx_bo*bo[2]={0},reference[2]={{0}};
		int error=0;
		for(unsigned i=0;i<2;i++){
			error=gfx_bo_create_private(80,48,384,formats[f],&bo[i]);
			if(error)goto out;
			memset(bo[i]->cpu,0xa5,bo[i]->size);
			reference[i]=*bo[i],reference[i].cpu=malloc(bo[i]->size);
			reference[i].cpu_managed=false;
			if(!reference[i].cpu){error=ENOMEM;goto out;}
			memcpy(reference[i].cpu,bo[i]->cpu,bo[i]->size);
		}
		gfx2d_op ops[3]={
			{.dst=bo[0],.cmd={.op=GFX2D_FILL,.to={1,2,23,13},.argb=0xff123456}},
			{.dst=bo[1],.cmd={.op=GFX2D_FILL,.to={2,1,39,21},.argb=0xffabcdef}},
			{.src=bo[0],.dst=bo[1],.cmd={.op=GFX2D_COPY,.from={1,2,23,13},.to={7,4,23,13}}},
		};
		for(unsigned pass=0;pass<2;pass++){
			for(unsigned i=0;i<ARRAY_SIZE(ops);i++){
				gfx2d_op op=ops[i];
				if(op.src)op.src=&reference[0];
				op.dst=op.dst==bo[0]?&reference[0]:&reference[1];
				if((error=gfx2d_cpu_exec(&op)))goto out;
			}
			uint32_t before=gpu->exec.submitted;
			if((error=adreno_gfx2d_test_batch(&gpu->exec,ops,ARRAY_SIZE(ops))))goto out;
			if(gpu->exec.submitted!=before+1U||!bo[0]->gpu_dirty||!bo[1]->gpu_dirty){
				error=EIO;goto out;
			}
			ops[0].cmd.argb=0xff876543,ops[2].cmd.to.y=19;
		}
		for(unsigned i=0;i<2;i++){
			if((error=gfx_bo_cpu_acquire(bo[i])))goto out;
			if(bo[i]->gpu_dirty||memcmp(bo[i]->cpu,reference[i].cpu,bo[i]->size)){
				error=EIO;goto out;
			}
		}
		/* Return CPU-written guards and pixels to GPU ownership once more. */
		memset(bo[0]->cpu,0x71,bo[0]->size);
		memset(reference[0].cpu,0x71,reference[0].size);
		gfx2d_op op=ops[2],expected=op;
		expected.src=&reference[0],expected.dst=&reference[1];
		if((error=gfx2d_cpu_exec(&expected))||(error=adreno_gfx2d_test_batch(&gpu->exec,&op,1))||
			(error=gfx_bo_cpu_acquire(bo[1])))goto out;
		if(memcmp(bo[1]->cpu,reference[1].cpu,bo[1]->size))error=EIO;
out:
		for(unsigned i=0;i<2;i++){gfx_bo_put(bo[i]);free(reference[i].cpu);}
		if(error){dev_err(gpu->dev,"private ownership format %u: %s",formats[f],strerror(error));return error;}
	}
	dev_dbg(gpu->dev,"Adreno private ownership and packed copies match CPU and padding");
	return 0;
}

int adreno_hardware_gfx2d_batch(adreno_platform*gpu,bool full){
	if(!gpu->config.info->backend->paint)return native_batch(gpu);
	gfx_bo*bo[5]={0};
	gfx_bo*storage=NULL;
	gfx2d_op ops[8],reference;
	uint64_t hw=0,sw=0;
	uint32_t before=gpu->exec.submitted;
	int error;
	for(unsigned i=0;i<ARRAY_SIZE(bo);i++){
		color_format format=i==4?FORMAT_BGR565:i%2?FORMAT_BGRA8888:FORMAT_RGBA8888;
		if(i==1){
			error=gfx_bo_create(16,17,128,format,&storage);
			if(error)goto out;
			memset(storage->cpu,0x6d,storage->size);
			ipcbus_kshm shm={.file=storage->memfd,.offset=4,.size=2048,.writable=true};
			error=gfx_bo_import(&shm,16,16,128,format,&bo[i]);
		}else error=gfx_bo_create(16,16,128,format,&bo[i]);
		if(error){
			dev_err(gpu->dev,"gfx2d batch BO %u create: %s",i,strerror(error));goto out;
		}
		memset(bo[i]->cpu,i%2?0xa5:0x3c,bo[i]->size);
	}
	ops[0]=(gfx2d_op){.dst=bo[0],.cmd={.op=GFX2D_FILL,.to={1,2,4,3},.argb=0xff123456}};
	ops[1]=(gfx2d_op){.src=bo[0],.dst=bo[1],.cmd={.op=GFX2D_CONVERT,.from={1,2,4,3},.to={5,4,4,3}}};
	ops[2]=(gfx2d_op){.dst=bo[1]};
	paint_case rounded={.op=GFX2D_ROUND_RECT};
	paint_case_init(&rounded,&ops[2].cmd);
	ops[3]=(gfx2d_op){.src=bo[0],.dst=bo[1],.cmd={.op=GFX2D_BLEND,
		.from={1,2,4,3},.to={3,3,4,3},.alpha=139,.flags=GFX2D_DST_OPAQUE}};
	ops[4]=(gfx2d_op){.src=bo[4],.dst=bo[1],.cmd={.op=GFX2D_CONVERT,
		.from={2,3,5,3},.to={8,8,5,3}}};
	ops[5]=ops[2],ops[5].cmd.argb=0x80402010,ops[5].cmd.alpha=139;
	ops[6]=ops[5],ops[6].cmd.argb=0x90301405,ops[6].cmd.alpha=171;
	ops[7]=(gfx2d_op){.dst=bo[1],.cmd={.op=GFX2D_FILL,.to={1,1,2,2},.argb=0x6e7ac42d}};
	for(unsigned i=0;i<ARRAY_SIZE(ops);i++){
		reference=ops[i],reference.dst=ops[i].dst==bo[0]?bo[2]:bo[3];
		if(reference.src==bo[0])reference.src=bo[2];
		if((error=gfx2d_cpu_exec(&reference))){
			dev_err(gpu->dev,"gfx2d batch reference %u: %s",i,strerror(error));goto out;
		}
	}
	if((error=test_batch(gpu,ops,ARRAY_SIZE(ops),&hw,&sw))){
		dev_err(gpu->dev,"gfx2d batch execution: %s",strerror(error));goto out;
	}
	if(hw!=ARRAY_SIZE(ops)||sw||gpu->exec.submitted!=before+1){
		dev_err(gpu->dev,"gfx2d batch counts GPU %"FMT_U64" CPU %"FMT_U64" fences %u",
			hw,sw,gpu->exec.submitted-before);
		error=EIO;
	}
	for(unsigned i=0;i<2;i++)for(size_t byte=0;byte<bo[i]->size;byte++){
		unsigned actual=((uint8_t*)bo[i]->cpu)[byte],expected=((uint8_t*)bo[i+2]->cpu)[byte];
		if(actual==expected)continue;
		dev_err(gpu->dev,"gfx2d batch BO %u byte %zu read %#x expected %#x",i,byte,actual,expected);
		error=EIO;break;
	}
	for(size_t byte=0;byte<storage->size;byte++){
		if(byte>=4U&&byte<4U+bo[1]->size)continue;
		if(((uint8_t*)storage->cpu)[byte]==0x6d)continue;
		dev_err(gpu->dev,"gfx2d batch changed import guard byte %zu",byte);
		error=EIO;break;
	}
	if(!error)dev_dbg(gpu->dev,"Adreno gfx2d native/shader batch matches CPU with one fence");
	if(!error)error=imported_paint(gpu,full);
	if(!error)error=private_batch(gpu);
out:
	for(unsigned i=0;i<ARRAY_SIZE(bo);i++)gfx_bo_put(bo[i]);
	gfx_bo_put(storage);
	return error;
}
#endif
#if !__has_include(<kernel/interaction/display/gfx2d.h>)
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/blit2d.h>

int adreno_hardware_blit2d(adreno_platform*gpu){
	blit2d_engine*engine=blit2d_engine_get("adreno-2d");
	uint8_t*src=malloc(4096U),*dest=malloc(4096U),*expected=malloc(4096U);
	screen output;
	area to={.s={1U,2U},.d={5U,5U}},from={.s={2U,3U},.d={6U,6U}};
	area dirty;
	color value={.alpha=0x78U,.red=0x12U,.green=0x34U,.blue=0x56U};
	int error=ENOMEM;
	if(!src||!dest||!expected)goto out;
	if(!engine||!engine->ops->fill||!engine->ops->copy){error=ENODEV;goto out;}
	if((error=screen_init(&output,dest,4096U,16U,16U,128U,FORMAT_RGBA8888)))goto out;
	if((error=screen_flush(&output)))goto out;
	memset(dest,0xa5,4096U);memcpy(expected,dest,4096U);
	for(unsigned i=0;i<4096U;i++)src[i]=(uint8_t)(i*37U+i/128U);
	for(unsigned y=2U;y<5U;y++)for(unsigned x=1U;x<5U;x++){
		uint8_t*p=expected+y*128U+x*4U;
		p[0]=value.red,p[1]=value.green,p[2]=value.blue,p[3]=value.alpha;
	}
	uint32_t before=gpu->exec.submitted;
	if((error=engine->ops->fill(engine,&output,&to,value)))goto out;
	if(memcmp(dest,expected,4096U)||gpu->exec.submitted!=before+1U){error=EIO;goto out;}
	if(!screen_get_dirty(&output,&dirty)||memcmp(&dirty,&to,sizeof(to))){error=EIO;goto out;}
	if((error=screen_flush(&output)))goto out;
	for(unsigned y=0;y<3U;y++)memcpy(expected+(2U+y)*128U+4U,src+(3U+y)*128U+8U,16U);
	if((error=engine->ops->copy(engine,&output,&to,src,128U,FORMAT_RGBA8888,&from)))goto out;
	if(memcmp(dest,expected,4096U)||gpu->exec.submitted!=before+2U){error=EIO;goto out;}
	if(!screen_get_dirty(&output,&dirty)||memcmp(&dirty,&to,sizeof(to))){error=EIO;goto out;}
	if((error=screen_flush(&output)))goto out;
	if(output.frame!=3U||output.dirty_valid){error=EIO;goto out;}
	dev_dbg(gpu->dev,"Adreno blit2d registry fill/copy passed");
out:
	free(src);free(dest);free(expected);
	return error;
}
#endif

int adreno_hardware_pixels(adreno_platform*gpu){
	adreno_mem source={0},dest={0};
	uint8_t*expected=NULL;
	int error=ENOMEM;
	bool safe=true;
	source.size=dest.size=4096U;
	error=adreno_mem_alloc(gpu->dev,&source,source.size);
	if(!error)error=adreno_mem_alloc(gpu->dev,&dest,dest.size);
	if(error)goto out;
	dma_buffer_view*view=NULL;
	if((error=dma_buffer_acquire(gpu->dev,dest.cpu,dest.iova,dest.size,&view)))goto out;
	dev_dbg(gpu->dev,"Adreno pixel DMA cpu_coherent=%u uncached=%u device_coherent=%u",
		dest.cpu_coherent,view->uncached,dma_is_coherent(gpu->dev));
	dma_buffer_put(view);
	if(!(expected=malloc(dest.size))){error=ENOMEM;goto out;}
	for(unsigned mode=0;mode<7U;mode++){
		color_format sf=mode==5U?FORMAT_RGB565:FORMAT_RGBA8888;
		color_format df=mode==1U||mode==4U||mode==6U?FORMAT_RGB565:FORMAT_RGBA8888;
		adreno_2d_op op={.opcode=mode<2U?ADRENO_2D_FILL:mode==2U?ADRENO_2D_COPY:
			mode==3U?ADRENO_2D_SCALE:ADRENO_2D_CONVERT,
			.src={.iova=source.iova,.size=source.size,.width=16U,.height=16U,.stride=128U,
				.format=sf==FORMAT_RGB565?ADRENO_2D_RGB565:ADRENO_2D_RGBA8888},
			.dst={.iova=dest.iova,.size=dest.size,.width=16U,.height=16U,.stride=128U,
				.format=df==FORMAT_RGB565?ADRENO_2D_RGB565:ADRENO_2D_RGBA8888},
			.sx=2U,.sy=3U,.sw=4U,.sh=3U,.dx=1U,.dy=2U,.dw=4U,.dh=3U,.argb=0xffff00ffU};
		if(mode==3U)op.dw=8U,op.dh=6U;
		memset(dest.cpu,0xa5U,dest.size);
		memcpy(expected,dest.cpu,dest.size);
		memset(source.cpu,0,source.size);
		for(unsigned y=0;y<16U;y++)for(unsigned x=0;x<16U;x++){
			uint8_t rgba[]={x&1U?255U:0U,y&1U?255U:0U,(x^y)&1U?255U:0U,255U};
			uint8_t*p=(uint8_t*)source.cpu+y*128U+x*(sf==FORMAT_RGB565?2U:4U);
			if((error=color_convert(1U,1U,FORMAT_RGBA8888,rgba,sf,p,NULL)))goto out;
		}
		for(unsigned y=0;y<op.dh;y++)for(unsigned x=0;x<op.dw;x++){
			color_convertor_arg convert={.add_alpha=sf==FORMAT_RGB565,.alpha=255U};
			uint8_t solid[]={255U,0U,255U,255U};
			uint8_t*p=expected+(op.dy+y)*128U+(op.dx+x)*(df==FORMAT_RGB565?2U:4U);
			const void*s=mode<2U?(const void*)solid:(uint8_t*)source.cpu+
				(op.sy+y*op.sh/op.dh)*128U+(op.sx+x*op.sw/op.dw)*(sf==FORMAT_RGB565?2U:4U);
			if((error=color_convert(1U,1U,mode<2U?FORMAT_RGBA8888:sf,s,df,p,&convert)))goto out;
		}
		adreno_barrier();
		error=adreno_exec_blit_wait(&gpu->exec,&op,1000U);
		if(error){safe=!gpu->exec.power_on;goto out;}
		adreno_barrier();
		if(memcmp(dest.cpu,expected,dest.size)){
			dev_err(gpu->dev,"Adreno pixel comparison failed at case %u",mode);
			dev_err(gpu->dev,"Adreno pixel IOVA src=%#"FMT_H64" dst=%#"FMT_H64" fence=%u/%u",
				source.iova,dest.iova,gpu->exec.completed,gpu->exec.submitted);
			for(size_t i=0;i<dest.size;i++)if(((uint8_t*)dest.cpu)[i]!=expected[i]){
				dev_err(gpu->dev,"pixel byte %zu read %#x expected %#x",i,
					((uint8_t*)dest.cpu)[i],expected[i]);
				break;
			}
			error=EIO;goto out;
		}
		dev_dbg(gpu->dev,"Adreno pixel case %u passed",mode);
	}
	error=0;
out:
	if(error&&gpu->exec.power_on){
		if(gpu->config.ops->report_faults)gpu->config.ops->report_faults(gpu->config.context);
		(void)adreno_exec_abort(&gpu->exec);
		safe=!gpu->exec.power_on;
	}
	if(safe){
		int cleanup=0;
		if(dest.cpu)cleanup=dma_free_coherent_checked(gpu->dev,dest.size,dest.cpu,dest.iova);
		if(source.cpu){
			int r=dma_free_coherent_checked(gpu->dev,source.size,source.cpu,source.iova);
			if(!cleanup)cleanup=r;
		}
		if(!error)error=cleanup;
	}else dev_err(gpu->dev,"Adreno pixel buffers retained after failed DMA stop");
	free(expected);
	return error;
}
